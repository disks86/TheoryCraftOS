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
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Process/AddressSpace.hpp"
#include "Process/ObjectPath.hpp"
#include "Process/IoRequest.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace process {

// Synchronization objects shared by every process of the system: events, mutexes (mutants) and semaphores, with names, so that two programs that open the same name get the
// same object. Handles in a process's table refer to an object by its id; the object lives while a handle (or a name lookup in progress) refers to it.

// The one lock and wake-up all the waiting on these objects (and on threads) is built on: whoever runs the system (the kernel) supplies it. A waiter takes the lock, looks, and
// waits; whoever changes something takes the lock, changes it, and wakes everybody (the waiters look again).
class ISystemSync {
 public:
  virtual void lock() = 0;
  virtual void unlock() = 0;
  // With the lock held: releases it and sleeps until notify_all() or the timeout (nanoseconds, ~0 = none); the lock is held again on return. False on timeout.
  virtual bool wait(uint64_t timeout_ns) = 0;
  virtual void notify_all() = 0;
  // A clock that only goes forward, in nanoseconds (for the timers).
  virtual uint64_t now_ns() { return 0; }

 protected:
  ISystemSync() = default;
  ~ISystemSync() = default;
};

enum class ObjectKind : uint8_t { None, Event, Mutex, Semaphore, Process, Pipe, Timer, Section, Job, ChangeNotification, Mailslot, DebugObject, Token, KeyedEvent, IoCompletion, Reserve, Directory, SymbolicLink, Port,
                                  DxgSharedResource /* "DxgkSharedResource": a Direct3D resource shared through an NT handle (win32k D3DKMTShareObjects) */,
                                  DxgSharedSync /* "DxgkSharedSyncObject": a Direct3D fence shared the same way */ };

// What an object of a kind the manager knows nothing about holds (the Direct3D shares: the kernel-mode driver's exports and the runtime's data). The manager keeps it with the
// object and lets it go when the object goes - after its own lock is let go, since a payload may take other locks (dxgk::Kernel's) when it is destroyed.
// (No virtual destructor - the kernel has no operator delete: a payload is made with SharedPointer::make_as, whose control block destroys it as the class it was made.)
class ObjectPayload {
 protected:
  ObjectPayload() = default;
  ~ObjectPayload() = default;
  ObjectPayload(const ObjectPayload&) = delete;
  ObjectPayload& operator=(const ObjectPayload&) = delete;

 private:
  friend class ObjectManager;
  SharedPointer<ObjectPayload> dropped_next_;      // (the manager's list of payloads to let go once its lock is free)
};

class ObjectManager {
 public:
  static constexpr uint32_t kCapacity = 1024;      // the object slots kept in place; up to kCapacity * (1 + ObjectTable::kChunks) with the chunks added on demand

  explicit ObjectManager(ISystemSync& sync) : sync_(sync) {}
  ~ObjectManager();
  ObjectManager(const ObjectManager&) = delete;
  ObjectManager& operator=(const ObjectManager&) = delete;

  ISystemSync& sync() { return sync_; }
  // Wakes every waiter (takes the lock itself): to be called after anything a waiter looks at changed outside the manager (a thread ended, a process was told to stop).
  void notify();

  // --- making and finding objects (these take the lock themselves). `status` is an NTSTATUS: 0, 0x40000000 (the name existed: the existing object is returned), or an error.
  // `owned` / `signaled`: a mutex created owned by `owner`; an event created signaled. A semaphore starts at `initial` and can reach `maximum`.
  struct Created {
    uint32_t id = 0;           // 0 on failure
    uint32_t status = 0;
    uint32_t end_code = 0;     // pipes: which end the handle is (see below)
    bool existed = false;      // create_pipe: other instances of the name were there (FILE_OPENED rather than FILE_CREATED)
  };
  // `text` is kept with the object: a symbolic link's target, a directory's absolute path (see ObjectPath.hpp).
  Created create(ObjectKind kind, StringView name, bool manual_reset, bool initial_state, int32_t initial, int32_t maximum, uint64_t owner, StringView text = StringView());
  Created open(ObjectKind kind, StringView name);
  // The namespace of the Windows ABI (ObjectPath.hpp): what is at a flat name, the text kept with an object, and the objects in a directory.
  // Names are as long as an UNICODE_STRING allows: they are kept in allocator-backed Strings, and the calls that hand one out copy it into a String of the caller's.
  objpath::Found lookup_entry(StringView flat, bool case_insensitive, objpath::Entry* out);
  [[nodiscard]] bool object_text(uint32_t id, String* out);      // false if it has none (or memory ran out)
  // The `index`-th object (in the order they were made) directly in the directory with the flat name `directory`: its name, kind and the name of its type.
  [[nodiscard]] bool directory_child(StringView directory, uint32_t index, String* name, ObjectKind* kind);
  // A process (waited for by its parent): signalled when it has ended. `pid` finds it again when the process ends.
  Created create_process(uint64_t pid);
  // An object with a payload (ObjectKind::DxgSharedResource / DxgSharedSync): as create(), and the payload goes with the new object (an existing one of the name keeps its own;
  // the status says it existed).
  Created create_with_payload(ObjectKind kind, StringView name, SharedPointer<ObjectPayload> payload);
  // The payload of the object (a reference of the caller's), empty if it has none or there is no such object.
  SharedPointer<ObjectPayload> payload(uint32_t id);

  // --- pipes. A pipe is one object with two ends: end 0 is the server's (CreateNamedPipe, or the write side of CreatePipe), end 1 the client's (CreateFile on the name, or the
  // read side of CreatePipe). Each end is counted separately: the other side sees the end of the data / a broken pipe when no handle to it is left. The buffers come from the
  // allocator given to set_allocator().
  void set_allocator(allocators::IAllocator* allocator) { allocator_ = allocator; }
  allocators::IAllocator* allocator() const { return allocator_; }
  static constexpr uint32_t kPipeInbound = 1, kPipeOutbound = 2, kPipeDuplex = 3;      // the server's direction (PIPE_ACCESS_*); anonymous pipes are outbound
  // `name` empty: an anonymous pipe, already connected. Otherwise a new instance of the pipe of that name (up to `max_instances` of them, 0: no limit), not connected.
  Created create_pipe(StringView name, uint32_t out_size, uint32_t in_size, uint32_t max_instances, uint32_t access, bool message_type = false, uint64_t pid = 0, uint32_t disposition = 3);
  // A client connects to an instance of the named pipe that is not connected yet (status 0xC0000034 if no pipe has the name, 0xC00000AE if all are connected).
  // `want_read` / `want_write`: what the client asks for; an instance whose direction does not allow it is refused (0xC0000022) and stays unconnected.
  Created connect_pipe(StringView name, bool want_read, bool want_write, uint64_t pid = 0);
  // An end is named by an `end_code`: bit 0 says which end, the rest (for the client end) which connection it belongs to, so that a handle left over from a connection the server
  // ended cannot be mistaken for the next client.
  void add_pipe_end(uint32_t id, uint32_t end_code);
  void release_pipe_end(uint32_t id, uint32_t end_code);
  enum class PipeResult { Ok, WouldBlock, Broken, Closing, NotConnected, Listening, MoreData, NoResources, InvalidState, Busy };      // MoreData: a message was read in part (the data moved is valid)      // (Listening: the server end has not had a client yet; NotConnected: the server disconnected it)
  // The lock must be held (sync().lock()) for the _locked calls. Read/write move what fits (at least one byte) or say why not.
  PipeResult pipe_read_locked(uint32_t id, uint32_t end_code, uint8_t* out, uint32_t capacity, uint32_t* got, bool peek = false, uint32_t* available = nullptr, bool message_mode = false, uint32_t* message_length = nullptr);
  // (A message-type pipe keeps what each write wrote as a message. message_mode reads one message at a time; message_length gets the length of the first one, 0 for a byte pipe.)
  // Writes what fits at once as a message of its own (the part that does not fit stays with the caller): for a pipe that does not make the caller wait.
  PipeResult pipe_write_locked(uint32_t id, uint32_t end_code, const uint8_t* data, uint32_t count, uint32_t* done);
  // The server end listens: Ok if a client is connected (already or now), WouldBlock otherwise.
  PipeResult pipe_listen_locked(uint32_t id);
  // How much this end wrote that the other end has not read yet (0 when the other end is gone).
  uint32_t pipe_room_locked(uint32_t id, uint32_t end_code);      // how much more this end can write before the pipe is full
  uint32_t pipe_pending_locked(uint32_t id, uint32_t end_code);
  bool pipe_disconnect(uint32_t id);      // false if nothing was connected      // the server ends the connection (the instance can listen again)
  // --- operations. A call that has to wait is an operation of the pipe, with a tag: it is served in the order it was made (reads), a write that does not fit is queued whole,
  // as the other end sees it at once (peeking, ReadDataAvailable), and is complete when enough was read to make room. An operation is cancelled by its tag, which takes back
  // the bytes of a write that have not been read. The call that made an operation either waits for it itself (pipe_op_poll_locked, pipe_op_release) or hands it to an IoRequest
  // (pipe_pend_locked), which ends with it and carries its outcome to the program.
  enum class PipeOpKind : uint8_t { None, Read, Write, Flush, Listen };
  enum class PipeOpPoll { Missing, Pending, Done };
  struct PipeOpResult {
    uint32_t status = 0, transferred = 0;
    ByteView data;      // a read: what it took, to be given back with pipe_op_free_data
  };
  static constexpr uint32_t kMaxPipeWrite = 8u << 20;      // the longest write that is queued as one (longer ones are cut)
  // Read: Ok/error when it can be answered now (nothing was queued), WouldBlock when it was queued as `tag`.
  PipeResult pipe_begin_read_locked(uint32_t id, uint32_t end_code, uint32_t length, bool message_mode, uint64_t owner, uint32_t* tag);
  // Write: Ok when all of it went at once (`done` bytes, no operation), WouldBlock when it is queued as `tag`, or why not.
  PipeResult pipe_begin_write_locked(uint32_t id, uint32_t end_code, ConstByteView data, uint64_t owner, uint32_t* tag, uint32_t* done);
  // TransactNamedPipe: `data` is written as a message that does not make it wait (it is queued like any write, but nobody waits for it) and then a read of at most
  // `read_length` is queued as `tag` (WouldBlock). InvalidState if the pipe is not a message pipe read as messages, Busy if there is something to read already.
  PipeResult pipe_begin_transact_locked(uint32_t id, uint32_t end_code, ConstByteView data, uint32_t read_length, bool message_mode, uint64_t owner, uint32_t* tag);
  PipeResult pipe_begin_listen_locked(uint32_t id, uint64_t owner, uint32_t* tag);
  // Waits until what this end wrote has been read: Ok at once, WouldBlock when queued as `tag`.
  PipeResult pipe_begin_flush_locked(uint32_t id, uint32_t end_code, uint64_t owner, uint32_t* tag);
  PipeOpPoll pipe_op_poll_locked(uint32_t id, uint32_t end_code, uint32_t tag, PipeOpResult* result);      // Done: the result is moved out, the operation stays until released
  PipeResult pipe_op_cancel_locked(uint32_t id, uint32_t end_code, uint32_t tag, uint32_t status);      // Ok if it was pending (now finished with `status`), else Broken
  void pipe_op_release(uint32_t id, uint32_t tag);      // takes the operation away (what the thread that waited for it has done)
  void pipe_op_free_data(ByteView& data);
  void pipe_owner_gone(uint64_t pid);      // the process ended: what it waits for is cancelled
  // A thread that waits in the kernel for a call on a pipe end (one that is not an operation of the pipe): while it does, the file object is not signalled, and
  // CancelSynchronousIo can end the call. begin returns a slot (1 and up), 0 if there is none.
  uint32_t pipe_sync_begin(uint32_t id, uint32_t end_code, uint64_t thread, uint64_t iosb = 0);
  bool pipe_sync_cancelled_locked(uint32_t slot);
  void pipe_sync_end(uint32_t slot);
  bool pipe_cancel_synchronous(uint64_t thread, uint64_t iosb = 0);      // false if the thread waits for no call
  // A pipe end tied to an I/O completion port (NtSetInformationFile FileCompletionInformation): the port object is referenced while it is tied. `flags` are the
  // FILE_SKIP_COMPLETION_PORT_ON_SUCCESS (1) and FILE_SKIP_SET_EVENT_ON_HANDLE (2) of FileIoCompletionNotificationInformation.
  bool pipe_set_port(uint32_t id, uint32_t end_code, uint32_t port_object, uint64_t key);
  void pipe_set_port_flags(uint32_t id, uint32_t end_code, uint32_t flags);
  bool pipe_port(uint32_t id, uint32_t end_code, uint32_t* port_object, uint64_t* key, uint32_t* flags);      // false if the end is not tied to a port
  // A call that waits on the pending operation `tag` of an end becomes the request made from `request` (see IoRequest.hpp): when the operation ends, the request ends with its
  // outcome (and, for a read, its data). `signal_file`: the call has no event of its own, so the file object is not signalled until it ends. False if the request cannot be
  // queued; the operation is cancelled then.
  bool pipe_pend_locked(uint32_t id, uint32_t end_code, uint32_t tag, const io::IoRequest& request, bool signal_file);
  uint32_t pipe_end_refs_locked(uint32_t id, uint32_t end_code);
  // FILE_PIPE_DISCONNECTED_STATE 1, _LISTENING_STATE 2, _CONNECTED_STATE 3, _CLOSING_STATE 4 of an end (0 if there is no such pipe).
  uint32_t pipe_state_locked(uint32_t id, uint32_t end_code);      // the handles (of every process) that hold the end
  bool pipe_client_gone_locked(uint32_t id, uint32_t end_code);      // a client end whose server disconnected it
  // The event of the file object of an end: set when it is made, reset when an operation that waits is started on it, set when one that was started without an event of its
  // own is over (what a wait on the handle looks at).
  bool pipe_file_signaled_locked(uint32_t id, uint32_t end_code);
  void pipe_set_file_signaled(uint32_t id, uint32_t end_code, bool signaled);
  bool pipe_name_exists_locked(StringView name);      // some instance of the pipe exists (listening or not)
  [[nodiscard]] bool object_name(uint32_t id, String* out);      // the name a pipe (or other named object) was made with; false if it has none (or memory ran out)
  bool pipe_name_available_locked(StringView name);      // some instance of the named pipe is not connected
  struct PipeInfo {
    bool anonymous = false, connected = false, message_type = false;
    uint32_t access = 0, out_size = 0, in_size = 0, max_instances = 0, instances = 0;
  };
  bool pipe_info(uint32_t id, PipeInfo* out);
  // The processes of a connection: `which` 0 the client, 1 the server. Ok, or why the end has no answer (NotConnected: the server disconnected it, Listening: nobody is connected).
  PipeResult pipe_process(uint32_t id, uint32_t end_code, uint32_t which, uint64_t* pid);
  // A write on a pipe that does not make the caller wait (PIPE_NOWAIT): what the reads that wait take and what fits goes, the rest is not written; `done` says how much.
  PipeResult pipe_write_nowait_locked(uint32_t id, uint32_t end_code, ConstByteView data, uint32_t* done);
  void process_exited(uint64_t pid, uint32_t code);
  // A handle to the process object of `pid` (made if there is none and `create` says the process exists).
  Created open_process(uint64_t pid, bool create);
  bool query_process(uint32_t id, bool* exited, uint32_t* code, uint64_t* pid);
  void add_ref(uint32_t id);
  void release(uint32_t id);
  void release_locked(uint32_t id);
  ObjectKind kind(uint32_t id);

  // --- I/O requests and completion ports (IoRequest.hpp). The _locked calls need the system lock; the others take it.
  io::IoRequest* io_add_locked(const io::IoRequest& request);      // takes a reference on the request's event and port objects; nullptr if there is no room
  io::IoRequest* io_find_locked(uint32_t id);
  bool io_complete_locked(uint32_t id, uint32_t status, uint64_t information, ByteView data = ByteView());
  uint32_t io_ready() const;      // finished requests nobody has taken (no lock)
  // The finished requests of a process, oldest first (they leave the table; the caller applies them, then io_dispose()s each).
  uint32_t io_take_completed(uint64_t owner, io::IoRequest* out, uint32_t capacity);
  void io_dispose(io::IoRequest& request);      // lets go of the data and of the references the request held
  // Cancels the pending requests on an end of an object (`end`: 0/1 as the pipe has it) that were made by `owner` (0: any process), by `thread` (0: any thread) and, when
  // `status_block` is not 0, with that IO_STATUS_BLOCK; they end with `status`. How many there were.
  uint32_t io_cancel_locked(uint32_t source, uint32_t end, uint64_t owner, uint64_t thread, uint64_t status_block, uint32_t status, bool closing = false);
  uint32_t io_cancel_thread(uint64_t thread);      // a thread ended: what it has pending on any object is cancelled
  void io_owner_gone(uint64_t pid);      // a process ended: its requests are dropped; those that have a completion port with a context report to it
  bool io_signal_source(uint32_t source, uint32_t end);      // the file object of an end is signalled (a call without an event of its own completed)
  bool is_port(uint32_t id);
  bool is_port_locked(uint32_t id) { return port_queue_locked(id) != nullptr; }
  // A thread waiting in NtRemoveIoCompletion(Ex) on a port. A packet posted while threads wait is handed to the newest of them (last in, first out, as NT does) and
  // never sits in the queue, so a thread that waits for the port object itself is not woken by it; when the last handle to the port is closed every waiter is told
  // (abandoned). The record lives on the waiting thread's stack and is linked into its port only while it waits, under the lock.
  struct PortWaiter {
    PortWaiter* next = nullptr;
    io::Packet handed;
    bool filled = false, abandoned = false;
  };
  bool port_wait_begin_locked(uint32_t port_object, PortWaiter* waiter);      // false if it is not a port
  void port_wait_end_locked(uint32_t port_object, PortWaiter* waiter);        // unlinks it; a packet handed to it and not taken goes back to the queue
  // References that are not handles (a file, pipe end, job or I/O request tied to the port): when only these are left, the port is run down as when its last handle
  // is closed.
  void add_internal_ref(uint32_t id);
  void add_internal_ref_locked(uint32_t id);
  void release_internal(uint32_t id);
  void release_internal_locked(uint32_t id);
  bool port_post(uint32_t port_object, const io::Packet& packet);
  bool port_post_locked(uint32_t port_object, const io::Packet& packet);
  bool port_remove_locked(uint32_t port_object, io::Packet* out);
  uint64_t port_depth_locked(uint32_t port_object);

  // --- operations on one object (they take the lock and wake the waiters). They return an NTSTATUS.
  uint32_t set_event(uint32_t id, int32_t* previous);
  uint32_t reset_event(uint32_t id, int32_t* previous);
  uint32_t pulse_event(uint32_t id, int32_t* previous);
  uint32_t release_mutex(uint32_t id, uint64_t owner, int32_t* previous_count);
  uint32_t release_semaphore(uint32_t id, int32_t count, int32_t* previous);
  // A thread (or all the threads of a process) ended: the mutexes it owns become abandoned and free.
  void abandon_thread(uint64_t thread);
  void abandon_process(uint64_t process);

  // --- sections: memory that processes map into their address spaces (CreateFileMapping). Named ones are shared by name. A section backed by a file reads it when made and
  // writes it back when asked to flush, when its last view goes away and when it is gone.
  struct SectionInfo {
    uint64_t size = 0;
    bool writable = false, file_backed = false;
    uint32_t page = 0;      // the PAGE_* protection it was made with
    uint32_t attributes = 0;      // what NtQuerySection reports: SEC_COMMIT / SEC_RESERVE / SEC_FILE / SEC_NOCACHE ...
    uint64_t reported_size = 0;   // an image section: the size NtQuerySection reports (0: the rounded size)
  };
  // `fs` / `host_path`: the file that backs it (nullptr: plain memory, zero at the start). A file is read into the section (its size or `size`, the bigger).
  Created create_section(StringView name, uint64_t size, uint32_t page, uint32_t attributes, filesystem::IFileSystem* fs, StringView host_path);
  // The memory of the section for AddressSpace::map_shared(); false if there is no such section.
  bool section_memory(uint32_t id, uint8_t** storage, uint64_t* size, SharedMemory** owner);
  bool section_info(uint32_t id, SectionInfo* out);
  void section_set_reported_size(uint32_t id, uint64_t size);
  // The lower-case name of the file behind the section (no folders, cut to 39 characters); false if it has no file.
  bool section_file_name(uint32_t id, char (&out)[40]);
  // The system path of the file behind the section ("/Windows/Windows/System32/x.dll"), by its id or by the owner its views were mapped with; false if it has none.
  [[nodiscard]] bool section_file_path(uint32_t id, String* out);
  [[nodiscard]] bool section_file_path_of_owner(const SharedMemory* owner, String* out);
  // SEC_RESERVE sections: which pages VirtualAlloc has committed. `owner` is what AddressSpace::map_shared() was given; `offset` counts from the start of the section.
  bool section_reserved(const SharedMemory* owner);
  uint64_t section_offset(const SharedMemory* owner, const uint8_t* pointer);
  void section_commit_pages(const SharedMemory* owner, uint64_t offset, uint64_t length);
  bool section_page_committed(const SharedMemory* owner, uint64_t offset);
  // A section of a file made with SEC_RESERVE is extendable, as on Windows: a view mapped with MEM_RESERVE may reach past the section's end, those pages are only
  // reserved, and committing them (VirtualAlloc MEM_COMMIT in the view) extends the section and its file to the end of the committed pages.
  void section_set_extendable(uint32_t id);
  [[nodiscard]] bool section_extendable(uint32_t id);
  [[nodiscard]] bool section_extendable_owner(const SharedMemory* owner);
  // Makes the section's memory hold at least `end` bytes (rounded up to pages) for a reserved view of an extendable section. The memory moves only while no view maps it;
  // the old block is kept until the section goes (a view being mapped at that moment may still hold it: see map_view_in). An NTSTATUS.
  [[nodiscard]] uint32_t section_reserve_capacity(uint32_t id, uint64_t end);
  // Pages up to `end` (bytes from the start of the section) were committed in a view of an extendable section: the section and its file grow to `end` if they are
  // shorter. An NTSTATUS (STATUS_SECTION_TOO_BIG beyond the memory the section holds, the file system's error if the file cannot grow).
  [[nodiscard]] uint32_t section_extend(const SharedMemory* owner, uint64_t end);
  // Is there a section (a mapping handle or a view) of the file at this path in the OS file system? A file in that state cannot be truncated, deleted or renamed.
  // 0: none, 1: a data section, 2: an image section.
  uint32_t file_has_section(StringView host_path);
  // A program wrote to (or reads from) the file at `host_path` through a handle. A data section of a file is a copy of it, so the copy is kept coherent the way Windows
  // keeps views and ReadFile/WriteFile coherent: a write goes into the copies too, and a read sees what was written through a writable view and not yet written back.
  // (SQLite writes pages with WriteFile and reads them back through its MapViewOfFile view: a stale copy is a "corrupt" database.) `offset` is in the file.
  bool any_file_sections() const { return __atomic_load_n(&file_sections_, __ATOMIC_ACQUIRE) != 0; }
  void file_written(StringView host_path, uint64_t offset, ConstByteView data);
  void file_read(StringView host_path, uint64_t offset, ByteView data);
  // The base the contents of an image section are relocated for: every view shows the image as it is at that base (Windows relocates an image section once, for its
  // system-wide base; a view elsewhere is STATUS_IMAGE_NOT_AT_BASE and left for the loader). The first call sets it to `candidate`; true if it was set before.
  [[nodiscard]] bool section_image_base(uint32_t id, uint64_t candidate, uint64_t* base);
  void flush_section(uint32_t id);
  void flush_section_at(uint32_t index);      // (by its index among the sections)
  // How many views and handles keep the section alive (for the mapping side: see SharedMemory).
  void section_count(uint32_t index, int32_t delta);

  // --- byte-range locks on files (LockFileEx): advisory, for the whole system; a file is named by its path in the OS file system, a lock belongs to an open file (`owner`)
  enum class LockResult { Granted, Conflict, Full };
  LockResult lock_range_locked(StringView path, const void* owner, uint64_t offset, uint64_t length, bool exclusive);      // (the lock must be held)
  bool unlock_range(StringView path, const void* owner, uint64_t offset, uint64_t length);
  void unlock_all(const void* owner);      // the open file is gone
  // flock(): the one lock an open file has on the whole of a file, shared or exclusive. Asking again changes the kind it has (granted only if no other open file's lock
  // stands in the way; the one it has stays until then). Taken off with unlock_range(path, owner, 0, kWholeFile), or with the open file. (The lock must be held.)
  static constexpr uint64_t kWholeFile = ~uint64_t{0};
  LockResult lock_whole_locked(StringView path, const void* owner, bool exclusive);

  // fcntl() record locks (F_SETLK, F_OFD_SETLK), by the POSIX rules: a lock of `owner` over `length` bytes from `offset` replaces whatever the same owner had there (its
  // other locks are cut or split around the range), Unlock only takes away. Conflict when another owner's lock stands in the way (*blocker, if given, is that lock).
  // With `test_only` nothing changes (F_GETLK). These locks and the ones above do not see each other. (The lock must be held.)
  enum class RecordKind : uint8_t { Unlock, Shared, Exclusive };
  struct RecordLock {
    uint64_t offset = 0, length = 0;
    bool exclusive = false;
    const void* owner = nullptr;
  };
  LockResult record_lock_locked(StringView path, const void* owner, uint64_t offset, uint64_t length, RecordKind kind, bool test_only, RecordLock* blocker);

  // --- sharing of files (the access an open file has and the access it lets others have): a new open fails with a sharing violation if the access it wants is not shared by an
  // open file of the same path, or if it shares less than the access an open file already has. `access` and `share` use ShareBits. Opens that want none of the three (attribute
  // queries) neither conflict nor count.
  static constexpr uint32_t kShareRead = 1, kShareWrite = 2, kShareDelete = 4;
  enum class ShareResult { Granted, Violation, Full };
  ShareResult share_acquire(StringView path, const void* owner, uint32_t access, uint32_t share);      // (owner null: only check)
  // Would an open wanting `access` with everything shared be allowed? (Deleting a file, renaming it.) Takes the lock itself.
  bool share_allows(StringView path, uint32_t access);
  void share_release(const void* owner);      // the open file is gone
  void share_retarget(const void* owner, StringView new_path);      // the open file was renamed: its share now belongs to the new name
  // The open files of `path` (at most `capacity` of them are written to `owners`); how many there are.
  uint32_t share_owners(StringView path, const void** owners, uint32_t capacity);
  bool share_any_below(StringView directory);      // whether anything below the folder `directory` is open (it cannot be renamed meanwhile)

  // --- file times finer than the file systems keep them: the time of a file in 100 ns units since 1601 (Windows' FILETIME), kept by path for files that were written, created or had
  // their times set while the system runs. `which` says which of created (1), accessed (2) and written (4) a call sets; 0 in a field read back means no precise time is known.
  // The Windows attributes no file system here keeps (hidden, system, archive, temporary, offline, not content indexed) are kept with them: `which` 8 sets them, and
  // `attributes_known` says whether they were ever set for the file.
  struct FileTimes {
    uint64_t created = 0, accessed = 0, written = 0;
    uint32_t attributes = 0;
    bool attributes_known = false;
  };
  void file_times_set(StringView path, uint32_t which, const FileTimes& times);
  bool file_times_get(StringView path, FileTimes* times);
  void file_times_move(StringView from, StringView to);      // the file was renamed
  void file_times_forget(StringView path);                   // the file is gone

  // --- security blobs, kept by key for as long as what they belong to is there: the self-relative security descriptors (AccessCheck.hpp) of files and directories (the key is the path) and
  // of kernel objects, processes, threads and registry keys (object_key()), and the blobs of tokens (src/Windows/tcos_token.h). A bounded number can be kept (kMaxSecurity, together
  // kMaxSecurityBytes): security_set() says whether this one fit.
  // A file or directory can also keep its extended attributes here (kind kBlobExtendedAttributes, WindowsEa.hpp), which follow the node when it is renamed and go with
  // it, as its descriptor does; `kind` keeps the two apart under one key.
  static constexpr uint8_t kBlobSecurity = 0, kBlobExtendedAttributes = 1;
  bool security_room();
  bool security_set(StringView path, ConstByteView descriptor, uint8_t kind = kBlobSecurity);
  uint32_t security_get(StringView path, ByteView out, uint8_t kind = kBlobSecurity);      // the size of the descriptor written to `out`, 0 if the node has none or it does not fit
  uint32_t security_size(StringView path, uint8_t kind = kBlobSecurity);      // the size of the descriptor kept, 0 if none
  // How much of the table is in use (of kMaxSecurity entries and kMaxSecurityBytes): a full one refuses security_set(), and with it new tokens and
  // changes to them. `refused`: how often that happened so far.
  struct SecurityUse {
    uint32_t entries = 0, capacity = 0, refused = 0;
    uint64_t bytes = 0;
  };
  SecurityUse security_use();
  void security_erase(StringView path, uint8_t kind);      // the node keeps no blob of that kind any more
  static constexpr uint32_t kMaxSecurityBlob = 16384, kMaxSecurityBytes = 4u << 20;      // the longest blob, and all of them together
  static constexpr uint32_t kMaxExtendedAttributesBlob = 65536;      // (the most extended attributes NTFS keeps on one file)
  static uint32_t object_key(char tag, uint32_t id, char (&out)[16]);      // the key of an object's blob: 't' its token, 's' its security descriptor
  // The key of the security descriptor of a named pipe: one for every instance of the name (Windows keeps it with the pipe, not the instance), kept until the last
  // instance is gone. False for an empty name (or if memory ran out).
  [[nodiscard]] static bool pipe_security_key(StringView name, String* out);
  void security_move(StringView from, StringView to);       // the node (and what is below it) was renamed
  void security_forget(StringView path);                    // the node is gone

  // --- symbolic links as the program that made them wrote them: the file systems keep the place a link points to, the program also wants the text it gave (a reparse point
  // has it as the "print name", and a relative target stays relative). Kept by the link's path for as long as the link is there.
  void link_note(StringView link_path, StringView target_text);
  uint32_t link_text(StringView link_path, char* out, uint32_t capacity);      // the target text, 0 if none is known
  void link_forget(StringView link_path);

  // --- the file a process was started from (its Win32 path), kept by process id while it runs and for a while after: what NtQueryInformationProcess answers about another process.
  void process_image_note(uint64_t pid, StringView path);
  uint32_t process_image_get(uint64_t pid, char* out, uint32_t capacity);      // the length of the path, 0 if none is known (or it does not fit)

  // --- job objects (kind Job: create() and open() make and find them). A job groups processes: its limits (active process count, kill on close, breakaway) are enforced and
  // its members can be ended together. A process belongs to at most one job; the processes it starts join the same job. Members are ended by a flag that they see themselves
  // at their next system call or timer tick (job_kill_for(), which takes no lock). All these take the lock themselves.
  static constexpr uint32_t kJobMaxMembers = 64, kJobMaxJobs = 32;
  static constexpr uint32_t kJobLimitActiveProcess = 0x8, kJobLimitAffinity = 0x10, kJobLimitPriorityClass = 0x20, kJobLimitBreakawayOk = 0x800, kJobLimitSilentBreakawayOk = 0x1000,
                            kJobLimitKillOnClose = 0x2000, kJobLimitAll = 0x3FFFu;
  struct JobInfo {
    uint64_t per_process_time = 0, per_job_time = 0, min_working_set = 0, max_working_set = 0, affinity = 0, process_memory_limit = 0, job_memory_limit = 0;
    uint32_t limit_flags = 0, active_limit = 0, priority_class = 0, scheduling_class = 0, ui_flags = 0;
    uint32_t total_processes = 0, active_processes = 0, terminated_processes = 0;
  };
  // A process may be in several jobs (nested, as since Windows 8: a job assigned to a process already in one is inside it); limits, kills and events of each apply.
  uint32_t job_assign(uint32_t job, uint64_t pid);                  // NTSTATUS: 0, access denied (already in this job), quota exceeded
  uint32_t job_of_process(uint64_t pid);                            // the job object's id (the innermost: the one it joined last), 0 if none
  bool job_contains(uint32_t job, uint64_t pid);                    // whether the process is in that job (at any depth)
  // A process starts another: the child joins the parent's job unless it breaks away (`breakaway`: asked to; allowed only if the job says so). NTSTATUS.
  uint32_t job_inherit(uint64_t parent, uint64_t child, bool breakaway);
  void job_forget(uint64_t pid);                                    // the process is not a member any more (it ended, or it could not be started)
  uint32_t job_terminate(uint32_t job, uint32_t code);              // flags every member to end with `code`
  bool job_info(uint32_t job, JobInfo* out, uint64_t* pids, uint32_t capacity, uint32_t* pid_count);
  uint32_t job_set(uint32_t job, const JobInfo& in, bool extended);       // NTSTATUS
  bool job_kill_for(uint64_t pid, uint32_t* code);                  // lock-free: has this process been flagged to end?
  uint32_t pending_job_kills() const { return __atomic_load_n(&pending_kills_, __ATOMIC_ACQUIRE); }      // members flagged to end that still run (0: job_kill_for() costs nothing)
  // A completion port (JobObjectAssociateCompletionPortInformation): the job keeps the JOB_OBJECT_MSG_* events (new process, exit, no process left) for whoever reads them
  // from the port. NTSTATUS: invalid parameter if a port is associated already (and `present`). Associating queues a new-process event for each process in the job.
  uint32_t job_set_port(uint32_t job, uint64_t key, uint32_t port_object);      // port_object 0: no port. The events are packets of the port (key, process id as the context, the message as the information).

  // --- change notifications (kind ChangeNotification; FindFirstChangeNotification/ReadDirectoryChangesW): a handle that becomes signalled, exactly like a manual-reset
  // event, when something is created, deleted, renamed or linked directly under the directory it watches (or anywhere under it, if `watch_subtree`). Reset it
  // (FindNextChangeNotification) with reset_event(), which this kind shares with Event. `filter` is matched against the kind of each change (see
  // notify_entry_changed).
  // A watch also queues what changed (action + name), FILE_NOTIFY_INFORMATION-style, for ReadDirectoryChangesW - a plain FindFirstChangeNotification watch just never
  // drains that queue, relying only on `signaled`, so one mechanism serves both APIs exactly as it does on real Windows (both go through the same underlying service).
  static constexpr uint32_t kMaxWatches = 128, kWatchPathBytes = 512, kMaxWatchRecords = 32, kWatchNameBytes = 128;
  Created create_change_notification(StringView path, bool watch_subtree, uint32_t filter);
  // FILE_NOTIFY_CHANGE_* bits a change is matched against the watch's `filter` with (0: matches every watch).
  static constexpr uint32_t kChangeFileName = 0x1, kChangeDirName = 0x2, kChangeAttributes = 0x4, kChangeSize = 0x8, kChangeLastWrite = 0x10, kChangeLastAccess = 0x20, kChangeCreation = 0x40, kChangeSecurity = 0x100;
  // Call after any successful change to a directory's contents (a file or subdirectory created, deleted, linked, or its attributes, size or times changed): `changed_path`
  // is the changed entry's own full virtual path; `action` is a FILE_ACTION_* constant; `filter_mask` says what kind of change it is (a file's or a directory's name, its
  // attributes, size ...). Signals every watch whose directory this is under (or equal to) and whose filter has one of those bits, and queues a record for it if there is
  // room (a full queue sets its overflow flag - `signaled` still fires, so a FindFirstChangeNotification-only watcher is unaffected, and ReadDirectoryChangesW then answers
  // STATUS_NOTIFY_ENUM_DIR, as the real one does when its buffer overflows). A removed directory also signals the watches of that very directory.
  void notify_entry_changed(StringView changed_path, uint32_t action, uint32_t filter_mask);
  // A rename: a watch that covers both names gets the old-name and new-name records, one that covers only the old name a removal, only the new name an addition.
  void notify_entry_renamed(StringView old_path, StringView new_path, uint32_t filter_mask);
  // The first call of ReadDirectoryChangesW on a handle decides if the watch keeps what changed (a call with no buffer only ever learns that something did: STATUS_NOTIFY_ENUM_DIR).
  void watch_set_want_data(uint32_t id, bool want_data);

  // --- the watch of a directory handle (NtNotifyChangeDirectoryFile, ReadDirectoryChangesW). Made on the handle's first call with that call's filter and subtree flag,
  // and kept for the rest of the file object's life, as NT keeps its notify structure: it queues what changes from then on, between calls too. Its object also stands
  // for the file object's own signalled state (what a wait on the directory handle sees): signalled while no call is under way, reset when a call starts, set when a
  // call that has no event of its own ends. The calls that cannot be answered at once are I/O requests (IoRequest.hpp) queued on the watch, oldest first; the first
  // change completes the oldest with everything queued.
  static constexpr uint32_t kStatusNotifyCleanup = 0x10Bu, kStatusNotifyEnumDir = 0x10Cu, kStatusDeletePending = 0xC0000056u, kStatusPending = 0x103u;
  Created create_directory_watch(StringView path, bool watch_subtree, uint32_t filter);
  void watch_file_reset_locked(uint32_t id);
  void watch_file_signal(uint32_t id);
  void watch_file_signal_locked(uint32_t id);
  // What a call with a buffer of `length` bytes is answered with now: kStatusPending if nothing has changed since the last call; STATUS_NOTIFY_ENUM_DIR (nothing in
  // *data) if more changed than the watch could keep, than fits in `length`, or the call has no buffer; STATUS_DELETE_PENDING once the directory itself is gone (after
  // what changed before); STATUS_NOTIFY_CLEANUP once its handle is closed; or success, with the FILE_NOTIFY_INFORMATION records in *data (allocated: hand it to an
  // I/O request or let go of it with release_bytes) and their length in *information. What is answered is taken from the watch.
  uint32_t watch_take_notify_locked(uint32_t id, uint32_t length, ByteView* data, uint64_t* information);
  // Queues a request (made by io_new_request) on the watch; it completes with the next change. False if there is no room for it (its references are not taken then).
  bool watch_pend_locked(uint32_t id, const io::IoRequest& request);
  // Ends the pending requests on the watch made by `owner` (0: any process), by `thread` (0: any thread) and, if `status_block` is not 0, with that IO_STATUS_BLOCK,
  // with `status`. How many there were.
  uint32_t watch_cancel_locked(uint32_t id, uint64_t owner, uint64_t thread, uint64_t status_block, uint32_t status);
  // The last handle of the file object is closed (its cleanup): the pending requests end with STATUS_NOTIFY_CLEANUP, as do calls that wait for the watch in the
  // kernel (they hold a reference of it, so it stays until they have seen that).
  void watch_cleanup(uint32_t id);
  void release_bytes(ByteView& data);
  struct WatchRecord { uint32_t action = 0; char name[kWatchNameBytes] = {}; uint32_t name_size = 0; bool directory = false; uint32_t rename = 0; };      // (directory: what changed is one; rename: not 0 for the records of a rename, the same number for the old and the new name wherever they are told)
  // FILE_NOTIFY_INFORMATION { ULONG NextEntryOffset; ULONG Action; ULONG FileNameLength (bytes); WCHAR FileName[]; } for each record, each starting on a 4-byte
  // boundary, the last one with NextEntryOffset 0 and not padded. False if they do not fit in `limit` bytes (*out is left empty) or memory is short. A record whose
  // name is not UTF-8 is left out.
  static bool format_notify_records(ArrayView<const WatchRecord> records, uint64_t limit, ByteBuffer* out, bool* fits);
  // Takes every record a watch has queued (up to `capacity` of them) as parallel arrays; the watch's queue is cleared. False if `id`
  // is not a change-notification handle. Returns how many were taken in *count (0 with no error: nothing was queued).
  bool take_watch_records(uint32_t id, WatchRecord* out, uint32_t capacity, uint32_t* count);
  // The same for a caller that holds the system lock already (the attempt of wait_until); the mutex is not recursive.
  bool take_watch_records_locked(uint32_t id, WatchRecord* out, uint32_t capacity, uint32_t* count);
  // Is any change notification being watched at all? (No lock: for whoever makes changes very often, a Linux program's write(), to skip the rest.)
  bool any_watches() const { return __atomic_load_n(&live_watches_, __ATOMIC_RELAXED) != 0; }
  // For a reader that takes everything a watch has (inotify), the system's lock held: its records as take_watch_records_locked, whether changes were lost
  // for want of room (*overflow, cleared), and whether the watched directory itself was removed (*removed). The watch is not signalled afterwards. False
  // if `id` is no change notification.
  bool drain_watch_locked(uint32_t id, WatchRecord* out, uint32_t capacity, uint32_t* count, bool* overflow, bool* removed);
  // Has that watch anything for such a reader (the system's lock held)?
  bool watch_has_news_locked(uint32_t id);

  // --- registry key notifications (NtNotifyChangeKey): the same watches, over the names of the registry. A key's path is spelled "/:registry/MACHINE/SOFTWARE/X" (':' is a
  // character no file name has, so a file never matches it); the registry calls notify_entry_changed() with the key's path and a leaf below it ("name" for a subkey, "\x01" for
  // a value or the key itself). `filter` bits are REG_NOTIFY_CHANGE_*. With `event_object` (an Event, referenced here) the watch belongs to the kernel: the first matching change signals
  // the event and the watch goes (one shot, also when `owner` - a process id - ends first). Without, the caller waits for it (key_watch_fired_locked) and releases it.
  Created create_key_watch(StringView path, bool watch_subtree, uint32_t filter, uint32_t event_object, uint64_t owner);
  bool key_watch_fired_locked(uint32_t id);
  // The notification of one key handle (an asynchronous NtNotifyChangeKey): one per handle (`owner` - a process id - and `handle`), made by the first request with its
  // filter and subtree, which stay; a later request on the handle adds its event (up to kMaxKeyWatchEvents) to it. Each event is reset when it is added. A change the watch
  // covers signals all its events and empties the list; the watch stays for the next requests until the handle is closed (close_key_watch), which signals what waits too.
  static constexpr uint32_t kMaxKeyWatchEvents = 16;
  uint32_t arm_key_watch(StringView path, bool watch_subtree, uint32_t filter, uint32_t event_object, uint64_t owner, uint64_t handle);
  void close_key_watch(uint64_t owner, uint64_t handle);

  // --- mailslots (kind Mailslot; CreateMailslot/CreateFile(\\.\mailslot\name)): one reader (the handle CreateMailslot returns) and any number of writers, all on this
  // machine - there is no network broadcast here, unlike a real mailslot's domain-wide one. A writer's message is queued whole (never split across reads) until the
  // reader takes it; closing the reader destroys the mailslot (a writer with a handle still open then sees it as gone). `read_timeout_100ns`: ~0 (MAILSLOT_WAIT_FOREVER,
  // a null NT timeout) waits forever, 0 does not wait at all, matching every other timeout in this codebase (not real mailslots' own millisecond convention - kernel32
  // converts GetMailslotInfo/SetMailslotInfo/CreateMailslot's millisecond values at that layer, the way it already converts disposition/options for CreateFile).
  static constexpr uint32_t kMaxMailslots = 64, kMailslotBufferBytes = 16384, kMaxMailslotMessages = 256;
  Created create_mailslot(StringView name, uint32_t max_message_size, uint64_t read_timeout_100ns);
  // A writer's handle (CreateFile on the name): finds the reader's mailslot by name. Status 0xC0000034 (STATUS_OBJECT_NAME_NOT_FOUND) if no mailslot has that name.
  Created open_mailslot_writer(StringView name);
  enum class MailslotResult { Ok, NoMessage, TooSmall, TooBig, Full, Gone };
  // Queues one whole message (a no-op boundary, never coalesced with another write's bytes). TooBig: longer than `max_message_size` (0: no cap - just the buffer's own
  // capacity). Full: the buffer or the pending-message count is full right now (there is no "wait for room": a message is queued at once or not at all).
  MailslotResult mailslot_write_locked(uint32_t id, ConstByteView data);
  // Takes the oldest pending message. TooSmall (nothing taken; `*message_size` is how big it actually is, so the caller can retry with a bigger buffer, matching a
  // real mailslot's ERROR_INSUFFICIENT_BUFFER - the message is not lost) if `capacity` is less than the message's size; NoMessage if the queue is empty right now.
  MailslotResult mailslot_read_locked(uint32_t id, uint8_t* out, uint32_t capacity, uint32_t* got, uint32_t* message_size);
  // GetMailslotInfo/SetMailslotInfo (NtQueryInformationFile/NtSetInformationFile classes 26/27).
  uint32_t mailslot_message_count_locked(uint32_t id);      // (the system lock held) how many messages wait; 0 for a gone mailslot
  bool mailslot_info(uint32_t id, uint32_t* max_message_size, uint64_t* read_timeout_100ns, uint32_t* next_message_size, uint32_t* message_count);
  bool mailslot_set_timeout(uint32_t id, uint64_t read_timeout_100ns);
  // The reader's own handle closing (not a writer's): destroys the mailslot at once, same as the real one. A no-op if `id` is a writer or already gone.
  void mailslot_close_reader(uint32_t id);

  // --- timers (kind Timer: create() and open() make and find them; a notification timer stays signalled once it fired, a synchronization timer wakes one waiter)
  struct TimerApc { uint64_t routine = 0, context = 0, time = 0; };
  // Arms the timer: due at `due_ns` on the clock of sync().now_ns() (periodic every `period_ns`, 0: once). With a `routine`, `thread` gets it as an APC each time it fires.
  uint32_t set_timer(uint32_t id, uint64_t due_ns, uint64_t period_ns, uint64_t thread, uint64_t routine, uint64_t context, bool* was_signaled);
  uint32_t cancel_timer(uint32_t id, bool* was_signaled);
  uint32_t reserve_take(uint32_t id);      // (kind Reserve) see Objects.cpp
  uint32_t reserve_type(uint32_t id);      // a reserve object's MEMORY_RESERVE_TYPE (0 a user APC, 1 an I/O completion); ~0u if `id` is no reserve object
  void reserve_give_back(uint32_t id);
  uint32_t query_timer(uint32_t id, uint64_t* remaining_ns, bool* signaled);
  // The timers that fired for `thread` since it asked (the lock must be held). Their routines are returned in `out`; the number in *count.
  void take_timer_apcs_locked(uint64_t thread, TimerApc* out, uint32_t capacity, uint32_t* count);
  // When the next timer of `thread` with a routine is due, or the given timer (~0: none; the lock must be held).
  uint64_t thread_timer_deadline_locked(uint64_t thread);
  uint64_t timer_deadline_locked(uint32_t id);

  // --- waiting (the caller holds the lock: sync().lock())
  bool ready_locked(uint32_t id, uint64_t waiter);
  // What NtQueryEvent / NtQueryMutant / NtQuerySemaphore report about an object (the lock must be held). False if there is no such object.
  struct ObjectState {
    ObjectKind kind = ObjectKind::None;
    bool manual_reset = false, signaled = false, abandoned = false, owned_by_waiter = false;
    int32_t count = 0, maximum = 0, recursion = 0;
  };
  bool object_state_locked(uint32_t id, uint64_t waiter, ObjectState* out);
  uint32_t clear_event(uint32_t id);      // NtClearEvent: like reset_event() but for events only
  // Takes what a finished wait takes (the mutex, a unit of the semaphore, the auto-reset event's signal). *abandoned: the mutex was abandoned by its last owner.
  void acquire_locked(uint32_t id, uint64_t waiter, bool* abandoned);
  void waiting_locked(uint32_t id, int32_t delta);      // a waiter starts (+1) or stops (-1) waiting for the object

 private:
  struct Object {
    ObjectKind kind = ObjectKind::None;
    uint32_t references = 0;
    Optional<String> name;                 // (none: an object without a name)
    Optional<String> text;                 // symbolic link: its target; directory: its absolute path
    StringView name_view() const { return name ? name.get()->view() : StringView(); }
    StringView text_view() const { return text ? text.get()->view() : StringView(); }
    bool manual_reset = false, signaled = false, abandoned = false;
    bool dying = false;                    // no handle is left, but a thread waits for it or a mutex is owned: it goes with the last of those
    int32_t count = 0, maximum = 0;        // semaphore
    uint64_t owner = 0;                    // mutex: the thread that owns it, 0 if none
    int32_t recursion = 0;
    int32_t waiters = 0, pulses = 0;       // PulseEvent lets through the threads that are waiting now
    int32_t pipe = -1;                     // pipe: its index in pipes_
    int32_t section = -1;                  // section: its index in sections_
    int32_t job = -1;                      // job: its index in jobs_
    int32_t watch = -1;                    // change notification: its index in watches_
    int32_t mailslot = -1;                 // mailslot: its index in mailslots_
    int32_t port = -1;                     // I/O completion port: its index in ports_
    uint32_t internal_references = 0;      // I/O completion port: the references that are not handles (add_internal_ref)
    bool run_down = false;                 // I/O completion port: its last handle was closed; waiters were told, and a wait for it is satisfied
    uint64_t due_ns = 0, period_ns = 0;    // timer: when it fires next, how often
    uint64_t apc_thread = 0, apc_routine = 0, apc_context = 0;      // timer: the APC it queues
    bool armed = false, apc_pending = false;
    uint64_t fired_at = 0;
    SharedPointer<ObjectPayload> payload;  // (create_with_payload)
  };
  // The object slots: kCapacity in place, then chunks of kCapacity more, made from the allocator when the ones there are all taken (a program like Chromium keeps
  // thousands of events and sections). A chunk is never moved or freed before the manager, so a pointer to a slot stays good. An object's id is its index + 1.
  // Under the manager's lock, except size() (a chunk is in place before it is counted).
  class ObjectTable {
   public:
    static constexpr uint32_t kChunks = 16;
    ObjectTable() = default;
    ObjectTable(const ObjectTable&) = delete;
    ObjectTable& operator=(const ObjectTable&) = delete;
    Object& operator[](uint32_t i) { return i < kCapacity ? first_[i] : chunks_[i / kCapacity - 1][i % kCapacity]; }
    uint32_t size() const { return kCapacity * (1 + __atomic_load_n(&chunk_count_, __ATOMIC_ACQUIRE)); }
    uint32_t index_of(const Object* o) const;
    bool has_free() const;
    bool grow(allocators::IAllocator* allocator);      // one chunk more; false without an allocator, memory or chunks left
    void release(allocators::IAllocator* allocator);      // (the manager's destructor)
    class Iterator {
     public:
      Iterator(ObjectTable* table, uint32_t index) : table_(table), index_(index) {}
      Object& operator*() const { return (*table_)[index_]; }
      Iterator& operator++() { ++index_; return *this; }
      bool operator!=(const Iterator& other) const { return index_ != other.index_; }
     private:
      ObjectTable* table_;
      uint32_t index_;
    };
    Iterator begin() { return Iterator(this, 0); }
    Iterator end() { return Iterator(this, size()); }
   private:
    Object first_[kCapacity];
    Object* chunks_[kChunks] = {};
    uint32_t chunk_count_ = 0;
  };
  Object* at(uint32_t id) { return id >= 1 && id <= objects_.size() && objects_[id - 1].kind != ObjectKind::None ? &objects_[id - 1] : nullptr; }
  void make_room_locked() { if (!objects_.has_free()) objects_.grow(allocator_); }      // (before a search for a free slot)
  Object* find_locked(StringView name, bool case_insensitive = false);
  void fire_timer_locked(Object& o, uint64_t now);
  void free_object_locked(Object& o);
  SharedPointer<ObjectPayload> dropped_;      // payloads of objects freed under the lock, let go by release() once it is free (ObjectPayload::dropped_next_)
  SharedPointer<ObjectPayload> take_dropped_locked() { SharedPointer<ObjectPayload> d = util::move(dropped_); dropped_ = SharedPointer<ObjectPayload>(); return d; }
  static void let_go(SharedPointer<ObjectPayload> chain);      // (without the lock: one by one, not recursively)
  void finish_dying_locked(Object& o);

  struct Pipe;
  struct Section;
  class SectionRef;
  void write_section_locked(Section& s);
  Section* section_of_owner(const SharedMemory* owner);      // (locked)
  void free_section_locked(Object& o);
  struct JobMember { uint64_t pid = 0; uint32_t kill = 0, code = 0, gone = 0; uint64_t joined = 0; };      // (gone: the process has ended; it is still said to be in the job. joined: when, in assignment order)
  struct JobEvent { uint32_t message = 0; uint64_t pid = 0; };
  struct Job {
    bool used = false;
    uint32_t object = 0;
    uint32_t parent = 0;      // the job object it nested under (its first process was in that job already), 0 if none: whoever joins this one joins that one too
    JobInfo info;
    JobMember members[kJobMaxMembers];
    bool port_set = false;      // a completion port is associated: the events below wait to be taken
    uint64_t port_key = 0;
    uint32_t port_object = 0;      // the port object (referenced) the events go to
    static constexpr uint32_t kMaxEvents = 32;
    JobEvent events[kMaxEvents];
    uint32_t event_head = 0, event_count = 0;
    bool terminating = false;      // TerminateJobObject was called: the job is signalled once the members it flagged have all ended
    bool signaled = false;         // (it stays so: a process that joins later does not reset it, as on Windows)
  };
  void job_settle_locked(Job& j);      // a job being ended whose members have all ended becomes signalled
  void job_event_locked(Job& j, uint32_t message, uint64_t pid);
  bool job_add_locked(Job& j, uint64_t pid);      // a new member (it is not in the job); false when the job is full
  void free_job_locked(Object& o);
  void job_forget_locked(uint64_t pid);
  Job* job_of(uint32_t id);      // (locked)
  void job_flag_all_locked(Job& j, uint32_t code);
  void job_unflag_locked(JobMember& m);      // clears the member's flag, and its part of pending_kills_
  Pipe* pipe_of(uint32_t id);      // (locked)
  void free_pipe_locked(Object& o);
  struct PipeOp;
  bool pipe_grow_locked(Pipe& p, uint32_t q, uint64_t needed);
  bool pipe_append_locked(Pipe& p, uint32_t q, ConstByteView data, uint32_t op);
  uint32_t pipe_take_locked(Pipe& p, uint32_t q, ByteView out, bool message_mode, bool peek, bool* more, uint32_t* front_length);
  void pipe_consume_locked(Pipe& p, uint32_t q, uint32_t n);
  void pipe_pop_record_locked(Pipe& p, uint32_t q);
  void pipe_settle_locked(Pipe& p, uint32_t q);
  void pipe_finish_locked(Pipe& p, PipeOp& op, uint32_t status, uint32_t transferred);
  void pipe_cancel_op_locked(Pipe& p, PipeOp& op, uint32_t status);
  void pipe_fail_ops_locked(Pipe& p, int end, uint32_t status);      // every pending operation of an end (-1: of both)
  void pipe_clear_queue_locked(Pipe& p, uint32_t q);
  PipeOp* pipe_new_op_locked(Pipe& p, PipeOpKind kind, uint32_t end, uint64_t owner);
  PipeOp* pipe_find_op_locked(Pipe& p, uint32_t tag);
  void pipe_free_op_locked(Pipe& p, PipeOp& op);
  static constexpr uint64_t kMaxSectionBytes = 1ull << 30;      // of one section
  static constexpr uint32_t kMaxPipes = 128, kMaxSections = 1024, kMaxLocks = 256, kMaxShares = 1024, kMaxTimes = 512, kMaxLinkTexts = 64, kMaxSecurity = 2048;

  struct Watch {
    bool used = false;
    char path[kWatchPathBytes] = {};
    uint32_t path_size = 0;
    bool subtree = false;
    uint32_t filter = 0;
    WatchRecord records[kMaxWatchRecords];      // a ring, oldest first: ReadDirectoryChangesW's own queue (a plain FindFirstChangeNotification watch never drains it)
    uint32_t record_head = 0, record_count = 0;
    bool overflow = false, want_data = true;
    bool removed = false;      // the watched directory itself was removed
    bool file_object = false;  // the watch of a directory handle (create_directory_watch): its object is the file object's signalled state
    bool cleaned_up = false;   // its handle was closed (watch_cleanup)
    uint32_t event_object = 0;      // a registry watch of the kernel: the event it signals once (0: none), and the process it belongs to
    uint64_t owner = 0;
    bool key_handle = false;        // the watch of a key handle (arm_key_watch): `handle` of `owner`, with the events of its requests
    uint64_t handle = 0;
    uint32_t events[kMaxKeyWatchEvents] = {};
    uint32_t event_count = 0;
  };
  void signal_key_watch_locked(Watch& w);      // (sets and lets go of the events of a key handle's watch)
  void free_watch_locked(Object& o);
  void watch_complete_locked(uint32_t id);      // a directory handle's watch has news: its oldest pending requests are answered

  struct Mailslot;
  Mailslot* mailslot_of(uint32_t id);      // (locked)
  void free_mailslot_locked(Object& o);

  ISystemSync& sync_;
  struct SyncWait { uint64_t thread = 0, iosb = 0; uint32_t pipe = 0, end_code = 0; bool used = false, cancelled = false; };
  static constexpr uint32_t kMaxSyncWaits = 64;
  SyncWait sync_waits_[kMaxSyncWaits];
  io::IoRequestTable* requests_ = nullptr;      // made with the first request
  struct PortState { bool used = false; uint32_t object = 0; io::CompletionQueue* queue = nullptr; PortWaiter* waiters = nullptr; /* (newest first) */ };
  static constexpr uint32_t kMaxPorts = 128;
  PortState* ports_ = nullptr;      // kMaxPorts of them, made with the first port
  io::IoRequestTable* request_table();      // (locked) made when needed
  io::CompletionQueue* port_queue_locked(uint32_t port_object);
  void free_port_locked(Object& o);
  void port_rundown_locked(Object& o);
  uint64_t pipe_sequence_ = 0;      // numbers the instances of pipes in the order they start to listen
  allocators::IAllocator* allocator_ = nullptr;
  ObjectTable objects_;
  Pipe* pipes_ = nullptr;      // kMaxPipes of them, made when the first pipe is
  struct RangeLock;
  bool lock_table_locked(StringView path);
  RangeLock* locks_ = nullptr;      // kMaxLocks of them, made with the first
  struct ShareEntry;
  ShareEntry* shares_ = nullptr;      // kMaxShares of them, made with the first
  struct TimesEntry;
  TimesEntry* times_ = nullptr;      // kMaxTimes of them, made with the first
  struct SecurityEntry;
  void security_erase_locked(SecurityEntry& e);
  void free_security_table();      // (the manager's destructor)
  void forget_object_security_locked(uint32_t id);
  SecurityEntry* security_ = nullptr;      // kMaxSecurity of them, made with the first
  uint32_t security_refused_ = 0;         // security_set() calls that found no room (under sync_)
  struct LinkEntry;
  LinkEntry* links_ = nullptr;      // kMaxLinkTexts of them, made with the first
  struct ImageEntry;
  ImageEntry* images_ = nullptr;     // kMaxImages of them, made with the first
  uint32_t image_next_ = 0;
  Section* sections_ = nullptr;      // kMaxSections, made with the first section
  // Copies `data` (bytes of the file at `offset`) into every data section of the file but `except`. (The lock must be held.)
  void mirror_locked(StringView host_path, uint64_t offset, ConstByteView data, const Section* except);
  uint32_t file_sections_ = 0;       // data sections of files in use (atomic: file I/O looks at it without the lock)
  Job* jobs_ = nullptr;              // kJobMaxJobs, made with the first job (never moved: job_kill_for() reads it without the lock)
  uint32_t pending_kills_ = 0;       // members flagged to end that have not ended yet (atomic)
  uint64_t job_joins_ = 0;           // counts assignments to jobs (JobMember::joined)
  Watch* watches_ = nullptr;         // kMaxWatches, made with the first change notification
  uint32_t live_watches_ = 0;        // how many of them are in use (read without the lock by any_watches())
  uint32_t renames_ = 0;             // numbers the renames (WatchRecord::rename)
  Mailslot* mailslots_ = nullptr;    // kMaxMailslots, made with the first mailslot
};

// The objects of the system (null until whoever runs it has made them: the kernel, at start-up; host tests set their own).
ObjectManager* system_objects();
void set_system_objects(ObjectManager* manager);

}  // namespace process
