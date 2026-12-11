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

// A folder of this computer as a drive of the remote computer (MS-RDPEFS 3.2.5.1, the file system device): the I/O requests the server sends
// for it, carried out on the system's files (filesystem::IFileSystem) under the folder, and answered as MS-RDPEFS and MS-FSCC have them.
//
//   Create    every disposition (supersede, open, create, open-if, overwrite, overwrite-if) and the options that change what happens (directory
//             or not, delete on close; open by file id is refused), the access asked for checked against the file and the volume, the sharing
//             modes of this session's other handles to the same file, FILE_ATTRIBUTE_READONLY for a new file. Names are looked up without
//             regard to case, as Windows does, on file systems that keep it.
//   Close     (a handle with its delete pending removes the file or empty folder once no other handle has it open), Read, Write (at an
//             offset, or at the end for append-only handles and FILE_WRITE_TO_END_OF_FILE), Flush.
//   Device control   FSCTL_IS_VOLUME_MOUNTED, FSCTL_GET_COMPRESSION, FSCTL_QUERY_ALLOCATED_RANGES, FSCTL_GET_REPARSE_POINT and
//             FSCTL_GET_OBJECT_ID (from the file system's node attributes); every other control code: STATUS_INVALID_DEVICE_REQUEST, as a file
//             system without the feature answers.
//   Query volume information   FileFsVolumeInformation, FileFsSizeInformation, FileFsFullSizeInformation, FileFsAttributeInformation,
//             FileFsDeviceInformation. Set volume information: the label cannot be changed (STATUS_NOT_SUPPORTED).
//   Query information   FileBasicInformation, FileStandardInformation, FileAttributeTagInformation, FileAlternateNameInformation (the
//             short name; STATUS_OBJECT_NAME_NOT_FOUND for a name that is 8.3 already, as NTFS answers).
//   Set information   FileBasicInformation (the creation and write times, read-only, and hidden, system and archive where the volume keeps
//             them: FileSystemInfo::windows_attributes), FileEndOfFileInformation,
//             FileAllocationInformation, FileDispositionInformation, FileRenameInformation (with ReplaceIfExists).
//   Query directory   FileDirectoryInformation, FileFullDirectoryInformation, FileBothDirectoryInformation (with the 8.3 short name,
//             RdpShortNames.hpp), FileNamesInformation, one entry per request, with the patterns of FsRtlIsNameInExpression (*, ?, and DOS's <,
//             > and "), "." and ".." in every folder but the drive's root. A path may name a file by its short name.
//   Notify change directory   pending until something changes. On a file system that reports changes (IFileSystem::add_watch) the
//             handle's watch records them as they happen, from the first request until the close (changes between two requests wait for the
//             next one, as on NTFS), each as its FILE_NOTIFY_INFORMATION (added, removed, modified, renamed old and new name); elsewhere the
//             folder (or its tree) is looked at again every kNotifyPollMs and the difference reported (added, removed, modified). The file
//             systems report one kind of modification: any of the attribute, size, write, access and creation filters takes it.
//             STATUS_NOTIFY_ENUM_DIR when there is more than fits, STATUS_NOTIFY_CLEANUP when the handle closes.
//   Lock control   shared and exclusive byte-range locks and unlocks between this session's handles (reads and writes on other handles that
//             cross them fail with STATUS_FILE_LOCK_CONFLICT); a lock that conflicts waits unless the request says to fail at once.
//
// Not kept: hidden and system on a volume that has no place for them (BeFS, a revision 0 ext volume, the read-only ones: asking to set
// them is STATUS_NOT_SUPPORTED, for a new file too) and the other Windows attributes (offline, encrypted, ...: STATUS_NOT_SUPPORTED;
// ARCHIVE where it is not kept, NORMAL, TEMPORARY and NOT_CONTENT_INDEXED, which carry nothing, are taken); the last access and change
// times (what is reported is the write time). Short names are made for the session (RdpShortNames.hpp), not written to the volume. The
// locks are this session's: other programs on this computer do not see them.
#pragma once
#include "FileSystem/IFileSystem.hpp"
#include "Network/RemoteDesktop/Rdp/RdpShortNames.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

// NTSTATUS values the device redirection answers with.
namespace ntstatus {
constexpr uint32_t kSuccess = 0x00000000, kPending = 0x00000103, kNotifyCleanup = 0x0000010B, kNotifyEnumDir = 0x0000010C, kBufferOverflow = 0x80000005,
                   kNoMoreFiles = 0x80000006, kUnsuccessful = 0xC0000001, kNotImplemented = 0xC0000002, kInvalidInfoClass = 0xC0000003,
                   kInfoLengthMismatch = 0xC0000004, kInvalidHandle = 0xC0000008, kInvalidParameter = 0xC000000D, kNoSuchFile = 0xC000000F,
                   kInvalidDeviceRequest = 0xC0000010, kEndOfFile = 0xC0000011, kNoMediaInDevice = 0xC0000013, kNoMemory = 0xC0000017,
                   kAccessDenied = 0xC0000022, kBufferTooSmall = 0xC0000023, kObjectNameInvalid = 0xC0000033, kObjectNameNotFound = 0xC0000034,
                   kObjectNameCollision = 0xC0000035, kObjectPathNotFound = 0xC000003A, kSharingViolation = 0xC0000043, kFileLockConflict = 0xC0000054,
                   kLockNotGranted = 0xC0000055, kDeletePending = 0xC0000056, kLogonFailure = 0xC000006D, kRangeNotLocked = 0xC000007E,
                   kDiskFull = 0xC000007F, kInsufficientResources = 0xC000009A, kMediaWriteProtected = 0xC00000A2, kFileIsADirectory = 0xC00000BA,
                   kNotSupported = 0xC00000BB, kUnexpectedNetworkError = 0xC00000C4, kPrintQueueFull = 0xC00000C6, kDirectoryNotEmpty = 0xC0000101,
                   kFileCorrupt = 0xC0000102, kNotADirectory = 0xC0000103, kTooManyOpenedFiles = 0xC000011F, kCancelled = 0xC0000120,
                   kCannotDelete = 0xC0000121, kIoDeviceError = 0xC0000185, kTooManyLinks = 0xC0000265, kNotAReparsePoint = 0xC0000275;
}  // namespace ntstatus

// The NTSTATUS for a file system status.
uint32_t nt_status(filesystem::Status status);

// One DR_DEVICE_IOREQUEST (MS-RDPEFS 2.2.1.4): its fields, and what comes after MinorFunction.
struct DeviceIoRequest {
  uint32_t device_id = 0, file_id = 0, completion_id = 0, major = 0, minor = 0;
  ConstByteView body;
};

// IRP_MJ_* (MS-RDPEFS 2.2.1.4).
namespace irp {
constexpr uint32_t kCreate = 0x00, kClose = 0x02, kRead = 0x03, kWrite = 0x04, kQueryInformation = 0x05, kSetInformation = 0x06, kFlushBuffers = 0x09,
                   kQueryVolumeInformation = 0x0A, kSetVolumeInformation = 0x0B, kDirectoryControl = 0x0C, kDeviceControl = 0x0E, kLockControl = 0x11;
constexpr uint32_t kMinorQueryDirectory = 0x01, kMinorNotifyChangeDirectory = 0x02;
}  // namespace irp

// Where a device's requests are answered.
class IIoCompletions {
 public:
  // A DR_DEVICE_IOCOMPLETION for `completion_id` with `status` and the function's response `body`. False: the session failed.
  virtual bool complete(uint32_t device_id, uint32_t completion_id, uint32_t status, ConstByteView body) = 0;

 protected:
  ~IIoCompletions() = default;
};

// Windows wildcards (FsRtlIsNameInExpression): * ? and DOS_STAR '<', DOS_QM '>', DOS_DOT '"', without regard to ASCII case.
bool name_matches(StringView pattern, StringView name);

class RedirectedDrive {
 public:
  static constexpr uint32_t kMaxHandles = 1024;
  static constexpr uint32_t kMaxTransfer = 16u << 20;     // a read or write
  static constexpr uint32_t kNotifyPollMs = 1000;          // a folder looked at again (a file system without watches)
  static constexpr uint32_t kWatchPollMs = 20;             // what a watch recorded, answered
  static constexpr uint32_t kMaxWatchEvents = 1024;        // changes a watch keeps between two requests (more: STATUS_NOTIFY_ENUM_DIR)
  static constexpr uint32_t kMaxSnapshot = 4096;           // names looked at for one change notification
  static constexpr uint32_t kMaxNotifyBytes = 4096;        // FILE_NOTIFY_INFORMATION in one answer (more: STATUS_NOTIFY_ENUM_DIR)
  static constexpr uint32_t kBytesPerSector = 512, kSectorsPerUnit = 8;   // the allocation unit reported (4 KiB)

  // The folder `root` (an absolute path of `files`) as the drive, called `label`; its requests come with `device_id` and are answered
  // through `completions`.
  RedirectedDrive(allocators::IAllocator& allocator, filesystem::IFileSystem& files, StringView root, StringView label, uint32_t device_id, IIoCompletions& completions);
  ~RedirectedDrive();
  RedirectedDrive(const RedirectedDrive&) = delete;
  RedirectedDrive& operator=(const RedirectedDrive&) = delete;

  // Copies the root and label. False if memory ran out.
  [[nodiscard]] bool initialize();
  uint32_t device_id() const { return device_id_; }

  // One request for this drive. False if the session failed (memory ran out, the answer could not be sent).
  bool handle(const DeviceIoRequest& request);
  // Change notifications. False if the session failed.
  bool poll(uint64_t now_ms);
  // Every handle is closed (the channel is going): pending requests are not answered.
  void close_all();
  uint32_t open_handles() const { return static_cast<uint32_t>(handles_.count()); }
  // A notification is waiting for a change (poll() has work), and how soon poll() wants to run for it.
  bool watching() const;
  uint32_t notify_poll_ms() const;

 private:
  struct Snapshot;
  struct Handle;
  struct Recorder;
  class FolderNames;
  struct Lock {
    uint32_t file = 0;
    uint64_t offset = 0, length = 0;
    bool exclusive = false;
  };
  struct PendingLock;

  bool create(const DeviceIoRequest& request);
  bool close(const DeviceIoRequest& request, Handle& handle);
  bool read(const DeviceIoRequest& request, Handle& handle);
  bool write(const DeviceIoRequest& request, Handle& handle);
  bool device_control(const DeviceIoRequest& request, Handle& handle);
  bool query_volume(const DeviceIoRequest& request);
  bool query_information(const DeviceIoRequest& request, Handle& handle);
  bool set_information(const DeviceIoRequest& request, Handle& handle);
  bool query_directory(const DeviceIoRequest& request, Handle& handle);
  bool notify_change(const DeviceIoRequest& request, Handle& handle);
  bool lock_control(const DeviceIoRequest& request, Handle& handle);
  // Tries the locks of a lock request; kPending if one conflicts and the request may wait.
  uint32_t try_lock(uint32_t file, uint32_t operation, bool fail_immediately, ConstByteView locks);
  bool retry_pending_locks();
  bool locked_out(uint32_t file, uint64_t offset, uint64_t length, bool writing) const;

  bool reply(const DeviceIoRequest& request, uint32_t status, ConstByteView body) { return completions_.complete(device_id_, request.completion_id, status, body); }
  bool reply_status(const DeviceIoRequest& request, uint32_t status, uint32_t padding);
  Handle* find(uint32_t id);
  // The file system path for a Windows path ("\folder\name") under the root, found without regard to case: *exists says whether it is
  // there (with *entry); a status other than success if the path cannot be (a folder on the way is missing, a name is not valid).
  uint32_t resolve(StringView windows, String* path, filesystem::DirectoryEntry* entry, bool* exists);
  uint32_t set_basic(Handle& handle, ConstByteView buffer);
  uint32_t rename(Handle& handle, ConstByteView buffer);
  uint32_t set_disposition(Handle& handle, bool delete_file);
  bool take_snapshot(const Handle& handle, Snapshot* out);
  bool notify_now(Handle& handle, bool closing);
  // Watches the handle's folder through the file system; false if it cannot (the snapshots are used then).
  bool start_watch(Handle& handle);
  void unwatch(Handle& handle);
  bool deliver(Handle& handle);   // what the watch recorded, to the first waiting request
  // The short name of `name` in `folder` (an empty *out if it needs none); false if memory ran out.
  bool short_name_of(StringView folder, StringView name, FolderNames& names, FixedString<16>* out);
  void release(Handle& handle);   // drops the handle's open file and listing
  bool forget(uint32_t id);       // removes the handle (deleting its file if that is pending), answering its pending requests
  uint32_t reopen(Handle& handle);

  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  String root_, label_;
  StringView root_in_, label_in_;
  uint32_t device_id_;
  IIoCompletions& completions_;
  List<UniquePointer<Handle>> handles_;
  List<Lock> locks_;
  List<UniquePointer<PendingLock>> pending_locks_;
  uint32_t next_id_ = 1;
  uint64_t last_poll_ = 0;
  uint32_t serial_ = 0;
  ShortNameTable short_names_;
};

}  // namespace network::remote::rdp
