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
#include "Process/WindowsEa.hpp"
#include "Process/EaList.hpp"
#include "Process/Objects.hpp"
#include "Process/ProcessFiles.hpp"
#include "Process/WindowsFiles.hpp"
#include "Utility/ByteBuffer.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kAccessDenied = 0xC0000022u, kTypeMismatch = 0xC0000024u,
                   kBufferTooSmall = 0xC0000023u, kEasNotSupported = 0xC000004Fu, kEaTooLarge = 0xC0000050u, kNonexistentEaEntry = 0xC0000051u,
                   kNoEasOnFile = 0xC0000052u, kInsufficientResources = 0xC000009Au, kBufferOverflow = 0x80000005u, kNoMoreEas = 0x80000012u;
constexpr uint32_t kFileReadEa = 0x8, kFileWriteEa = 0x10, kGenericAll = 0x10000000u, kGenericWrite = 0x40000000u, kGenericRead = 0x80000000u;
constexpr uint8_t kNeedEa = kEaFlagNeedEa;
constexpr uint64_t kMaxUserList = 1u << 20;      // (the most of a caller's list this copies in: the I/O manager would fail to allocate more)

// One attribute, as kept: { UCHAR Flags; UCHAR NameLength; USHORT ValueLength; CHAR Name[NameLength]; BYTE Value[ValueLength] } one after the other, the name in
// upper case (no terminator, no padding).
struct Attribute {
  uint8_t flags = 0;
  ConstByteView name;
  ConstByteView value;
};

// The attribute at *at of a kept set, moving *at past it; false at the end (or if the set is damaged).
bool next_attribute(ConstByteView set, uint64_t* at, Attribute* out) {
  ConstByteView header;
  if (!set.try_subview(*at, 4, &header)) return false;
  const uint64_t name_size = header[1], value_size = header[2] | (uint64_t{header[3]} << 8);
  if (!set.try_subview(*at + 4, name_size, &out->name) || !set.try_subview(*at + 4 + name_size, value_size, &out->value)) [[unlikely]] return false;
  out->flags = header[0];
  *at += 4 + name_size + value_size;
  return true;
}

// The size of an attribute as a FILE_FULL_EA_INFORMATION entry { NextEntryOffset, Flags, EaNameLength, EaValueLength, EaName[] with its terminator, value }.
uint64_t full_entry_size(const Attribute& a) { return 8 + a.name.size() + 1 + a.value.size(); }

uint8_t upper(uint8_t c) { return uint8_t(c - 'a') < 26 ? uint8_t(c - 32) : c; }

bool same_name(ConstByteView a, ConstByteView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i) if (upper(a[i]) != upper(b[i])) return false;
  return true;
}

// The kept attributes of the node into *set (empty if it has none). False only if there is no memory for them.
bool load_set(StringView path, ByteBuffer* set) {
  set->clear();
  ObjectManager* objects = system_objects();
  if (!objects) return true;
  const uint32_t size = objects->security_size(path, ObjectManager::kBlobExtendedAttributes);
  if (size == 0) return true;
  if (!set->put_zeros(size)) [[unlikely]] return false;
  if (objects->security_get(path, set->writable_view(), ObjectManager::kBlobExtendedAttributes) != size) set->clear();      // (gone meanwhile)
  return true;
}

// The open object a handle given to NtQueryEaFile / NtSetEaFile names, after the checks Windows makes: the handle, the kind of object, and the right asked for.
uint32_t ea_target(Process& p, uint64_t handle, uint32_t right, OpenObject** out) {
  if (handle == ~uint64_t{0}) return kTypeMismatch;      // (-1 is the current process)
  if (handle == 0 || handle % 4 != 0 || handle / 4 > Process::kMaxDescriptors) return kInvalidHandle;
  const uint64_t slot = handle / 4 - 1;
  ProcessFiles& files = p.files();
  const DescriptorKind kind = files.kind(slot);
  switch (kind) {
    case DescriptorKind::Closed: return kInvalidHandle;
    case DescriptorKind::File: case DescriptorKind::Directory: break;
    case DescriptorKind::Event: case DescriptorKind::Mutex: case DescriptorKind::Semaphore: case DescriptorKind::Process: case DescriptorKind::Thread: case DescriptorKind::Timer:
    case DescriptorKind::Section: case DescriptorKind::Job: case DescriptorKind::Key: case DescriptorKind::ChangeNotification: case DescriptorKind::DebugObject: case DescriptorKind::KeyedEvent:
    case DescriptorKind::IoCompletion: case DescriptorKind::Reserve: case DescriptorKind::ObjectDirectory: case DescriptorKind::SymbolicLink: case DescriptorKind::Port: case DescriptorKind::Token:
    case DescriptorKind::DxgSharedResource: case DescriptorKind::DxgSharedSync: return kTypeMismatch;      // (not a file object)
    default: return kEasNotSupported;      // a pipe, a mailslot, a console, a device: their file systems keep no extended attributes
  }
  OpenObject* object = files.object(slot);
  if (!object) [[unlikely]] return kInvalidHandle;
  const uint32_t generic = right == kFileReadEa ? kGenericRead : kGenericWrite;
  if (!(object->granted_access & (right | generic | kGenericAll))) return kAccessDenied;
  *out = object;
  return kSuccess;
}

// Copies `length` bytes of the caller's at `address` into *out.
uint32_t copy_in(Process& p, uint64_t address, uint64_t length, ByteBuffer* out) {
  out->clear();
  if (length > kMaxUserList) return kInsufficientResources;
  if (!out->put_zeros(length)) [[unlikely]] return kInsufficientResources;
  if (length != 0 && !p.read_user(address, out->writable_view())) return kAccessViolation;
  return kSuccess;
}

// Puts one FILE_FULL_EA_INFORMATION entry at the end of *out, after padding the one before it to 4 bytes and pointing its NextEntryOffset here. *last is the offset
// of the entry before (or ~0 for none), and becomes this one's.
bool put_full_entry(ByteBuffer* out, uint64_t* last, uint8_t flags, ConstByteView name, ConstByteView value) {
  if (*last != ~uint64_t{0}) {
    while (out->size() % 4 != 0) if (!out->put8(0)) [[unlikely]] return false;
    if (!out->patch32(*last, uint32_t(out->size() - *last))) [[unlikely]] return false;
  }
  *last = out->size();
  if (!out->put32(0) || !out->put8(flags) || !out->put8(uint8_t(name.size())) || !out->put16(uint32_t(value.size()))) [[unlikely]] return false;
  for (uint8_t c : name) if (!out->put8(upper(c))) [[unlikely]] return false;
  return out->put8(0) && out->append(value);
}

// The size *out would have with one more entry of `entry_size` bytes (after the padding of the one before).
uint64_t size_with(const ByteBuffer& out, uint64_t last, uint64_t entry_size) { return (last == ~uint64_t{0} ? 0 : ea_aligned4(out.size())) + entry_size; }

}  // namespace

uint32_t ea_change(StringView path, ConstByteView list, bool replace, uint32_t* error_offset) {
  // Every entry is looked at before anything changes: a list with a bad name or flag changes nothing.
  if (const uint32_t valid = ea_check_set_list(list, error_offset); valid != kSuccess) [[unlikely]] return valid;
  ObjectManager* objects = system_objects();
  if (!objects || !objects->allocator()) return list.size() == 0 ? kSuccess : kEasNotSupported;      // (with no store there are none to drop, and none can be kept)
  ByteBuffer before(*objects->allocator()), after(*objects->allocator());
  if (!replace && !load_set(path, &before)) [[unlikely]] return kInsufficientResources;
  // What the node keeps: its attributes that the list does not name, in their order, then those the list gives a value (the last one for a name given twice).
  Attribute kept;
  for (uint64_t at = 0; next_attribute(before.view(), &at, &kept);) {
    bool named = false;
    for (uint64_t e = 0; list.size() != 0 && !named;) {
      named = same_name(kept.name, list.subview(e + 8, list[e + 5]));
      const uint64_t next = ea_read_u32(list, e);
      if (next == 0) break;
      e += next;
    }
    if (named) continue;
    if (!after.put8(kept.flags) || !after.put8(uint8_t(kept.name.size())) || !after.put16(uint32_t(kept.value.size())) || !after.append(kept.name) || !after.append(kept.value))
      [[unlikely]] return kInsufficientResources;
  }
  for (uint64_t at = 0; list.size() != 0;) {
    const uint64_t name_size = list[at + 5], value_size = list[at + 6] | (uint64_t{list[at + 7]} << 8), next = ea_read_u32(list, at);
    const ConstByteView name = list.subview(at + 8, name_size);
    bool later = false;      // (the same name again further on: that one counts)
    for (uint64_t e = at; next != 0 && !later;) {
      const uint64_t e_next = ea_read_u32(list, e);
      if (e_next == 0) break;
      e += e_next;
      later = same_name(name, list.subview(e + 8, list[e + 5]));
    }
    if (!later && value_size != 0) {
      if (!after.put8(list[at + 4]) || !after.put8(uint8_t(name_size)) || !after.put16(uint32_t(value_size))) [[unlikely]] return kInsufficientResources;
      for (uint8_t c : name) if (!after.put8(upper(c))) [[unlikely]] return kInsufficientResources;
      if (!after.append(list.subview(at + 8 + name_size + 1, value_size))) [[unlikely]] return kInsufficientResources;
    }
    if (next == 0) break;
    at += next;
  }
  if (after.size() == 0) {
    objects->security_erase(path, ObjectManager::kBlobExtendedAttributes);
    return kSuccess;
  }
  if (after.size() > ObjectManager::kMaxExtendedAttributesBlob) return kEaTooLarge;
  return objects->security_set(path, after.view(), ObjectManager::kBlobExtendedAttributes) ? kSuccess : kInsufficientResources;
}

uint32_t ea_size(StringView path) {
  ObjectManager* objects = system_objects();
  if (!objects || !objects->allocator() || objects->security_size(path, ObjectManager::kBlobExtendedAttributes) == 0) return 0;
  ByteBuffer set(*objects->allocator());
  if (!load_set(path, &set)) [[unlikely]] return 0;
  uint64_t total = 0;
  Attribute a;
  for (uint64_t at = 0; next_attribute(set.view(), &at, &a);) total += ea_aligned4(full_entry_size(a));
  return uint32_t(total);
}

bool ea_needed(StringView path) {
  ObjectManager* objects = system_objects();
  if (!objects || !objects->allocator() || objects->security_size(path, ObjectManager::kBlobExtendedAttributes) == 0) return false;
  ByteBuffer set(*objects->allocator());
  if (!load_set(path, &set)) [[unlikely]] return false;
  Attribute a;
  for (uint64_t at = 0; next_attribute(set.view(), &at, &a);) if (a.flags & kNeedEa) return true;
  return false;
}

uint32_t nt_set_ea_file(Process& p, const SyscallRequest& r) {
  // NtSetEaFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length)
  OpenObject* object = nullptr;
  if (const uint32_t found = ea_target(p, r.args[0], kFileWriteEa, &object); found != kSuccess) return found;
  ByteBuffer list(p.files().allocator());
  if (const uint32_t copied = copy_in(p, r.args[2], uint32_t(r.args[3]), &list); copied != kSuccess) return copied;
  uint32_t error_offset = 0;
  const uint32_t status = ea_change(object->path.view(), list.view(), false, &error_offset);
  if (status == kSuccess) if (ObjectManager* objects = system_objects()) objects->notify_entry_changed(object->path.view(), 3 /* FILE_ACTION_MODIFIED */, 0x80 /* FILE_NOTIFY_CHANGE_EA */);
  if ((status >> 30) == 3) return status;      // (an error leaves the status block alone; a warning fills it in, with the offset of the entry at fault)
  return put_io_status(p, r.args[1], status, error_offset) ? status : kAccessViolation;
}

uint32_t nt_query_ea_file(Process& p, const SyscallRequest& r) {
  // NtQueryEaFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, BOOLEAN ReturnSingleEntry, PVOID EaList, ULONG EaListLength,
  //               PULONG EaIndex, BOOLEAN RestartScan)
  uint64_t single = 0, get_list_at = 0, get_list_length = 0, index_at = 0, restart = 0;
  if (!argument(p, r, 4, &single) || !argument(p, r, 5, &get_list_at) || !argument(p, r, 6, &get_list_length) || !argument(p, r, 7, &index_at) || !argument(p, r, 8, &restart))
    return kAccessViolation;
  OpenObject* object = nullptr;
  if (const uint32_t found = ea_target(p, r.args[0], kFileReadEa, &object); found != kSuccess) return found;
  const uint64_t buffer = r.args[2], length = uint32_t(r.args[3]);
  const bool one = (single & 0xFF) != 0;
  ByteBuffer set(p.files().allocator());
  if (!load_set(object->path.view(), &set)) [[unlikely]] return kInsufficientResources;
  // The caller's buffer is cleared first, as the I/O manager hands the file system a zeroed system buffer and copies all of it back.
  if (length != 0 && buffer != 0) {
    static const uint8_t kZeros[512] = {};
    for (uint64_t done = 0; done < length;) {
      const uint64_t piece = length - done < sizeof(kZeros) ? length - done : sizeof(kZeros);
      if (!p.write_user(buffer + done, ConstByteView(kZeros, piece))) return kAccessViolation;
      done += piece;
    }
  }
  uint64_t count = 0;
  Attribute a;
  for (uint64_t at = 0; next_attribute(set.view(), &at, &a);) ++count;
  if (count == 0) return kNoEasOnFile;
  ByteBuffer out(p.files().allocator());
  uint64_t last = ~uint64_t{0}, returned = 0;
  bool more = false;
  if (get_list_at != 0 && uint32_t(get_list_length) != 0) {
    // The attributes the list names (FILE_GET_EA_INFORMATION { ULONG NextEntryOffset; UCHAR EaNameLength; CHAR EaName[] }), in its order; a name the file does not
    // have comes back with no value.
    ByteBuffer names(p.files().allocator());
    if (const uint32_t copied = copy_in(p, get_list_at, uint32_t(get_list_length), &names); copied != kSuccess) return copied;
    const ConstByteView v = names.view();
    for (uint64_t at = 0;;) {
      if (v.size() - at < 5 || v[at + 4] == 0 || 5 + uint64_t{v[at + 4]} > v.size() - at) return put_io_status(p, r.args[1], kEaListInconsistent, at) ? kEaListInconsistent : kAccessViolation;
      const uint64_t next = ea_read_u32(v, at);
      if (next != 0 && (next % 4 != 0 || next < 5 + uint64_t{v[at + 4]} || next > v.size() - at)) return put_io_status(p, r.args[1], kEaListInconsistent, at) ? kEaListInconsistent : kAccessViolation;
      at += next;
      if (next == 0) break;
    }
    for (uint64_t at = 0;;) {
      const ConstByteView name = v.subview(at + 5, v[at + 4]);
      Attribute found;
      bool have = false;
      for (uint64_t s = 0; !have && next_attribute(set.view(), &s, &found);) have = same_name(found.name, name);
      const uint8_t flags = have ? found.flags : 0;
      const ConstByteView value = have ? found.value : ConstByteView();
      if (size_with(out, last, 8 + name.size() + 1 + value.size()) > length) { more = true; break; }
      if (!put_full_entry(&out, &last, flags, name, value)) [[unlikely]] return kInsufficientResources;
      ++returned;
      const uint64_t next = ea_read_u32(v, at);
      if (next == 0) break;
      if (one) break;      // (a single entry asked for is the whole answer)
      at += next;
    }
  } else {
    uint64_t start = (restart & 0xFF) ? 0 : object->ea_cursor;
    if (index_at != 0) {      // EaIndex: the 1-based number of the attribute to start at
      uint8_t raw[4];
      if (!p.read_user(index_at, ByteView(raw, 4))) return kAccessViolation;
      const uint32_t index = ea_read_u32(ConstByteView(raw, 4), 0);
      if (index == 0 || index - 1 > count) return kNonexistentEaEntry;
      start = index - 1;
    }
    if (start >= count) return put_io_status(p, r.args[1], kNoMoreEas, 0) ? kNoMoreEas : kAccessViolation;
    uint64_t position = 0;
    for (uint64_t at = 0; next_attribute(set.view(), &at, &a); ++position) {
      if (position < start) continue;
      if (size_with(out, last, full_entry_size(a)) > length) { more = true; break; }
      if (!put_full_entry(&out, &last, a.flags, a.name, a.value)) [[unlikely]] return kInsufficientResources;
      ++returned;
      if (one) break;
    }
    if (returned != 0) object->ea_cursor = uint32_t(start + returned);
  }
  if (returned == 0) return kBufferTooSmall;
  const uint32_t status = more ? kBufferOverflow : kSuccess;
  if (!p.write_user(buffer, out.view())) return kAccessViolation;
  return put_io_status(p, r.args[1], status, out.size()) ? status : kAccessViolation;
}

}  // namespace process::windowsabi
