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
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsIo.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/DosWildcard.hpp"
#include "Process/Objects.hpp"
#include "Process/WindowsEa.hpp"
#include "Process/WindowsMailslots.hpp"
#include "Process/WindowsObjects.hpp"
#include "Process/WindowsPipes.hpp"
#include "Process/WindowsReparse.hpp"
#include "Process/ReparseData.hpp"
#include "Process/WindowsWait.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Utf16.hpp"

namespace process::windowsabi {

namespace {

using filesystem::DirectoryEntry;
using filesystem::NodeType;
using filesystem::Status;

constexpr uint32_t kSuccess = 0, kBufferOverflow = 0x80000005u, kNoMoreFiles = 0x80000006u, kInvalidInfoClass = 0xC0000003u, kInfoLengthMismatch = 0xC0000004u,
                   kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kEndOfFile = 0xC0000011u,
                   kNoMemory = 0xC0000017u, kAccessDenied = 0xC0000022u, kObjectNameInvalid = 0xC0000033u, kObjectNameNotFound = 0xC0000034u,
                   kObjectNameCollision = 0xC0000035u, kObjectPathNotFound = 0xC000003Au, kSharingViolation = 0xC0000043u, kDiskFull = 0xC000007Fu,
                   kFileIsADirectory = 0xC00000BAu, kMediaWriteProtected = 0xC00000A2u, kDirectoryNotEmpty = 0xC0000101u, kNotADirectory = 0xC0000103u,
                   kIoDeviceError = 0xC0000185u, kNotImplemented = 0xC0000002u, kInvalidDeviceRequest = 0xC0000010u, kTooManyOpenedFiles = 0xC000011Fu, kTooManyLinks = 0xC0000112u,
                   kNoResources = 0xC000009Au, kTypeMismatch = 0xC0000024u, kObjectPathSyntaxBad = 0xC000003Bu, kNoSuchFile = 0xC000000Fu,
                   kInvalidUserBuffer = 0xC00000E8u;
constexpr uint64_t kMaxIoBytes = 0x7FFFF000u, kChunk = 4096;
// The open options FileModeInformation reports: FILE_WRITE_THROUGH, FILE_SEQUENTIAL_ONLY, FILE_NO_INTERMEDIATE_BUFFERING, FILE_SYNCHRONOUS_IO_ALERT and _NONALERT,
// FILE_DELETE_ON_CLOSE.
constexpr uint32_t kModeOptions = 0x2 | 0x4 | 0x8 | 0x10 | 0x20;      // what FileModeInformation reports of the options: write through, sequential only, no buffering, synchronous I/O
constexpr uint64_t kUnixToNtSeconds = 11644473600ull;
constexpr uint64_t kUseFilePointer = 0xFFFFFFFFFFFFFFFEull, kWriteToEnd = 0xFFFFFFFFFFFFFFFFull;
// NtCreateFile dispositions, options, access bits, Information results
constexpr uint32_t kSupersede = 0, kOpen = 1, kCreate = 2, kOpenIf = 3, kOverwrite = 4, kOverwriteIf = 5;
constexpr uint32_t kDirectoryFile = 1, kNonDirectoryFile = 0x40, kDeleteOnClose = 0x1000, kOpenByFileId = 0x2000, kOpenReparsePoint = 0x200000;
constexpr uint32_t kCannotDelete = 0xC0000121u, kUserMappedFile = 0xC0000243u, kDeletePending = 0xC0000056u;
constexpr uint32_t kNoEaKnowledge = 0x200;      // FILE_NO_EA_KNOWLEDGE
constexpr uint32_t kGenericRead = 0x80000000u, kGenericWrite = 0x40000000u, kGenericAll = 0x10000000u, kFileReadData = 1, kFileWriteData = 2, kFileAppendData = 4;
constexpr uint64_t kFileSuperseded = 0, kFileOpened = 1, kFileCreated = 2, kFileOverwritten = 3;
constexpr uint32_t kAttributeReadOnly = 1, kAttributeDirectory = 0x10, kAttributeNormal = 0x80, kAttributeArchive = 0x20, kAttributeReparsePoint = 0x400;
// FILE_INFORMATION_CLASS
constexpr uint32_t kFileDirectoryInformation = 1, kFileFullDirectoryInformation = 2, kFileBothDirectoryInformation = 3, kFileBasicInformation = 4,
                   kFileStandardInformation = 5, kFileRenameInformation = 10, kFileNamesInformation = 12, kFileDispositionInformation = 13,
                   kFilePositionInformation = 14, kFileNameInformation = 9, kFileAllocationInformation = 19, kFileEndOfFileInformation = 20,
                   kFileNetworkOpenInformation = 34, kFileIdBothDirectoryInformation = 37, kFileLinkInformation = 11;

uint32_t nt_status(Status status) {
  switch (status) {
    case Status::Ok: return kSuccess;
    case Status::EndOfDirectory: return kNoMoreFiles;
    case Status::NotFound: return kObjectNameNotFound;
    case Status::AlreadyExists: return kObjectNameCollision;
    case Status::NotADirectory: return kNotADirectory;
    case Status::IsADirectory: return kFileIsADirectory;
    case Status::NotEmpty: return kDirectoryNotEmpty;
    case Status::Busy: return kSharingViolation;
    case Status::ReadOnly: return kMediaWriteProtected;
    case Status::NoSpace: return kDiskFull;
    case Status::InvalidPath: return kObjectNameInvalid;
    case Status::InvalidArgument: return kInvalidParameter;
    case Status::OutOfMemory: return kNoMemory;
    case Status::AccessDenied:
    case Status::LoginRequired:
    case Status::LoginFailed: return kAccessDenied;
    case Status::TooManyLinks: return kTooManyLinks;
    default: return kIoDeviceError;
  }
}

bool handle_slot(uint64_t handle, uint64_t* slot) {
  if (handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return false;
  *slot = handle / 4 - 1;
  return true;
}

// The directory part of a virtual path that files.resolve() already produced (so it has no "." or ".." components): "/Windows/sub/x.txt" -> "/Windows/sub", "/x.txt" -> "/".
StringView virtual_directory_of(StringView virtual_path) {
  uint64_t at = virtual_path.size();
  while (at > 0 && virtual_path[at - 1] != '/') --at;
  return at <= 1 ? StringView("/") : virtual_path.first(at - 1);
}

// After any successful change to a directory's contents (a file or subdirectory created, deleted, renamed or linked, or a file's attributes, size or times changed): wakes
// any FindFirstChangeNotification/ReadDirectoryChangesW handle watching the directory of `changed_path` or an ancestor of it whose filter asks for this kind of change, and
// queues a FILE_ACTION_*/name record for the latter (see ObjectManager::notify_entry_changed). `changed_path` is the changed entry's own full virtual path; `action` one
// of the FILE_ACTION_* constants below. A no-op if there is no ObjectManager yet (a host test that never made one; the real kernel always has).
constexpr uint32_t kFileActionAdded = 1, kFileActionRemoved = 2, kFileActionModified = 3, kFileActionRenamedOldName = 4, kFileActionRenamedNewName = 5;

void notify_directory_changed(Process& p, StringView changed_path, uint32_t action, bool is_directory) {
  (void)p;      // (a request a change completes is applied by its own process: see io_reap)
  if (ObjectManager* objects = system_objects()) {
    objects->notify_entry_changed(changed_path, action, is_directory ? ObjectManager::kChangeDirName : ObjectManager::kChangeFileName);
  }
}

void notify_entry_modified(Process& p, StringView changed_path, uint32_t filter_mask) {
  (void)p;      // (a request a change completes is applied by its own process: see io_reap)
  if (ObjectManager* objects = system_objects()) {
    objects->notify_entry_changed(changed_path, kFileActionModified, filter_mask);
  }
}

void notify_directory_renamed(Process& p, StringView old_path, StringView new_path, bool is_directory) {
  (void)p;      // (a request a change completes is applied by its own process: see io_reap)
  if (ObjectManager* objects = system_objects()) {
    objects->notify_entry_renamed(old_path, new_path, is_directory ? ObjectManager::kChangeDirName : ObjectManager::kChangeFileName);
  }
}

// IO_STATUS_BLOCK { NTSTATUS Status (8 bytes with padding); ULONG_PTR Information; }
// A 32-bit program's is { NTSTATUS Status; ULONG Information; }: written as such, since it may be written when the operation completes, long after the call
// (so the 32-bit ntdll.dll cannot stand in a 64-bit one of its own for it, as it does for what is only read; docs/Wow64.md).
bool store_io_status(Process& p, uint64_t address, uint32_t status, uint64_t information) {
  if (p.arch() == UserArch::X86_32) return p.write_user_u32(address, status) && p.write_user_u32(address + 4, static_cast<uint32_t>(information));
  return p.write_user_u64(address, status) && p.write_user_u64(address + 8, information);
}

uint64_t file_time(uint64_t unix_seconds) { return unix_seconds ? (unix_seconds + kUnixToNtSeconds) * 10000000ull : 0; }

// The time now as a FILETIME, and a file's exact times noted: after a write the last write time moves to now, a file made starts with now everywhere.
uint64_t nt_now(Process& p) { return p.host().realtime_ns() / 100 + kUnixToNtSeconds * 10000000ull; }
void note_times(Process& p, StringView virtual_path, uint32_t which) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  ObjectManager::FileTimes t;
  t.created = t.accessed = t.written = nt_now(p);
  objects->file_times_set(virtual_path, which, t);
}


void put(ByteView out, uint64_t at, uint64_t value, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

// The attributes kept beside the file systems (ObjectManager::FileTimes): hidden, system, archive, temporary, offline, not content indexed, and a directory's read-only
// flag (the file systems keep a file's).
constexpr uint32_t kKeptAttributes = 0x2 | 0x4 | kAttributeArchive | 0x100 | 0x1000 | 0x2000;

uint32_t attributes_of(const DirectoryEntry& e) {
  const bool directory = e.type == NodeType::Directory;
  uint32_t a = directory ? kAttributeDirectory : 0;
  if (e.read_only) a |= kAttributeReadOnly;
  if (e.is_symlink || e.reparse_tag != 0) a |= kAttributeReparsePoint;
  if (e.windows_attributes_known) a |= e.windows_attributes & (kKeptAttributes | (directory ? kAttributeReadOnly : 0));
  else if (!directory) a |= kAttributeArchive;      // (a file nothing was said about counts as one that has not been backed up, as a new file does)
  return a ? a : kAttributeNormal;
}

// The reparse tag of a node: the one of its reparse point, IO_REPARSE_TAG_SYMLINK for a symbolic link of the file system, 0 for neither.
uint32_t reparse_tag_of_entry(const DirectoryEntry& e) { return e.reparse_tag != 0 ? e.reparse_tag : e.is_symlink ? kReparseTagSymlink : 0; }

// Keeps the attributes of `virtual_path` that the file systems do not (see kKeptAttributes).
void keep_attributes(StringView virtual_path, uint32_t attributes) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  ObjectManager::FileTimes t;
  t.attributes = attributes;
  objects->file_times_set(virtual_path, 8, t);
}

// --- names

// Reads a UNICODE_STRING (Length, MaximumLength, Buffer) into UTF-8.
uint32_t read_unicode_string(Process& p, uint64_t address, String* out) {
  uint8_t header[16];
  if (address == 0 || !p.read_user(address, ByteView(header, 16))) return kAccessViolation;
  const uint64_t length = header[0] | (uint64_t{header[1]} << 8);
  uint64_t buffer = 0;
  for (uint32_t i = 0; i < 8; ++i) buffer |= uint64_t{header[8 + i]} << (8 * i);
  // (as the object manager captures a name: an odd length, or one with no room left for the terminator, is no name; how long a path may be is the file system's to say)
  if (length % 2 != 0 || length >= 65534) return kObjectNameInvalid;
  out->clear();
  if (length == 0) return kSuccess;
  ByteBuffer units(out->allocator());
  if (!units.put_zeros(length)) [[unlikely]] return kNoMemory;
  if (!p.read_user(buffer, units.writable_view())) return kAccessViolation;
  return util::append_utf8_from_utf16le(out, units.view()) ? kSuccess : kNoMemory;
}

// The checks Windows' object manager and file system make of an NT file name before anything is looked up. An absolute name starts with a backslash (else
// STATUS_OBJECT_PATH_SYNTAX_BAD); "\??/x" and a device link with a "/" in it are names that are not there; "\??\" is not a file. Below a drive ("\??\C:\...")
// and below a root directory handle the name is the file system's, taken as it is: no empty component (one leading "\\" after the drive is taken), no "." or "..",
// no wildcard, '/', '|', '"' or control character in a component - STATUS_OBJECT_NAME_INVALID; a relative name may not start with a backslash
// (STATUS_INVALID_PARAMETER). *trailing_separator: the name ended in one backslash (the last component must be a directory). Names of other object directories
// (\??\UNC, \??\pipe, \Device\...) are left to the callers that know them.
uint32_t nt_file_name_check(StringView name, bool relative, bool* trailing_separator) {
  *trailing_separator = false;
  StringView rest = name;
  if (!relative) {
    if (name.empty()) return kSuccess;
    if (name[0] != '\\') [[unlikely]] return kObjectPathSyntaxBad;
    const bool dos_devices = name.size() >= 4 && name[1] == '?' && name[2] == '?';
    if (dos_devices && name[3] == '/') return name.find('\\', 4) != StringView::npos ? kObjectPathNotFound : kObjectNameNotFound;      // an object "??/..." in the root
    if (!dos_devices || name[3] != '\\') return kSuccess;
    const StringView device = name.without_prefix(4);
    if (device.empty()) [[unlikely]] return kObjectNameInvalid;      // \??\ itself
    uint64_t end = 0;
    while (end < device.size() && device[end] != '\\') ++end;
    const StringView link = device.first(end);
    const bool drive = link.size() == 2 && link[1] == ':' && ((link[0] >= 'A' && link[0] <= 'Z') || (link[0] >= 'a' && link[0] <= 'z'));
    if (!drive) {
      if (link.find('/') != StringView::npos) return end < device.size() ? kObjectPathNotFound : kObjectNameNotFound;      // "C:/windows" is no link of \??
      return kSuccess;
    }
    rest = device.without_prefix(end);
    if (rest.empty()) return kSuccess;      // the volume
    rest = rest.without_prefix(1);
    if (!rest.empty() && rest[0] == '\\') rest = rest.without_prefix(1);      // (Windows opens \??\C:\\windows)
  } else if (!name.empty() && name[0] == '\\') [[unlikely]] {
    return kInvalidParameter;
  }
  uint64_t at = 0;
  while (at < rest.size()) {
    uint64_t end = at;
    while (end < rest.size() && rest[end] != '\\') ++end;
    const StringView part = rest.substr(at, end - at);
    if (part.empty()) [[unlikely]] return kObjectNameInvalid;
    if (part == StringView(".") || part == StringView("..")) [[unlikely]] return kObjectNameInvalid;
    for (const char c : part) {
      const bool bad = static_cast<unsigned char>(c) < 0x20 || c == '*' || c == '?' || c == '<' || c == '>' || c == '"' || c == '|' || c == '/';
      if (bad) [[unlikely]] return kObjectNameInvalid;
    }
    if (end == rest.size()) break;
    if (end + 1 == rest.size()) { *trailing_separator = true; break; }
    at = end + 1;
  }
  return kSuccess;
}

// How the reparse points (mount points, symbolic links: WindowsReparse.hpp) along a name are taken: those of the directories it goes through only (what a
// question about the node itself sees: NtQueryAttributesFile, a new name), or of its last name too (an open without FILE_OPEN_REPARSE_POINT, NtDeleteFile).
enum class Follow : uint8_t { Intermediate, All };

// OBJECT_ATTRIBUTES { ULONG Length; HANDLE RootDirectory; PUNICODE_STRING ObjectName; ULONG Attributes; ... } -> the cleaned virtual path, with the reparse points
// on the way followed (`follow`). *trailing_separator (if asked for): the name ended in a backslash (or a link it ends in leads to a name that does). *device (if
// asked for): the name a symbolic link at the end leads to outside the volumes ("\Device\NamedPipe\"); without it such a name is not found.
uint32_t object_path_of(Process& p, uint64_t attributes, String* virtual_path, bool* trailing_separator, uint64_t* resolved_prefix, bool* root_itself);
uint32_t object_path(Process& p, uint64_t attributes, String* virtual_path, bool* trailing_separator = nullptr, Follow follow = Follow::Intermediate, String* device = nullptr) {
  bool trailing = false, root_itself = false;
  uint64_t resolved = 0;
  const uint32_t named = object_path_of(p, attributes, virtual_path, &trailing, &resolved, &root_itself);
  if (named != kSuccess) return named;
  ProcessFiles& files = p.files();
  if (resolved != 0 && files.file_system() && files.file_system()->reparse_points_used()) {      // relative to a handle: the node it has open is not reparsed again
    DirectoryEntry root;
    const StringView root_path = virtual_path->view().first(resolved);
    if (files.stat(root_path, &root) == Status::Ok && reparse_tag_reparses(root.reparse_tag)) {
      // A name below a reparse point opened itself names nothing NTFS can find; the reparse point itself, named again by an empty name without
      // FILE_OPEN_REPARSE_POINT (ReOpenFile), is refused as data that cannot be reparsed.
      if (!root_itself) return kStatusReparsePointNotResolved;
      if (follow == Follow::All) return kStatusIoReparseDataInvalid;
    }
  }
  String ignored(files.allocator());
  String* out_device = device ? device : &ignored;
  if (const uint32_t followed = reparse_follow(p, virtual_path, root_itself ? virtual_path->size() : resolved, follow == Follow::All && !root_itself, &trailing, out_device);
      followed != kSuccess)
    return followed;
  if (!device && !out_device->empty()) return kObjectPathNotFound;
  if (trailing_separator) *trailing_separator = trailing;
  return kSuccess;
}

uint32_t object_path_of(Process& p, uint64_t attributes, String* virtual_path, bool* trailing_separator, uint64_t* resolved_prefix, bool* root_itself) {
  *resolved_prefix = 0;
  *root_itself = false;
  ProcessFiles& files = p.files();
  if (!files.attached()) return kObjectPathNotFound;
  uint8_t raw[0x20];
  if (attributes == 0 || !p.read_user(attributes, ByteView(raw, sizeof(raw)))) return kAccessViolation;
  const uint64_t length = raw[0] | (uint64_t{raw[1]} << 8) | (uint64_t{raw[2]} << 16) | (uint64_t{raw[3]} << 24);
  uint64_t root = 0, name = 0;
  for (uint32_t i = 0; i < 8; ++i) { root |= uint64_t{raw[8 + i]} << (8 * i); name |= uint64_t{raw[0x10 + i]} << (8 * i); }
  if (length < 0x30) return kInvalidParameter;
  String text(files.allocator());
  const uint32_t read = read_unicode_string(p, name, &text);
  if (read != kSuccess) [[unlikely]] return read;
  bool trailing = false;
  if (const uint32_t checked = nt_file_name_check(text.view(), root != 0, &trailing); checked != kSuccess) return checked;
  *trailing_separator = trailing;
  PathResult result;
  if (root != 0) {
    uint64_t slot = 0;
    if (text.empty() && handle_slot(root, &slot) && (files.kind(slot) == DescriptorKind::ConsoleInput || files.kind(slot) == DescriptorKind::ConsoleOutput || files.kind(slot) == DescriptorKind::ConsoleError))
      return 0xC0000225u;      // STATUS_NOT_FOUND: nothing is below a console (asked for with no name)
    if (!handle_slot(root, &slot)) return kInvalidHandle;
    if (files.kind(slot) == DescriptorKind::File && files.object(slot) && !files.object(slot)->is_link) {      // relative to a file: only the file itself (no name) can be opened
      if (!text.empty()) return kObjectPathNotFound;
      if (!virtual_path->assign(files.object(slot)->path.view())) [[unlikely]] return kNoMemory;
      *resolved_prefix = virtual_path->size();
      *root_itself = true;
      return kSuccess;
    }
    if (files.kind(slot) != DescriptorKind::Directory) return kInvalidHandle;
    result = files.resolve_nt_from(files.object(slot)->path.view(), text.view(), virtual_path);
    if (result == PathResult::Empty && !virtual_path->assign(files.object(slot)->path.view())) [[unlikely]] return kNoMemory;      // (no name: the directory itself)
    *resolved_prefix = files.object(slot)->path.size();
    *root_itself = text.empty();
    if (*resolved_prefix > virtual_path->size()) *resolved_prefix = virtual_path->size();
  } else {
    result = files.resolve_nt(text.view(), virtual_path);
  }
  switch (result) {
    case PathResult::Ok: return kSuccess;
    case PathResult::Empty: return root != 0 ? kSuccess : kObjectNameInvalid;
    case PathResult::Invalid: return kObjectNameInvalid;
    case PathResult::UnknownDrive: return kObjectPathNotFound;
    default: return kObjectNameInvalid;
  }
}

// The file index (FileInternalInformation, the FileId of a directory listing, what OpenFileById opens): the file systems here have no inode numbers to give, so it is a hash of the
// file's path (spelled in lower case), which names the same file for as long as it is there under that name. Never 0 and never with all ones in the low half.
uint64_t file_id_of(StringView virtual_path) {
  uint64_t hash = 0xCBF29CE484222325ull;
  for (char c : virtual_path) {
    hash ^= static_cast<uint8_t>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    hash *= 0x100000001B3ull;
  }
  if ((hash & 0xFFFFFFFFu) == 0xFFFFFFFFu) hash ^= 1;
  return hash ? hash : 1;
}

// The index of a name that a file system listed or reported: its own identity when it has one (hard links share it), else the hash of the path.
uint64_t entry_file_id(const DirectoryEntry& entry, StringView virtual_path) { return entry.file_id != 0 ? entry.file_id : file_id_of(virtual_path); }

// The path of the file whose index is `id`, looked for from `start` downwards (the directory a caller of OpenFileById names); the search is small and bounded.
bool find_file_id(ProcessFiles& files, StringView start, uint64_t id, uint32_t depth, uint32_t* budget, String* found) {
  if (file_id_of(start) == id) return found->assign(start);
  if (depth == 0) return false;
  String host(files.allocator());
  UniquePointer<filesystem::IDirectory> directory;
  if (!files.host_path_of(start, &host) || !files.file_system() || files.file_system()->open_directory(host.view(), &directory) != Status::Ok) return false;
  DirectoryEntry entry;
  while (*budget != 0 && directory->next(&entry) == Status::Ok) {
    --*budget;
    String child(files.allocator());
    if (!child.assign(start) || (start != StringView("/") && !child.push_back('/')) || !child.append(entry.name.view())) return false;
    if (entry_file_id(entry, child.view()) == id) return found->assign(child.view());
    if (entry.type == NodeType::Directory && !entry.is_symlink && find_file_id(files, child.view(), id, depth - 1, budget, found)) return true;
  }
  return false;
}

// FILE_OPEN_BY_FILE_ID: the object name is the 8 bytes of a file index and the root directory the one to look in (the whole tree when there is none).
uint32_t path_by_file_id(Process& p, uint64_t attributes, String* virtual_path) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return kObjectPathNotFound;
  uint64_t root = 0, name = 0, buffer = 0, id = 0;
  uint8_t header[8];
  if (attributes == 0 || !p.read_user_u64(attributes + 8, &root) || !p.read_user_u64(attributes + 16, &name) || name == 0 || !p.read_user(name, ByteView(header, 8)) || !p.read_user_u64(name + 8, &buffer))
    return kAccessViolation;
  const uint32_t id_bytes = header[0] | (header[1] << 8);
  if (id_bytes == 16) {      // an object identifier (FSCTL_CREATE_OR_GET_OBJECT_ID's ObjectId): the node of the volume that has it
    uint8_t object_id[16];
    if (!p.read_user(buffer, ByteView(object_id, sizeof(object_id)))) [[unlikely]] return kAccessViolation;
    if (root != 0) {
      uint64_t slot = 0;
      if (!handle_slot(root, &slot) || (files.kind(slot) != DescriptorKind::Directory && files.kind(slot) != DescriptorKind::File)) [[unlikely]] return kInvalidHandle;
    }
    return reparse_path_by_object_id(p, ConstByteView(object_id, sizeof(object_id)), virtual_path);
  }
  if (id_bytes != 8) return kInvalidParameter;
  if (!p.read_user_u64(buffer, &id)) [[unlikely]] return kAccessViolation;
  String start(files.allocator());
  if (root != 0) {
    uint64_t slot = 0;
    if (!handle_slot(root, &slot) || files.kind(slot) != DescriptorKind::Directory) return kInvalidHandle;
    start.assign(files.object(slot)->path.view());
  } else {
    start.assign(StringView("/"));
  }
  // The index names a file of the whole volume: below the root directory first, then the folders above it (".."), then the rest of the tree.
  uint32_t budget = 4096;
  if (find_file_id(files, start.view(), id, 4, &budget, virtual_path)) return kSuccess;
  for (StringView above = start.view(); above.size() > 1;) {
    const uint64_t cut = above.rfind('/');
    above = cut == 0 || cut == StringView::npos ? StringView("/") : above.first(cut);
    if (file_id_of(above) == id) return virtual_path->assign(above) ? kSuccess : kNoMemory;
  }
  budget = 4096;
  return start.view() != StringView("/") && find_file_id(files, StringView("/"), id, 6, &budget, virtual_path) ? kSuccess : kObjectNameNotFound;
}

// The status for a missing name: the path is wrong if the folder above is missing too.
uint32_t not_found_status(ProcessFiles& files, StringView virtual_path) {
  const uint64_t cut = virtual_path.rfind('/');
  if (cut == StringView::npos || cut == 0) return kObjectNameNotFound;
  DirectoryEntry parent;
  return files.stat(virtual_path.first(cut), &parent) == Status::Ok ? kObjectNameNotFound : kObjectPathNotFound;
}

// A name below a file ("\\dir\\file.txt\\x"): Windows reports the path as not found.
bool below_a_file(ProcessFiles& files, StringView virtual_path) {
  const uint64_t cut = virtual_path.rfind('/');
  if (cut == StringView::npos || cut == 0) return false;
  DirectoryEntry parent;
  const Status found = files.stat(virtual_path.first(cut), &parent);
  return found == Status::NotADirectory || (found == Status::Ok && parent.type != NodeType::Directory);
}

uint32_t status_for(ProcessFiles& files, Status status, StringView virtual_path) {
  if (status == Status::NotADirectory && below_a_file(files, virtual_path)) return kObjectPathNotFound;
  return status == Status::NotFound ? not_found_status(files, virtual_path) : nt_status(status);
}

// Opens (or creates) what the OBJECT_ATTRIBUTES name. On success *handle and *information (FILE_OPENED, ...) are set.
// Is the file (by its virtual path) the file of a section: mapped, or held by a mapping handle?
// 0: no, 1: a data section, 2: an image section.
uint32_t file_is_mapped(ProcessFiles& files, StringView virtual_path) {
  ObjectManager* objects = system_objects();
  String host(files.allocator());
  return objects && files.host_path_of(virtual_path, &host) ? objects->file_has_section(host.view()) : 0;
}

// --- security descriptors of files and directories: kept by path (ObjectManager::security_*), made by ntdll when the node is made and changed by NtSetSecurityObject; here they decide
// who may add to a directory, open a node and delete it.

constexpr uint32_t kFileAddFile = 0x2, kFileAddSubdirectory = 0x4, kFileDeleteChild = 0x40, kDeleteAccess = 0x10000, kMaximumAllowedAccess = 0x02000000;

// The directory a node is in ("/a/b" is in "/a"; "/a" is in "/").
StringView directory_part(StringView path) {
  const uint64_t cut = path.rfind('/');
  return cut == StringView::npos || cut == 0 ? StringView("/") : path.first(cut);
}

// Does the descriptor of the node (if it has one) grant `access` to the calling thread? A node with none grants everything. *granted gets the rights.
bool node_allows(Process& p, StringView path, uint32_t access, uint32_t* granted = nullptr, bool backup = false) {
  ObjectManager* objects = system_objects();
  uint32_t got = 0, status = 0;
  if (granted) *granted = kFileMapping.map(access & ~kMaximumAllowedAccess);
  if (!(access & kMaximumAllowedAccess)) {      // (waiting for a file is always allowed to whoever has it open)
    access = kFileMapping.map(access) & ~0x100000u;
    if (access == 0) return true;
  }
  if (!objects || !objects->allocator()) return true;
  const uint32_t size = objects->security_size(path);
  if (size == 0) return true;
  ByteBuffer sd(*objects->allocator());
  if (!sd.put_zeros(size) || objects->security_get(path, sd.writable_view()) != size) return false;      // (a descriptor that cannot be read grants nothing)
  const bool ok = caller_may(p, sd.view(), access, kFileMapping, &got, &status, backup);
  if (granted) *granted = got;
  return ok;
}

// Adding a file or directory below `path` (its directory is that of the new node's name).
uint32_t check_add_below(Process& p, StringView new_path, bool directory) {
  return node_allows(p, directory_part(new_path), directory ? kFileAddSubdirectory : kFileAddFile) ? kSuccess : kAccessDenied;
}

// Opening a node that exists with `access`, or deleting it (DELETE; the right to delete a node can also come from its directory, which grants FILE_DELETE_CHILD).
uint32_t check_open(Process& p, StringView path, uint32_t access, uint32_t* granted = nullptr, bool backup = false) {
  if (const uint32_t gate = impersonation_gate(p)) return gate;
  if (node_allows(p, path, access, granted, backup)) return kSuccess;
  const uint32_t mapped = kFileMapping.map(access & ~kMaximumAllowedAccess);
  if ((mapped & kDeleteAccess) && !(access & kMaximumAllowedAccess) && ((mapped & ~kDeleteAccess) == 0 || node_allows(p, path, mapped & ~kDeleteAccess)) && node_allows(p, directory_part(path), kFileDeleteChild)) { if (granted) *granted = mapped; return kSuccess; }
  return kAccessDenied;
}

uint32_t open_by_attributes(Process& p, uint64_t object_attributes, uint32_t access, uint32_t disposition, uint32_t options, uint64_t* information, uint64_t* handle, uint32_t share = 7, uint32_t file_attributes = 0,
                            ConstByteView ea_list = ConstByteView()) {
  ProcessFiles& files = p.files();
  // Synchronous calls on the file need the right to wait for it: the literal SYNCHRONIZE bit, looked at before generic rights are mapped and before the name is.
  if ((options & 0x30) && !(access & 0x100000u)) [[unlikely]] return kInvalidParameter;
  // A directory is never superseded or overwritten.
  if ((options & kDirectoryFile) && (disposition == kSupersede || disposition == kOverwrite || disposition == kOverwriteIf)) [[unlikely]] return kInvalidParameter;
  if (access == 0) [[unlikely]] return kAccessDenied;      // no rights asked for: the I/O manager refuses the file object (STATUS_ACCESS_DENIED)
  {
    uint32_t pipe_status = 0;
    if (pipe_open_by_name(p, object_attributes, access, options, &pipe_status, handle)) {      // \\.\pipe\name
      if (pipe_status == kSuccess) *information = 1;      // FILE_OPENED
      return pipe_status;
    }
  }
  {
    uint32_t mailslot_status = 0;
    if (mailslot_open_by_name(p, object_attributes, access, options, &mailslot_status, handle)) {      // \\.\mailslot\name (a writer)
      if (mailslot_status == kSuccess) *information = 1;      // FILE_OPENED
      return mailslot_status;
    }
  }
  if (!files.attached()) return kObjectPathNotFound;
  // Each open of a device is a file object of its own (NtCompareObjects tells two apart; a duplicate shares it): its token is a serial number (bits 8 and up), the
  // FILE_* options of the open that FileModeInformation reports (kModeOptions, bits 1-5), and in bit 0 whether the object was opened for synchronous I/O
  // (FILE_SYNCHRONOUS_IO_ALERT / _NONALERT), which decides how a read or write without an offset is taken.
  auto open_device = [&](DescriptorKind device) -> uint32_t {
    static uint64_t device_serial = 0;
    const uint64_t serial = __atomic_add_fetch(&device_serial, 1, __ATOMIC_RELAXED);
    const int64_t slot = files.open_token(device, (serial << 8) | (options & kModeOptions) | ((options & 0x30u) != 0 ? 1u : 0u));
    if (slot < 0) return kTooManyOpenedFiles;
    uint8_t flag_bytes[4] = {};
    if (p.read_user(object_attributes + 24, ByteView(flag_bytes, 4))) files.set_handle_flags(uint64_t(slot), (flag_bytes[0] & 2) != 0, false);      // OBJ_INHERIT
    *handle = (uint64_t(slot) + 1) * 4;
    *information = kFileOpened;
    return kSuccess;
  };
  {      // a name below a directory of the object namespace (a RootDirectory handle that is no file directory): walked there, links followed, to a device
    uint64_t root = 0, root_slot = 0;
    if (object_attributes != 0 && p.read_user_u64(object_attributes + 8, &root) && root != 0 && handle_slot(root, &root_slot) && files.kind(root_slot) == DescriptorKind::ObjectDirectory) {
      String device(files.allocator());
      if (const uint32_t found = file_object_in_namespace(p, object_attributes, &device)) return found;
      if (device.view().equals_ignore_case("\\Device\\Null")) return open_device(DescriptorKind::Null);
      // The pipe and mailslot file systems and the disk volume are opened by their names under \??; reached through a directory handle they are not taken here.
      return 0xC00000BBu;      // STATUS_NOT_SUPPORTED
    }
  }
  {      // \\??\\NUL, the device that swallows what is written to it
    uint64_t name_at = 0;
    String text(files.allocator());
    if (object_attributes != 0 && p.read_user_u64(object_attributes + 16, &name_at) && name_at != 0 && read_unicode_string(p, name_at, &text) == kSuccess) {
      static const char* const names[] = {"\\??\\nul", "\\device\\null", "\\??\\mountpointmanager", "\\device\\mountpointmanager"};
      StringView spelled = text.view();
      {      // \??\GLOBALROOT is the root of the object namespace: \??\GLOBALROOT\Device\Null is \Device\Null
        static const char kGlobalRoot[] = "\\??\\globalroot\\";
        constexpr uint64_t kRootChars = sizeof(kGlobalRoot) - 2;      // (the backslash after it stays: it starts the rest)
        bool global = spelled.size() > kRootChars;
        for (uint64_t i = 0; global && i <= kRootChars; ++i) global = (spelled[i] >= 'A' && spelled[i] <= 'Z' ? char(spelled[i] + 32) : spelled[i]) == kGlobalRoot[i];
        if (global) spelled = spelled.without_prefix(kRootChars);
      }
      for (const char* device : names) {
        uint64_t n = 0;
        while (device[n]) ++n;
        if (spelled.size() != n) continue;
        bool same = true;
        for (uint64_t i = 0; same && i < n; ++i) same = (spelled[i] >= 'A' && spelled[i] <= 'Z' ? char(spelled[i] + 32) : spelled[i]) == device[i];
        if (!same) continue;
        return open_device(n > 12 ? DescriptorKind::MountManager : DescriptorKind::Null);
      }
    }
  }
  {      // \\Device\\ConDrv\\TcosIn / TcosOut / TcosErr: a new descriptor for the terminal (what a console that is made after the standard handles were closed gets); no other is the same object
    uint64_t name_at = 0;
    String text(files.allocator());
    if (object_attributes != 0 && p.read_user_u64(object_attributes + 16, &name_at) && name_at != 0 && read_unicode_string(p, name_at, &text) == kSuccess) {
      static const char kPrefix[] = "\\device\\condrv\\tcos";
      const StringView name = text.view();
      uint64_t n = 0;
      while (kPrefix[n]) ++n;
      bool same = name.size() > n;
      for (uint64_t i = 0; same && i < n; ++i) same = (name[i] >= 'A' && name[i] <= 'Z' ? char(name[i] + 32) : name[i]) == kPrefix[i];
      if (same) {
        const StringView rest = name.without_prefix(n);
        static uint64_t serial = 0;
        const DescriptorKind kind = rest == StringView("In") ? DescriptorKind::ConsoleInput : rest == StringView("Out") ? DescriptorKind::ConsoleOutput : rest == StringView("Err") ? DescriptorKind::ConsoleError : DescriptorKind::Closed;
        if (kind != DescriptorKind::Closed) {
          const int64_t slot = files.open_token(kind, ++serial);
          if (slot < 0) return kTooManyOpenedFiles;
          *handle = (uint64_t(slot) + 1) * 4;
          *information = kFileOpened;
          return kSuccess;
        }
      }
    }
  }
  String virtual_path(files.allocator());
  bool trailing_separator = false;
  if (!(options & kOpenByFileId)) {      // an absolute name outside \??\ (where the drives are) may be the object manager's: a directory, a link, an object that is no file
    uint64_t root = 0, name_at = 0;
    String text(files.allocator());
    if (object_attributes != 0 && p.read_user_u64(object_attributes + 8, &root) && root == 0 && p.read_user_u64(object_attributes + 16, &name_at) && name_at != 0 &&
        read_unicode_string(p, name_at, &text) == kSuccess && text.view().starts_with('\\') && !text.view().starts_with(StringView("\\??\\"))) {
      String device(files.allocator());
      const uint32_t found = file_object_in_namespace(p, object_attributes, &device);
      if (found == kTypeMismatch || found == kObjectNameInvalid) return found;
    }
  }
  String reparsed_device(files.allocator());      // (a symbolic link at the end of the name that leads out of the volumes)
  const Follow follow = (options & kOpenReparsePoint) ? Follow::Intermediate : Follow::All;
  uint32_t named = kSuccess;
  if (options & kOpenByFileId) {
    named = path_by_file_id(p, object_attributes, &virtual_path);
    // The node the identifier names is reparsed like a node named by its path (its directories are where they are: nothing to follow there).
    if (named == kSuccess && follow == Follow::All) named = reparse_follow(p, &virtual_path, directory_part(virtual_path.view()).size(), true, &trailing_separator, &reparsed_device);
  } else {
    named = object_path(p, object_attributes, &virtual_path, &trailing_separator, follow, &reparsed_device);
  }
  if (named != kSuccess) return named;
  if (!reparsed_device.empty()) {      // the pipe file system, the null device: opened as if named themselves
    const StringView device = reparsed_device.view();
    uint32_t pipe_status = 0;
    uint8_t flag_bytes[4] = {};
    const bool inherit = p.read_user(object_attributes + 24, ByteView(flag_bytes, 4)) && (flag_bytes[0] & 2) != 0;
    if (pipe_open_by_nt_name(p, device, access, options, inherit, &pipe_status, handle)) {
      if (pipe_status == kSuccess) *information = kFileOpened;
      return pipe_status;
    }
    if (device.equals_ignore_case(StringView("\\Device\\Null")) || device.equals_ignore_case(StringView("\\??\\NUL"))) return open_device(DescriptorKind::Null);
    return kObjectPathNotFound;      // (no other device is reached through a link here)
  }
  if (disposition > kOverwriteIf) return kInvalidParameter;
  if ((options & kDirectoryFile) && (options & kNonDirectoryFile)) return kInvalidParameter;

  if ((options & kOpenReparsePoint) && disposition == kOpen) {      // a symbolic link opened itself
    uint32_t link_slot = 0;
    if (files.open_link(virtual_path.view(), &link_slot) == Status::Ok) {
      if (files.kind(link_slot) == DescriptorKind::File) if (OpenObject* opened = files.object(link_slot)) opened->granted_access = access;
      uint32_t object_flags = 0;
      uint8_t flag_bytes[4];
      if (p.read_user(object_attributes + 24, ByteView(flag_bytes, 4))) object_flags = flag_bytes[0] | (uint32_t{flag_bytes[1]} << 8) | (uint32_t{flag_bytes[2]} << 16) | (uint32_t{flag_bytes[3]} << 24);
      files.set_handle_flags(link_slot, (object_flags & 2) != 0, false);
      *handle = (uint64_t{link_slot} + 1) * 4;
      *information = kFileOpened;
      return kSuccess;
    }
  }
  OpenFlags f;
  const bool all = access & kGenericAll;
  f.write = all || (access & (kGenericWrite | kFileWriteData | kFileAppendData));
  f.read = all || (access & (kGenericRead | kFileReadData)) || !f.write;
  f.create = disposition == kSupersede || disposition == kCreate || disposition == kOpenIf || disposition == kOverwriteIf;
  f.exclusive = disposition == kCreate;
  f.truncate = disposition == kSupersede || disposition == kOverwrite || disposition == kOverwriteIf;
  f.must_be_directory = options & kDirectoryFile;
  f.must_not_be_directory = options & kNonDirectoryFile;
  // Overwriting needs the file open for writing even if the program only asked to read.
  if (f.truncate) f.write = true;
  DirectoryEntry before;
  const Status looked_up = files.stat(virtual_path.view(), &before);
  const bool existed = looked_up == Status::Ok;
  // "file.txt\\" names no file: a directory was asked for (or is to be made) by the name
  if (existed && trailing_separator && before.type != NodeType::Directory) return (options & kDirectoryFile) ? kNotADirectory : kObjectNameInvalid;
  if (!existed && trailing_separator && f.create && !(options & kDirectoryFile)) return kObjectNameInvalid;
  if (looked_up == Status::NotADirectory && below_a_file(files, virtual_path.view())) return kObjectPathNotFound;
  if (existed && ProcessFiles::delete_pending(virtual_path.view())) return kDeletePending;      // (a file marked for deletion opens no more, whatever is asked)
  if (existed && (options & kNoEaKnowledge) && ea_needed(virtual_path.view())) return kAccessDenied;      // (a program that knows nothing of extended attributes cannot use this file)
  // What the descriptors of the nodes involved allow (the descriptor of a new node is made by ntdll, which stores it once the node is there).
  if (!existed && f.create) {
    if (const uint32_t allowed = check_add_below(p, virtual_path.view(), f.must_be_directory != 0); allowed != kSuccess) return allowed;
  } else if (existed) {
    uint32_t granted = 0;
    if (const uint32_t allowed = check_open(p, virtual_path.view(), access, &granted, (options & 0x4000u) != 0 /* FILE_OPEN_FOR_BACKUP_INTENT */); allowed != kSuccess) return allowed;
    if (access & kMaximumAllowedAccess) access = granted;      // (the rights it gets)
  }
  if (existed && before.type == NodeType::Directory) {
    f.write = false;      // a directory is opened to be listed or queried
    f.truncate = false;
    if (f.must_not_be_directory) return kFileIsADirectory;
    if (disposition == kCreate) return kObjectNameCollision;
    if (disposition == kSupersede || disposition == kOverwrite || disposition == kOverwriteIf) return kAccessDenied;      // (a directory has no data to replace)
  }
  ObjectManager* sharing = system_objects();
  uint32_t wanted = 0;      // what the open does with the file, for the sharing rules
  if (access & (kGenericRead | kGenericAll | kFileReadData | 0x20 /* FILE_EXECUTE */ | 0x20000000u /* GENERIC_EXECUTE */)) wanted |= ObjectManager::kShareRead;
  if (access & (kGenericWrite | kGenericAll | kFileWriteData | kFileAppendData)) wanted |= ObjectManager::kShareWrite;
  if ((access & (kGenericAll | 0x10000 /* DELETE */)) || (options & kDeleteOnClose)) wanted |= ObjectManager::kShareDelete;
  if (f.truncate) wanted |= ObjectManager::kShareWrite;      // overwriting a file writes to it
  if (existed && before.type != NodeType::Directory) {
    if (f.must_be_directory) return kNotADirectory;
    // A read-only file cannot be opened for writing, nor overwritten; it can be superseded (replaced by a new file of the name).
    if (before.read_only && f.write && disposition != kSupersede) return kAccessDenied;
    // A hidden or system file is only overwritten by a call that asks for those attributes again (as NTFS checks).
    if (f.truncate && (attributes_of(before) & 0x6 & ~file_attributes) != 0) return kAccessDenied;
    if (options & kDeleteOnClose) {
      if (!(access & (kGenericAll | 0x10000))) return kAccessDenied;
      if (before.read_only) return kCannotDelete;
    }
    if (sharing && wanted && sharing->share_acquire(virtual_path.view(), nullptr, wanted, share) == ObjectManager::ShareResult::Violation) return kSharingViolation;
    if (f.truncate || (options & kDeleteOnClose)) {      // a mapped file cannot be overwritten; a mapped image cannot be deleted either
      const uint32_t mapped = file_is_mapped(files, virtual_path.view());
      if (mapped && f.truncate) return mapped == 2 ? kSharingViolation : kUserMappedFile;
      if (mapped == 2) return kAccessDenied;
    }
  } else if ((options & kDeleteOnClose) && !(access & (kGenericAll | 0x10000))) {
    return kAccessDenied;
  }
  if (existed && before.type == NodeType::Directory && sharing && wanted && sharing->share_acquire(virtual_path.view(), nullptr, wanted, share) == ObjectManager::ShareResult::Violation)
    return kSharingViolation;      // (a directory somebody holds open without sharing delete - the current directory of a program - cannot be removed or opened for deleting)
  if (existed && before.type != NodeType::Directory && before.read_only && disposition == kSupersede) {      // (the file that replaces it has the attributes asked for)
    filesystem::MetadataChange change;
    change.set_read_only = true;
    change.read_only = false;
    const Status cleared = files.set_metadata(virtual_path.view(), change);
    if (cleared != Status::Ok) [[unlikely]] return nt_status(cleared);
  }
  uint32_t slot = 0;
  bool created = false;
  const Status status = files.open(virtual_path.view(), f, &slot, &created);
  if (status == Status::OutOfMemory && files.free_slot(0) < 0) return kTooManyOpenedFiles;
  if (status != Status::Ok) return status_for(files, status, virtual_path.view());
  if (created) { notify_directory_changed(p, virtual_path.view(), kFileActionAdded, files.kind(slot) == DescriptorKind::Directory); note_times(p, virtual_path.view(), 7); }
  if (!created && f.truncate && existed) {
    note_times(p, virtual_path.view(), 4);
    notify_entry_modified(p, virtual_path.view(), (before.size != 0 ? ObjectManager::kChangeSize : 0) | ObjectManager::kChangeLastWrite);
  }
  if (created || (existed && f.truncate)) {      // the attributes asked for (a file is marked for backing up), which a file that is overwritten takes too
    const bool directory = files.kind(slot) == DescriptorKind::Directory;
    keep_attributes(virtual_path.view(), directory ? file_attributes & (kKeptAttributes | kAttributeReadOnly) : (file_attributes & kKeptAttributes) | kAttributeArchive);
    // ... and the extended attributes of NtCreateFile's EaBuffer (checked before), in place of any it had.
    uint32_t ea_offset = 0;
    const uint32_t ea_status = ea_change(virtual_path.view(), ea_list, true, &ea_offset);
    if (ea_status != kSuccess) [[unlikely]] {
      files.close(slot);
      return ea_status;
    }
  }
  if ((created || (existed && f.truncate)) && (file_attributes & kAttributeReadOnly) && files.kind(slot) != DescriptorKind::Directory) {      // (a file that is overwritten takes the attributes asked for too)
    filesystem::MetadataChange change;
    change.set_read_only = true;
    change.read_only = true;
    files.set_metadata(virtual_path.view(), change);
  }
  if (files.kind(slot) == DescriptorKind::File) {
    if (OpenObject* opened = files.object(slot)) opened->no_data_access = !(access & (kGenericRead | kGenericWrite | kGenericAll | kFileReadData | kFileWriteData | kFileAppendData | 0x20 | 0x20000000u));
  }
  if (files.kind(slot) == DescriptorKind::File) {
    OpenObject* opened = files.object(slot);
    opened->granted_access = access;
    opened->async_io = (options & 0x30) == 0;
    opened->mode = static_cast<uint32_t>(options) & kModeOptions;
    if (opened->no_data_access) opened->readable = false;      // (a handle for attributes only reads nothing)
    opened->writable = (access & (kGenericAll | kGenericWrite | kFileWriteData | kFileAppendData)) != 0;      // (an overwrite writes through the file system's own handle, not the program's)
  }
  if (files.kind(slot) == DescriptorKind::Directory) if (OpenObject* opened = files.object(slot)) {
    opened->granted_access = access;
    opened->async_io = (options & 0x30) == 0;      // (FILE_FLAG_OVERLAPPED: NtNotifyChangeDirectoryFile answers STATUS_PENDING)
    opened->mode = static_cast<uint32_t>(options) & kModeOptions;
  }
  if (sharing && wanted && (files.kind(slot) == DescriptorKind::File || files.kind(slot) == DescriptorKind::Directory)) sharing->share_acquire(virtual_path.view(), files.object(slot), wanted, share);
  if (options & kDeleteOnClose) files.object(slot)->delete_on_close = true;
  uint32_t object_flags = 0;
  uint8_t flag_bytes[4];
  if (p.read_user(object_attributes + 24, ByteView(flag_bytes, 4))) object_flags = flag_bytes[0] | (uint32_t{flag_bytes[1]} << 8) | (uint32_t{flag_bytes[2]} << 16) | (uint32_t{flag_bytes[3]} << 24);
  files.set_handle_flags(slot, (object_flags & 2) != 0, false);      // OBJ_INHERIT
  *handle = (uint64_t{slot} + 1) * 4;
  if (created) *information = kFileCreated;
  else if (disposition == kSupersede) *information = kFileSuperseded;
  else if (disposition == kOverwrite || disposition == kOverwriteIf) *information = kFileOverwritten;
  else *information = kFileOpened;
  return kSuccess;
}

// The 1.. 64-bit unit position a Read/WriteFile uses: -2 = the file pointer, -1 = the end (writes only), anything else is absolute.
uint32_t read_offset(Process& p, uint64_t pointer, uint64_t* value) {
  if (pointer == 0) { *value = kUseFilePointer; return kSuccess; }
  return p.read_user_u64(pointer, value) ? kSuccess : kAccessViolation;
}

uint32_t file_io_core(Process& p, const SyscallRequest& r, bool write, const IoCall& call) {
  uint64_t apc = 0, status_block = 0, buffer = 0, length = 0, offset_pointer = 0, key = 0;
  if (!argument(p, r, 2, &apc) || !argument(p, r, 8, &key) || !argument(p, r, 4, &status_block) || !argument(p, r, 5, &buffer) || !argument(p, r, 6, &length) || !argument(p, r, 7, &offset_pointer))
    return kAccessViolation;
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) return kInvalidHandle;
  ProcessFiles& files = p.files();
  const DescriptorKind kind = files.kind(slot);
  if (kind == DescriptorKind::Closed) return kInvalidHandle;
  (void)apc;
  length &= 0xFFFFFFFFu;
  if (length > kMaxIoBytes) length = kMaxIoBytes;
  if (kind == DescriptorKind::Pipe) return pipe_io(p, slot, write, status_block, buffer, length, key == 1 || call.wait, &call);      // (a Key of 1 is the library's: wait, as a handle opened for synchronous calls does)
  if (kind == DescriptorKind::Mailslot) return mailslot_io(p, slot, write, status_block, buffer, length);
  if (kind == DescriptorKind::Null) {      // the NUL device takes everything and has nothing to read
    if ((files.token(slot) & 1) == 0 && offset_pointer == 0) return kInvalidParameter;      // a file object for asynchronous I/O has no file position: the offset must be given
    const uint32_t status = write ? kSuccess : kEndOfFile;
    return store_io_status(p, status_block, status, write ? length : 0) ? status : kAccessViolation;
  }

  if (kind == DescriptorKind::ConsoleInput || kind == DescriptorKind::ConsoleOutput || kind == DescriptorKind::ConsoleError) {
    if (write) {
      if (kind == DescriptorKind::ConsoleInput) return kAccessDenied;
      bool faulted = false;
      const uint64_t done = copy_user_to_console(p, kind == DescriptorKind::ConsoleError ? 2 : 1, buffer, length, &faulted);
      if (faulted && done == 0) return kAccessViolation;
      return store_io_status(p, status_block, kSuccess, done) ? kSuccess : kAccessViolation;
    }
    if (kind != DescriptorKind::ConsoleInput) return kAccessDenied;
    bool faulted = false;
    const uint64_t got = copy_console_to_user(p, buffer, length, &faulted);
    if (faulted) return kAccessViolation;
    const uint32_t status = got == 0 && length != 0 ? kEndOfFile : kSuccess;
    return store_io_status(p, status_block, status, got) ? status : kAccessViolation;
  }
  if (kind == DescriptorKind::Directory) return kInvalidDeviceRequest;
  OpenObject& object = *files.object(slot);
  if (write ? !object.writable : !object.readable) return kAccessDenied;
  if (write && buffer == 0 && length != 0) [[unlikely]] return kInvalidUserBuffer;      // (the file system finds no buffer to take the data from)
  uint64_t requested = 0;
  uint32_t status = read_offset(p, offset_pointer, &requested);
  if (status != kSuccess) [[unlikely]] return status;
  if (int64_t(requested) < 0 && requested != kUseFilePointer && requested != kWriteToEnd) [[unlikely]] return kInvalidParameter;      // (a negative offset other than the two special ones)
  // A handle opened for overlapped calls has no file pointer: every call says where it reads or writes.
  if (object.async_io && (offset_pointer == 0 || requested == kUseFilePointer)) [[unlikely]] return kInvalidParameter;
  uint64_t at = requested == kUseFilePointer ? object.position : requested;
  // A handle that may append and may not write elsewhere (FILE_APPEND_DATA without FILE_WRITE_DATA: how a program opens a log that others write too) writes at the
  // end, wherever it was asked to.
  const bool appends = write && (object.granted_access & kFileAppendData) && !(object.granted_access & (kFileWriteData | kGenericWrite | kGenericAll));
  if (requested == kWriteToEnd || appends) {
    if (!write) return kInvalidParameter;
    at = files.size_of(object);
  }
  uint64_t done = 0;
  uint8_t chunk[kChunk];
  Status io = Status::Ok;
  const uint64_t size_before = write ? files.size_of(object) : 0;
  // A file with a data section (a mapping) is kept coherent with the section's copy of it (ObjectManager::file_written).
  ObjectManager* sections = system_objects();
  String host(files.allocator());
  const bool mapped = sections && sections->any_file_sections() && files.host_path_of(object.path.view(), &host);
  while (done < length && io == Status::Ok) {
    const uint64_t n = length - done < sizeof(chunk) ? length - done : sizeof(chunk);
    uint64_t moved = 0;
    if (write) {
      if (!p.read_user(buffer + done, ByteView(chunk, n))) { if (done == 0) return kAccessViolation; break; }
      io = files.write(object, at + done, ConstByteView(chunk, n), &moved);
      if (mapped && moved) sections->file_written(host.view(), at + done, ConstByteView(chunk, moved));
    } else {
      io = files.read(object, at + done, ByteView(chunk, n), &moved);
      if (mapped && moved) sections->file_read(host.view(), at + done, ByteView(chunk, moved));
      if (io == Status::Ok && moved && !p.write_user(buffer + done, ConstByteView(chunk, moved))) { if (done == 0) return kAccessViolation; break; }
    }
    done += moved;
    if (io == Status::Ok && moved < n) break;      // end of the file
  }
  if (io != Status::Ok && done == 0) return nt_status(io);
  if (write && done != 0) {
    note_times(p, object.path.view(), 4);
    notify_entry_modified(p, object.path.view(), (at + done > size_before ? ObjectManager::kChangeSize : 0) | ObjectManager::kChangeLastWrite);
  }
  if (!object.async_io) object.position = at + done;
  status = kSuccess;
  if (!write && done == 0 && length != 0) status = kEndOfFile;
  return store_io_status(p, status_block, status, done) ? status : kAccessViolation;
}

uint32_t file_io(Process& p, const SyscallRequest& r, bool write) {
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) return kInvalidHandle;
  if (p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  uint64_t key = 0, buffer = 0, length = 0;
  if (!argument(p, r, 8, &key) || !argument(p, r, 5, &buffer) || !argument(p, r, 6, &length)) [[unlikely]] return kAccessViolation;
  length &= 0xFFFFFFFFu;
  // A read probes the buffer it fills before anything else (the event is left as it is, the IO_STATUS_BLOCK is not written).
  if (!write && length != 0 && p.files().kind(slot) == DescriptorKind::File && !p.user_writable(buffer, length < kMaxIoBytes ? length : kMaxIoBytes)) [[unlikely]] return kAccessViolation;
  IoCall call;
  if (const uint32_t refused = io_call_begin(p, slot, r, &call)) return refused;
  uint32_t status = file_io_core(p, r, write, call);
  const OpenObject* opened = p.files().kind(slot) == DescriptorKind::File ? p.files().object(slot) : nullptr;
  // A handle opened for overlapped calls answers STATUS_PENDING, as the file system does (the call is done here: the file object stays signalled); the library's own
  // calls (Key 1, or an event of 1) wait instead.
  const bool asynchronous = opened && opened->async_io && !call.wait && key != 1;
  if (asynchronous && (status == kSuccess || status == kEndOfFile || (status >> 30) == 2)) {      // a handle opened for overlapped calls: the call is done here, but it answers as the file system would, pending
    uint64_t information = 0;
    if (call.status_block != 0) p.read_user_u64(call.status_block + 8, &information);
    io_call_completed(p, slot, call, status, information);
    return 0x103;
  }
  // (a read from a handle opened for synchronous calls does not queue its APC; a call that ran into the end of the file has still completed)
  return io_call_end(p, slot, call, status, write || !opened, status == kEndOfFile);
}

// --- queries


void write_times(ByteView out, uint64_t at, const DirectoryEntry& e) {
  const uint64_t modified = e.exact_modified ? e.exact_modified : file_time(e.modified);
  const uint64_t created = e.exact_created ? e.exact_created : e.created ? file_time(e.created) : modified;
  const uint64_t accessed = e.exact_accessed ? e.exact_accessed : e.accessed ? file_time(e.accessed) : modified;
  put(out, at, created, 8);            // CreationTime
  put(out, at + 8, accessed, 8);       // LastAccessTime
  put(out, at + 16, modified, 8);      // LastWriteTime
  put(out, at + 24, modified, 8);      // ChangeTime
}

uint64_t allocation_of(const DirectoryEntry& e) { return (e.size + 4095) & ~uint64_t{4095}; }

// FILE_BASIC_INFORMATION is 40 bytes.
bool write_basic(Process& p, uint64_t address, const DirectoryEntry& e) {
  uint8_t b[40] = {};
  ByteView v(b, sizeof(b));
  write_times(v, 0, e);
  put(v, 32, attributes_of(e), 4);
  return p.write_user(address, ConstByteView(b, sizeof(b)));
}

// UTF-8 to UTF-16LE without allocating; returns the number of bytes written (0 if `capacity` is too small or the text is malformed).
uint64_t to_utf16(StringView text, uint8_t* out, uint64_t capacity) {
  uint64_t i = 0, n = 0;
  auto emit = [&](uint32_t unit) {
    if (n + 2 > capacity) return false;
    out[n++] = static_cast<uint8_t>(unit);
    out[n++] = static_cast<uint8_t>(unit >> 8);
    return true;
  };
  while (i < text.size()) {
    const uint8_t b = static_cast<uint8_t>(text[i]);
    uint32_t cp, extra;
    if (b < 0x80) cp = b, extra = 0;
    else if ((b & 0xE0) == 0xC0) cp = b & 0x1F, extra = 1;
    else if ((b & 0xF0) == 0xE0) cp = b & 0x0F, extra = 2;
    else if ((b & 0xF8) == 0xF0) cp = b & 0x07, extra = 3;
    else return 0;
    if (i + extra >= text.size() && extra != 0) return 0;
    for (uint32_t k = 1; k <= extra; ++k) {
      const uint8_t c = static_cast<uint8_t>(text[i + k]);
      if ((c & 0xC0) != 0x80) return 0;
      cp = (cp << 6) | (c & 0x3F);
    }
    i += extra + 1;
    if (cp > 0x10FFFF) return 0;
    if (cp >= 0x10000) {
      const uint32_t v = cp - 0x10000;
      if (!emit(0xD800 + (v >> 10)) || !emit(0xDC00 + (v & 0x3FF))) return 0;
    } else if (!emit(cp)) {
      return 0;
    }
  }
  return n;
}

// Where the fields of a FILE_*_DIRECTORY_INFORMATION record are; 0 for a field the class does not have. Every class but FileNamesInformation starts with the
// FILE_DIRECTORY_INFORMATION fields (times, sizes, attributes, FileNameLength at 60).
struct DirectoryLayout {
  uint32_t info_class;
  uint16_t name_at;          // FileName
  uint16_t ea_size;          // EaSize
  uint16_t reparse_tag;      // ReparsePointTag
  uint16_t short_name;       // ShortNameLength (a CCHAR), with ShortName[12] two bytes after it
  uint16_t file_id;          // FileId (LARGE_INTEGER)
  uint16_t file_id_128;      // FileId (FILE_ID_128)
};
constexpr DirectoryLayout kDirectoryLayouts[] = {
  {kFileDirectoryInformation, 64, 0, 0, 0, 0, 0},
  {kFileFullDirectoryInformation, 68, 64, 0, 0, 0, 0},
  {kFileBothDirectoryInformation, 94, 64, 0, 68, 0, 0},
  {12 /* FileNamesInformation */, 12, 0, 0, 0, 0, 0},
  {kFileIdBothDirectoryInformation, 104, 64, 0, 68, 96, 0},
  {38 /* FileIdFullDirectoryInformation */, 80, 64, 0, 0, 72, 0},
  {50 /* FileIdGlobalTxDirectoryInformation: FileId, LockingTransactionId (no transaction: zero), TxInfoFlags 0 */, 92, 0, 0, 0, 64, 0},
  {60 /* FileIdExtdDirectoryInformation */, 88, 64, 68, 0, 0, 72},
  {63 /* FileIdExtdBothDirectoryInformation */, 114, 64, 68, 88, 0, 72},
  {78 /* FileId64ExtdDirectoryInformation */, 80, 64, 68, 0, 72, 0},
  {79 /* FileId64ExtdBothDirectoryInformation */, 106, 64, 68, 80, 72, 0},
  {80 /* FileIdAllExtdDirectoryInformation */, 96, 64, 68, 0, 72, 80},
  {81 /* FileIdAllExtdBothDirectoryInformation */, 122, 64, 68, 96, 72, 80},
};

const DirectoryLayout* directory_layout(uint32_t info_class) {
  for (const DirectoryLayout& layout : kDirectoryLayouts) if (layout.info_class == info_class) return &layout;
  return nullptr;
}

// One directory entry in `layout`, with NextEntryOffset left 0. Returns its size (unpadded), or 0 if the name cannot be written. FileIndex is 0 (NTFS's: an index has
// no meaning in a B-tree directory).
uint64_t build_directory_record(const DirectoryLayout& layout, const DirectoryEntry& e, uint64_t file_id, uint32_t ea_bytes, uint8_t* out, uint64_t capacity) {
  uint8_t name[2 * (filesystem::kMaxNameLength + 1)];
  const uint64_t name_bytes = to_utf16(e.name.view(), name, sizeof(name));
  if (name_bytes == 0 && !e.name.empty()) return 0;
  const uint64_t header = layout.name_at;
  if (header + name_bytes > capacity) return 0;
  ByteView v(out, header + name_bytes);
  v.fill(0);
  if (layout.info_class == 12) {      // FileNamesInformation { NextEntryOffset, FileIndex, FileNameLength, FileName }
    put(v, 8, name_bytes, 4);
  } else {
    write_times(v, 8, e);
    put(v, 40, e.size, 8);                             // EndOfFile
    put(v, 48, allocation_of(e), 8);                   // AllocationSize
    put(v, 56, attributes_of(e), 4);
    put(v, 60, name_bytes, 4);
    // A reparse point's tag is in ReparsePointTag where the class has one, and in place of EaSize where it has not (a reparse point has no extended attributes).
    const uint32_t tag = reparse_tag_of_entry(e);
    if (layout.reparse_tag) put(v, layout.reparse_tag, tag, 4);
    if (layout.ea_size) put(v, layout.ea_size, tag != 0 && !layout.reparse_tag ? tag : ea_bytes, 4);
    if (layout.file_id) put(v, layout.file_id, file_id, 8);
    if (layout.file_id_128) put(v, layout.file_id_128, file_id, 8);      // (the 64-bit reference, zero-extended, as NTFS gives it)
    if (layout.short_name) {
      char alias[16];
      const uint32_t alias_length = dos_short_name(e.name.view(), alias, sizeof(alias));
      put(v, layout.short_name, 2 * alias_length, 1);
      for (uint32_t i = 0; i < alias_length; ++i) put(v, layout.short_name + 2 + 2 * i, static_cast<uint8_t>(alias[i]), 2);
    }
  }
  if (!v.subview(header, name_bytes).copy_from(ConstByteView(name, name_bytes))) [[unlikely]] return 0;
  return header + name_bytes;
}

}  // namespace

uint32_t read_unicode_string_argument(Process& p, uint64_t address, String* out) { return read_unicode_string(p, address, out); }

bool argument(Process& p, const SyscallRequest& r, uint32_t index, uint64_t* out) {
  if (index < 4) { *out = r.args[index]; return true; }
  const uint64_t offset = 0x28 + uint64_t{index - 4} * 8;      // past the return address and the 32 bytes of home space
  if (r.user_stack > ~uint64_t{0} - offset - 7) return false;
  return p.read_user_u64(r.user_stack + offset, out);
}

uint32_t nt_create_file(Process& p, const SyscallRequest& r) {
  // NtCreateFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess,
  //              ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength)
  uint64_t status_block = 0, disposition = 0, options = 0, file_attributes = 0, share = 0;
  if (!argument(p, r, 3, &status_block) || !argument(p, r, 5, &file_attributes) || !argument(p, r, 6, &share) || !argument(p, r, 7, &disposition) || !argument(p, r, 8, &options)) return kAccessViolation;
  uint64_t ea_at = 0, ea_length = 0;
  if (!argument(p, r, 9, &ea_at) || !argument(p, r, 10, &ea_length)) return kAccessViolation;
  ByteBuffer ea_list(p.files().allocator());      // EaBuffer: the extended attributes a file that is made (or replaced) takes, checked before anything is done
  if (ea_at != 0 && uint32_t(ea_length) != 0) {
    if (uint32_t(ea_length) > 1u << 20) return kNoResources;
    if (!ea_list.put_zeros(uint32_t(ea_length))) [[unlikely]] return kNoResources;
    if (!p.read_user(ea_at, ea_list.writable_view())) return kAccessViolation;
    uint32_t ea_offset = 0;
    if (const uint32_t valid = ea_check_set_list(ea_list.view(), &ea_offset); valid != kSuccess) {
      store_io_status(p, status_block, valid, ea_offset);
      return valid;
    }
  }
  uint64_t information = 0, handle = 0;
  const uint32_t status = open_by_attributes(p, r.args[2], static_cast<uint32_t>(r.args[1]), static_cast<uint32_t>(disposition), static_cast<uint32_t>(options), &information, &handle, static_cast<uint32_t>(share) & 7, static_cast<uint32_t>(file_attributes),
                                             ea_list.view());
  if (status != kSuccess) {
    store_io_status(p, status_block, status, 0);
    return status;
  }
  if (!p.write_user_u64(r.args[0], handle) || !store_io_status(p, status_block, kSuccess, information)) {
    p.close_descriptor(handle / 4 - 1);
    return kAccessViolation;
  }
  return kSuccess;
}

uint32_t nt_open_file(Process& p, const SyscallRequest& r) {
  // NtOpenFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG ShareAccess, ULONG OpenOptions)
  uint64_t status_block = 0, options = 0, share = 0;
  if (!argument(p, r, 3, &status_block) || !argument(p, r, 4, &share) || !argument(p, r, 5, &options)) return kAccessViolation;
  uint64_t information = 0, handle = 0;
  const uint32_t status = open_by_attributes(p, r.args[2], static_cast<uint32_t>(r.args[1]), kOpen, static_cast<uint32_t>(options), &information, &handle, static_cast<uint32_t>(share) & 7);
  if (status != kSuccess) {
    store_io_status(p, status_block, status, 0);
    return status;
  }
  if (!p.write_user_u64(r.args[0], handle) || !store_io_status(p, status_block, kSuccess, information)) {
    p.close_descriptor(handle / 4 - 1);
    return kAccessViolation;
  }
  return kSuccess;
}

uint32_t nt_read_file(Process& p, const SyscallRequest& r) { return file_io(p, r, false); }
uint32_t nt_write_file(Process& p, const SyscallRequest& r) { return file_io(p, r, true); }

uint32_t nt_close(Process& p, const SyscallRequest& r) {
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) return kInvalidHandle;
  if (p.files().protected_from_close(slot)) return 0xC0000235u;      // STATUS_HANDLE_NOT_CLOSABLE
  if (!p.close_descriptor(slot)) return kInvalidHandle;
  return kSuccess;
}

uint32_t nt_query_information_file(Process& p, const SyscallRequest& r) {
  // NtQueryInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass)
  uint64_t info_class = 0;
  if (!argument(p, r, 4, &info_class)) return kAccessViolation;
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) {
    const bool pseudo = r.args[0] >= ~uint64_t{5};      // -1 the current process, -2 the current thread, -4..-6 the tokens: objects that are no file
    if (!pseudo && !is_window_station_handle(p, r.args[0])) return kInvalidHandle;
    const uint32_t c = static_cast<uint32_t>(info_class);
    return c - 1 < 0x4Bu ? 0xC0000024u : kInvalidInfoClass;      // a pseudo handle, a window station or desktop: no file (a class beyond FileMaximumInformation is refused first)
  }
  ProcessFiles& files = p.files();
  const DescriptorKind kind = files.kind(slot);
  if (kind == DescriptorKind::Closed) return kInvalidHandle;
  if (static_cast<uint32_t>(info_class) == 8 || static_cast<uint32_t>(info_class) == 41) {      // FileAccessInformation, FileIoCompletionNotificationInformation: only of a file
    switch (kind) {
      case DescriptorKind::Event: case DescriptorKind::Mutex: case DescriptorKind::Semaphore: case DescriptorKind::Process: case DescriptorKind::Thread: case DescriptorKind::Timer:
      case DescriptorKind::Section: case DescriptorKind::Job: case DescriptorKind::Key: case DescriptorKind::ChangeNotification: case DescriptorKind::DebugObject: case DescriptorKind::KeyedEvent:
      case DescriptorKind::IoCompletion: case DescriptorKind::Reserve: case DescriptorKind::ObjectDirectory: case DescriptorKind::SymbolicLink: case DescriptorKind::Port: case DescriptorKind::Token: case DescriptorKind::DxgSharedResource: case DescriptorKind::DxgSharedSync: return 0xC0000024u;
      default: break;
    }
  }
  if (static_cast<uint32_t>(info_class) == 41) {      // FileIoCompletionNotificationInformation
    uint32_t io_status = 0;
    uint64_t io_size = 0;
    if (io_query_file_information(p, slot, 41, r.args[2], uint32_t(r.args[3]), &io_status, &io_size)) return io_status != kSuccess ? io_status : (store_io_status(p, r.args[1], io_status, io_size) ? io_status : kAccessViolation);
  }
  if (kind == DescriptorKind::ConsoleInput && static_cast<uint32_t>(info_class) == 24) {      // FilePipeLocalInformation: what the console input could give at once
    bool at_end = false;
    const uint64_t available = p.host().console_input_available(&at_end);
    uint8_t b[40] = {};
    const uint32_t value = available > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(available);
    for (int i = 0; i < 4; ++i) b[20 + i] = uint8_t(value >> (8 * i));      // ReadDataAvailable
    b[24] = at_end ? 1 : 0;      // (OutboundQuota's first byte: the end of input is there; a read would not wait)
    if ((r.args[3] & 0xFFFFFFFFu) < sizeof b) return kInfoLengthMismatch;
    if (!p.write_user(r.args[2], ConstByteView(b, sizeof b))) return kAccessViolation;
    return store_io_status(p, r.args[1], kSuccess, sizeof b) ? kSuccess : kAccessViolation;
  }
  if ((kind == DescriptorKind::ConsoleInput || kind == DescriptorKind::ConsoleOutput || kind == DescriptorKind::ConsoleError) && static_cast<uint32_t>(info_class) == 5)
    return kInvalidDeviceRequest;      // FileStandardInformation: a console has no size
  if (kind == DescriptorKind::Pipe && static_cast<uint32_t>(info_class) == kFileNameInformation) {      // "\\name": where a pipe is
    String pipe_name(files.allocator()), windows_name(files.allocator());
    if ((r.args[3] & 0xFFFFFFFFu) < 8) return kInfoLengthMismatch;      // (a FILE_NAME_INFORMATION is the length and at least one character)
    if (!pipe_handle_name(p, slot, &pipe_name)) return kInvalidParameter;      // (not for the pipe device or its directory)
    if (pipe_name.empty()) {      // an anonymous pipe has a name too: "Win32Pipes.<process>.<number>"
      static const char digits[] = "0123456789abcdef";
      const uint32_t number = uint32_t(p.files().token(slot));
      if (!pipe_name.assign("Win32Pipes.00000000.")) return kInvalidParameter;
      for (int shift = 28; shift >= 0; shift -= 4) if (!pipe_name.push_back(digits[(number >> shift) & 15])) return kInvalidParameter;
    }
    if (!windows_name.push_back('\\') || !windows_name.append(pipe_name.view())) return kInvalidParameter;
    uint8_t name[2 * (kMaxPath + 1)];
    const uint64_t bytes = to_utf16(windows_name.view(), name, sizeof(name));
    const uint64_t length = r.args[3] & 0xFFFFFFFFu;
    if (length < 8) return kInfoLengthMismatch;      // (a FILE_NAME_INFORMATION is the length and at least one character)
    if (const uint32_t gone = pipe_client_state_status(p, slot)) return gone;
    uint8_t out[4];
    put(ByteView(out, 4), 0, bytes, 4);
    if (!p.write_user(r.args[2], ConstByteView(out, 4))) return kAccessViolation;
    const uint64_t room = length - 4 < bytes ? length - 4 : bytes;
    if (room && !p.write_user(r.args[2] + 4, ConstByteView(name, room))) return kAccessViolation;
    const uint32_t status = room < bytes ? kBufferOverflow : kSuccess;
    return store_io_status(p, r.args[1], status, 4 + room) ? status : kAccessViolation;
  }
  if (kind == DescriptorKind::Pipe) {
    const uint32_t pipe_class = static_cast<uint32_t>(info_class);      // (a ULONG: the upper half of the stack slot is not defined)
    if (pipe_class == 5 || pipe_class == 8 || pipe_class == 16 || pipe_class == 23 || pipe_class == 24) return pipe_query_information(p, slot, pipe_class, r.args[1], r.args[2], uint32_t(r.args[3]));
  }
  if (kind == DescriptorKind::Mailslot) {
    const uint32_t mailslot_class = static_cast<uint32_t>(info_class);
    if (mailslot_class == 26 || mailslot_class == 9 || mailslot_class == 16) return mailslot_query_information(p, slot, mailslot_class, r.args[1], r.args[2], uint32_t(r.args[3]));
  }
  DirectoryEntry e;
  OpenObject* object = files.object(slot);
  if (object) {
    const Status status = files.stat_object(*object, &e);
    if (status != Status::Ok) return nt_status(status);
  } else {
    e.type = NodeType::File;      // the console
  }
  const uint64_t status_block = r.args[1], address = r.args[2], length = r.args[3] & 0xFFFFFFFFu;      // (a ULONG: the upper half of the register is not defined)
  uint8_t b[64] = {};
  ByteView v(b, sizeof(b));
  uint64_t size = 0;
  switch (static_cast<uint32_t>(info_class)) {
    case kFileBasicInformation: write_times(v, 0, e); put(v, 32, attributes_of(e), 4); size = 40; break;
    case kFileStandardInformation:
      put(v, 0, allocation_of(e), 8);
      put(v, 8, e.size, 8);
      put(v, 16, e.link_count ? e.link_count : 1, 4);               // NumberOfLinks
      v[20] = object && object->delete_pending ? 1 : 0;             // DeletePending
      v[21] = e.type == NodeType::Directory ? 1 : 0;                // Directory
      size = 24;
      break;
    case kFilePositionInformation: put(v, 0, object ? object->position : 0, 8); size = 8; break;
    case 8: put(v, 0, object ? object->granted_access : 0, 4); size = 4; break;      // FileAccessInformation: the access the handle was opened with
    case 41: put(v, 0, 0, 4); size = 4; break;      // FileIoCompletionNotificationInformation: no flags set
    case 6: put(v, 0, object ? entry_file_id(e, object->path.view()) : 0, 8); size = 8; break;      // FileInternalInformation: the index of the file
    case kFileNetworkOpenInformation:
      write_times(v, 0, e);
      put(v, 32, allocation_of(e), 8);
      put(v, 40, e.size, 8);
      put(v, 48, attributes_of(e), 4);
      size = 56;
      break;
    case 7: put(v, 0, object ? ea_size(object->path.view()) : 0, 4); size = 4; break;      // FileEaInformation { EaSize }
    case 16: put(v, 0, object ? object->mode : (kind == DescriptorKind::Null || kind == DescriptorKind::MountManager) ? static_cast<uint32_t>(files.token(slot)) & kModeOptions : 0, 4); size = 4; break;      // FileModeInformation: the FILE_* options of the open that describe its calls
    case 17: put(v, 0, 0, 4); size = 4; break;      // FileAlignmentInformation: FILE_BYTE_ALIGNMENT (a buffer may be anywhere)
    case kFileNameInformation:
    case 18: {      // FileAllInformation: Basic, Standard, Internal, Ea, Access, Position, Mode, Alignment, then the name as FileNameInformation has it
      // The path on the volume, "\dir\file" (the root is "\").
      if (!object) return kInvalidParameter;
      const bool all = static_cast<uint32_t>(info_class) == 18;      // (a ULONG: the upper half is not defined)
      const uint64_t header = all ? 100 : 4;
      if (length < header + 4) return kInfoLengthMismatch;      // (the structure, with its first two characters of the name)
      uint8_t name[2 * (kMaxPath + 1)];
      String windows_name(files.allocator()), spelled(files.allocator());
      if (!files.canonical_path(object->path.view(), &spelled)) spelled.assign(object->path.view());
      for (char c : spelled.view()) if (!windows_name.push_back(c == '/' ? '\\' : c)) return kNoMemory;
      const uint64_t bytes = to_utf16(windows_name.view(), name, sizeof(name));
      uint8_t out[100] = {};
      ByteView ov(out, header);
      if (all) {
        write_times(ov, 0, e);
        put(ov, 32, attributes_of(e), 4);
        put(ov, 40, allocation_of(e), 8);
        put(ov, 48, e.size, 8);
        put(ov, 56, e.link_count ? e.link_count : 1, 4);
        ov[60] = object->delete_pending ? 1 : 0;
        ov[61] = e.type == NodeType::Directory ? 1 : 0;
        put(ov, 64, entry_file_id(e, object->path.view()), 8);      // InternalInformation
        put(ov, 72, ea_size(object->path.view()), 4);              // EaInformation
        put(ov, 76, object->granted_access, 4);                     // AccessInformation
        put(ov, 80, object->position, 8);                           // PositionInformation
        put(ov, 88, object->mode, 4);                               // ModeInformation
        put(ov, 92, 0, 4);                                          // AlignmentInformation
      }
      put(ov, header - 4, bytes, 4);                                // FileNameLength
      if (!p.write_user(address, ConstByteView(out, header))) return kAccessViolation;
      const uint64_t room = length - header < bytes ? length - header : bytes;
      if (room && !p.write_user(address + header, ConstByteView(name, room))) return kAccessViolation;
      const uint32_t status = room < bytes ? kBufferOverflow : kSuccess;
      return store_io_status(p, status_block, status, header + room) ? status : kAccessViolation;
    }
    case 35:      // FileAttributeTagInformation { FileAttributes, ReparseTag }
      put(v, 0, attributes_of(e), 4);
      put(v, 4, reparse_tag_of_entry(e), 4);
      size = 8;
      break;
    default: return kInvalidInfoClass;
  }
  if (length < size) return kInfoLengthMismatch;
  if (!p.write_user(address, ConstByteView(b, size))) return kAccessViolation;
  return store_io_status(p, status_block, kSuccess, size) ? kSuccess : kAccessViolation;
}

// The directories a new name goes through, with their mount points and symbolic links followed (the new name itself is the one made or replaced).
uint32_t follow_new_name(Process& p, String* target, uint64_t resolved_prefix) {
  String device(p.files().allocator());
  bool trailing = false;
  if (resolved_prefix > target->size()) resolved_prefix = target->size();
  const uint32_t followed = reparse_follow(p, target, resolved_prefix, false, &trailing, &device);
  return followed != kSuccess ? followed : device.empty() ? kSuccess : kObjectPathNotFound;
}

// The new name a FILE_RENAME_INFORMATION or FILE_LINK_INFORMATION gives { BOOLEAN ReplaceIfExists (ULONG Flags for the Ex classes); HANDLE RootDirectory;
// ULONG FileNameLength; WCHAR FileName[] }, as a virtual path: relative to RootDirectory when there is one.
uint32_t new_name_of(Process& p, uint64_t address, uint64_t length, bool* replace, String* target) {
  ProcessFiles& files = p.files();
  if (length < 20) return kInfoLengthMismatch;
  uint8_t header[20];
  if (!p.read_user(address, ByteView(header, 20))) return kAccessViolation;
  uint64_t root = 0;
  for (uint32_t i = 0; i < 8; ++i) root |= uint64_t{header[8 + i]} << (8 * i);
  const uint64_t name_bytes = header[16] | (uint64_t{header[17]} << 8) | (uint64_t{header[18]} << 16) | (uint64_t{header[19]} << 24);
  if (name_bytes % 2 != 0 || name_bytes > 2 * kMaxPath || name_bytes > length - 20) return kInvalidParameter;
  uint8_t units[2 * kMaxPath];
  if (name_bytes && !p.read_user(address + 20, ByteView(units, name_bytes))) return kAccessViolation;
  String name(files.allocator());
  if (!util::append_utf8_from_utf16le(&name, ConstByteView(units, name_bytes))) return kNoMemory;
  *replace = (header[0] & 1) != 0;      // (ReplaceIfExists, or FILE_RENAME_REPLACE_IF_EXISTS / FILE_LINK_REPLACE_IF_EXISTS)
  if (root != 0) {
    uint64_t root_slot = 0;
    if (!handle_slot(root, &root_slot) || files.kind(root_slot) == DescriptorKind::Closed) return kInvalidHandle;
    if (files.kind(root_slot) != DescriptorKind::Directory || !files.object(root_slot)) return kObjectPathNotFound;
    if (files.resolve_nt_from(files.object(root_slot)->path.view(), name.view(), target) != PathResult::Ok) return kObjectNameInvalid;
    return follow_new_name(p, target, files.object(root_slot)->path.size());
  }
  if (files.resolve(name.view(), target) != PathResult::Ok) return kObjectNameInvalid;
  return follow_new_name(p, target, 0);
}

bool same_ignoring_case(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) {
    const char x = a[i] >= 'A' && a[i] <= 'Z' ? char(a[i] + 32) : a[i], y = b[i] >= 'A' && b[i] <= 'Z' ? char(b[i] + 32) : b[i];
    if (x != y) return false;
  }
  return true;
}

// Moves the file open as `object` to `target`; the other opens of it follow it to its new name.
uint32_t move_open_file(Process& p, ProcessFiles& files, uint64_t slot, OpenObject* object, StringView target) {
  String old_path(files.allocator());
  if (!old_path.assign(object->path.view())) [[unlikely]] return kNoMemory;
  const uint32_t status = nt_status(files.rename(object->path.view(), target));
  if (status != kSuccess) return status;
  notify_directory_renamed(p, old_path.view(), target, files.kind(slot) == DescriptorKind::Directory);
  if (ObjectManager* sharing = system_objects()) {
    const void* others[8];
    const uint32_t count = sharing->share_owners(old_path.view(), others, 8);
    for (uint32_t i = 0; i < count && i < 8; ++i) {
      OpenObject* other = const_cast<OpenObject*>(static_cast<const OpenObject*>(others[i]));
      other->path.assign(target);
      sharing->share_retarget(other, target);
    }
    sharing->share_retarget(object, target);
  }
  object->path.assign(target);
  return kSuccess;
}

uint32_t nt_set_information_file(Process& p, const SyscallRequest& r) {
  // NtSetInformationFile(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass)
  uint64_t info_class = 0;
  if (!argument(p, r, 4, &info_class)) return kAccessViolation;
  uint64_t slot = 0;
  if (r.args[0] == ~uint64_t{0}) return 0xC0000024u;      // STATUS_OBJECT_TYPE_MISMATCH: -1 is the current process
  if (!handle_slot(r.args[0], &slot)) return kInvalidHandle;
  ProcessFiles& files = p.files();
  if (files.kind(slot) != DescriptorKind::Closed && (static_cast<uint32_t>(info_class) == 30 || static_cast<uint32_t>(info_class) == 41)) {      // FileCompletionInformation, FileIoCompletionNotificationInformation
    uint32_t io_status = 0;
    if (io_set_file_information(p, slot, uint32_t(info_class), r.args[2], uint32_t(r.args[3]), &io_status)) return io_status != kSuccess ? io_status : (store_io_status(p, r.args[1], io_status, 0) ? io_status : kAccessViolation);
  }
  if (files.kind(slot) == DescriptorKind::Pipe) {
    if (static_cast<uint32_t>(info_class) != 23) return kInvalidInfoClass;
    const uint32_t pipe_status = pipe_set_information(p, slot, 23, r.args[2], uint32_t(r.args[3]));
    return store_io_status(p, r.args[1], pipe_status, 0) ? pipe_status : kAccessViolation;
  }
  if (files.kind(slot) == DescriptorKind::Mailslot) {
    if (static_cast<uint32_t>(info_class) != 27) return kInvalidInfoClass;
    const uint32_t mailslot_status = mailslot_set_information(p, slot, 27, r.args[2], uint32_t(r.args[3]));
    return store_io_status(p, r.args[1], mailslot_status, 0) ? mailslot_status : kAccessViolation;
  }
  OpenObject* object = files.object(slot);
  if (!object) return files.kind(slot) == DescriptorKind::Closed ? kInvalidHandle : kInvalidParameter;
  const uint64_t status_block = r.args[1], address = r.args[2], length = r.args[3] & 0xFFFFFFFFu;
  uint32_t status = kSuccess;
  uint64_t value = 0;
  switch (static_cast<uint32_t>(info_class)) {
    case kFilePositionInformation:
      if (length < 8) return kInfoLengthMismatch;
      if (!p.read_user_u64(address, &value)) return kAccessViolation;
      if (int64_t(value) < 0) return kInvalidParameter;
      object->position = value;
      break;
    case kFileEndOfFileInformation:
      if (length < 8) return kInfoLengthMismatch;
      if (!p.read_user_u64(address, &value)) return kAccessViolation;
      if (int64_t(value) < 0) return kInvalidParameter;
      if (value < files.size_of(*object) && file_is_mapped(files, object->path.view())) return kUserMappedFile;      // (a mapped file cannot be made shorter)
      status = nt_status(files.resize(*object, value));
      if (status == kSuccess) {
        note_times(p, object->path.view(), 4);
        notify_entry_modified(p, object->path.view(), ObjectManager::kChangeSize | ObjectManager::kChangeLastWrite);
      }
      break;
    case kFileAllocationInformation: break;      // nothing to change: sizes are exact
    case 43: {      // FileIoPriorityHintInformation { IO_PRIORITY_HINT }: the hint is taken and has no effect
      if (length < 4) return kInfoLengthMismatch;
      uint8_t hint[4];
      if (!p.read_user(address, ByteView(hint, 4))) return kAccessViolation;
      if ((hint[0] | (hint[1] << 8) | (hint[2] << 16) | (uint32_t(hint[3]) << 24)) > 2) return kInvalidParameter;      // (VeryLow, Low, Normal; "Max" is no hint)
      break;
    }
    case kFileBasicInformation: {      // the times (0 or -1: leave as they are) and the read-only attribute (0: leave); the file system says if it keeps none of that
      if (length < 40) return kInfoLengthMismatch;
      if (!(object->granted_access & (0x100 /* FILE_WRITE_ATTRIBUTES */ | kGenericWrite | kGenericAll))) return kAccessDenied;
      uint8_t raw[40];
      if (!p.read_user(address, ByteView(raw, 40))) return kAccessViolation;
      auto le64 = [&](uint32_t at) { uint64_t v = 0; for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{raw[at + i]} << (8 * i); return v; };
      auto unix_seconds = [&](uint64_t nt, uint64_t* out) {
        if (nt == 0 || nt == ~uint64_t{0}) return false;
        if (nt / 10000000ull < kUnixToNtSeconds) { *out = 0; return true; }
        *out = nt / 10000000ull - kUnixToNtSeconds;
        return true;
      };
      filesystem::MetadataChange change;
      change.set_created = unix_seconds(le64(0), &change.created);
      change.set_modified = unix_seconds(le64(16), &change.modified);
      const uint32_t attributes = raw[32] | (uint32_t{raw[33]} << 8) | (uint32_t{raw[34]} << 16) | (uint32_t{raw[35]} << 24);
      const bool directory = files.kind(slot) == DescriptorKind::Directory;
      if (attributes != 0 && !directory) {      // (a file's read-only flag is the file system's; the rest, and a directory's, are kept here: see kKeptAttributes)
        DirectoryEntry current;
        const bool read_only = (attributes & kAttributeReadOnly) != 0;
        if (files.stat_object(*object, &current) != Status::Ok || current.read_only != read_only) {
          change.set_read_only = true;
          change.read_only = read_only;
        }
      }
      if (change.set_created || change.set_modified || change.set_read_only) {
        Status changed = files.set_metadata(object->path.view(), change);
        if (changed == Status::Unsupported && !change.set_read_only) changed = Status::Ok;      // (times a file system does not keep are kept here, below)
        status = nt_status(changed);
      }
      if (status == kSuccess && attributes != 0) keep_attributes(object->path.view(), attributes & (kKeptAttributes | (directory ? kAttributeReadOnly : 0)));
      if (status == kSuccess) {      // the exact times are kept here (the file systems keep seconds)
        ObjectManager::FileTimes exact;
        uint32_t which = 0;
        auto exact_time = [&](uint32_t at, uint32_t bit, uint64_t* field) {
          const uint64_t nt = le64(at);
          if (nt == 0 || nt == ~uint64_t{0}) return;
          *field = nt;
          which |= bit;
        };
        exact_time(0, 1, &exact.created);
        exact_time(8, 2, &exact.accessed);
        exact_time(16, 4, &exact.written);
        if (which != 0) if (ObjectManager* objects = system_objects()) objects->file_times_set(object->path.view(), which, exact);
        const uint32_t touched = (attributes != 0 ? ObjectManager::kChangeAttributes : 0) | ((which & 1) ? ObjectManager::kChangeCreation : 0) | ((which & 2) ? ObjectManager::kChangeLastAccess : 0) |
                                 ((which & 4) ? ObjectManager::kChangeLastWrite : 0);
        if (touched != 0) notify_entry_modified(p, object->path.view(), touched);
      }
      break;
    }
    case kFileDispositionInformation: {      // FILE_DISPOSITION_INFORMATION { BOOLEAN DeleteFile }: marks the file (every open of it) for deletion once its last open ends, or unmarks it
      uint8_t flag = 0;
      if (length < 1) return kInfoLengthMismatch;
      if (!p.read_user(address, ByteView(&flag, 1))) return kAccessViolation;
      if (!(object->granted_access & (kDeleteAccess | kGenericAll))) return kAccessDenied;
      if (flag != 0) {
        DirectoryEntry e;
        const Status looked = files.stat_object(*object, &e);
        if (looked != Status::Ok) return nt_status(looked);
        if (e.type == NodeType::Directory && !object->is_link) {      // (a symbolic link opened itself goes without what it leads to)
          bool empty = false;
          const Status listed = files.directory_is_empty(object->path.view(), &empty);
          if (listed != Status::Ok) return nt_status(listed);
          if (!empty) return kDirectoryNotEmpty;
        } else if (e.read_only) {
          return kCannotDelete;
        }
        if (file_is_mapped(files, object->path.view())) return kCannotDelete;      // (a file with a section - a mapping handle or a view - stays)
      }
      ProcessFiles::set_delete_pending(object->path.view(), object, flag != 0);
      break;
    }
    case kFileRenameInformation: {
      if (!(object->granted_access & (kDeleteAccess | kGenericAll))) return kAccessDenied;      // (a rename takes the right to delete)
      bool replace = false;
      String target(files.allocator());
      if (const uint32_t named = new_name_of(p, address, length, &replace, &target); named != kSuccess) return named;
      const bool directory = files.kind(slot) == DescriptorKind::Directory;
      if (directory_part(target.view()) != directory_part(object->path.view())) if (const uint32_t allowed = check_add_below(p, target.view(), directory); allowed != kSuccess) [[unlikely]] return allowed;
      if (file_is_mapped(files, object->path.view()) == 1) return kSharingViolation;      // (a file with a data view stays where it is; a program image can be renamed)
      if (target.view() == object->path.view()) break;      // (the name it has: nothing to do)
      // A folder with something open below it stays where it is (the names of those opens would go stale).
      if (directory) if (ObjectManager* sharing = system_objects()) if (sharing->share_any_below(object->path.view())) return kAccessDenied;
      DirectoryEntry existing;
      if (!same_ignoring_case(object->path.view(), target.view()) && files.stat(target.view(), &existing) == Status::Ok) {
        if (!replace) return kObjectNameCollision;
        if (existing.type == NodeType::Directory) return kAccessDenied;      // (a directory is never replaced)
        const Status removed = files.remove(target.view());
        status = removed == Status::Busy ? kAccessDenied : nt_status(removed);      // (a file somebody has open stays)
      }
      if (status == kSuccess) status = move_open_file(p, files, slot, object, target.view());
      break;
    }
    case kFileLinkInformation: {      // CreateHardLink(new name = the name in the buffer, existing = the handle this call is on)
      bool replace = false;
      String target(files.allocator());
      if (const uint32_t named = new_name_of(p, address, length, &replace, &target); named != kSuccess) return named;
      if (files.kind(slot) == DescriptorKind::Directory) return kFileIsADirectory;      // (a folder has one name)
      if (const uint32_t allowed = check_add_below(p, target.view(), false); allowed != kSuccess) [[unlikely]] return allowed;
      DirectoryEntry existing;
      if (files.stat(target.view(), &existing) == Status::Ok) {
        if (!replace) return kObjectNameCollision;
        if (existing.type == NodeType::Directory) return kAccessDenied;      // (a directory is never replaced)
        if (same_ignoring_case(object->path.view(), target.view())) {      // the file's own name: only its spelling can change
          if (target.view() != object->path.view()) status = move_open_file(p, files, slot, object, target.view());
          break;
        }
        const Status removed = files.remove(target.view());
        status = removed == Status::Busy ? kAccessDenied : nt_status(removed);      // (a file somebody has open stays)
      }
      if (status == kSuccess) {
        status = nt_status(files.create_hard_link(object->path.view(), target.view()));
        if (status == kSuccess) notify_directory_changed(p, target.view(), kFileActionAdded, false);
      }
      break;
    }
    default: return kInvalidInfoClass;
  }
  if ((status >> 30) == 3) return status;      // (an error leaves the IO_STATUS_BLOCK as it was)
  return store_io_status(p, status_block, status, status == kSuccess ? length : 0) ? status : kAccessViolation;
}

uint32_t nt_query_directory_file(Process& p, const SyscallRequest& r) {
  // NtQueryDirectoryFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, FileInformation, Length, FileInformationClass, ReturnSingleEntry,
  //                      FileName, RestartScan)
  uint64_t status_block = 0, buffer = 0, length = 0, info_class = 0, single = 0, pattern_pointer = 0, restart = 0;
  if (!argument(p, r, 4, &status_block) || !argument(p, r, 5, &buffer) || !argument(p, r, 6, &length) || !argument(p, r, 7, &info_class) ||
      !argument(p, r, 8, &single) || !argument(p, r, 9, &pattern_pointer) || !argument(p, r, 10, &restart)) [[unlikely]]
    return kAccessViolation;
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) [[unlikely]] return kInvalidHandle;
  ProcessFiles& files = p.files();
  const DescriptorKind kind = files.kind(slot);
  if (kind == DescriptorKind::Closed) [[unlikely]] return kInvalidHandle;
  length &= 0xFFFFFFFFu;
  info_class &= 0xFFFFFFFFu;
  const DirectoryLayout* layout = directory_layout(static_cast<uint32_t>(info_class));
  if (!layout) {
    // The classes NTFS answers for its $Extend files only: the buffer is checked against their size, and then a directory refuses them.
    const uint32_t fixed = info_class == 29 ? 72 /* FILE_OBJECTID_INFORMATION */ : info_class == 32 ? 56 /* FILE_QUOTA_INFORMATION */ : info_class == 33 ? 16 /* FILE_REPARSE_POINT_INFORMATION */ : 0;
    if (fixed == 0) [[unlikely]] return kInvalidInfoClass;
    if (length < fixed) [[unlikely]] return kInfoLengthMismatch;
    return kInvalidInfoClass;
  }
  if (length < ((uint64_t{layout->name_at} + 2 + 7) & ~uint64_t{7})) [[unlikely]] return kInfoLengthMismatch;      // (room for the header and one character, rounded up)
  if (kind == DescriptorKind::File) [[unlikely]] return kInvalidParameter;      // (the file system refuses the request on a file)
  if (kind != DescriptorKind::Directory) [[unlikely]] return kTypeMismatch;
  OpenObject& object = *files.object(slot);
  // The expression: the first call on the file object sets it (none, or an empty one, is "*"); a call that restarts the scan with a new one replaces it; any
  // other call keeps the one it has.
  String mask(files.allocator());
  if (pattern_pointer != 0) {
    const uint32_t named = read_unicode_string(p, pattern_pointer, &mask);
    if (named != kSuccess) [[unlikely]] return named;
  }
  const bool first = !object.listed;
  if (restart & 0xFF) files.rewind(object);
  if (first) object.pattern.assign(mask.view());
  else if ((restart & 0xFF) && !mask.view().empty()) object.pattern.assign(mask.view());
  object.listed = true;
  const StringView pattern = object.pattern.view();
  uint64_t used = 0, last_header = 0, end = 0;      // (end: where the last record ends, unpadded: what IoStatus.Information says)
  bool any = false;
  uint8_t record[2 * (filesystem::kMaxNameLength + 1) + 128];
  for (;;) {
    DirectoryEntry entry;
    Status status = files.next_entry(object, &entry);
    if (status == Status::EndOfDirectory) break;
    if (status != Status::Ok) [[unlikely]] {
      if (any) break;
      return nt_status(status);
    }
    if (!pattern.empty() && !nt_expression_matches(pattern, entry.name.view())) continue;
    String entry_path(files.allocator());
    if (entry.name.view() == StringView(".")) entry_path.assign(object.path.view());
    else if (entry.name.view() == StringView("..")) entry_path.assign(virtual_directory_of(object.path.view()));
    else if (entry_path.assign(object.path.view()) && (object.path.view() == StringView("/") || entry_path.push_back('/'))) entry_path.append(entry.name.view());
    const uint64_t size = build_directory_record(*layout, entry, entry_file_id(entry, entry_path.view()), ea_size(entry_path.view()), record, sizeof(record));
    if (size == 0) [[unlikely]] continue;      // (a name that cannot be written in UTF-16 is not listed)
    const uint64_t padded = (size + 7) & ~uint64_t{7};
    if (size > length - used) {
      object.pending = entry;      // it did not fit: the next call starts with it
      object.has_pending = true;
      if (!any) {      // not even the first: as much of it as there is room for (its FileNameLength says how long the name is), STATUS_BUFFER_OVERFLOW
        if (!p.write_user(buffer, ConstByteView(record, length))) [[unlikely]] return kAccessViolation;
        store_io_status(p, status_block, kBufferOverflow, length);
        return kBufferOverflow;
      }
      break;
    }
    if (any) {
      uint8_t next[4];
      put(ByteView(next, 4), 0, used - last_header, 4);
      if (!p.write_user(buffer + last_header, ConstByteView(next, 4))) [[unlikely]] return kAccessViolation;      // NextEntryOffset of the one before
    }
    if (!p.write_user(buffer + used, ConstByteView(record, size))) [[unlikely]] return kAccessViolation;
    last_header = used;
    end = used + size;
    used += padded > length - used ? size : padded;
    any = true;
    if (single & 0xFF) break;
  }
  if (!any) {
    if (first) return kNoSuchFile;      // (the first scan of the handle found nothing: STATUS_NO_SUCH_FILE, and the IO_STATUS_BLOCK is not written)
    store_io_status(p, status_block, kNoMoreFiles, 0);
    return kNoMoreFiles;
  }
  return store_io_status(p, status_block, kSuccess, end) ? kSuccess : kAccessViolation;
}

uint32_t nt_query_attributes_file(Process& p, const SyscallRequest& r) {
  // NtQueryAttributesFile(POBJECT_ATTRIBUTES, PFILE_BASIC_INFORMATION)
  ProcessFiles& files = p.files();
  if (!files.attached()) return kObjectPathNotFound;
  String virtual_path(files.allocator());
  const uint32_t named = object_path(p, r.args[0], &virtual_path);
  if (named != kSuccess) [[unlikely]] return named;
  if (ProcessFiles::delete_pending(virtual_path.view())) return kDeletePending;      // (a name that goes when its last handle closes answers no more questions)
  DirectoryEntry e;
  if (files.stat_link(virtual_path.view(), &e) == Status::Ok) return write_basic(p, r.args[1], e) ? kSuccess : kAccessViolation;      // (a link answers for itself)
  const Status status = files.stat(virtual_path.view(), &e);
  if (status != Status::Ok) return status_for(files, status, virtual_path.view());
  return write_basic(p, r.args[1], e) ? kSuccess : kAccessViolation;
}

uint32_t nt_create_symbolic_link(Process& p, const SyscallRequest& r) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return kObjectPathNotFound;
  String link_virtual(files.allocator());
  const uint32_t named = object_path(p, r.args[0], &link_virtual);
  if (named != kSuccess) [[unlikely]] return named;
  if (link_virtual.view() == StringView("/")) return kAccessDenied;
  String raw_target(files.allocator());
  const uint32_t read = read_unicode_string(p, r.args[1], &raw_target);
  if (read != kSuccess) [[unlikely]] return read;
  if (raw_target.view().empty()) return kInvalidParameter;
  String target_virtual(files.allocator());
  // A relative target is the app's own idea of "next to the link", so it is resolved against the link's directory, not the process's current directory.
  if (files.resolve_from(virtual_directory_of(link_virtual.view()), raw_target.view(), &target_virtual) != PathResult::Ok) return kObjectNameInvalid;
  const bool target_is_directory = (r.args[2] & 0xFF) != 0;
  const Status status = files.create_symbolic_link(link_virtual.view(), target_virtual.view(), target_is_directory);
  if (status == Status::Ok) {
    notify_directory_changed(p, link_virtual.view(), kFileActionAdded, target_is_directory);
    if (ObjectManager* objects = system_objects()) objects->link_note(link_virtual.view(), raw_target.view());      // (the text of the target as the program wrote it)
  }
  return status_for(files, status, link_virtual.view());
}

uint32_t nt_delete_file(Process& p, const SyscallRequest& r) {
  ProcessFiles& files = p.files();
  if (!files.attached()) return kObjectPathNotFound;
  String virtual_path(files.allocator());
  const uint32_t named = object_path(p, r.args[0], &virtual_path, nullptr, Follow::All);      // (an open for delete-on-close: a link at the end leads to what goes)
  if (named != kSuccess) [[unlikely]] return named;
  if (virtual_path.view() == StringView("/")) return kAccessDenied;
  if (const uint32_t allowed = check_open(p, virtual_path.view(), kDeleteAccess); allowed != kSuccess) return allowed;
  if (ObjectManager* sharing = system_objects()) {
    if (!sharing->share_allows(virtual_path.view(), ObjectManager::kShareDelete)) return kSharingViolation;
    if (file_is_mapped(files, virtual_path.view())) return kCannotDelete;
    // Files that are open (and share deletion) go away when the last of them is closed.
    if (sharing->share_owners(virtual_path.view(), nullptr, 0) != 0) {
      ProcessFiles::set_delete_pending(virtual_path.view(), nullptr, true);
      return kSuccess;
    }
  }
  DirectoryEntry removed_entry;
  const bool was_directory = files.stat(virtual_path.view(), &removed_entry) == Status::Ok && removed_entry.type == NodeType::Directory;
  const Status status = files.remove(virtual_path.view());
  if (status == Status::Ok) notify_directory_changed(p, virtual_path.view(), kFileActionRemoved, was_directory);
  // (NtDeleteFile is an open for delete-on-close and a close: a folder that is not empty survives the close, and the call has succeeded)
  if (status == Status::NotEmpty && was_directory) return kSuccess;
  return status_for(files, status, virtual_path.view());
}

uint32_t nt_create_change_notification(Process& p, const SyscallRequest& r) {
  // NtCreateChangeNotification(POBJECT_ATTRIBUTES DirectoryAttributes, ULONG WatchTree, ULONG NotifyFilter, PHANDLE Result)
  ProcessFiles& files = p.files();
  if (!files.attached()) return kObjectPathNotFound;
  String virtual_path(files.allocator());
  const uint32_t named = object_path(p, r.args[0], &virtual_path, nullptr, Follow::All);
  if (named != kSuccess) [[unlikely]] return named;
  DirectoryEntry e;
  const Status status = files.stat(virtual_path.view(), &e);
  if (status != Status::Ok) return status_for(files, status, virtual_path.view());
  if (e.type != NodeType::Directory) return kNotADirectory;
  if (r.args[3] == 0) return kAccessViolation;
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  const ObjectManager::Created c = objects->create_change_notification(virtual_path.view(), (r.args[1] & 0xFF) != 0, static_cast<uint32_t>(r.args[2]));
  if (c.id == 0) return c.status;
  const int64_t slot = files.open_token(DescriptorKind::ChangeNotification, c.id);
  if (slot < 0) { objects->release(c.id); return kNoResources; }
  files.set_handle_flags(static_cast<uint64_t>(slot), false, false);
  if (!p.write_user_u64(r.args[3], (static_cast<uint64_t>(slot) + 1) * 4)) { p.close_descriptor(static_cast<uint64_t>(slot)); return kAccessViolation; }
  return kSuccess;
}

uint32_t nt_notify_change_directory_file(Process& p, const SyscallRequest& r) {
  // NtNotifyChangeDirectoryFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length,
  // ULONG CompletionFilter, BOOLEAN WatchTree). What changed since the handle's previous call is answered at once; otherwise a handle opened for overlapped use
  // answers STATUS_PENDING and the call completes with the next change (its IO_STATUS_BLOCK and buffer written, its event or the file object set, its APC queued, its
  // port told), and a synchronous one waits for it. The watch is made by the first call, with its filter and subtree flag, as NT keeps its notify structure.
  uint64_t status_block = 0, buffer = 0, length = 0, filter = 0, watch_tree = 0;
  if (!argument(p, r, 4, &status_block) || !argument(p, r, 5, &buffer) || !argument(p, r, 6, &length) || !argument(p, r, 7, &filter) ||
      !argument(p, r, 8, &watch_tree)) [[unlikely]]
    return kAccessViolation;
  if (status_block == 0) [[unlikely]] return kAccessViolation;      // (probed before anything else)
  length &= 0xFFFFFFFFu;
  filter &= 0xFFFFFFFFu;
  if (filter == 0 || (filter & ~uint64_t{0xFFF})) [[unlikely]] return kInvalidParameter;      // (FILE_NOTIFY_VALID_MASK)
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) [[unlikely]] return kInvalidHandle;
  ProcessFiles& files = p.files();
  const DescriptorKind kind = files.kind(slot);
  if (kind == DescriptorKind::Closed) [[unlikely]] return kInvalidHandle;
  if (kind == DescriptorKind::File) [[unlikely]] return kInvalidParameter;      // (a file is not a directory: the file system refuses the request)
  if (kind != DescriptorKind::Directory) [[unlikely]] return kTypeMismatch;
  if (files.denied_access(slot) & 1u) [[unlikely]] return kAccessDenied;      // (FILE_LIST_DIRECTORY)
  OpenObject* object = files.object(slot);
  if (!object) [[unlikely]] return kInvalidHandle;
  if (length != 0 && (buffer == 0 || !p.user_writable(buffer, length))) [[unlikely]] return kAccessViolation;
  ObjectManager* objects = system_objects();
  if (!objects) [[unlikely]] return kNotImplemented;
  IoCall call;
  if (const uint32_t begun = io_call_begin(p, slot, r, &call); begun != kSuccess) [[unlikely]] return begun;
  if (object->change_watch == 0) {      // made on this handle's first call, and kept (not re-made) for the rest of its life
    const ObjectManager::Created c = objects->create_directory_watch(object->path.view(), (watch_tree & 0xFF) != 0, uint32_t(filter));
    if (c.id == 0) [[unlikely]] return c.status;
    object->change_watch = c.id;
    objects->watch_set_want_data(c.id, length != 0);      // (a first call without a buffer makes a watch that only ever tells that something changed: STATUS_NOTIFY_ENUM_DIR, as NT's does)
  }
  const uint32_t watch = object->change_watch;
  ByteView data;
  uint64_t information = 0;
  uint32_t status = ObjectManager::kStatusPending;
  objects->sync().lock();
  objects->watch_file_reset_locked(watch);      // (a call is under way on the file object)
  status = objects->watch_take_notify_locked(watch, uint32_t(length), &data, &information);
  if (status == ObjectManager::kStatusPending && object->async_io && !call.wait) {
    io::IoRequest request = io_new_request(p, slot, call, buffer, uint32_t(length));
    request.signal_source = !(object->io_flags & 2);      // (FILE_SKIP_SET_EVENT_ON_HANDLE)
    const bool queued = objects->watch_pend_locked(watch, request);
    objects->sync().unlock();
    if (!queued) [[unlikely]] return kNoResources;
    return ObjectManager::kStatusPending;
  }
  objects->sync().unlock();
  if (status == ObjectManager::kStatusPending) {      // a synchronous handle: the call waits for the change (holding the watch, which a close of the handle ends)
    objects->add_ref(watch);
    status = wait_until(p, ~uint64_t{0}, [&]() -> uint64_t {
      const uint32_t taken = objects->watch_take_notify_locked(watch, uint32_t(length), &data, &information);
      return taken == ObjectManager::kStatusPending ? kWaitPending : taken;
    });
    objects->release(watch);
  }
  if (!data.empty()) {
    const bool copied = p.write_user(buffer, ConstByteView(data));
    objects->release_bytes(data);
    if (!copied) [[unlikely]] return kAccessViolation;
  }
  if ((status >> 30) == 3) return io_call_end(p, slot, call, status);      // (an error completes nothing)
  if (!store_io_status(p, status_block, status, information)) [[unlikely]] return kAccessViolation;
  return io_call_end(p, slot, call, status);
}

uint32_t nt_flush_buffers_file(Process& p, const SyscallRequest& r) {
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) return kInvalidHandle;
  ProcessFiles& files = p.files();
  if (files.kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (files.kind(slot) == DescriptorKind::Pipe) {
    const uint32_t pipe_status = pipe_flush(p, slot);
    return store_io_status(p, r.args[1], pipe_status, 0) ? pipe_status : kAccessViolation;
  }
  OpenObject* object = files.object(slot);
  // A file's buffers are flushed through a handle that may change it (FILE_WRITE_DATA or FILE_APPEND_DATA).
  if (object && files.kind(slot) == DescriptorKind::File && !(object->granted_access & (kFileWriteData | kFileAppendData | kGenericWrite | kGenericAll))) return kAccessDenied;
  const uint32_t status = object ? nt_status(files.flush(*object)) : kSuccess;
  return store_io_status(p, r.args[1], status, 0) ? status : kAccessViolation;
}

// NtQueryVolumeInformationFile(FileHandle, IoStatusBlock, FsInformation, Length, FsInformationClass): only FileFsDeviceInformation, which is how GetFileType tells a
// console (FILE_DEVICE_CONSOLE) from a file (FILE_DEVICE_DISK).
uint32_t nt_query_volume_information_file(Process& p, const SyscallRequest& r) {
  uint64_t info_class = 0;
  if (!argument(p, r, 4, &info_class)) return kAccessViolation;
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot)) return kInvalidHandle;
  const DescriptorKind kind = p.files().kind(slot);
  if (kind == DescriptorKind::Closed) return kInvalidHandle;
  switch (kind) {      // an event, a section, a thread ... is not a file
    case DescriptorKind::Event: case DescriptorKind::Mutex: case DescriptorKind::Semaphore: case DescriptorKind::Process: case DescriptorKind::Thread: case DescriptorKind::Timer:
    case DescriptorKind::Section: case DescriptorKind::Job: case DescriptorKind::Key: case DescriptorKind::ChangeNotification: case DescriptorKind::DebugObject: case DescriptorKind::KeyedEvent: case DescriptorKind::IoCompletion: case DescriptorKind::Reserve: case DescriptorKind::ObjectDirectory: case DescriptorKind::SymbolicLink: case DescriptorKind::Port: case DescriptorKind::DxgSharedResource: case DescriptorKind::DxgSharedSync: return 0xC0000024u;      // STATUS_OBJECT_TYPE_MISMATCH
    default: break;
  }
  const uint32_t volume_class = static_cast<uint32_t>(info_class);      // (a ULONG: the upper half of the argument is not defined)
  if (volume_class == 1 || volume_class == 3 || volume_class == 5 || volume_class == 7) {      // volume, size, attribute and full size information: what the file system underneath says
    if (!p.files().attached() || !p.files().file_system()) return kInvalidDeviceRequest;
    String host(p.files().allocator());      // (the volume the handle's node is on)
    const OpenObject* opened = p.files().object(slot);
    const filesystem::FileSystemInfo fs = opened && p.files().host_path_of(opened->path.view(), &host) ? p.files().file_system()->info_at(host.view()) : p.files().file_system()->info();
    constexpr uint64_t kUnit = 4096, kSector = 512;
    const uint64_t total_units = fs.total_bytes ? fs.total_bytes / kUnit : (4ull << 30) / kUnit;      // (a file system without a limit is told to have 4 GiB)
    const uint64_t free_units = fs.total_bytes ? fs.free_bytes / kUnit : total_units - 1;      // (and one unit of it is in use: the root folder)
    uint8_t out[160] = {};
    ByteView v(out, sizeof(out));
    uint64_t size = 0;
    auto utf16 = [&](StringView text, uint64_t at) { uint64_t n = 0; for (char c : text) { out[at + 2 * n] = uint8_t(c); ++n; } return n * 2; };
    if (volume_class == 1) {      // FILE_FS_VOLUME_INFORMATION { VolumeCreationTime, VolumeSerialNumber, VolumeLabelLength, SupportsObjects, VolumeLabel[] }
      const uint64_t bytes = utf16(fs.label.view(), 18);
      // VolumeCreationTime: the volumes are mounted (the RAM one made) when the system starts, so that is the time they came to be for this system.
      const uint64_t boot_ns = p.host().realtime_ns() - p.host().monotonic_ns();
      put(v, 0, boot_ns / 100 + kUnixToNtSeconds * 10000000ull, 8);
      put(v, 8, 0x544F5343u, 4);
      put(v, 12, bytes, 4);
      v[16] = fs.node_attributes ? 1 : 0;      // SupportsObjects: the volume keeps object identifiers
      size = 18 + bytes;
    } else if (volume_class == 3) {      // FILE_FS_SIZE_INFORMATION
      put(v, 0, total_units, 8); put(v, 8, free_units, 8); put(v, 16, kUnit / kSector, 4); put(v, 20, kSector, 4);
      size = 24;
    } else if (volume_class == 5) {      // FILE_FS_ATTRIBUTE_INFORMATION { FileSystemAttributes, MaximumComponentNameLength, FileSystemNameLength, FileSystemName[] }
      const uint64_t bytes = utf16(fs.type_name.view(), 12);
      // case-sensitive search, case preserving names, open by file ID, (read-only volume), (reparse points and object identifiers where the volume keeps them)
      put(v, 0, 0x3 | 0x4 | 0x01000000 | (fs.read_only ? 0x80000 : 0) | (fs.node_attributes ? 0x80 | 0x10000 : 0), 4);
      put(v, 4, 255, 4);
      put(v, 8, bytes, 4);
      size = 12 + bytes;
    } else {                  // FILE_FS_FULL_SIZE_INFORMATION
      put(v, 0, total_units, 8); put(v, 8, free_units, 8); put(v, 16, free_units, 8); put(v, 24, kUnit / kSector, 4); put(v, 28, kSector, 4);
      size = 32;
    }
    if ((r.args[3] & 0xFFFFFFFFu) < size) return kInfoLengthMismatch;
    if (!p.write_user(r.args[2], ConstByteView(out, size))) return kAccessViolation;
    return store_io_status(p, r.args[1], kSuccess, size) ? kSuccess : kAccessViolation;
  }
  if (volume_class != 4) return kInvalidInfoClass;      // FileFsDeviceInformation
  if ((r.args[3] & 0xFFFFFFFFu) < 8) return kInfoLengthMismatch;
  const bool console = kind == DescriptorKind::ConsoleInput || kind == DescriptorKind::ConsoleOutput || kind == DescriptorKind::ConsoleError;
  uint8_t b[8] = {};
  put(ByteView(b, 8), 0, console ? 0x50 : (kind == DescriptorKind::Pipe ? 0x11 : kind == DescriptorKind::Null ? 0x15 : kind == DescriptorKind::Mailslot ? 0x0c : 7), 4);      // DeviceType: FILE_DEVICE_CONSOLE / FILE_DEVICE_NAMED_PIPE / FILE_DEVICE_DISK
  if (console) put(ByteView(b, 8), 4, 0x20000, 4);      // Characteristics: FILE_DEVICE_ALLOW_APPCONTAINER_TRAVERSAL
  if (!p.write_user(r.args[2], ConstByteView(b, 8))) return kAccessViolation;
  return store_io_status(p, r.args[1], kSuccess, 8) ? kSuccess : kAccessViolation;
}

// NtDeviceIoControlFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, IoControlCode, InputBuffer, InputBufferLength, OutputBuffer, OutputBufferLength).
// The mount manager knows the one volume: its drive letter and its volume name, both pointing at the device of the volume.
uint32_t file_fs_control(Process& p, uint64_t slot, uint64_t status_block, uint32_t code, uint64_t input, uint64_t input_length, uint64_t output, uint64_t output_length) {
  constexpr uint32_t kGetReparsePoint = 0x900A8, kBufferTooSmall = 0xC0000023u, kSymlinkTag = 0xA000000Cu;
  ProcessFiles& files = p.files();
  OpenObject* object = files.object(slot);
  if (!object) [[unlikely]] return kInvalidDeviceRequest;
  if (code != kGetReparsePoint || !object->is_link) {      // the reparse points and object identifiers kept as attributes of the node
    bool handled = false;
    const uint32_t status = reparse_fs_control(p, slot, status_block, code, input, input_length, output, output_length, &handled);
    return handled ? status : kInvalidDeviceRequest;
  }
  if (output == 0 || output_length == 0) [[unlikely]] return kInvalidUserBuffer;
  // The text of the target as it was written, or the place it points to written out as a path of drive C.
  DirectoryEntry entry;
  String host_target(files.allocator()), raw(files.allocator());
  if (files.stat_link(object->path.view(), &entry, &host_target) != Status::Ok) return kObjectNameNotFound;
  char text[520];
  const uint32_t text_size = system_objects() ? system_objects()->link_text(object->path.view(), text, sizeof(text)) : 0;
  if (text_size != 0) {
    raw.assign(StringView(text, text_size));
  } else {
    String inside(files.allocator());
    if (!files.virtual_path_of_host(host_target.view(), &inside) || !raw.assign(StringView("C:"))) return kInvalidParameter;
    for (char c : inside.view()) if (!raw.push_back(c == '/' ? '\\' : c)) return kNoMemory;
    if (inside.view() == StringView("/")) raw.push_back('\\');
  }
  const bool rooted = !raw.empty() && (raw.view()[0] == '\\' || raw.view()[0] == '/');
  const bool drive = raw.size() >= 2 && raw.view()[1] == ':';
  const bool relative = !rooted && !drive;
  String substitute(files.allocator());
  if (relative) {
    substitute.assign(raw.view());
  } else {
    String resolved(files.allocator());
    if (files.resolve(raw.view(), &resolved) != PathResult::Ok || !substitute.assign(StringView("\\??\\C:"))) return kObjectNameInvalid;
    if (resolved.view() == StringView("/")) substitute.push_back('\\');
    else for (char c : resolved.view()) if (!substitute.push_back(c == '/' ? '\\' : c)) return kNoMemory;
    if (resolved.view() != StringView("/") && (raw.view()[raw.size() - 1] == '\\' || raw.view()[raw.size() - 1] == '/')) substitute.push_back('\\');
  }
  uint8_t substitute_units[2 * 1100], print_units[2 * 600];
  const uint64_t substitute_bytes = to_utf16(substitute.view(), substitute_units, sizeof(substitute_units)), print_bytes = to_utf16(raw.view(), print_units, sizeof(print_units));
  if ((substitute_bytes == 0 && !substitute.empty()) || (print_bytes == 0 && !raw.empty())) return kInvalidParameter;
  const uint64_t data_length = 12 + substitute_bytes + print_bytes, total = 8 + data_length;
  if (output_length < kReparseGetMinimum) return kBufferTooSmall;      // (not even a REPARSE_GUID_DATA_BUFFER; a longer buffer takes what fits)
  uint8_t image[8 + 12 + 2 * 1100 + 2 * 600];
  ByteView v(image, total);
  v.fill(0);
  put(v, 0, kSymlinkTag, 4);
  put(v, 4, data_length, 2);
  put(v, 8, 0, 2); put(v, 10, substitute_bytes, 2);      // SubstituteNameOffset, SubstituteNameLength
  put(v, 12, substitute_bytes, 2); put(v, 14, print_bytes, 2);      // PrintNameOffset, PrintNameLength
  put(v, 16, relative ? 1 : 0, 4);      // SYMLINK_FLAG_RELATIVE
  for (uint64_t i = 0; i < substitute_bytes; ++i) v[20 + i] = substitute_units[i];
  for (uint64_t i = 0; i < print_bytes; ++i) v[20 + substitute_bytes + i] = print_units[i];
  const uint64_t written = output_length < total ? output_length : total;
  if (!p.write_user(output, ConstByteView(image, written))) return kAccessViolation;
  const uint32_t status = written < total ? kBufferOverflow : kSuccess;
  return store_io_status(p, status_block, status, written) ? status : kAccessViolation;
}

uint32_t nt_device_io_control_file(Process& p, const SyscallRequest& r) {
  uint64_t status_block = 0, code = 0, input = 0, input_length = 0, output = 0, output_length = 0;
  if (!argument(p, r, 4, &status_block) || !argument(p, r, 5, &code) || !argument(p, r, 6, &input) || !argument(p, r, 7, &input_length) || !argument(p, r, 8, &output) ||
      !argument(p, r, 9, &output_length))
    return kAccessViolation;
  uint64_t slot = 0;
  if (!handle_slot(r.args[0], &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (p.files().kind(slot) != DescriptorKind::MountManager) return kInvalidDeviceRequest;
  input_length &= 0xFFFFFFFFu;
  output_length &= 0xFFFFFFFFu;
  constexpr uint32_t kQueryPoints = 0x6D0008u;      // IOCTL_MOUNTMGR_QUERY_POINTS
  if (static_cast<uint32_t>(code) != kQueryPoints) return kInvalidDeviceRequest;
  // MOUNTMGR_MOUNT_POINT is six ULONGs; MOUNTMGR_MOUNT_POINTS is { Size, NumberOfMountPoints, MountPoints[] }.
  constexpr uint64_t kPoint = 24, kHeader = 8;
  if (input_length < kPoint || output_length < kHeader + kPoint) return kInvalidParameter;
  static const char* const kLinks[] = {"\\DosDevices\\C:", "\\??\\Volume{544f5343-0000-4000-8000-000000000001}"};
  static const char kDevice[] = "\\Device\\HarddiskVolume1";
  static const uint8_t kUnique[] = {'T', 'C', 'O', 'S', 'V', 'O', 'L', '1'};
  auto length_of = [](const char* s) { uint64_t n = 0; while (s[n]) ++n; return n; };
  constexpr uint64_t kCount = 2;
  uint8_t image[512] = {};
  ByteView v(image, sizeof(image));
  uint64_t at = kHeader + kCount * kPoint;
  const uint64_t device_bytes = 2 * length_of(kDevice);
  for (uint64_t i = 0; i < kCount; ++i) {
    const uint64_t link_bytes = 2 * length_of(kLinks[i]), entry = kHeader + i * kPoint;
    if (at + link_bytes + sizeof(kUnique) + device_bytes > sizeof(image)) return kNoMemory;
    put(v, entry + 0, at, 4); put(v, entry + 4, link_bytes, 4);
    for (uint64_t k = 0; k < link_bytes / 2; ++k) image[at + 2 * k] = uint8_t(kLinks[i][k]);
    at += link_bytes;
    put(v, entry + 8, at, 4); put(v, entry + 12, sizeof(kUnique), 4);
    for (uint64_t k = 0; k < sizeof(kUnique); ++k) image[at + k] = kUnique[k];
    at += sizeof(kUnique);
    put(v, entry + 16, at, 4); put(v, entry + 20, device_bytes, 4);
    for (uint64_t k = 0; k < device_bytes / 2; ++k) image[at + 2 * k] = uint8_t(kDevice[k]);
    at += device_bytes;
  }
  put(v, 0, at, 4);
  put(v, 4, kCount, 4);
  if (output_length < at) {      // only the header: the size that is needed and how many there are
    if (!p.write_user(output, ConstByteView(image, kHeader))) return kAccessViolation;
    return store_io_status(p, status_block, kBufferOverflow, kHeader) ? kBufferOverflow : kAccessViolation;
  }
  if (!p.write_user(output, ConstByteView(image, at))) return kAccessViolation;
  return store_io_status(p, status_block, kSuccess, at) ? kSuccess : kAccessViolation;
}

bool put_io_status(Process& p, uint64_t address, uint32_t status, uint64_t information) {
  if (address == 0) return true;
  if (p.arch() == UserArch::X86_32) return p.write_user_u32(address, status) && p.write_user_u32(address + 4, static_cast<uint32_t>(information));
  return p.write_user_u64(address, status) && p.write_user_u64(address + 8, information);
}

}  // namespace process::windowsabi
