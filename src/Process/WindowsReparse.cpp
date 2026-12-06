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
#include "Process/WindowsReparse.hpp"
#include "Process/Objects.hpp"
#include "Process/ReparseData.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsTokens.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Utf16.hpp"

namespace process::windowsabi {

namespace {

using filesystem::DirectoryEntry;
using filesystem::NodeAttribute;
using filesystem::NodeType;
using filesystem::Status;

constexpr uint32_t kSuccess = 0, kBufferOverflow = 0x80000005u, kAccessViolation = 0xC0000005u, kInvalidParameter = 0xC000000Du, kInvalidDeviceRequest = 0xC0000010u,
                   kNoMemory = 0xC0000017u, kBufferTooSmall = 0xC0000023u, kAccessDenied = 0xC0000022u, kObjectNameInvalid = 0xC0000033u,
                   kObjectNameNotFound = 0xC0000034u, kObjectNameCollision = 0xC0000035u, kObjectPathNotFound = 0xC000003Au, kPrivilegeNotHeld = 0xC0000061u,
                   kMediaWriteProtected = 0xC00000A2u, kNoResources = 0xC000009Au, kFileIsADirectory = 0xC00000BAu, kInvalidUserBuffer = 0xC00000E8u,
                   kDirectoryNotEmpty = 0xC0000101u, kNotADirectory = 0xC0000103u, kIoDeviceError = 0xC0000185u, kDuplicateObjectId = 0xC000022Au,
                   kObjectIdNotFound = 0xC00002F0u;

constexpr uint32_t kSetReparsePoint = 0x900A4u, kGetReparsePoint = 0x900A8u, kDeleteReparsePoint = 0x900ACu, kSetObjectId = 0x90098u, kGetObjectId = 0x9009Cu,
                   kDeleteObjectId = 0x900A0u, kSetObjectIdExtended = 0x900BCu, kCreateOrGetObjectId = 0x900C0u;

// The access that changes a node's reparse point or object identifier: FILE_WRITE_DATA or FILE_WRITE_ATTRIBUTES, or a generic right that includes them.
constexpr uint32_t kWriteAccess = 0x2u | 0x100u | 0x40000000u | 0x10000000u;
constexpr uint32_t kSeCreateSymbolicLinkPrivilege = 35, kSeRestorePrivilege = 18;
// The I/O manager gives up on an open that reparses more often than this (IO_MAX_REPARSE... the 64th reparse fails).
constexpr uint32_t kMaxReparseHops = 63;
// FILE_OBJECTID_BUFFER { ObjectId[16]; BirthVolumeId[16]; BirthObjectId[16]; DomainId[16] } and its ExtendedInfo (everything after ObjectId).
constexpr uint64_t kObjectIdBytes = 16, kObjectIdBuffer = 64, kObjectIdExtended = 48;
// The volume's GUID, as the mount manager names it (\??\Volume{544f5343-0000-4000-8000-000000000001}), in the byte order of a GUID in memory.
constexpr uint8_t kVolumeGuid[16] = {0x43, 0x53, 0x4F, 0x54, 0x00, 0x00, 0x00, 0x40, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
constexpr char kVolumeName[] = "\\??\\Volume{544f5343-0000-4000-8000-000000000001}";

uint32_t status_of(Status status) {
  switch (status) {
    case Status::Ok: return kSuccess;
    case Status::NotFound: return kObjectNameNotFound;
    case Status::Unsupported: return kInvalidDeviceRequest;      // (FAT answers the reparse and object ID codes so)
    case Status::ReadOnly: return kMediaWriteProtected;
    case Status::OutOfMemory: return kNoMemory;
    case Status::InvalidArgument: return kStatusIoReparseDataInvalid;
    case Status::NotADirectory: return kObjectPathNotFound;
    default: return kIoDeviceError;
  }
}

StringView directory_of(StringView path) {
  const uint64_t cut = path.rfind('/');
  return cut == StringView::npos || cut == 0 ? StringView("/") : path.first(cut);
}

bool ascii_prefix_ignoring_case(StringView text, StringView prefix) {
  if (text.size() < prefix.size()) return false;
  return text.first(prefix.size()).equals_ignore_case(prefix);
}

// The node attribute of a virtual path (its last name not followed).
Status node_attribute(ProcessFiles& files, StringView virtual_path, NodeAttribute which, ByteBuffer* out) {
  String host(files.allocator());
  if (!files.file_system() || !files.host_path_of(virtual_path, &host)) [[unlikely]] return Status::NotFound;
  return files.file_system()->get_node_attribute(host.view(), which, out);
}

Status set_node_attribute(ProcessFiles& files, StringView virtual_path, NodeAttribute which, ConstByteView data) {
  String host(files.allocator());
  if (!files.file_system() || !files.host_path_of(virtual_path, &host)) [[unlikely]] return Status::NotFound;
  return files.file_system()->set_node_attribute(host.view(), which, data);
}

void notify_attributes_changed(StringView virtual_path) {
  if (ObjectManager* objects = system_objects()) objects->notify_entry_changed(virtual_path, 3 /* FILE_ACTION_MODIFIED */, ObjectManager::kChangeAttributes);
}

// Where an absolute target leads ("\??\C:\dir\", "\??\Volume{...}\dir", "\Device\NamedPipe\"): a virtual path in *out, or the name of a device in *device.
uint32_t absolute_target(ProcessFiles& files, StringView text, String* out, bool* trailing, String* device) {
  *trailing = false;
  if (!text.starts_with('\\')) [[unlikely]] return kObjectNameInvalid;      // ("C:\dir", ".\dir": not an NT name)
  if (text.size() < 2 || text[1] == '\\') [[unlikely]] return kObjectNameInvalid;      // ("\\?\C:\dir": an empty name first)
  if (!text.starts_with(StringView("\\??\\"))) {      // a name in the object namespace outside the drives: the caller opens the device, if it is one it knows
    return device->assign(text) ? kSuccess : kNoMemory;
  }
  const StringView after = text.without_prefix(4);
  StringView names;
  if (ascii_prefix_ignoring_case(text, StringView(kVolumeName))) {      // the volume by its GUID: its root
    const StringView rest = text.without_prefix(sizeof(kVolumeName) - 1);
    if (!rest.empty() && rest[0] != '\\') [[unlikely]] return kObjectNameNotFound;
    names = rest.without_prefix(1);
    if (const uint32_t checked = reparse_check_absolute_names(names); checked != kSuccess) [[unlikely]] return checked;
    String rebuilt(files.allocator());
    if (!rebuilt.assign(StringView("\\??\\C:\\")) || !rebuilt.append(names)) [[unlikely]] return kNoMemory;
    *trailing = names.ends_with('\\');
    return files.resolve_nt(rebuilt.view(), out) == PathResult::Ok ? kSuccess : kObjectNameInvalid;
  }
  if (after.size() < 2 || after[1] != ':') [[unlikely]] return kObjectPathNotFound;      // (\??\UNC\..., a name of \?? that is no drive: nothing here)
  if (after.size() > 2 && after[2] != '\\') [[unlikely]] return kObjectNameInvalid;
  names = after.without_prefix(3);
  if (const uint32_t checked = reparse_check_absolute_names(names); checked != kSuccess) [[unlikely]] return checked;
  *trailing = names.ends_with('\\');
  switch (files.resolve_nt(text, out)) {
    case PathResult::Ok: return kSuccess;
    case PathResult::UnknownDrive: return kObjectPathNotFound;
    default: return kObjectNameInvalid;
  }
}

// The access of the handle allows changing the node (FILE_WRITE_DATA or FILE_WRITE_ATTRIBUTES).
bool may_change(const OpenObject& object) { return (object.granted_access & kWriteAccess) != 0; }

// Reads the program's input buffer (at most `limit` bytes are taken; a longer one is the caller's to refuse).
uint32_t read_input(Process& p, uint64_t input, uint64_t length, ByteBuffer* out) {
  if (!out->put_zeros(length)) [[unlikely]] return kNoMemory;
  if (length != 0 && (input == 0 || !p.read_user(input, out->writable_view()))) [[unlikely]] return kAccessViolation;
  return kSuccess;
}

uint32_t get_reparse_point(Process& p, ProcessFiles& files, const OpenObject& object, uint64_t status_block, uint64_t output, uint64_t output_length) {
  if (output == 0 || output_length == 0) [[unlikely]] return kInvalidUserBuffer;
  ByteBuffer data(files.allocator());
  const Status got = node_attribute(files, object.path.view(), NodeAttribute::ReparsePoint, &data);
  if (got != Status::Ok) [[unlikely]] return status_of(got);
  if ((data.size() == 0)) return kStatusNotAReparsePoint;
  const uint64_t total = data.size();
  if (output_length >= total) {
    if (!p.write_user(output, data.view())) [[unlikely]] return kAccessViolation;
    return put_io_status(p, status_block, kSuccess, total) ? kSuccess : kAccessViolation;
  }
  if (output_length < kReparseGetMinimum) return kBufferTooSmall;      // (not even a REPARSE_GUID_DATA_BUFFER: nothing is written)
  if (!p.write_user(output, data.view().first(output_length))) [[unlikely]] return kAccessViolation;
  return put_io_status(p, status_block, kBufferOverflow, output_length) ? kBufferOverflow : kAccessViolation;
}

uint32_t set_reparse_point(Process& p, ProcessFiles& files, const OpenObject& object, uint64_t status_block, uint64_t input, uint64_t input_length) {
  if (input_length > kMaxReparseDataSize) [[unlikely]] return kStatusIoReparseDataInvalid;
  ByteBuffer buffer(files.allocator());
  if (const uint32_t read = read_input(p, input, input_length, &buffer); read != kSuccess) [[unlikely]] return read;
  if (const uint32_t checked = reparse_check_set(buffer.view()); checked != kSuccess) [[unlikely]] return checked;
  if (!may_change(object)) [[unlikely]] return kAccessDenied;
  const uint32_t tag = reparse_tag_of(buffer.view());
  if (tag == kReparseTagSymlink && !caller_privilege_enabled(p, kSeCreateSymbolicLinkPrivilege)) [[unlikely]] return kPrivilegeNotHeld;
  DirectoryEntry entry;
  if (const Status looked = files.stat_object(object, &entry); looked != Status::Ok) [[unlikely]] return status_of(looked);
  ByteBuffer existing(files.allocator());
  if (const Status got = node_attribute(files, object.path.view(), NodeAttribute::ReparsePoint, &existing); got != Status::Ok) [[unlikely]] return status_of(got);
  if (!(existing.size() == 0)) {      // only the same tag (and for somebody else's tag, the same GUID) replaces a reparse point
    if (reparse_tag_of(existing.view()) != tag) [[unlikely]] return kStatusIoReparseTagMismatch;
    if (!reparse_tag_microsoft(tag) && !reparse_same_guid(existing.view(), buffer.view())) [[unlikely]] return kStatusReparseAttributeConflict;
  }
  const bool directory = entry.type == NodeType::Directory;
  if (tag == kReparseTagMountPoint && !directory) [[unlikely]] return kNotADirectory;
  if (directory && !reparse_tag_directory(tag)) {      // a directory that has entries can only take a tag that lets it keep them
    bool empty = false;
    const Status listed = files.directory_is_empty(object.path.view(), &empty);
    if (listed != Status::Ok) [[unlikely]] return status_of(listed);
    if (!empty) [[unlikely]] return kDirectoryNotEmpty;
  }
  if (tag == kReparseTagSymlink && !directory && entry.size != 0) [[unlikely]] return kStatusIoReparseDataInvalid;      // (NTFS: a symbolic link has no data of its own)
  if (const Status stored = set_node_attribute(files, object.path.view(), NodeAttribute::ReparsePoint, buffer.view()); stored != Status::Ok) [[unlikely]] return status_of(stored);
  notify_attributes_changed(object.path.view());
  return put_io_status(p, status_block, kSuccess, 0) ? kSuccess : kAccessViolation;
}

uint32_t delete_reparse_point(Process& p, ProcessFiles& files, const OpenObject& object, uint64_t status_block, uint64_t input, uint64_t input_length) {
  if (input_length > kMaxReparseDataSize) [[unlikely]] return kStatusIoReparseDataInvalid;
  ByteBuffer buffer(files.allocator());
  if (const uint32_t read = read_input(p, input, input_length, &buffer); read != kSuccess) [[unlikely]] return read;
  uint32_t tag = 0;
  if (const uint32_t checked = reparse_check_delete(buffer.view(), &tag); checked != kSuccess) [[unlikely]] return checked;
  if (!may_change(object)) [[unlikely]] return kAccessDenied;
  ByteBuffer existing(files.allocator());
  if (const Status got = node_attribute(files, object.path.view(), NodeAttribute::ReparsePoint, &existing); got != Status::Ok) [[unlikely]] return status_of(got);
  if ((existing.size() == 0)) return kStatusNotAReparsePoint;
  if (reparse_tag_of(existing.view()) != tag) [[unlikely]] return kStatusIoReparseTagMismatch;
  if (!reparse_tag_microsoft(tag) && !reparse_same_guid(existing.view(), buffer.view())) [[unlikely]] return kStatusReparseAttributeConflict;
  if (const Status stored = set_node_attribute(files, object.path.view(), NodeAttribute::ReparsePoint, ConstByteView()); stored != Status::Ok) [[unlikely]] return status_of(stored);
  notify_attributes_changed(object.path.view());
  return put_io_status(p, status_block, kSuccess, 0) ? kSuccess : kAccessViolation;
}

// The object identifier a node of the volume already has, if any (by its first 16 bytes).
uint32_t object_id_in_use(ProcessFiles& files, StringView virtual_path, ConstByteView id, bool* in_use) {
  *in_use = false;
  String host(files.allocator()), found(files.allocator());
  if (!files.host_path_of(virtual_path, &host)) [[unlikely]] return kObjectNameNotFound;
  const Status status = files.file_system()->find_object_id(host.view(), id, &found);
  if (status == Status::NotFound) return kSuccess;
  if (status != Status::Ok) [[unlikely]] return status_of(status);
  *in_use = true;
  return kSuccess;
}

uint32_t write_object_id(Process& p, uint64_t status_block, ConstByteView id, uint64_t output, uint64_t output_length) {
  if (output == 0 || output_length < kObjectIdBuffer) [[unlikely]] return kBufferTooSmall;
  if (!p.write_user(output, id)) [[unlikely]] return kAccessViolation;
  return put_io_status(p, status_block, kSuccess, kObjectIdBuffer) ? kSuccess : kAccessViolation;
}

uint32_t object_id_control(Process& p, ProcessFiles& files, const OpenObject& object, uint64_t status_block, uint32_t code, uint64_t input, uint64_t input_length,
                           uint64_t output, uint64_t output_length) {
  ByteBuffer existing(files.allocator());
  if (const Status got = node_attribute(files, object.path.view(), NodeAttribute::ObjectId, &existing); got != Status::Ok) [[unlikely]] return status_of(got);
  switch (code) {
    case kGetObjectId:
      if ((existing.size() == 0)) return kObjectIdNotFound;
      return write_object_id(p, status_block, existing.view(), output, output_length);
    case kCreateOrGetObjectId: {
      if (output == 0 || output_length < kObjectIdBuffer) [[unlikely]] return kBufferTooSmall;
      if (!(existing.size() == 0)) return write_object_id(p, status_block, existing.view(), output, output_length);
      // A new identifier: a random (version 4) GUID no other node of the volume has; born on this volume, as itself, in no domain.
      uint8_t fresh[kObjectIdBuffer] = {};
      const ByteView view(fresh, sizeof(fresh));
      for (uint32_t attempt = 0;; ++attempt) {
        if (attempt == 16) [[unlikely]] return kDuplicateObjectId;
        if (!p.host().random_bytes(view.first(kObjectIdBytes))) [[unlikely]] return kNoResources;
        fresh[7] = uint8_t((fresh[7] & 0x0F) | 0x40);
        fresh[8] = uint8_t((fresh[8] & 0x3F) | 0x80);
        bool in_use = false;
        if (const uint32_t looked = object_id_in_use(files, object.path.view(), ConstByteView(fresh, kObjectIdBytes), &in_use); looked != kSuccess) [[unlikely]] return looked;
        if (!in_use) break;
      }
      if (!view.subview(16, 16).copy_from(ConstByteView(kVolumeGuid, sizeof(kVolumeGuid))) || !view.subview(32, 16).copy_from(ConstByteView(fresh, kObjectIdBytes))) [[unlikely]]
        return kNoMemory;
      if (const Status stored = set_node_attribute(files, object.path.view(), NodeAttribute::ObjectId, ConstByteView(fresh, sizeof(fresh))); stored != Status::Ok) [[unlikely]]
        return status_of(stored);
      notify_attributes_changed(object.path.view());
      return write_object_id(p, status_block, ConstByteView(fresh, sizeof(fresh)), output, output_length);
    }
    case kSetObjectId: {
      if (input_length != kObjectIdBuffer) [[unlikely]] return kInvalidParameter;
      if (!may_change(object) || !caller_privilege_enabled(p, kSeRestorePrivilege)) [[unlikely]] return kAccessDenied;
      ByteBuffer buffer(files.allocator());
      if (const uint32_t read = read_input(p, input, input_length, &buffer); read != kSuccess) [[unlikely]] return read;
      if (!(existing.size() == 0)) [[unlikely]] return kObjectNameCollision;
      bool in_use = false;
      if (const uint32_t looked = object_id_in_use(files, object.path.view(), buffer.view().first(kObjectIdBytes), &in_use); looked != kSuccess) [[unlikely]] return looked;
      if (in_use) [[unlikely]] return kDuplicateObjectId;
      if (const Status stored = set_node_attribute(files, object.path.view(), NodeAttribute::ObjectId, buffer.view()); stored != Status::Ok) [[unlikely]] return status_of(stored);
      notify_attributes_changed(object.path.view());
      return put_io_status(p, status_block, kSuccess, 0) ? kSuccess : kAccessViolation;
    }
    case kSetObjectIdExtended: {
      if (input_length != kObjectIdExtended) [[unlikely]] return kInvalidParameter;
      if (!may_change(object)) [[unlikely]] return kAccessDenied;
      ByteBuffer buffer(files.allocator());
      if (const uint32_t read = read_input(p, input, input_length, &buffer); read != kSuccess) [[unlikely]] return read;
      if ((existing.size() == 0)) [[unlikely]] return kObjectIdNotFound;
      if (!existing.writable_view().subview(kObjectIdBytes, kObjectIdExtended).copy_from(buffer.view())) [[unlikely]] return kNoMemory;
      if (const Status stored = set_node_attribute(files, object.path.view(), NodeAttribute::ObjectId, existing.view()); stored != Status::Ok) [[unlikely]] return status_of(stored);
      notify_attributes_changed(object.path.view());
      return put_io_status(p, status_block, kSuccess, 0) ? kSuccess : kAccessViolation;
    }
    case kDeleteObjectId:
      if (!may_change(object)) [[unlikely]] return kAccessDenied;
      if (!(existing.size() == 0)) {
        if (const Status stored = set_node_attribute(files, object.path.view(), NodeAttribute::ObjectId, ConstByteView()); stored != Status::Ok) [[unlikely]] return status_of(stored);
        notify_attributes_changed(object.path.view());
      }
      return put_io_status(p, status_block, kSuccess, 0) ? kSuccess : kAccessViolation;
    default:
      return kInvalidDeviceRequest;
  }
}

}  // namespace

uint32_t reparse_follow(Process& p, String* virtual_path, uint64_t resolved_prefix, bool follow_last, bool* trailing_separator, String* device) {
  ProcessFiles& files = p.files();
  device->clear();
  filesystem::IFileSystem* fs = files.file_system();
  if (!fs || !fs->reparse_points_used()) return kSuccess;      // (no node anywhere has one: nothing to look for)
  allocators::IAllocator& allocator = files.allocator();
  ByteBuffer data(allocator);
  String target(allocator), text(allocator), rebuilt(allocator);
  uint64_t at = resolved_prefix;
  uint32_t hops = 0;
  for (;;) {
    const StringView whole = virtual_path->view();
    while (at < whole.size() && whole[at] == '/') ++at;
    if (at >= whole.size()) return kSuccess;
    uint64_t end = at;
    while (end < whole.size() && whole[end] != '/') ++end;
    const bool last = end == whole.size();
    if (last && !follow_last) return kSuccess;
    const StringView up_to = whole.first(end);
    DirectoryEntry entry;
    if (files.stat(up_to, &entry) != Status::Ok) return kSuccess;      // (a name that is not there: the open says so)
    if (!reparse_tag_reparses(entry.reparse_tag)) {
      at = end;
      continue;
    }
    if (entry.reparse_tag != kReparseTagMountPoint && entry.reparse_tag != kReparseTagSymlink) [[unlikely]] return kStatusIoReparseTagNotHandled;
    if (++hops > kMaxReparseHops) [[unlikely]] return kStatusReparsePointNotResolved;
    const Status got = node_attribute(files, up_to, NodeAttribute::ReparsePoint, &data);
    if (got != Status::Ok) [[unlikely]] return status_of(got);
    ReparseLink link;
    if (!reparse_parse_link(data.view(), &link)) [[unlikely]] return kStatusIoReparseDataInvalid;
    text.clear();
    if (!util::append_utf8_from_utf16le(&text, link.substitute)) [[unlikely]] return kStatusIoReparseDataInvalid;
    bool target_trailing = false;
    if (link.tag == kReparseTagSymlink && (link.flags & kSymlinkFlagRelative)) {
      const uint32_t made = reparse_relative_target(directory_of(up_to), text.view(), &target, &target_trailing);
      if (made != kSuccess) [[unlikely]] return made;
    } else {
      target.clear();
      const uint32_t made = absolute_target(files, text.view(), &target, &target_trailing, device);
      if (made != kSuccess) [[unlikely]] return made;
      if (!device->empty()) {
        if (!last) [[unlikely]] {      // (names below a device are not looked for here)
          device->clear();
          return kObjectPathNotFound;
        }
        return kSuccess;
      }
    }
    DirectoryEntry target_entry;
    const bool target_exists = files.stat(target.view(), &target_entry) == Status::Ok;
    const bool target_directory = target_exists && target_entry.type == NodeType::Directory;
    if (link.tag == kReparseTagMountPoint && target_exists && !target_directory) [[unlikely]] return kNotADirectory;
    if (last && link.tag == kReparseTagSymlink && target_exists) {      // a symbolic link stands for a file or for a directory, as it was made
      const bool link_directory = entry.type == NodeType::Directory;
      if (!link_directory && target_directory) [[unlikely]] return kFileIsADirectory;
      if (link_directory && !target_directory) [[unlikely]] return kNotADirectory;
    }
    if (last && target_trailing) *trailing_separator = true;
    // The target in place of the names up to the reparse point, and the walk again from the root (the target may hold reparse points of its own).
    if (!rebuilt.assign(target.view())) [[unlikely]] return kNoMemory;
    const StringView rest = whole.without_prefix(end);
    if (!rest.empty()) {
      if (rebuilt.view() == StringView("/")) {
        if (!rebuilt.assign(rest)) [[unlikely]] return kNoMemory;
      } else if (!rebuilt.append(rest)) [[unlikely]] {
        return kNoMemory;
      }
    }
    if (!virtual_path->assign(rebuilt.view())) [[unlikely]] return kNoMemory;
    at = 0;
  }
}

uint32_t reparse_fs_control(Process& p, uint64_t slot, uint64_t status_block, uint32_t code, uint64_t input, uint64_t input_length, uint64_t output,
                            uint64_t output_length, bool* handled) {
  *handled = code == kSetReparsePoint || code == kGetReparsePoint || code == kDeleteReparsePoint || code == kSetObjectId || code == kGetObjectId ||
             code == kDeleteObjectId || code == kSetObjectIdExtended || code == kCreateOrGetObjectId;
  if (!*handled) return kInvalidDeviceRequest;
  ProcessFiles& files = p.files();
  const OpenObject* object = files.object(slot);
  if (!object || !files.file_system()) [[unlikely]] return kInvalidDeviceRequest;
  switch (code) {
    case kGetReparsePoint: return get_reparse_point(p, files, *object, status_block, output, output_length);
    case kSetReparsePoint: return set_reparse_point(p, files, *object, status_block, input, input_length);
    case kDeleteReparsePoint: return delete_reparse_point(p, files, *object, status_block, input, input_length);
    default: return object_id_control(p, files, *object, status_block, code, input, input_length, output, output_length);
  }
}

uint32_t reparse_path_by_object_id(Process& p, ConstByteView object_id, String* virtual_path) {
  ProcessFiles& files = p.files();
  filesystem::IFileSystem* fs = files.file_system();
  if (!fs) [[unlikely]] return kObjectPathNotFound;
  String host_root(files.allocator()), found(files.allocator());
  if (!files.host_path_of(StringView("/"), &host_root)) [[unlikely]] return kObjectPathNotFound;
  const Status status = fs->find_object_id(host_root.view(), object_id, &found);
  if (status == Status::Unsupported) [[unlikely]] return kInvalidParameter;
  if (status != Status::Ok) return status == Status::NotFound ? kObjectNameNotFound : status_of(status);
  if (!files.virtual_path_of_host(found.view(), virtual_path)) [[unlikely]] return kObjectNameNotFound;      // (a node outside the drive this process sees)
  return kSuccess;
}

}  // namespace process::windowsabi
