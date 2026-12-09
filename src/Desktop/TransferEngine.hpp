/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The work of the File Transfer application (docs/FileTransfer.md), without its window: a queue of files and folders to copy between this
// computer and a server, and the commands of the two file lists (read a folder, make one, rename, delete). Both sides are paths of one
// IFileSystem - the system's mount table, where the servers are the folders /SFTP/<server> and /FTPS/<server> - so a transfer is a copy
// from one path to another, and Direction only says which way the user sees it go.
//
// Everything that touches the file system runs on worker threads, which exist only while there is something to do, so the window never
// waits for the network. As many files move at once as max_transfers() says (one at first), each on a worker of its own; commands are
// carried out one at a time and in the order they were given, on a worker that is free (there is one more than transfers) or between two
// chunks of a transfer: the lists stay usable while large files move. Without threads (the tests: kernel::running() is false) the work is
// done in the caller, before the call that asked for it returns.
//
//  - A folder in the queue is replaced by its contents when its turn comes (the folder is made at the target first). Folders that are
//    symbolic links are left out, so a link that points back up cannot make the queue endless.
//  - A file whose target exists is treated as its IfExists says. Ask parks the item (State::Asking) until answer() and goes on with the next
//    one, so one question does not hold up the queue.
//  - A transfer that is cancelled or fails leaves what it has written where it is: retry() (or a transfer with IfExists::Resume) goes on
//    from there instead of starting over. A connection that breaks is tried again from where it broke (kNetworkRetries times).
//  - The changed function is called (on the worker, or in the caller without threads) whenever items() or the results may look different;
//    it must not block. version() counts those changes.
// Safe from any thread.
#pragma once
#include "FileSystem/IFileSystem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace desktop {

class TransferEngine {
 public:
  static constexpr uint32_t kMaxItems = 20000;       // in the queue at once, finished ones included
  static constexpr uint32_t kMaxCommands = 256;      // waiting commands (and results not yet taken)
  static constexpr uint64_t kChunkBytes = 256 * 1024;
  static constexpr uint32_t kMaxDepth = 64;          // folders inside folders
  static constexpr uint32_t kNetworkRetries = 2;
  static constexpr uint32_t kMaxTransfers = 10;      // files that move at the same time, at the most
  static constexpr uint64_t kMinChunkBytes = 4 * 1024;   // a slow speed limit makes the chunks smaller, down to this

  enum class Direction : uint8_t { Download, Upload };
  enum class State : uint8_t { Queued, Active, Asking, Done, Failed, Cancelled };
  // What to do when the target of a file exists: ask; replace it; replace it if the source is newer or of another size; go on where the
  // target ends (a target that is not shorter than the source is left alone); give the new file another name ("name (2).txt"); leave it.
  enum class IfExists : uint8_t { Ask, Overwrite, OverwriteIfNewer, Resume, KeepBoth, Skip };
  static constexpr uint32_t kIfExistsCount = 6;

  struct Item {
    explicit Item(allocators::IAllocator& allocator) : source(allocator), target(allocator) {}
    uint32_t id = 0;
    Direction direction = Direction::Download;
    State state = State::Queued;
    IfExists if_exists = IfExists::Ask;
    filesystem::Status status = filesystem::Status::Ok;   // why it failed (State::Failed)
    bool folder = false;
    bool skipped = false;         // Done without copying: the target was left as it was
    bool ours = false;            // this item has written to its target (so it may go on, or start over, without asking)
    bool cancel = false;          // asked to stop (Active)
    uint8_t depth = 0;
    uint64_t size = 0, done = 0;  // bytes of the file, and how many of them are at the target
    uint64_t source_modified = 0;
    uint64_t target_size = 0, target_modified = 0;   // what is there already (State::Asking)
    String source, target;
  };

  enum class CommandKind : uint8_t { List, MakeFolder, Remove, Rename, SetMode, Call };
  // What a permission change inside a folder applies to (the folder itself always gets it).
  enum class ModeScope : uint8_t { OnlyThis, Everything, FilesOnly, FoldersOnly };
  // A piece of work of the caller's that has to wait for the network (CommandKind::Call): it gets the command's path and may write an
  // answer into *other; what it returns is the result's status. It runs on a worker, and must not call into the engine.
  using CallFunction = filesystem::Status (*)(void* context, StringView path, String* other);
  // Where the time comes from for the speed limits: microseconds that only go up, and a wait of so many.
  struct TimeSource {
    uint64_t (*now_us)(void* context) = nullptr;
    void (*sleep_us)(void* context, uint64_t us) = nullptr;   // (nullptr: kernel::sleep_us)
    void* context = nullptr;
  };
  struct Result {
    explicit Result(allocators::IAllocator& allocator) : path(allocator), other(allocator), entries(allocator) {}
    uint32_t id = 0;
    CommandKind kind = CommandKind::List;
    uint8_t tag = 0;                                      // whatever the caller gave the command (which list it is for)
    filesystem::Status status = filesystem::Status::Ok;
    String path, other;                                   // the command's path, and the new path of a Rename
    List<filesystem::DirectoryEntry> entries;             // List: folders first, each group by name
  };

  struct Totals {
    uint32_t queued = 0, active = 0, asking = 0, done = 0, failed = 0, cancelled = 0;
    uint64_t bytes_total = 0, bytes_done = 0;             // of the items that are queued, active or asking
    uint32_t waiting() const { return queued + active + asking; }
  };

  explicit TransferEngine(allocators::IAllocator& allocator);
  ~TransferEngine();
  TransferEngine(const TransferEngine&) = delete;
  TransferEngine& operator=(const TransferEngine&) = delete;

  // The file system everything happens on (nullptr: none; what is queued then fails with NoMedia). Waits for the work in progress first; the
  // file system must outlive the engine or be replaced before it goes.
  void set_file_system(filesystem::IFileSystem* fs);
  using ChangedFunction = void (*)(void* context);
  void set_changed(ChangedFunction function, void* context);
  // What new items do when their target exists (Ask at first), and whether a finished file gets its source's modification time.
  void set_if_exists(IfExists action) { __atomic_store_n(&default_if_exists_, static_cast<uint8_t>(action), __ATOMIC_RELEASE); }
  IfExists if_exists() const { return static_cast<IfExists>(__atomic_load_n(&default_if_exists_, __ATOMIC_ACQUIRE)); }
  void set_preserve_times(bool preserve) { __atomic_store_n(&preserve_times_, preserve, __ATOMIC_RELEASE); }
  bool preserve_times() const { return __atomic_load_n(&preserve_times_, __ATOMIC_ACQUIRE); }
  // How many files move at the same time (1 to kMaxTransfers; other values are brought into that range).
  void set_max_transfers(uint32_t count);
  uint32_t max_transfers() const { return __atomic_load_n(&max_transfers_, __ATOMIC_ACQUIRE); }
  // The most bytes a second that all transfers of one direction move together (0: no limit). Needs a time source; without one nothing is held back.
  void set_speed_limit(Direction direction, uint64_t bytes_per_second);
  uint64_t speed_limit(Direction direction) const { return __atomic_load_n(&speed_limit_[static_cast<uint8_t>(direction)], __ATOMIC_ACQUIRE); }
  void set_time_source(const TimeSource& source);
  // The bytes that have arrived at their targets since the engine was made, in each direction (for a speed display).
  uint64_t bytes_moved(Direction direction) const { return __atomic_load_n(&bytes_moved_[static_cast<uint8_t>(direction)], __ATOMIC_ACQUIRE); }

  // --- The queue
  // Queues the copy of `source` (a file, or a folder with everything in it) to `target`, both full paths. Returns the item's number, 0 if
  // it was refused (an empty path, the queue is full, out of memory). The queue is worked on only while processing() is on.
  // `if_exists` (an IfExists, or -1 for what set_if_exists() says) is what this item does when its target is there.
  uint32_t add(Direction direction, StringView source, StringView target, bool folder, uint64_t size, int32_t if_exists = -1);
  // Starts or stops working on the queue. Stopping lets the file in progress end its chunk and puts it back in the queue; it goes on from
  // there when processing starts again. It switches itself off when nothing is left to do.
  void set_processing(bool on);
  bool processing() const { return __atomic_load_n(&processing_, __ATOMIC_ACQUIRE); }
  // Cancels an item that is not finished (the file in progress stops after its chunk). False if there is none with that number or it is finished.
  bool cancel(uint32_t id);
  uint32_t cancel_all();
  // Takes finished items out of the list: the done ones, or the failed and cancelled ones. Returns how many.
  uint32_t clear_finished(bool successful);
  // Takes one item out (not the one in progress).
  bool remove(uint32_t id);
  // Queues a failed or cancelled item again (0: all of them). Returns how many.
  uint32_t retry(uint32_t id);
  // The answer for an item that is Asking (not Ask itself); with `for_all` every other item that is not finished gets the same answer.
  bool answer(uint32_t id, IfExists action, bool for_all);
  // A copy of the items, in queue order: those whose state is in `states` (bits 1 << State), `limit` of them at the most. False if memory
  // ran out (*out is then incomplete).
  static constexpr uint32_t kAllStates = 0x3F;
  static constexpr uint32_t state_bit(State state) { return 1u << static_cast<uint8_t>(state); }
  bool items(List<Item>* out, uint32_t states = kAllStates, uint32_t limit = 0xFFFFFFFFu) const;
  bool item(uint32_t id, Item* out) const;
  // The first item that is Asking; false if none is.
  bool first_asking(Item* out) const;
  Totals totals() const;
  uint64_t version() const { return __atomic_load_n(&version_, __ATOMIC_ACQUIRE); }

  // --- Commands. Each returns its number (0: refused, too many are waiting or out of memory); the outcome comes out of take_result() later.
  uint32_t list(uint8_t tag, StringView path);
  uint32_t make_folder(uint8_t tag, StringView path);
  // Removes a file, or a folder with everything in it.
  uint32_t remove_path(uint8_t tag, StringView path);
  uint32_t rename(uint8_t tag, StringView from, StringView to);
  // Gives `path` the Unix permission bits `mode` (the low twelve bits), and with a scope other than OnlyThis what is inside the folder too.
  uint32_t set_mode(uint8_t tag, StringView path, uint16_t mode, ModeScope scope);
  uint32_t call(uint8_t tag, StringView path, CallFunction function, void* context);
  // The oldest result that has not been taken; null if there is none.
  UniquePointer<Result> take_result();
  // Drops the commands that have not started and the results that have not been taken.
  void drop_commands();

  // Whether the worker has something in hand or waiting.
  bool busy() const;
  // Waits until busy() is false; false on timeout.
  bool wait_until_idle(uint64_t timeout_us);
  // For a caller that drives the engine itself (tests with their own threads): with `manual` nothing runs until run_pending() is called,
  // which does everything that is waiting in the calling thread (and returns at once if another thread is doing it).
  void set_manual(bool manual) { __atomic_store_n(&manual_, manual, __ATOMIC_RELEASE); }
  void run_pending();

  // "name (2).txt" for "name.txt" and number 2: the name a file gets next to one that is there already. False if memory ran out.
  static bool numbered_name(StringView name, uint32_t number, String* out);
  // `folder` + "/" + `name`. False if memory ran out.
  static bool join_path(StringView folder, StringView name, String* out);

 private:
  struct Command {
    explicit Command(allocators::IAllocator& allocator) : path(allocator), other(allocator) {}
    uint32_t id = 0;
    CommandKind kind = CommandKind::List;
    uint8_t tag = 0;
    uint16_t mode = 0;
    ModeScope scope = ModeScope::OnlyThis;
    CallFunction function = nullptr;
    void* context = nullptr;
    String path, other;
  };

  static void thread_main(void* self);
  void work();                              // a worker's loop (it is counted in active_workers_)
  bool work_available() const;              // (with mutex_ held) something a new worker could take right now
  filesystem::Status set_mode_tree(StringView path, uint16_t mode, ModeScope scope, uint32_t depth);
  void throttle(uint32_t id, Direction direction, uint64_t bytes);
  uint64_t chunk_bytes(Direction direction) const;
  void kick();                              // makes sure somebody carries out what is waiting
  void notify();
  uint32_t add_command(Command&& command, StringView path, StringView other);
  bool next_command(Command* out);          // (with mutex_ held)
  void run_command(Command& command);
  void run_waiting_commands();
  void run_item(uint32_t id);
  void expand_folder(const Item& item);
  void copy_file(const Item& item);
  // One go at the bytes from *offset on; Network means the connection broke and *offset says how far it got.
  filesystem::Status copy_range(const Item& item, StringView target, uint64_t* offset, bool truncate, bool* stopped);
  void fail(uint32_t id, filesystem::Status status) { finish(id, State::Failed, status, false); }
  bool has_work() const;                    // (with mutex_ held)
  filesystem::Status free_target(StringView target, String* out);
  int64_t index_of(uint32_t id) const;      // (with mutex_ held) -1 if gone
  void finish(uint32_t id, State state, filesystem::Status status, bool skipped);
  static bool copy_item(const Item& from, Item* to);
  bool should_stop(uint32_t id);

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex mutex_;             // guards everything below that is not atomic
  filesystem::IFileSystem* fs_ = nullptr;
  ChangedFunction changed_ = nullptr;
  void* changed_context_ = nullptr;
  List<Item> items_;
  List<Command> commands_;
  List<UniquePointer<Result>> results_;
  uint32_t next_id_ = 1, next_command_id_ = 1;
  uint32_t active_workers_ = 0;             // threads in work()
  uint32_t transfers_running_ = 0;          // of them, those that have an item in hand
  bool command_running_ = false;            // one of them has a command in hand (commands go one at a time, in order)
  uint64_t next_free_us_[2] = {0, 0};       // per direction: when the bytes allowed so far are used up (the speed limit)
  TimeSource time_;
  bool closing_ = false;                    // work() is to return (the engine goes away, or its file system is being replaced)
  uint32_t workers_ = 0;                    // (atomic) threads that have not left work() for good: the destructor waits for 0
  uint64_t version_ = 0;                    // (atomic)
  bool processing_ = false, manual_ = false, preserve_times_ = false;   // (atomic)
  uint8_t default_if_exists_ = 0;           // (atomic)
  uint32_t max_transfers_ = 1;              // (atomic)
  uint64_t speed_limit_[2] = {0, 0};        // (atomic) bytes a second, by Direction
  uint64_t bytes_moved_[2] = {0, 0};        // (atomic)
};

}  // namespace desktop
