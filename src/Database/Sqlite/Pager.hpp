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

// The pages of a database file: kept in a cache, changed in transactions that happen completely or not at all. Before a page of the file is overwritten its old
// content is safe in the rollback journal (<database>-journal), or the new one goes to the write-ahead log (<database>-wal) first, both written the way SQLite
// writes them, so that either program can clean up after the other.
//
// One connection has one Pager for each of its databases; what they share is in the SharedFile. A transaction sees the database as it was when it began.
#pragma once
#include "Database/Sqlite/SharedFile.hpp"
#include "ObjectContainer/Hive.hpp"

namespace database::sqlite {

// How hard a checkpoint tries: Passive copies what nobody needs as it was; the others want all of it copied (and say busy if it cannot be); Truncate empties the log too.
enum class Checkpoint : uint8_t { Passive, Full, Truncate };

enum class JournalMode : uint8_t { Delete, Persist, Off, Truncate, Memory, Wal };
const char* journal_mode_name(JournalMode mode);

class Pager;

struct Page {
  Page(allocators::IAllocator& allocator, uint32_t number) : allocator(allocator), number(number) {}
  ~Page() { release_view(allocator, data); }
  Page(const Page&) = delete;
  Page& operator=(const Page&) = delete;

  allocators::IAllocator& allocator;
  uint32_t number;
  uint32_t pins = 0;       // PageRefs to it: it stays in memory while there are any
  bool dirty = false;      // newer than the file and the log
  uint64_t ready = 0;      // the pager's epoch when it was last made writable: while that lasts it can be changed at once
  bool orphan = false;     // no longer in the cache, only in the hands of who still has it pinned
  bool compact = false;    // (for the b-tree) the free space is in one piece; cleared whenever the page is read again
  ByteView data;
  Page* newer = nullptr;   // the list of pages by last use (only those that may be thrown out: not pinned and not dirty)
  Page* older = nullptr;
};

// A page in use.
class PageRef {
 public:
  PageRef() = default;
  ~PageRef() { release(); }
  PageRef(PageRef&& other) : pager_(other.pager_), page_(other.page_) { other.page_ = nullptr; }
  PageRef& operator=(PageRef&& other) {
    if (this != &other) {
      release();
      pager_ = other.pager_;
      page_ = other.page_;
      other.page_ = nullptr;
    }
    return *this;
  }
  PageRef(const PageRef&) = delete;
  PageRef& operator=(const PageRef&) = delete;

  explicit operator bool() const { return page_ != nullptr; }
  uint32_t number() const { return page_ ? page_->number : 0; }
  ConstByteView data() const { return page_->data; }
  // Only after Pager::make_writable().
  ByteView writable() const { return page_->data; }
  Page* page() const { return page_; }
  void release();

 private:
  friend class Pager;
  PageRef(Pager* pager, Page* page) : pager_(pager), page_(page) { ++page_->pins; }
  Pager* pager_ = nullptr;
  Page* page_ = nullptr;
};

// A set of page numbers.
class PageSet {
 public:
  explicit PageSet(allocators::IAllocator& allocator) : bits_(allocator) {}
  bool contains(uint32_t page) const { return page / 64 < bits_.count() && (bits_[page / 64] >> (page % 64) & 1); }
  [[nodiscard]] bool add(uint32_t page) {
    if (page / 64 >= bits_.count() && !bits_.resize(uint64_t{page / 64} + 1 + bits_.count() / 2)) [[unlikely]] return false;
    bits_[page / 64] |= uint64_t{1} << (page % 64);
    return true;
  }
  void clear() { bits_.clear(); }

 private:
  List<uint64_t> bits_;
};

class Pager {
 public:
  Pager(allocators::IAllocator& allocator, Fault& fault);
  ~Pager() { close(); }
  Pager(const Pager&) = delete;
  Pager& operator=(const Pager&) = delete;

  [[nodiscard]] bool open(FileRegistry& registry, filesystem::IFileSystem* files, StringView path, bool create);
  void close();
  bool is_open() const { return static_cast<bool>(shared_); }
  StringView path() const { return shared_ ? shared_->path.view() : StringView(); }
  bool read_only() const { return shared_ && (shared_->read_only || query_only_); }
  bool in_memory() const { return shared_ && shared_->in_memory(); }

  // --- Transactions. begin_read() cleans up after a crash if there is anything to clean up. Fails with Code::Busy when another connection is in the way.
  [[nodiscard]] bool begin_read();
  [[nodiscard]] bool begin_write();
  bool reading() const { return state_ != State::Idle; }
  bool writing() const { return state_ == State::Writing; }
  // Nobody else may even read until the transaction ends (BEGIN EXCLUSIVE).
  [[nodiscard]] bool lock_exclusive();
  // Committing in two steps, so that several databases can change together: after prepare_commit() the new state is on the disk, but a crash still brings the old one
  // back; finish_commit() makes it final. `super_journal`: the file that says that the databases belong together, or "".
  [[nodiscard]] bool prepare_commit(StringView super_journal);
  // `decided`: it has happened already (the super-journal is gone), so that a journal that cannot be removed now is no failure: it counts no longer.
  [[nodiscard]] bool finish_commit(bool decided = false);
  // Removes the file that ties several databases' journals together once none of them is left.
  void remove_super_journal(StringView name);
  [[nodiscard]] bool commit() { return prepare_commit(StringView()) && finish_commit(); }
  // Ends the transaction (reading or writing); what was changed and not committed is undone. False if undoing failed: the next begin_read() tries again.
  bool end();
  bool changed() const { return changed_; }

  // Points in a write transaction to go back to. They count from 0.
  [[nodiscard]] bool open_savepoint();
  uint32_t savepoints() const { return static_cast<uint32_t>(savepoints_.count()); }
  // Undoes everything since savepoint `index` was opened and forgets those opened after it; it stays open itself.
  [[nodiscard]] bool rollback_to(uint32_t index);
  void release_savepoints(uint32_t index);   // forgets savepoint `index` and those after it

  // --- Pages count from 1.
  uint32_t page_size() const { return page_size_; }
  uint32_t usable_size() const { return page_size_ - reserved_; }
  uint32_t page_count() const { return page_count_; }
  uint32_t lock_page() const { return kLockByte / page_size_ + 1; }   // SQLite's locks are taken on its bytes, so it is never used
  [[nodiscard]] bool get(uint32_t number, PageRef* out);
  // A page whose old content does not matter: zeros. It may be one past the end, which makes the database longer.
  [[nodiscard]] bool get_fresh(uint32_t number, PageRef* out);
  [[nodiscard]] bool make_writable(PageRef& page) {
    if (page.page()->ready == epoch_) return true;
    return prepare_page(page.page());
  }
  // Cuts the database down to `pages` pages.
  void truncate(uint32_t pages);
  // Chooses the layout of a database that is still empty. False if it is not, or the size is not a power of two from 512 to 65536.
  bool set_layout(uint32_t page_size, uint32_t reserved);
  // When the open write transaction commits, the database becomes a copy of the one `source` has (VACUUM), whatever the size of its pages.
  // `source` is reading or writing and stays so until then.
  void replace_with(Pager& source) {
    replacement_ = &source;
    changed_ = true;
  }

  // --- Settings
  JournalMode journal_mode() const;
  [[nodiscard]] bool set_journal_mode(JournalMode mode);
  // Copies what is in the log to the database file. *busy: somebody was in the way of it.
  [[nodiscard]] bool checkpoint(Checkpoint how, bool* busy, uint32_t* log_frames, uint32_t* copied_frames);
  void set_cache_pages(uint32_t pages) { cache_pages_ = pages < 10 ? 10 : pages; }
  void set_spill_pages(uint32_t pages) { spill_pages_ = pages; }
  void set_synchronous(uint32_t level) { synchronous_ = level; }
  uint32_t synchronous() const { return synchronous_; }
  void set_query_only(bool on) { query_only_ = on; }
  void set_auto_checkpoint(uint32_t frames) { auto_checkpoint_ = frames; }
  uint32_t auto_checkpoint() const { return auto_checkpoint_; }
  // The number of the version that this transaction reads: the same number means that nothing changed in between.
  uint64_t version() const { return cache_version_; }

  static constexpr uint32_t kLockByte = 0x40000000;
  static constexpr uint32_t kDefaultPageSize = 4096;

 private:
  enum class State : uint8_t { Idle, Reading, Writing };
  struct JournalEntry {
    uint32_t page;
    uint64_t offset;   // of its content in the journal
  };
  struct Savepoint {
    explicit Savepoint(allocators::IAllocator& allocator) : saved(allocator), copies(allocator), reload(allocator) {}
    uint32_t page_count = 0;
    uint64_t journal_entries = 0;
    uint32_t wal_frames = 0;
    WalChecksum wal_checksum;
    PageSet saved;                   // pages whose content at the savepoint can be brought back
    List<SharedPointer<ByteBuffer>> copies;   // ... from here (the page number is in front of the content)
    List<uint32_t> reload;           // ... or by reading them again
  };
  friend class PageRef;

  bool clean_up_locked();
  bool recover_journal();
  bool play_journal(filesystem::IFile& journal, uint64_t size);
  bool read_super_journal(filesystem::IFile& journal, uint64_t size, String* name);
  bool undo();
  bool try_exclusive();
  bool write_page_to_file(uint32_t number, ConstByteView data);
  bool open_wal();
  bool write_wal_header(uint32_t sequence, uint32_t salt0, uint32_t salt1);
  bool append_frames(bool commit);
  bool checkpoint_locked(bool* busy);
  bool load_header();
  bool read_page(uint32_t number, ByteView out);
  bool prepare_page(Page* page);
  bool save_for_savepoints(const Page& page, bool clean, bool in_journal);
  bool journal_page(const Page& page);
  bool open_journal();
  bool write_journal_header();
  bool sync_journal();
  bool write_dirty_pages(bool unpinned_only);
  bool spill();
  bool finish_journal();
  bool collect_dirty(List<Page*>* out);
  bool sync(filesystem::IFile& file, uint32_t level = 1);
  void forget_changes();
  bool add_to_cache(uint32_t number, Page** out);
  void discard(Page* page);
  void drop_cache();
  void unpin(Page* page);
  void list_add(Page* page);
  void list_remove(Page* page);
  bool uses_wal() const { return shared_->wal.active; }
  // The sizes of the headers and sectors of the journals that this writes.
  static constexpr uint32_t kSectorBytes = 512;

  allocators::IAllocator& allocator_;
  Fault& fault_;
  FileRegistry* registry_ = nullptr;
  SharedPointer<SharedFile> shared_;
  State state_ = State::Idle;
  bool query_only_ = false;
  uint32_t page_size_ = kDefaultPageSize;
  uint32_t reserved_ = 0;
  uint32_t page_count_ = 0;

  Hive<Page> pages_;
  Dictionary<uint32_t, Page*> by_number_;
  Page* newest_ = nullptr;
  Page* oldest_ = nullptr;
  uint64_t dirty_count_ = 0;
  uint64_t cache_version_ = 0;
  uint64_t read_version_ = 0;      // the version of the file that this transaction reads
  uint8_t cache_stamp_[16] = {};   // bytes 24 to 39 of the file when the cache was filled
  static constexpr uint64_t kDefaultCacheBytes = 16 << 20;
  uint32_t cache_pages_ = 0;       // pages to keep in memory; 0: kDefaultCacheBytes of them
  uint32_t spill_pages_ = 0;       // dirty pages to keep in memory; 0: 64 MiB of them

  // The write transaction.
  bool changed_ = false;
  bool prepared_ = false;
  bool file_touched_ = false;      // the database file has been written to: undoing takes the journal
  uint32_t original_pages_ = 0;
  JournalMode mode_ = JournalMode::Delete;
  UniquePointer<filesystem::IFile> journal_;
  uint64_t journal_end_ = 0;       // where the next record goes
  uint64_t journal_header_ = 0;    // the header that counts the records being written
  uint32_t journal_unsynced_ = 0;  // records since the journal was last made safe
  uint32_t journal_records_ = 0;   // records behind the current header
  uint32_t nonce_ = 0;
  List<JournalEntry> journal_entries_;
  PageSet journaled_;
  List<UniquePointer<Savepoint>> savepoints_;
  ByteBuffer scratch_;
  Pager* replacement_ = nullptr;
  uint64_t epoch_ = 1;             // a new one whenever pages have to be saved again before they are changed
  bool super_written_ = false;
  bool truncated_ = false;

  uint32_t wal_mark_ = 0;          // the frames of the log that this transaction sees
  uint32_t synchronous_ = 2;
  uint32_t auto_checkpoint_ = 1000;
};

}  // namespace database::sqlite
