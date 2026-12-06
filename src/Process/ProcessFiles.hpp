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
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace process {

// A program sees one tree of its own. The OS keeps the trees of the two worlds side by side in its file system: "/Linux" is what a Linux program calls "/",
// and "/Windows" is what a Windows program calls "C:\". A path a program writes is first made absolute against its current directory, then cleaned ("." and
// ".." removed, ".." never climbing above the program's root), and only then joined to the root: a program cannot name anything outside its tree.
// The one window between the two: a Linux program sees the Windows C: drive at /mnt/c (as under WSL), names compared without case there as Windows does, so
// that files and unix sockets one kind of program makes are there for the other.
enum class PathStyle : uint8_t {
  Posix,      // "/", names are bytes (UTF-8), case counts as the file system says
  Windows,    // "C:\dir\file", "\\??\\C:\dir\file" (NT), either slash, drive C only, no < > : " | ? * in names
};
enum class PathResult : uint8_t { Ok, Empty, TooLong, Invalid, UnknownDrive };
constexpr uint64_t kMaxPath = 4096;

// Makes `path` absolute against `cwd` (both in the cleaned form this function produces: "/" or "/a/b") and cleans it. `*out` is the cleaned virtual path.
// `literal` (Windows names only): the name is an NT name, which the file system takes as it is - trailing dots and spaces of a component stay (a Win32 name loses
// them); the caller has refused "." and ".." components already.
PathResult resolve_path(PathStyle style, StringView cwd, StringView path, String* out, bool literal = false);

// What a descriptor (Linux file descriptor, Windows handle) refers to.
enum class DescriptorKind : uint8_t { Closed, ConsoleInput, ConsoleOutput, ConsoleError, File, Directory, Null, Zero, Random, Thread, Event, Mutex, Semaphore, Process, Pipe, Timer, Section, Job, Socket, ChangeNotification, Mailslot, Key, MountManager, DebugObject, Token, KeyedEvent, IoCompletion, Reserve, ObjectDirectory, SymbolicLink, Port,
                                    Dxg /* /dev/dxg: the kernel-mode Direct3D layer for a Linux process (DxgDevice.h) */,
                                    UnixSocket /* an AF_UNIX socket (UnixSockets.hpp), shared with Windows programs */,
                                    InputDevice /* /dev/input/eventN or jsN: a game controller for a Linux process (LinuxInput.hpp) */,
                                    DxgSharedResource /* an NT handle of a shared Direct3D resource (ObjectKind::DxgSharedResource) */,
                                    DxgSharedSync /* an NT handle of a shared Direct3D fence (ObjectKind::DxgSharedSync) */,
                                    RenderNode /* /dev/dri/renderD128: the virtio-gpu DRM render node for a Linux process (LinuxRenderNode.hpp) */ };

// How open() treats the path. (The Linux O_* and Windows dispositions both reduce to these.)
struct OpenFlags {
  bool read = false, write = false;
  bool create = false;              // make the file if it is missing
  bool exclusive = false;           // with create: fail if it exists
  bool truncate = false;            // empty it
  bool append = false;              // every write goes to the end
  bool must_be_directory = false;   // fail on a file (and create a directory instead of a file)
  bool must_not_be_directory = false;
};

// An open file or directory, shared by the descriptors that were duplicated from each other (they share the position too).
class MemoryFile;
class DxgBufferFile;
class DxgSyncFile;
class InputClient;
class RenderNodeClient;
class VirtualFile;

struct OpenObject {
  explicit OpenObject(allocators::IAllocator& allocator) : path(allocator), pattern(allocator), listing(allocator), listing_order(allocator) {}
  UniquePointer<filesystem::IFile> file;
  MemoryFile* memory = nullptr;      // `file` is a file in memory (memfd_create, MemoryFile.hpp): this is it (not owned; it can be mapped)
  DxgBufferFile* gpu_buffer = nullptr;      // `file` is a GPU image (a dmabuf of /dev/dxg, DxgBufferFile.hpp): this is it (not owned)
  DxgSyncFile* gpu_sync = nullptr;          // `file` is a fence (a sync object's timeline of /dev/dxg, DxgBufferFile.hpp): this is it (not owned)
  UniquePointer<InputClient> input;         // an InputDevice descriptor's own state (a /dev/input node, LinuxInput.hpp)
  UniquePointer<RenderNodeClient> render;   // a RenderNode descriptor's own state: its session on the GPU (LinuxRenderNode.hpp)
  VirtualFile* virtual_file = nullptr;      // `file` is one the kernel makes up (a /sys attribute, a dma-buf or sync_file of the render node: LinuxRenderNode.hpp): this is it (not owned)
  UniquePointer<filesystem::IDirectory> directory;
  String path;                       // the cleaned virtual path it was opened by
  String pattern;                    // directory listing: only names matching this (Windows wildcards); empty = all
  uint64_t position = 0;
  bool readable = false, writable = false, append = false;
  bool no_data_access = false;      // opened for its attributes only (no read, write or execute right): it cannot be mapped
  uint32_t granted_access = 0xFFFFFFFFu;      // the access mask it was opened with (Windows; a handle made some other way has every right)
  bool delete_on_close = false;      // FILE_DELETE_ON_CLOSE: when this open ends, the file is marked for deletion (delete_pending, on every open of it)
  // The file is to be deleted once its last open ends (FileDispositionInformation, or deleted while open): the mark belongs to the file, so every open of it carries
  // it (see ProcessFiles::set_delete_pending), and the file cannot be opened again meanwhile (STATUS_DELETE_PENDING).
  bool delete_pending = false;
  uint32_t ea_cursor = 0;           // NtQueryEaFile: the extended attributes handed out so far (where the next call without an index or list goes on)
  bool is_link = false;             // a symbolic link opened itself (not what it points to): it has no data, only the link
  // Directory listing: 0 = "." next, 1 = ".." next, 2 = the real entries.
  uint32_t directory_phase = 0;
  uint64_t directory_index = 0;      // entries handed out so far (a cookie for getdents)
  filesystem::DirectoryEntry pending;
  bool has_pending = false;          // an entry that was read but did not fit and waits for the next call
  bool listed = false;               // NtQueryDirectoryFile has been called on it (the first call sets the expression, and answers STATUS_NO_SUCH_FILE for none)
  // A Windows process's listing: the entries of the directory read at the first call after a rewind, handed out in the order NTFS keeps them (by their upper-case
  // UTF-16 names), `listing_order` holding the indexes into `listing` in that order.
  List<filesystem::DirectoryEntry> listing;
  List<uint32_t> listing_order;
  uint64_t listing_next = 0;
  bool listing_loaded = false;
  uint32_t change_watch = 0;         // ReadDirectoryChangesW's own change-notification object for this directory handle, made on its first call; 0 = none yet
  uint32_t mode = 0;                 // the FILE_* open options FileModeInformation reports (synchronous I/O, write-through, sequential, no buffering, delete on close)
  bool async_io = false;             // opened without FILE_SYNCHRONOUS_IO_ALERT / _NONALERT: a call with an event or an APC answers STATUS_PENDING
  uint32_t io_port = 0;              // the I/O completion port the file object is tied to (a referenced port object; 0: none), the key it was tied with, and the FILE_SKIP_* flags
  uint64_t io_key = 0;
  uint32_t io_flags = 0;

  // A file with no name in the file tree (a file in memory, a GPU image, a fence, a made-up file): nothing to look up by its path.
  bool anonymous() const { return memory || gpu_buffer || gpu_sync || virtual_file; }
};

// The descriptor table and file operations of one process. Console descriptors 0..2 exist from the start; the file system is attached once.
class ProcessFiles {
 public:
  // (Google Chrome's browser process holds well over a thousand handles - pipes, sections, jobs and tokens for each sandboxed child - and treats a
  // handle it cannot get as fatal; about 40 bytes each)
  static constexpr uint32_t kMaxDescriptors = 8192;

  explicit ProcessFiles(PathStyle style);
  ProcessFiles(const ProcessFiles&) = delete;
  ProcessFiles& operator=(const ProcessFiles&) = delete;

  // `root_prefix` is the folder of `fs` that is this process's root ("/Linux"). The file system must outlive the process's open files.
  void attach(allocators::IAllocator& allocator, filesystem::IFileSystem& fs, StringView root_prefix);
  bool attached() const { return fs_ != nullptr; }
  filesystem::IFileSystem* file_system() const { return fs_; }
  // The allocator given to attach() (for the temporary strings of the callers); only valid when attached().
  allocators::IAllocator& allocator() const { return *allocator_; }
  PathStyle style() const { return style_; }

  // --- descriptors
  DescriptorKind kind(uint64_t slot) const { return slot < kMaxDescriptors ? slots_[slot].kind : DescriptorKind::Closed; }
  OpenObject* object(uint64_t slot) const { return slot < kMaxDescriptors ? slots_[slot].object.get() : nullptr; }
  // Closes it; a file marked delete-on-close is removed with its last descriptor. False if it was not open.
  bool close(uint64_t slot);
  // A new descriptor for the same object, the lowest free one at or above `minimum`; -1 if the table is full.
  int64_t duplicate(uint64_t slot, uint64_t minimum);
  // Makes `target` refer to what `slot` does (closing what it had). False if either is invalid.
  bool duplicate_to(uint64_t slot, uint64_t target);
  bool close_on_exec(uint64_t slot) const { return slot < kMaxDescriptors && slots_[slot].close_on_exec; }
  void set_close_on_exec(uint64_t slot, bool value) { if (slot < kMaxDescriptors) slots_[slot].close_on_exec = value; }
  uint32_t denied_access(uint64_t slot) const { return slot < kMaxDescriptors ? slots_[slot].denied : 0; }
  void set_denied_access(uint64_t slot, uint32_t denied) { if (slot < kMaxDescriptors) slots_[slot].denied = denied; }
  bool inheritable(uint64_t slot) const { return slot < kMaxDescriptors && slots_[slot].inherit; }
  bool protected_from_close(uint64_t slot) const { return slot < kMaxDescriptors && slots_[slot].protect; }
  void set_handle_flags(uint64_t slot, bool inherit, bool protect) { if (slot < kMaxDescriptors) { slots_[slot].inherit = inherit; slots_[slot].protect = protect; } }
  // A new process's table gets the handles of `parent` that are inheritable, at the same numbers (what a Windows child receives). Console descriptors stay as they are.
  // `copy_token` is called for each token-carrying kind so the owner can count the extra use; returns how many were copied. With `restrict` only the descriptors in `only` are.
  uint32_t inherit_from(const ProcessFiles& parent, void (*copy_token)(DescriptorKind kind, uint64_t token), const uint64_t* only = nullptr, uint32_t only_count = 0, bool restrict = false);
  // What a Linux program started by execve gets: every descriptor of `parent` that is not close-on-exec, at the same number (the standard ones too, replacing this table's
  // console descriptors). `copy_token` as for inherit_from. How many were copied.
  uint32_t inherit_for_exec(const ProcessFiles& parent, void (*copy_token)(DescriptorKind kind, uint64_t token));
  // What a Linux process made by fork() gets: every descriptor of `parent` at the same number with its flags (the open files are shared, so is each file's position),
  // the current folder and the program file. This table must be new. `copy_token` as for inherit_from. How many were copied.
  uint32_t inherit_for_fork(const ProcessFiles& parent, void (*copy_token)(DescriptorKind kind, uint64_t token));
  // The one descriptor `slot` of `parent`, inheritable or not, with its handle flags, if this table has nothing at that number yet. False if the parent has nothing there or this
  // table does.
  bool adopt_from(const ProcessFiles& parent, uint64_t slot, void (*copy_token)(DescriptorKind kind, uint64_t token));
  // Opens a device node as a descriptor (the Null/Zero/Random kinds).
  int64_t open_device(DescriptorKind kind);
  // A descriptor for something the process keeps track of itself (a thread): `token` says which one. -1 if the table is full.
  int64_t open_token(DescriptorKind kind, uint64_t token);
  // A descriptor for what another table's slot held (a descriptor passed over a unix socket): the use of `token` comes with it. -1 if no slot at or above
  // `minimum` is free.
  int64_t install(DescriptorKind kind, const SharedPointer<OpenObject>& object, uint64_t token, uint64_t minimum = 0);
  // The open object of a slot, shared (null for kinds that have none).
  SharedPointer<OpenObject> shared_object(uint64_t slot) const { return slot < kMaxDescriptors ? slots_[slot].object : SharedPointer<OpenObject>(); }
  void set_token(uint64_t slot, uint64_t value) { if (slot < kMaxDescriptors) slots_[slot].token = value; }
  uint64_t token(uint64_t slot) const { return slot < kMaxDescriptors ? slots_[slot].token : 0; }
  // The lowest free descriptor at or above `minimum`; -1 if none.
  int64_t free_slot(uint64_t minimum) const;

  // --- names
  StringView cwd() const { return StringView(cwd_, cwd_size_); }
  // The cleaned virtual path of the program file the process runs (what Linux shows as /proc/self/exe); empty when it is not known. False if it is too long.
  bool set_executable(StringView virtual_path);
  StringView executable() const { return StringView(executable_, executable_size_); }
  // The target of the symbolic link at `virtual_path` (the link itself, not what it points to), as it is stored. InvalidArgument if it is not a link.
  filesystem::Status read_link(StringView virtual_path, String* target) const;
  // `virtual_path` with every symbolic link in it replaced by what it points to (as realpath does; the last component too). The path need not exist past the links.
  // TooManyLinks after 40 links, NotFound for a link whose target cannot be read.
  filesystem::Status canonical(StringView virtual_path, String* out) const;
  PathResult resolve(StringView path, String* virtual_path) const { return resolve_path(style_, cwd(), path, virtual_path); }
  PathResult resolve_from(StringView base, StringView path, String* virtual_path) const { return resolve_path(style_, base, path, virtual_path); }
  // An NT name (what NtCreateFile and the other file calls of the Windows ABI are given), taken literally.
  PathResult resolve_nt(StringView path, String* virtual_path) const { return resolve_path(style_, cwd(), path, virtual_path, true); }
  PathResult resolve_nt_from(StringView base, StringView path, String* virtual_path) const { return resolve_path(style_, base, path, virtual_path, true); }
  // The device node a cleaned Linux path names (/dev/null, /dev/zero, /dev/urandom, /dev/random, /dev/tty), or Closed.
  DescriptorKind device_at(StringView virtual_path) const;

  // --- operations on cleaned virtual paths
  filesystem::Status open(StringView virtual_path, const OpenFlags& flags, uint32_t* slot, bool* created = nullptr);
  filesystem::Status stat(StringView virtual_path, filesystem::DirectoryEntry* entry);
  // Puts the exact times the system keeps for the file (see ObjectManager::file_times_set) into `entry`.
  void apply_precise_times(StringView virtual_path, filesystem::DirectoryEntry* entry) const;
  // A name that is a symbolic link itself, even one whose target is not there: its entry (a directory or a file by what it was made to point to, with is_symlink) and the place it
  // points to as the file system keeps it. NotFound, or InvalidArgument for a name that is not a link.
  filesystem::Status stat_link(StringView virtual_path, filesystem::DirectoryEntry* entry, String* host_target = nullptr);
  // The path of this process's tree that a path of the file system underneath names (what a link keeps as its target); false if it is outside.
  bool virtual_path_of_host(StringView host, String* out) const;
  // A descriptor for the link itself (File kind, no file behind it).
  filesystem::Status open_link(StringView virtual_path, uint32_t* slot);
  filesystem::Status make_directory(StringView virtual_path);
  filesystem::Status set_metadata(StringView virtual_path, const filesystem::MetadataChange& change);
  filesystem::Status remove(StringView virtual_path);
  // Whether the directory at `virtual_path` has no entries (besides "." and "..").
  filesystem::Status directory_is_empty(StringView virtual_path, bool* empty);
  // Marks the file at `virtual_path` for deletion once its last open ends (or takes the mark away) on every open of it the system knows (they hold a share of it: see
  // ObjectManager::share_acquire), `self` included; and whether the file carries the mark.
  static void set_delete_pending(StringView virtual_path, OpenObject* self, bool pending);
  static bool delete_pending(StringView virtual_path);
  filesystem::Status rename(StringView from, StringView to);
  filesystem::Status change_directory(StringView virtual_path);
  // Hard and symbolic links (CreateHardLink, CreateSymbolicLink): Unsupported if the mounted file system has no way to make one.
  filesystem::Status create_hard_link(StringView existing, StringView link);
  filesystem::Status create_symbolic_link(StringView link, StringView target, bool target_is_directory);

  // --- operations on open files (the object must be of the right kind)
  filesystem::Status read(OpenObject& object, uint64_t offset, ByteView out, uint64_t* got);
  filesystem::Status write(OpenObject& object, uint64_t offset, ConstByteView data, uint64_t* done);
  filesystem::Status resize(OpenObject& object, uint64_t size);
  filesystem::Status flush(OpenObject& object);
  uint64_t size_of(const OpenObject& object) const { return object.file ? object.file->size() : 0; }
  // The metadata of an open file or directory.
  filesystem::Status stat_object(const OpenObject& object, filesystem::DirectoryEntry* entry);
  // Next entry of a directory, "." and ".." first. Ok, EndOfDirectory, or an error. `pending` entries are kept by the caller via the object.
  filesystem::Status next_entry(OpenObject& object, filesystem::DirectoryEntry* entry);
  void rewind(OpenObject& object);

 public:
  // The path as the file system spells it: the case of every name as it is stored, and the directories that are symbolic links replaced by what they point at (the last name is
  // kept as it is, a link opened itself stays the link). False if it cannot be worked out.
  bool canonical_path(StringView virtual_path, String* out, uint32_t depth = 0) const;

 private:
  struct Slot {
    DescriptorKind kind = DescriptorKind::Closed;
    SharedPointer<OpenObject> object;
    uint64_t token = 0;
    bool close_on_exec = false;
    uint32_t denied = 0;      // access rights the handle lacks (a duplicate made with fewer rights than the original); 0 for a handle with all its object's rights
    bool inherit = false, protect = false;      // Windows handle flags: a child process gets the handle (CreateProcess with bInheritHandles); it cannot be closed
  };
  bool host_path(StringView virtual_path, String* out) const;
  bool fold_case(String* path, uint64_t prefix_size) const;
  // Reads the whole directory into the object's listing and sorts it (a Windows process's first next_entry after a rewind).
  filesystem::Status load_listing(OpenObject& object);

 public:
  // The path in the OS file system of a path inside this process's tree (what the file system underneath is asked for).
  bool host_path_of(StringView virtual_path, String* out) const { return host_path(virtual_path, out); }

 private:
  PathStyle style_;
  Slot slots_[kMaxDescriptors];
  allocators::IAllocator* allocator_ = nullptr;
  filesystem::IFileSystem* fs_ = nullptr;
  StringView root_prefix_;
  char cwd_[kMaxPath + 1] = {'/'};      // the cleaned virtual path of the current directory
  uint64_t cwd_size_ = 1;
  char executable_[kMaxPath + 1] = {};      // the cleaned virtual path of the program file (/proc/self/exe)
  uint64_t executable_size_ = 0;
};

// Makes sure the two trees exist in the OS's file system, each with the folders programs expect: "/Linux" (bin etc home root tmp usr var) and "/Windows"
// (Windows, Windows/System32, Users, Program Files, Temp). Missing folders are created, existing ones kept. False if a folder could not be made (a file system
// that cannot be written, say); programs then see whatever is there.
bool prepare_program_folders(filesystem::IFileSystem& fs);

}  // namespace process
