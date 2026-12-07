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
#include "Process/WindowsObjects.hpp"
#include "Process/WindowsDebug.hpp"
#include "Process/WindowsMemory.hpp"
#include "Process/ModuleLoader.hpp"
#include "Executable/PeFile.hpp"
#include "Process/Objects.hpp"
#include "Process/AccessCheck.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsIo.hpp"
#include "Process/WindowsThreads.hpp"
#include "Process/WindowsWait.hpp"
#include "Process/WindowsMailslots.hpp"
#include "Process/WindowsRegistry.hpp"
#include "Process/WindowsPipes.hpp"
#include "Process/WindowsSockets.hpp"
#include "Process/WindowsProcess.hpp"

// The window manager answers for its own handles (Win32kUser.hpp); weak, so that what is built without it (the host tests) links.
namespace process::win32k::user {
bool station_object_name(uint64_t pid, uint64_t handle, bool* desktop, char16_t* name, uint32_t capacity, uint32_t* size, uint32_t* access) __attribute__((weak));
}  // namespace process::win32k::user

namespace process::windowsabi {

namespace {

constexpr uint32_t kUserApc = 0xC0, kSuccess = 0, kTimeout = 0x102, kAlerted = 0x101, kAbandonedWait0 = 0x80, kNotImplemented = 0xC0000002u, kInvalidHandle = 0xC0000008u,
                   kInvalidParameter = 0xC000000Du, kAccessViolation = 0xC0000005u, kTypeMismatch = 0xC0000024u, kNoResources = 0xC000009Au,
                   kNameInvalid = 0xC0000033u, kNameTooLong = 0xC0000106u, kNameExistsStatus = 0x40000000u, kNoMemory = 0xC0000017u;
constexpr uint64_t kUnixToNt = 11644473600ull * 10000000ull;
constexpr uint64_t kCurrentProcess = ~uint64_t{0};
constexpr uint32_t kMaxWait = 64;

// The allocator for the temporary strings of a call: the process's (once it has its files), else the object manager's, which whatever runs programs sets up first.
allocators::IAllocator& work_allocator(Process& p) { return p.files().attached() ? p.files().allocator() : *system_objects()->allocator(); }

bool is_object_kind(DescriptorKind k) { return k == DescriptorKind::Event || k == DescriptorKind::Mutex || k == DescriptorKind::Semaphore || k == DescriptorKind::Process || k == DescriptorKind::Timer || k == DescriptorKind::Section || k == DescriptorKind::Job || k == DescriptorKind::ChangeNotification || k == DescriptorKind::DebugObject || k == DescriptorKind::Token || k == DescriptorKind::KeyedEvent || k == DescriptorKind::IoCompletion || k == DescriptorKind::Reserve || k == DescriptorKind::ObjectDirectory || k == DescriptorKind::SymbolicLink || k == DescriptorKind::Port || k == DescriptorKind::DxgSharedResource || k == DescriptorKind::DxgSharedSync; }
DescriptorKind descriptor_kind_of(ObjectKind k) {
  switch (k) {
    case ObjectKind::Event: return DescriptorKind::Event;
    case ObjectKind::Mutex: return DescriptorKind::Mutex;
    case ObjectKind::Process: return DescriptorKind::Process;
    case ObjectKind::Timer: return DescriptorKind::Timer;
    case ObjectKind::Section: return DescriptorKind::Section;
    case ObjectKind::Job: return DescriptorKind::Job;
    case ObjectKind::ChangeNotification: return DescriptorKind::ChangeNotification;
    case ObjectKind::DebugObject: return DescriptorKind::DebugObject;
    case ObjectKind::Token: return DescriptorKind::Token;
    case ObjectKind::KeyedEvent: return DescriptorKind::KeyedEvent;
    case ObjectKind::IoCompletion: return DescriptorKind::IoCompletion;
    case ObjectKind::Reserve: return DescriptorKind::Reserve;
    case ObjectKind::Directory: return DescriptorKind::ObjectDirectory;
    case ObjectKind::SymbolicLink: return DescriptorKind::SymbolicLink;
    case ObjectKind::Port: return DescriptorKind::Port;
    case ObjectKind::DxgSharedResource: return DescriptorKind::DxgSharedResource;
    case ObjectKind::DxgSharedSync: return DescriptorKind::DxgSharedSync;
    default: return DescriptorKind::Semaphore;
  }
}

bool slot_of(uint64_t handle, uint64_t* slot) {
  handle &= ~uint64_t{3};      // (the low two bits of a handle are free for the program's own use, as on Windows)
  if (handle == 0 || handle / 4 > Process::kMaxDescriptors) return false;
  *slot = handle / 4 - 1;
  return true;
}

// The name in an UNICODE_STRING, as UTF-8 (a lone surrogate is kept, as the three bytes of its code point, so that every name has a spelling of its own and comes back as it
// was given). 0x80000002 (STATUS_DATATYPE_MISALIGNMENT) for characters at an odd address; STATUS_OBJECT_NAME_INVALID for an odd length or one with no room left for the
// terminator (65534 bytes), as the object manager of Windows captures a name.
uint32_t read_unicode_string(Process& p, uint64_t string_at, String* out) {
  out->clear();
  uint8_t header[16];
  if (!p.read_user(string_at, ByteView(header, sizeof(header)))) return kAccessViolation;
  const uint32_t bytes = uint32_t(header[0]) | uint32_t(header[1]) << 8;
  uint64_t buffer = 0;
  for (int i = 0; i < 8; ++i) buffer |= uint64_t{header[8 + i]} << (8 * i);
  if (bytes == 0) return kSuccess;
  if (buffer % 2 != 0) return 0x80000002u;
  if (bytes % 2 != 0 || bytes >= 65534) return kNameInvalid;
  ByteBuffer units(out->allocator());
  if (!units.put_zeros(bytes) || !out->reserve(bytes / 2 * 3)) [[unlikely]] return kNoMemory;
  if (!p.read_user(buffer, units.writable_view())) return kAccessViolation;
  const ConstByteView u = units.view();
  const uint32_t count = bytes / 2;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t cp = u[2 * i] | uint32_t(u[2 * i + 1]) << 8;
    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < count) {      // a surrogate pair
      const uint32_t low = u[2 * i + 2] | uint32_t(u[2 * i + 3]) << 8;
      if (low >= 0xDC00 && low < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00); ++i; }
    }
    char encoded[4];
    uint32_t len;
    if (cp < 0x80) { encoded[0] = char(cp); len = 1; }
    else if (cp < 0x800) { encoded[0] = char(0xC0 | (cp >> 6)); encoded[1] = char(0x80 | (cp & 0x3F)); len = 2; }
    else if (cp < 0x10000) { encoded[0] = char(0xE0 | (cp >> 12)); encoded[1] = char(0x80 | ((cp >> 6) & 0x3F)); encoded[2] = char(0x80 | (cp & 0x3F)); len = 3; }
    else { encoded[0] = char(0xF0 | (cp >> 18)); encoded[1] = char(0x80 | ((cp >> 12) & 0x3F)); encoded[2] = char(0x80 | ((cp >> 6) & 0x3F)); encoded[3] = char(0x80 | (cp & 0x3F)); len = 4; }
    if (!out->append(StringView(encoded, len))) [[unlikely]] return kNoMemory;
  }
  return kSuccess;
}

// UTF-8 to the UTF-16LE units of a Windows string, appended to `out` (read leniently: what read_unicode_string() made comes back as it was). False if memory ran out.
bool append_utf16_units(StringView text, ByteBuffer* out) {
  for (uint64_t i = 0; i < text.size();) {
    const uint8_t c = uint8_t(text[i]);
    uint32_t cp = c, extra = 0;
    if (c >= 0xF0) { cp = c & 7; extra = 3; }
    else if (c >= 0xE0) { cp = c & 15; extra = 2; }
    else if (c >= 0xC0) { cp = c & 31; extra = 1; }
    ++i;
    for (uint32_t k = 0; k < extra && i < text.size(); ++k, ++i) cp = (cp << 6) | (uint8_t(text[i]) & 0x3F);
    bool put = true;
    if (cp >= 0x10000) { cp -= 0x10000; put = out->put16(0xD800 + (cp >> 10)) && out->put16(0xDC00 + (cp & 0x3FF)); }
    else put = out->put16(cp);
    if (!put) [[unlikely]] return false;
  }
  return true;
}

// The walk of the object manager's names (ObjectPath.hpp) with the objects of the system behind it.
class ManagerLookup final : public objpath::ILookup {
 public:
  explicit ManagerLookup(ObjectManager& objects) : objects_(objects) {}
  objpath::Found find(StringView flat, bool case_insensitive, objpath::Entry* out) override { return objects_.lookup_entry(flat, case_insensitive, out); }

 private:
  ObjectManager& objects_;
};

// What OBJECT_ATTRIBUTES (and the walk of its name) says.
struct Named {
  explicit Named(allocators::IAllocator& allocator) : res(allocator) {}
  objpath::Resolved res;
  uint32_t same_object = 0;     // an empty name below a handle: the object of that handle itself (its object id), of the descriptor kind below
  DescriptorKind same_kind = DescriptorKind::Closed;
  bool anonymous = false;      // no name: an object nobody can find by name
  bool openif = false;         // OBJ_OPENIF
  StringView flat() const { return anonymous ? StringView() : res.flat.view(); }
  objpath::EntryKind exists() const { return anonymous ? objpath::EntryKind::None : res.entry.kind; }
};

constexpr uint32_t kObjOpenIf = 0x80, kObjOpenLink = 0x100, kObjCaseInsensitive = 0x40;

uint32_t resolve_name(Process& p, ObjectManager& objects, uint64_t attributes, bool creating, bool open_link, Named* out) {
  if (attributes == 0) {
    if (!creating) return kInvalidParameter;
    out->anonymous = true;
    return kSuccess;
  }
  uint8_t head[48];
  if (!p.read_user(attributes, ByteView(head, sizeof(head)))) return kAccessViolation;
  auto u32 = [&](int at) { return uint32_t(head[at]) | uint32_t(head[at + 1]) << 8 | uint32_t(head[at + 2]) << 16 | uint32_t(head[at + 3]) << 24; };
  auto u64 = [&](int at) { return uint64_t(u32(at)) | uint64_t(u32(at + 4)) << 32; };
  if (u32(0) != sizeof(head)) return kInvalidParameter;
  const uint64_t root = u64(8), name_at = u64(16);
  const uint32_t flags = u32(24);
  out->openif = (flags & kObjOpenIf) != 0;
  objpath::ResolveRequest request;
  request.case_insensitive = (flags & kObjCaseInsensitive) != 0;
  request.open_link = open_link || (flags & kObjOpenLink) != 0;
  String name(work_allocator(p));
  if (name_at == 0) {
    if (root != 0) return kNameInvalid;
    if (!creating) [[unlikely]] return objpath::kStatusPathSyntaxBad;
    out->anonymous = true;
    return kSuccess;
  }
  if (const uint32_t status = read_unicode_string(p, name_at, &name)) return status;
  const uint64_t size = name.size();
  if (size == 0 && creating) { out->anonymous = true; return kSuccess; }      // (an empty name makes an object without a name, whatever the directory)
  String root_path(work_allocator(p));
  if (root != 0) {
    uint64_t slot = 0;
    if (!slot_of(root, &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
    if (size == 0) {      // (the handle itself is what is opened)
      if (!is_object_kind(p.files().kind(slot))) return kTypeMismatch;
      out->same_object = uint32_t(p.files().token(slot));
      out->same_kind = p.files().kind(slot);
      return kSuccess;
    }
    if (p.files().kind(slot) != DescriptorKind::ObjectDirectory) return kTypeMismatch;
    if (!objects.object_text(uint32_t(p.files().token(slot)), &root_path)) return objpath::kStatusPathNotFound;
    request.has_root = true;
    request.root_path = root_path.view();
  }
  {      // \Device\NamedPipe (and what is below it) belongs to the pipe file system, not to the object manager's directories: it is of the wrong type
    static const char device[] = "\\Device\\NamedPipe";
    bool same = root == 0 && size >= sizeof(device) - 1 && (size == sizeof(device) - 1 || name[sizeof(device) - 1] == '\\');
    for (uint32_t i = 0; same && i < sizeof(device) - 1; ++i) same = (name[i] | 0x20) == (device[i] | 0x20);
    if (same) return kTypeMismatch;
  }
  request.name_given = true;
  request.name = name.view();
  ManagerLookup lookup(objects);
  objpath::resolve(lookup, request, &out->res);
  return out->res.status;
}

}  // namespace

uint32_t object_namespace_kind(StringView path, bool case_insensitive, objpath::EntryKind* kind, uint8_t* object_kind) {
  *kind = objpath::EntryKind::None;
  *object_kind = 0;
  ObjectManager* objects = system_objects();
  if (!objects) [[unlikely]] return objpath::kStatusPathNotFound;
  objpath::ResolveRequest request;
  request.name_given = true;
  request.name = path;
  request.case_insensitive = case_insensitive;
  ManagerLookup lookup(*objects);
  if (!objects->allocator()) [[unlikely]] return kNotImplemented;
  objpath::Resolved res(*objects->allocator());
  objpath::resolve(lookup, request, &res);
  *kind = res.entry.kind;
  *object_kind = res.entry.object_kind;
  return res.status;
}

uint32_t file_object_in_namespace(Process& p, uint64_t attributes, String* device) {
  ObjectManager* objects = system_objects();
  if (!objects) [[unlikely]] return objpath::kStatusPathNotFound;
  Named n(work_allocator(p));
  if (const uint32_t status = resolve_name(p, *objects, attributes, false, false, &n)) {
    // An object in the middle of the name (a device, whose own parse takes the rest; \Device\NamedPipe\...) is not the walk's to judge: the file system answers.
    return status == objpath::kStatusTypeMismatch ? objpath::kStatusPathNotFound : status;
  }
  if (n.same_object != 0) return kTypeMismatch;      // (the directory itself: no file)
  const objpath::Entry& entry = n.res.entry;
  if (entry.kind == objpath::EntryKind::None) return objpath::kStatusNameNotFound;
  if (entry.kind != objpath::EntryKind::Object || entry.object_kind != objpath::kDeviceKind) return kTypeMismatch;      // a directory, a link, an event ...: no file
  return device->assign(n.res.path.view()) ? kSuccess : 0xC0000017u;
}

uint32_t check_file_object_attributes(Process& p, uint64_t attributes) {
  if (attributes == 0) [[unlikely]] return kInvalidParameter;
  uint8_t head[48];
  if (!p.read_user(attributes, ByteView(head, sizeof(head)))) [[unlikely]] return kAccessViolation;
  auto u32 = [&](const uint8_t* at) { return uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24; };
  auto u64 = [&](const uint8_t* at) { return uint64_t(u32(at)) | uint64_t(u32(at + 4)) << 32; };
  if (u32(head) != sizeof(head)) [[unlikely]] return kInvalidParameter;
  const uint64_t root = u64(head + 8), name_at = u64(head + 16);
  if (name_at == 0) [[unlikely]] return root != 0 ? kNameInvalid : objpath::kStatusPathSyntaxBad;
  uint8_t string[16];
  if (!p.read_user(name_at, ByteView(string, sizeof(string)))) [[unlikely]] return kAccessViolation;
  const uint32_t bytes = uint32_t(string[0]) | uint32_t(string[1]) << 8;
  const uint64_t buffer = u64(string + 8);
  if (bytes % 2 != 0 || bytes >= 65534) [[unlikely]] return kNameInvalid;
  if (bytes != 0 && buffer % 2 != 0) [[unlikely]] return 0x80000002u;      // STATUS_DATATYPE_MISALIGNMENT
  if (root != 0) {
    uint64_t slot = 0;
    if (!slot_of(root, &slot) || p.files().kind(slot) == DescriptorKind::Closed) [[unlikely]] return kInvalidHandle;
    return kSuccess;
  }
  if (bytes == 0) [[unlikely]] return objpath::kStatusPathSyntaxBad;
  uint8_t first[2];
  if (!p.read_user(buffer, ByteView(first, 2))) [[unlikely]] return kAccessViolation;
  if (first[0] != '\\' || first[1] != 0) [[unlikely]] return objpath::kStatusPathSyntaxBad;
  return kSuccess;
}

namespace {

// Puts a handle for the object in the process's table and writes it to *handle_at.
bool wants_inherit(Process& p, uint64_t object_attributes) {      // OBJ_INHERIT in the OBJECT_ATTRIBUTES
  uint8_t raw[4];
  return object_attributes != 0 && p.read_user(object_attributes + 24, ByteView(raw, 4)) && (raw[0] & 2) != 0;
}
uint32_t give_handle(Process& p, ObjectManager& objects, ObjectKind kind, uint32_t id, uint64_t handle_at, uint32_t status, bool inherit) {
  const int64_t slot = p.files().open_token(descriptor_kind_of(kind), id);
  if (slot < 0) { objects.release(id); return kNoResources; }
  p.files().set_handle_flags(uint64_t(slot), inherit, false);
  if (!p.write_user_u64(handle_at, (uint64_t(slot) + 1) * 4)) {
    p.close_descriptor(uint64_t(slot));      // (releases the object)
    return kAccessViolation;
  }
  return status;
}


// The rights a handle of each kind can hold, and what its generic rights stand for (the generic mapping of the object type); false for a kind that is not told apart here.
struct KindAccess { uint32_t valid; security::GenericMapping mapping; };
bool kind_access(DescriptorKind kind, KindAccess* out) {
  switch (kind) {
    case DescriptorKind::Event: *out = {0x1F0003u, {0x20001u, 0x20002u, 0x120000u, 0x1F0003u}}; return true;
    case DescriptorKind::Mutex: *out = {0x1F0001u, {0x20001u, 0x20000u, 0x120000u, 0x1F0001u}}; return true;
    case DescriptorKind::Semaphore: *out = {0x1F0003u, {0x20001u, 0x20002u, 0x120000u, 0x1F0003u}}; return true;
    case DescriptorKind::Timer: *out = {0x1F0003u, {0x20001u, 0x20002u, 0x120000u, 0x1F0003u}}; return true;
    case DescriptorKind::Section: *out = {0xF001Fu, {0x20005u, 0x20002u, 0x20008u, 0xF001Fu}}; return true;
    case DescriptorKind::Job: *out = {0x1F001Fu, {0x20004u, 0x20003u, 0x120000u, 0x1F001Fu}}; return true;
    case DescriptorKind::Process: *out = {0x1FFFFFu, {0x20410u, 0x20BEAu, 0x121001u, 0x1FFFFFu}}; return true;
    case DescriptorKind::Thread: *out = {0x1FFFFFu, {0x20048u, 0x20037u, 0x120000u, 0x1FFFFFu}}; return true;
    case DescriptorKind::Key: *out = {0xF003Fu, {0x20019u, 0x20006u, 0x20019u, 0xF003Fu}}; return true;
    case DescriptorKind::Token: *out = {0xF01FFu, {0x20018u, 0x200E0u, 0x20000u, 0xF01FFu}}; return true;
    case DescriptorKind::KeyedEvent: *out = {0x1F0003u, {0x20001u, 0x20002u, 0x120000u, 0x1F0003u}}; return true;
    case DescriptorKind::Reserve: *out = {0x1F0001u, {0x20001u, 0x20000u, 0x120000u, 0x1F0001u}}; return true;
    case DescriptorKind::Port: *out = {0x1F0001u, {0x20001u, 0x20001u, 0x120000u, 0x1F0001u}}; return true;
    // (a shared Direct3D resource or fence: DXGI_SHARED_RESOURCE_READ is GENERIC_READ, DXGI_SHARED_RESOURCE_WRITE the one specific right, 1)
    case DescriptorKind::DxgSharedResource: case DescriptorKind::DxgSharedSync: *out = {0x1F0001u, {0x120000u, 0x120001u, 0x120000u, 0x1F0001u}}; return true;
    case DescriptorKind::IoCompletion: *out = {0x1F0003u, {0x120001u, 0x120002u, 0x120000u, 0x1F0003u}}; return true;
    case DescriptorKind::DebugObject: *out = {0x1F000Fu, {0x20001u, 0x20002u, 0x120000u, 0x1F000Fu}}; return true;
    case DescriptorKind::File: case DescriptorKind::Directory: case DescriptorKind::Pipe: *out = {0x1F01FFu, {0x120089u, 0x120116u, 0x1200A0u, 0x1F01FFu}}; return true;
    default: return false;
  }
}

// The rights a handle to a synchronization object can have: the object's own ("query state", and "modify state" for all but mutexes), the standard ones and SYNCHRONIZE.
// Generic requests are mapped to them; what is asked for that is not among them is refused. `granted` gets what the handle will hold.
constexpr uint32_t kAccessDeniedStatus = 0xC0000022u, kPrivilegeNotHeld = 0xC0000061u, kSynchronize = 0x100000u, kMaximumAllowed = 0x2000000u, kAccessSystemSecurity = 0x1000000u;
uint32_t map_sync_access(ObjectKind kind, uint32_t desired, bool opening, uint32_t* granted) {
  const bool modifiable = kind != ObjectKind::Mutex;
  const uint32_t all = 0x1F0001u | (modifiable ? 2u : 0u);
  if (kind != ObjectKind::Event && kind != ObjectKind::Mutex && kind != ObjectKind::Semaphore && kind != ObjectKind::Timer && kind != ObjectKind::KeyedEvent) {
    if (opening && (desired & ~0x01000000u) == 0) [[unlikely]] return kAccessDeniedStatus;      // an open (or a create that finds the object) asking for no rights is refused
    *granted = all;
    return kSuccess;
  }
  uint32_t access = desired;
  if (access & 0x80000000u) access |= 0x20001u;      // GENERIC_READ
  if (access & 0x40000000u) access |= modifiable ? 0x20002u : 0x20000u;      // GENERIC_WRITE
  if (access & 0x20000000u) access |= 0x120000u;      // GENERIC_EXECUTE
  if (access & 0x10000000u) access |= all;      // GENERIC_ALL
  access &= ~0xF0000000u;
  if (access & kMaximumAllowed) access = all;
  if (access & kAccessSystemSecurity) return kPrivilegeNotHeld;
  if (opening && access == 0) return kAccessDeniedStatus;
  if (!opening && access == 0) access = all;      // (a creator that asks for nothing gets everything)
  if (access & ~all) return kAccessDeniedStatus;
  *granted = access;
  return kSuccess;
}
// Records on a new handle which of the rights it does not carry.
void restrict_handle(Process& p, uint64_t handle_at, uint32_t granted, ObjectKind kind) {
  uint64_t handle = 0, slot = 0;
  if (!p.read_user_u64(handle_at, &handle) || !slot_of(handle, &slot)) return;
  const bool modifiable = kind != ObjectKind::Mutex;
  (void)modifiable;
  p.files().set_denied_access(slot, ~granted);
}
// Does the handle (a slot) hold the rights?
bool handle_allows(Process& p, uint64_t handle, uint32_t rights) {
  uint64_t slot = 0;
  return !slot_of(handle, &slot) || (p.files().denied_access(slot) & rights) == 0;
}

// The rights asked for in a duplicate, with the generic ones as the specific ones of the kind (MAXIMUM_ALLOWED asks for all).
uint32_t mapped_access(DescriptorKind kind, uint32_t desired) {
  KindAccess a;
  if (!kind_access(kind, &a)) return desired;
  uint32_t mapped = a.mapping.map(desired);
  if (desired & 0x02000000u) mapped = a.valid;
  return mapped & ~uint32_t{0x02000000u};
}

// The descriptor kept for an object limits what the calling thread may have of it: *desired becomes what it gets (MAXIMUM_ALLOWED asks for all the descriptor allows). 0, or why not.
uint32_t restrict_by_descriptor(Process& p, uint32_t id, DescriptorKind kind, uint32_t* desired) {
  if (const uint32_t gate = impersonation_gate(p)) return gate;
  ObjectManager* objects = system_objects();
  KindAccess a;
  if (!objects || !objects->allocator() || !kind_access(kind, &a)) return kSuccess;
  char key[16];
  const uint32_t n = ObjectManager::object_key('s', id, key);
  const uint32_t size = objects->security_size(StringView(key, n));
  if (size == 0) return kSuccess;
  ByteBuffer sd(*objects->allocator());
  if (!sd.put_zeros(size) || objects->security_get(StringView(key, n), sd.writable_view()) != size) return kAccessDeniedStatus;
  uint32_t granted = 0, status = 0;
  if (!caller_may(p, sd.view(), *desired, a.mapping, &granted, &status)) return status ? status : kAccessDeniedStatus;
  if (*desired & kMaximumAllowed) *desired = granted;
  return kSuccess;
}

// The same for a program other than the caller: its own token (the one of the process) decides.
uint32_t object_access_for_process(uint64_t pid, uint32_t id, DescriptorKind kind, uint32_t desired, uint32_t* granted) {
  ObjectManager* objects = system_objects();
  KindAccess a;
  if (!objects || !objects->allocator() || !kind_access(kind, &a)) return kSuccess;
  char key[16];
  const uint32_t n = ObjectManager::object_key('s', id, key);
  const uint32_t size = objects->security_size(StringView(key, n));
  if (size == 0) return kSuccess;
  ByteBuffer sd(*objects->allocator()), blob(*objects->allocator());
  if (!sd.put_zeros(size) || objects->security_get(StringView(key, n), sd.writable_view()) != size) return kAccessDeniedStatus;
  security::TokenView token;
  if (!process_token_blob(pid, blob) || !token.parse(blob.view())) return kSuccess;
  const security::CheckResult result = security::access_check(sd.view(), token, desired, a.mapping);
  *granted = result.granted;
  return result.status == 0 ? kSuccess : (result.status ? result.status : kAccessDeniedStatus);
}

// Makes the object (or finds the one with the name). `text` is kept with it (a directory's path, a link's target).
uint32_t create_object(Process& p, const SyscallRequest& r, ObjectKind kind, bool manual_reset, bool state, int32_t initial, int32_t maximum, StringView text = StringView(), bool collide = true) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  if (!p.write_user_u64(r.args[0], 0)) return kAccessViolation;      // (no handle, until there is one)
  Named n(work_allocator(p));
  if (const uint32_t status = resolve_name(p, *objects, r.args[2], true, kind == ObjectKind::SymbolicLink, &n)) return status;
  uint8_t object_flags[4] = {};
  if (r.args[2] != 0 && !p.read_user(r.args[2] + 24, ByteView(object_flags, 4))) [[unlikely]] return kAccessViolation;
  // OBJ_PERMANENT needs SeCreatePermanentPrivilege, which no program here holds (as NtMakePermanentObject answers): objects always go with their last handle.
  if (object_flags[0] & 0x10u) [[unlikely]] return kPrivilegeNotHeld;
  const bool directory_or_link = n.exists() == objpath::EntryKind::Directory || n.exists() == objpath::EntryKind::Link;
  const bool same_kind = (kind == ObjectKind::Directory && n.exists() == objpath::EntryKind::Directory) || (kind == ObjectKind::SymbolicLink && n.exists() == objpath::EntryKind::Link);
  if (directory_or_link && !same_kind) return kTypeMismatch;
  if (n.exists() == objpath::EntryKind::Object && n.res.entry.object_kind != uint8_t(kind)) return kTypeMismatch;
  uint32_t granted = 0;
  if (const uint32_t denied = map_sync_access(kind, uint32_t(r.args[1]), false, &granted)) return denied;
  const uint64_t owner = p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id();
  if (kind == ObjectKind::Directory && !n.anonymous) text = n.res.path.view();      // (a directory keeps its path: names below it are walked from there)
  ObjectManager::Created c;
  if (same_kind && n.res.entry.builtin) {      // a directory or link that is always there: a handle to it, as an object that has no name of its own
    if (collide && !n.openif) return objpath::kStatusNameCollision;
    c = objects->create(kind, StringView(), false, false, 0, 0, owner, n.res.entry.text.view());
    if (c.id != 0) c.status = kNameExistsStatus;
  } else {
    c = objects->create(kind, n.flat(), manual_reset, state, initial, maximum, owner, text);
  }
  if (c.id == 0) return c.status;
  if (collide && c.status == kNameExistsStatus && !n.openif) { objects->release(c.id); return objpath::kStatusNameCollision; }
  if (c.status == kNameExistsStatus && !(same_kind && n.res.entry.builtin)) {      // an object that was there is opened: the rights are checked as an open checks them (none asked for is refused)
    uint32_t wanted = uint32_t(r.args[1]);
    if (const uint32_t refused = restrict_by_descriptor(p, c.id, descriptor_kind_of(kind), &wanted)) [[unlikely]] { objects->release(c.id); return refused; }
    if (const uint32_t denied = map_sync_access(kind, wanted, true, &granted)) [[unlikely]] { objects->release(c.id); return denied; }
  }
  if (kind == ObjectKind::SymbolicLink && c.status == kNameExistsStatus) c.status = kSuccess;      // (a link that was there is opened, and that is not told)
  const uint32_t given = give_handle(p, *objects, kind, c.id, r.args[0], c.status, wants_inherit(p, r.args[2]));
  if (given == kSuccess || given == c.status) restrict_handle(p, r.args[0], granted, kind);
  return given;
}

uint32_t open_object(Process& p, const SyscallRequest& r, ObjectKind kind) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  if (!p.write_user_u64(r.args[0], 0)) return kAccessViolation;
  Named n(work_allocator(p));
  if (const uint32_t status = resolve_name(p, *objects, r.args[2], false, kind == ObjectKind::SymbolicLink, &n)) return status;
  uint32_t granted = 0, wanted = uint32_t(r.args[1]);
  ObjectManager::Created c;
  if (n.same_object != 0) {      // an empty name below a handle: a new handle to the object of that handle, if it is of the kind asked for
    if ((kind != ObjectKind::Directory && kind != ObjectKind::SymbolicLink) || n.same_kind != descriptor_kind_of(kind)) return kTypeMismatch;      // (only these two are opened by an empty name below themselves)
    objects->add_ref(n.same_object);
    c.id = n.same_object;
  } else {
  const objpath::EntryKind want = kind == ObjectKind::Directory ? objpath::EntryKind::Directory : kind == ObjectKind::SymbolicLink ? objpath::EntryKind::Link : objpath::EntryKind::Object;
  if (n.res.entry.kind == objpath::EntryKind::None) return objpath::kStatusNameNotFound;
  if (n.res.entry.kind != want || (want == objpath::EntryKind::Object && n.res.entry.object_kind != uint8_t(kind))) return kTypeMismatch;
  if (n.res.entry.builtin) {      // (a handle to a place that is always there)
    const bool root_dir = kind == ObjectKind::Directory;
    c = objects->create(kind, StringView(), false, false, 0, 0, 0, root_dir ? n.res.path.view() : n.res.entry.text.view());
  } else {
    c = objects->open(kind, n.flat());
  }
  }
  if (c.id == 0) return c.status;
  if (const uint32_t refused = restrict_by_descriptor(p, c.id, descriptor_kind_of(kind), &wanted)) { objects->release(c.id); return refused; }
  if (const uint32_t denied = map_sync_access(kind, wanted, true, &granted)) { objects->release(c.id); return denied; }
  const uint32_t given = give_handle(p, *objects, kind, c.id, r.args[0], kSuccess, wants_inherit(p, r.args[2]));
  if (given == kSuccess) restrict_handle(p, r.args[0], granted, kind);
  return given;
}

// The object a handle names, of the kind asked for. 0 if it is none.
uint32_t object_of(Process& p, uint64_t handle, DescriptorKind kind) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) != kind) return 0;
  return uint32_t(p.files().token(slot));
}

// Why a handle is no use for a call: it names an object of another kind (STATUS_OBJECT_TYPE_MISMATCH) or no object (STATUS_INVALID_HANDLE).
uint32_t bad_object_status(Process& p, uint64_t handle) {
  uint64_t slot = 0;
  if (handle == ~uint64_t{0} || handle == ~uint64_t{1}) return kTypeMismatch;
  return slot_of(handle, &slot) && p.files().kind(slot) != DescriptorKind::Closed ? kTypeMismatch : kInvalidHandle;
}

uint32_t put_previous(Process& p, uint64_t address, int32_t value) {
  if (address == 0) return kSuccess;
  const uint8_t raw[4] = {uint8_t(value), uint8_t(value >> 8), uint8_t(value >> 16), uint8_t(value >> 24)};
  return p.write_user(address, ConstByteView(raw, 4)) ? kSuccess : kAccessViolation;
}

// What can be waited for.
struct Waitable {
  enum Type { Invalid, Thread, Object, Mailslot, Never, Pipe, Always } type = Invalid;
  uint64_t thread = 0;      // (Mailslot: the descriptor slot)
  uint32_t object = 0;
};

bool resolve(Process& p, uint64_t handle, Waitable* w) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot)) return false;
  const DescriptorKind k = p.files().kind(slot);
  if (k == DescriptorKind::Thread) {
    if (p.files().denied_access(slot) & 0x100000u) return false;
    w->type = Waitable::Thread;
    w->thread = p.files().token(slot);
    return true;
  }
  if (k == DescriptorKind::Pipe) { w->type = Waitable::Pipe; w->thread = slot; return true; }      // (a pipe handle is signalled, as a file object with no call under way is)
  if (k == DescriptorKind::Mailslot) { w->type = Waitable::Mailslot; w->thread = slot; return true; }
  if (k == DescriptorKind::Directory) if (const OpenObject* o = p.files().object(slot); o && o->change_watch != 0) {      // a directory with a watch: its object is the file object's state
    w->type = Waitable::Object;      // (reset while NtNotifyChangeDirectoryFile is under way, set when one without an event of its own ends)
    w->object = o->change_watch;
    return true;
  }
  if (k == DescriptorKind::File || k == DescriptorKind::Directory || k == DescriptorKind::ConsoleInput || k == DescriptorKind::ConsoleOutput || k == DescriptorKind::ConsoleError ||
      k == DescriptorKind::Null || k == DescriptorKind::Zero || k == DescriptorKind::Random) {      // a file object is signalled when no call on it is under way
    w->type = Waitable::Always;
    return true;
  }
  if (k == DescriptorKind::DxgSharedResource || k == DescriptorKind::DxgSharedSync) return false;      // (not dispatcher objects: nothing to wait for)
  if (is_object_kind(k)) {
    if (p.files().denied_access(slot) & 0x100000u) return false;      // (no SYNCHRONIZE right)
    w->type = Waitable::Object;
    w->object = uint32_t(p.files().token(slot));
    return true;
  }
  return false;
}

uint64_t timeout_ns_of(Process& p, uint64_t pointer, bool* fault) {
  *fault = false;
  if (pointer == 0) return ~uint64_t{0};
  uint64_t raw = 0;
  if (!p.read_user_u64(pointer, &raw)) { *fault = true; return 0; }
  if (int64_t(raw) < 0) {
    const uint64_t units = uint64_t(0) - raw;
    return units > ~uint64_t{0} / 100 ? ~uint64_t{0} : units * 100;
  }
  const uint64_t now = p.host().realtime_ns() / 100 + kUnixToNt;
  return raw > now ? (raw - now) * 100 : 0;
}

// Waits until one (any) or all of the items are ready, or the time is up. Returns the NTSTATUS of the wait: the index of the item that ended it (all: 0), plus 0x80 if it
// was an abandoned mutex; STATUS_TIMEOUT; STATUS_ALERTED when the process is told to stop.
uint32_t wait_for(Process& p, const Waitable* items, uint32_t count, bool all, uint64_t timeout_ns, bool alertable = false) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  ISystemSync& sync = objects->sync();
  IProcessRuntime* runtime = p.runtime();
  const uint64_t waiter = runtime ? runtime->current_thread_id() : p.main_thread_id();
  const uint64_t started = p.host().monotonic_ns();
  auto ready = [&](uint32_t i) {
    if (items[i].type == Waitable::Thread) {
      Process::ThreadRecord* t = p.find_thread(items[i].thread);
      return !t || t->finished;
    }
    if (items[i].type == Waitable::Never) return false;
    if (items[i].type == Waitable::Always) return true;
    if (items[i].type == Waitable::Pipe) return !pipe_handle_gone_locked(p, items[i].thread);
    if (items[i].type == Waitable::Mailslot) return mailslot_read_ready_locked(p, items[i].thread);
    return objects->ready_locked(items[i].object, waiter);
  };
  sync.lock();
  // The objects are waited for from here to the return: one whose last handle is closed meanwhile stays (it is not freed, and its slot not given to a new object)
  // until this thread has stopped looking at it, as NT keeps a reference for the length of a wait.
  for (uint32_t i = 0; i < count; ++i) if (items[i].type == Waitable::Object) objects->waiting_locked(items[i].object, 1);
  auto leave = [&](uint32_t status) {      // (with the system lock held; it is let go)
    for (uint32_t i = 0; i < count; ++i) if (items[i].type == Waitable::Object) objects->waiting_locked(items[i].object, -1);
    sync.unlock();
    return status;
  };
  for (;;) {
    if (objects->io_ready() != 0) { sync.unlock(); io_reap(p); sync.lock(); }      // (calls that finished while this one waited are applied to the program: a wait for their event ends)
    if (alertable && runtime) {      // an APC queued for this thread (or a timer of its that fired) ends the wait; the caller's library runs it
      ObjectManager::TimerApc fired[8];
      uint32_t fired_count = 0;
      objects->take_timer_apcs_locked(waiter, fired, 8, &fired_count);
      Process::ThreadRecord* me = p.find_thread(waiter);
      for (uint32_t i = 0; me && i < fired_count; ++i) Process::queue_apc(*me, Process::ThreadRecord::Apc{fired[i].routine, fired[i].context, fired[i].time & 0xFFFFFFFFu, fired[i].time >> 32});
      if (me && me->apc_count > 0) return leave(kUserApc);
      if (me && me->alert_pending) { me->alert_pending = false; return leave(kAlerted); }      // (NtAlertThread)
    }
    int64_t chosen = -1;
    if (all) {
      bool every = true;
      for (uint32_t i = 0; i < count && every; ++i) every = ready(i);
      if (every) chosen = 0;
    } else {
      for (uint32_t i = 0; i < count; ++i) if (ready(i)) { chosen = i; break; }
    }
    if (chosen >= 0) {
      uint32_t status = kSuccess + uint32_t(chosen);
      for (uint32_t i = all ? 0 : uint32_t(chosen); i < (all ? count : uint32_t(chosen) + 1); ++i) {
        if (items[i].type != Waitable::Object) continue;
        bool abandoned = false;
        objects->acquire_locked(items[i].object, waiter, &abandoned);
        if (abandoned && status < kAbandonedWait0) status = kAbandonedWait0 + i;
      }
      leave(status);
      for (uint32_t i = all ? 0 : uint32_t(chosen); i < (all ? count : uint32_t(chosen) + 1); ++i) {
        if (items[i].type == Waitable::Mailslot && mailslot_complete_read(p, items[i].thread) != kSuccess) return kAccessViolation;      // (the read the wait was for)
      }
      return status;
    }
    if (timeout_ns == 0) return leave(kTimeout);
    uint64_t left = ~uint64_t{0};
    if (timeout_ns != ~uint64_t{0}) {
      const uint64_t used = p.host().monotonic_ns() - started;
      if (used >= timeout_ns) return leave(kTimeout);
      left = timeout_ns - used;
    }
    if (p.exited() || (runtime && runtime->interrupted())) return leave(kAlerted);
    if (runtime && runtime->park_wanted()) {      // asked to suspend while it waits: it stops here (its registers can be had) and goes on waiting when it is resumed
      sync.unlock();      // (only then: dropping the lock here would let a wake-up fall between the look above and the wait below)
      const int parked = runtime->park_point();
      sync.lock();
      if (parked == 2) return leave(kAlerted);
      continue;      // (look again: anything may have changed while the lock was let go)
    }
    {      // wake up when a timer that is waited for (or one that will queue an APC) is due
      const uint64_t now = sync.now_ns();
      uint64_t due = alertable ? objects->thread_timer_deadline_locked(waiter) : ~uint64_t{0};
      for (uint32_t i = 0; i < count; ++i) if (items[i].type == Waitable::Object) { const uint64_t d = objects->timer_deadline_locked(items[i].object); if (d < due) due = d; }
      if (due != ~uint64_t{0}) {
        const uint64_t until = due > now ? due - now : 0;
        if (until < left) left = until;
      }
    }
    if (runtime) runtime->unlock();      // the process's other threads go on while this one waits (the system lock stays held until the wait begins)
    else p.host().yield();
    sync.wait(left);
    sync.unlock();      // (never wait for the process's lock with the system's held)
    if (runtime) runtime->lock();
    sync.lock();
  }
}

}  // namespace

// The rights a handle holds: those of its kind it was not denied, or for a file or directory what it was opened for (SystemHandleInformation lists them).
uint32_t handle_granted_access(Process& p, uint64_t slot) {
  const DescriptorKind kind = p.files().kind(slot);
  KindAccess rights;
  if (!kind_access(kind, &rights)) return 0x001F0FFFu & ~p.files().denied_access(slot);
  uint32_t granted = rights.valid & ~p.files().denied_access(slot);
  if (kind == DescriptorKind::File || kind == DescriptorKind::Directory) if (const OpenObject* opened = p.files().object(slot)) if (opened->granted_access != 0xFFFFFFFFu && !(opened->granted_access & 0x02000000u))
    granted = rights.mapping.map(opened->granted_access) & rights.valid & ~p.files().denied_access(slot);      // (MAXIMUM_ALLOWED: everything the kind has)
  return granted;
}

// Ports (WindowsPorts.cpp). A port is an object of the manager like the others; these three make one by its OBJECT_ATTRIBUTES, find one by a UNICODE_STRING name, and give
// the process a handle for an object it holds a reference of.
uint32_t port_create_object(Process& p, uint64_t handle_at, uint64_t attributes, uint32_t* id) {
  SyscallRequest forward;
  forward.args[0] = handle_at;
  forward.args[1] = 0x1F0001;
  forward.args[2] = attributes;
  if (const uint32_t status = create_object(p, forward, ObjectKind::Port, false, false, 0, 0, StringView(), true)) return status;
  uint64_t handle = 0, slot = 0;
  if (!p.read_user_u64(handle_at, &handle) || !slot_of(handle, &slot)) return kAccessViolation;
  *id = uint32_t(p.files().token(slot));
  return kSuccess;
}
uint32_t port_find_by_name(Process& p, uint64_t unicode_name, uint32_t* id) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  String name(work_allocator(p));
  if (const uint32_t status = read_unicode_string(p, unicode_name, &name)) return status;
  if (name.empty()) return kNameInvalid;
  objpath::ResolveRequest request;
  request.case_insensitive = true;
  request.name_given = true;
  request.name = name.view();
  ManagerLookup lookup(*objects);
  objpath::Resolved res(work_allocator(p));
  objpath::resolve(lookup, request, &res);
  if (res.status != kSuccess) return res.status;
  if (res.entry.kind == objpath::EntryKind::None) return objpath::kStatusNameNotFound;
  if (res.entry.kind != objpath::EntryKind::Object || res.entry.object_kind != uint8_t(ObjectKind::Port)) return kTypeMismatch;
  const ObjectManager::Created c = objects->open(ObjectKind::Port, res.flat.view());
  if (c.id == 0) return c.status;
  *id = c.id;
  return kSuccess;
}
uint32_t port_give_handle(Process& p, uint32_t id, uint64_t handle_at) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  return give_handle(p, *objects, ObjectKind::Port, id, handle_at, kSuccess, false);
}
uint32_t port_object_of(Process& p, uint64_t handle, uint32_t* id) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (p.files().kind(slot) != DescriptorKind::Port) return kTypeMismatch;
  *id = uint32_t(p.files().token(slot));
  return kSuccess;
}
// A port object without a name, for the communication ports a connection makes; the caller holds the reference the call gives.
uint32_t port_make_anonymous(uint32_t* id) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  const ObjectManager::Created c = objects->create(ObjectKind::Port, StringView(), false, false, 0, 0, 0);
  if (c.id == 0) return c.status;
  *id = c.id;
  return kSuccess;
}

// NtCreateEvent(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, EVENT_TYPE (0: notification = manual reset, 1: synchronization = auto reset), BOOLEAN InitialState)
uint32_t nt_create_event(Process& p, const SyscallRequest& r) {
  uint64_t initial = 0;
  if (!argument(p, r, 4, &initial)) return kAccessViolation;
  const uint32_t type = uint32_t(r.args[3]);
  if (type > 1) return kInvalidParameter;
  return create_object(p, r, ObjectKind::Event, type == 0, (initial & 0xFF) != 0, 0, 0);
}
uint32_t nt_open_event(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::Event); }

uint32_t nt_set_event(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  if (!handle_allows(p, r.args[0], 2)) return kAccessDeniedStatus;
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Event);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  int32_t previous = 0;
  const uint32_t status = objects->set_event(id, &previous);
  return status != kSuccess ? status : put_previous(p, r.args[1], previous);
}
uint32_t nt_reset_event(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  if (!handle_allows(p, r.args[0], 2)) return kAccessDeniedStatus;
  // FindNextChangeNotification is this same call on a ChangeNotification handle (see ObjectManager::reset_event): both are "stays signalled until told
  // otherwise" handles with nothing else to resetting them.
  uint32_t id = object_of(p, r.args[0], DescriptorKind::Event);
  if (!id) id = object_of(p, r.args[0], DescriptorKind::ChangeNotification);
  if (!id) return kInvalidHandle;
  int32_t previous = 0;
  const uint32_t status = objects->reset_event(id, &previous);
  return status != kSuccess ? status : put_previous(p, r.args[1], previous);
}
uint32_t nt_pulse_event(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  if (!handle_allows(p, r.args[0], 2)) return kAccessDeniedStatus;
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Event);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  int32_t previous = 0;
  const uint32_t status = objects->pulse_event(id, &previous);
  return status != kSuccess ? status : put_previous(p, r.args[1], previous);
}

// NtCreateMutant(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, BOOLEAN InitialOwner)
uint32_t nt_create_mutant(Process& p, const SyscallRequest& r) { return create_object(p, r, ObjectKind::Mutex, false, (r.args[3] & 0xFF) != 0, 0, 0); }
uint32_t nt_open_mutant(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::Mutex); }
uint32_t nt_release_mutant(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Mutex);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  int32_t previous = 0;
  const uint32_t status = objects->release_mutex(id, p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id(), &previous);
  return status != kSuccess ? status : put_previous(p, r.args[1], 1 - previous);      // (the count of a mutant: 1 when free, one less for each time it is held)
}

// NtCreateSemaphore(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, LONG InitialCount, LONG MaximumCount)
uint32_t nt_create_semaphore(Process& p, const SyscallRequest& r) {
  uint64_t maximum = 0;
  if (!argument(p, r, 4, &maximum)) return kAccessViolation;
  const int32_t initial = int32_t(uint32_t(r.args[3])), most = int32_t(uint32_t(maximum));
  if (most <= 0 || initial < 0 || initial > most) [[unlikely]] {      // (the counts are checked before the name is looked at, as Windows does)
    if (!p.write_user_u64(r.args[0], 0)) return kAccessViolation;
    return kInvalidParameter;
  }
  return create_object(p, r, ObjectKind::Semaphore, false, false, int32_t(uint32_t(r.args[3])), int32_t(uint32_t(maximum)));
}
uint32_t nt_open_semaphore(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::Semaphore); }
uint32_t nt_release_semaphore(Process& p, const SyscallRequest& r) {
  if (!handle_allows(p, r.args[0], 2)) return kAccessDeniedStatus;
  ObjectManager* objects = system_objects();
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Semaphore);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  int32_t previous = 0;
  const uint32_t status = objects->release_semaphore(id, int32_t(uint32_t(r.args[1])), &previous);
  return status != kSuccess ? status : put_previous(p, r.args[2], previous);
}

uint32_t nt_wait_for_single_object(Process& p, const SyscallRequest& r) {
  Waitable w;
  if (r.args[0] == ~uint64_t{0} || r.args[0] == ~uint64_t{1}) w.type = Waitable::Never;      // the pseudo handles of the running process and thread: signalled when it ends, and it is running
  else if (!resolve(p, r.args[0], &w)) {
    uint64_t slot = 0;
    if (slot_of(r.args[0], &slot) && (is_object_kind(p.files().kind(slot)) || p.files().kind(slot) == DescriptorKind::Thread) && (p.files().denied_access(slot) & 0x100000u)) return kAccessDeniedStatus;      // (no SYNCHRONIZE right)
    return slot_of(r.args[0], &slot) && p.files().kind(slot) != DescriptorKind::Closed ? kTypeMismatch : kInvalidHandle;
  }
  bool fault = false;
  const uint64_t timeout = timeout_ns_of(p, r.args[2], &fault);
  if (fault) return kAccessViolation;
  return wait_for(p, &w, 1, false, timeout, (r.args[1] & 0xFF) != 0);
}

uint32_t nt_wait_for_multiple_objects(Process& p, const SyscallRequest& r) {
  uint64_t timeout_at = 0;
  if (!argument(p, r, 4, &timeout_at)) return kAccessViolation;
  const uint32_t count = uint32_t(r.args[0]);
  const uint32_t type = uint32_t(r.args[2]);
  if (count == 0 || count > kMaxWait || type > 1) return kInvalidParameter;
  Waitable items[kMaxWait];
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t handle = 0;
    if (!p.read_user_u64(r.args[1] + 8 * uint64_t{i}, &handle)) return kAccessViolation;
    if (!resolve(p, handle, &items[i])) return kInvalidHandle;
    for (uint32_t j = 0; type == 0 && j < i; ++j) {      // (a wait for all of them cannot be for the same object twice; a wait for any can)
      if (items[j].type == items[i].type && items[j].thread == items[i].thread && items[j].object == items[i].object) return 0xC0000030u;      // STATUS_INVALID_PARAMETER_MIX
    }
  }
  bool fault = false;
  const uint64_t timeout = timeout_ns_of(p, timeout_at, &fault);
  if (fault) return kAccessViolation;
  return wait_for(p, items, count, type == 0, timeout, (r.args[3] & 0xFF) != 0);
}

// Kinds whose handles another program can be given by sharing the open object (a file or directory with its position and I/O port, a device) and the token's use count
// (sockets, keys, mailslots): what CreateProcess inheritance shares too. Not threads (a thread handle names a thread of its own program) nor console handles.
static bool shares_open_object(DescriptorKind k) {
  return k == DescriptorKind::File || k == DescriptorKind::Directory || k == DescriptorKind::Null || k == DescriptorKind::Zero || k == DescriptorKind::Random || k == DescriptorKind::Socket ||
         k == DescriptorKind::Mailslot || k == DescriptorKind::Key || k == DescriptorKind::UnixSocket || k == DescriptorKind::MountManager;
}

// The handle in source_slot of this process, given to another running program (a process object handle names it). `object`: the open object of a kind that
// shares_open_object (the caller holds the token's use for the new handle).
uint32_t give_object_handle_in(Process& target, uint32_t kind, uint64_t token, uint32_t denied, bool inherit, uint64_t* handle, const SharedPointer<OpenObject>& object) {
  const int64_t copy = shares_open_object(DescriptorKind(kind)) ? target.files().install(DescriptorKind(kind), object, token) : target.files().open_token(DescriptorKind(kind), token);
  if (copy < 0) return kNoResources;
  target.files().set_denied_access(uint64_t(copy), denied);
  target.files().set_handle_flags(uint64_t(copy), inherit, false);
  *handle = (uint64_t(copy) + 1) * 4;
  return kSuccess;
}

uint32_t take_object_handle_from(Process& source, IProcessRuntime::RemoteOp& op) {
  uint64_t slot = 0;
  if (!slot_of(op.address, &slot) || source.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  const DescriptorKind kind = source.files().kind(slot);
  const uint64_t token = source.files().token(slot);
  if (kind != DescriptorKind::Pipe && !is_object_kind(kind) && !shares_open_object(kind)) return kNotImplemented;      // (the kinds with a count in the object manager, the pipes' ends, shared open objects)
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  op.type = uint32_t(kind);
  op.argument = token;
  op.protect = source.files().denied_access(slot);
  if (shares_open_object(kind)) { op.object = source.files().shared_object(slot); descriptor_token_add(kind, token); }
  else if (kind == DescriptorKind::Pipe) pipe_token_add(token);
  else objects->add_ref(uint32_t(token));
  if (op.suspended && !source.files().protected_from_close(slot)) source.close_descriptor(slot);      // DUPLICATE_CLOSE_SOURCE
  return kSuccess;
}

namespace {

// NtDuplicateObject from a program other than the caller into the caller.
uint32_t duplicate_from_other(Process& p, const SyscallRequest& r, uint64_t target_at, uint64_t desired_access, uint64_t attributes, uint64_t options) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) return kInvalidHandle;
  if (exited) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
  if (!p.runtime()) return kNotImplemented;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::TakeHandle;
  op.address = r.args[1];
  op.suspended = (options & 1) != 0;
  const uint32_t status = p.runtime()->remote_operation(pid, op);
  if (status != kSuccess) [[unlikely]] return status;
  if (!(options & 2) && caller_reduced(p) && is_object_kind(DescriptorKind(op.type))) {      // a thread that impersonates is held to the descriptor of the object
    KindAccess a;
    if (kind_access(DescriptorKind(op.type), &a) && (mapped_access(DescriptorKind(op.type), uint32_t(desired_access)) & a.valid & op.protect)) {
      if (ObjectManager* objects = system_objects()) objects->release(uint32_t(op.argument));
      return kAccessDeniedStatus;
    }
  }
  const uint32_t denied = ((options & 2) || shares_open_object(DescriptorKind(op.type))) ? op.protect : (op.protect | ~mapped_access(DescriptorKind(op.type), uint32_t(desired_access)));      // (a file keeps its rights, as a copy in the same program does)
  uint64_t handle = 0;
  uint32_t given = give_object_handle_in(p, op.type, op.argument, denied, (options & 4) ? false : (attributes & 2) != 0, &handle, op.object);
  if (given == kSuccess && target_at != 0 && !p.write_user_u64(target_at, handle)) { p.close_descriptor(handle / 4 - 1); return kAccessViolation; }
  if (given != kSuccess) {      // (the count the other program made for the copy)
    if (shares_open_object(DescriptorKind(op.type))) descriptor_token_release(DescriptorKind(op.type), op.argument);
    else if (DescriptorKind(op.type) == DescriptorKind::Pipe) pipe_token_release(op.argument);
    else if (ObjectManager* objects = system_objects()) objects->release(uint32_t(op.argument));
  }
  return given;
}

// NtDuplicateObject into a program other than the caller (only the kinds of the object manager, which count their references).
// A handle of one other program copied into a third (or the same other) program: taken out of the first, then put into the second.
uint32_t duplicate_between_others(Process& p, const SyscallRequest& r, uint64_t target_at, uint64_t desired_access, uint64_t attributes, uint64_t options) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t source_pid = 0, target_pid = 0;
  if (!process_handle_info(p, r.args[0], &exited, &code, &source_pid) || exited) return kInvalidHandle;
  if (!process_handle_info(p, r.args[2], &exited, &code, &target_pid) || exited) return kInvalidHandle;
  if (!p.runtime()) return kNotImplemented;
  IProcessRuntime::RemoteOp take;
  take.kind = IProcessRuntime::RemoteOp::TakeHandle;
  take.address = r.args[1];
  take.suspended = (options & 1) != 0;
  if (const uint32_t status = p.runtime()->remote_operation(source_pid, take)) return status;
  ObjectManager* objects = system_objects();
  auto drop_take = [&]() {      // (the use the source program's side made for the copy)
    if (DescriptorKind(take.type) == DescriptorKind::Pipe) pipe_token_release(take.argument);
    else if (shares_open_object(DescriptorKind(take.type))) descriptor_token_release(DescriptorKind(take.type), take.argument);
    else if (objects) objects->release(uint32_t(take.argument));
  };
  if (!objects) { drop_take(); return kNotImplemented; }
  if (!(options & 2) && caller_is_impersonating(p) && caller_reduced(p)) {
    KindAccess a;
    if (kind_access(DescriptorKind(take.type), &a) && (mapped_access(DescriptorKind(take.type), uint32_t(desired_access)) & a.valid & take.protect)) { drop_take(); return kAccessDeniedStatus; }
  }
  IProcessRuntime::RemoteOp put;
  put.kind = IProcessRuntime::RemoteOp::Duplicate;
  put.type = take.type;
  put.argument = take.argument;
  put.protect = ((options & 2) || shares_open_object(DescriptorKind(take.type))) ? take.protect : (take.protect | ~mapped_access(DescriptorKind(take.type), uint32_t(desired_access)));
  put.suspended = (options & 4) ? false : (attributes & 2) != 0;
  put.object = take.object;
  const uint32_t status = p.runtime()->remote_operation(target_pid, put);
  if (status != kSuccess) [[unlikely]] { drop_take(); return status; }
  if (target_at != 0 && !p.write_user_u64(target_at, put.address)) return kAccessViolation;
  return kSuccess;
}

uint32_t duplicate_to_other(Process& p, const SyscallRequest& r, uint64_t target_at, uint64_t desired_access, uint64_t attributes, uint64_t options) {
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, r.args[2], &exited, &code, &pid)) return kInvalidHandle;
  if (exited) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
  if (!p.runtime()) return kNotImplemented;
  uint64_t slot = 0;
  if (!slot_of(r.args[1], &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  const DescriptorKind kind = p.files().kind(slot);
  ObjectManager* objects = system_objects();
  const bool pipe = kind == DescriptorKind::Pipe;      // (a pipe handle is copied with its token: the other program holds the end too)
  const bool shared = shares_open_object(kind);       // (a file, directory, socket...: the other program's handle shares the open object)
  if ((!is_object_kind(kind) && !pipe && !shared) || !objects) return kNotImplemented;
  const uint64_t token = p.files().token(slot);
  const uint32_t id = uint32_t(token);
  const uint32_t original = p.files().denied_access(slot);
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::Duplicate;
  op.type = uint32_t(kind);
  op.argument = (pipe || shared) ? token : id;
  if (shared) op.object = p.files().shared_object(slot);
  op.protect = ((options & 2) || shared) ? original : (original | ~mapped_access(kind, uint32_t(desired_access)));
  if (!(options & 2)) {      // a program that runs under a restricted token only gets the rights the handle holds
    ByteBuffer blob(*objects->allocator());
    security::TokenView token;
    KindAccess a;
    if (process_token_blob(pid, blob) && token.parse(blob.view()) && token.is_reduced() && kind_access(kind, &a) &&
        (mapped_access(kind, uint32_t(desired_access)) & a.valid & original)) return kAccessDeniedStatus;
  }
  op.suspended = (options & 4) ? p.files().inheritable(slot) : (attributes & 2) != 0;
  if (shared) descriptor_token_add(kind, token); else if (pipe) pipe_token_add(token); else objects->add_ref(id);
  const uint32_t status = p.runtime()->remote_operation(pid, op);
  if (status != kSuccess) [[unlikely]] { if (shared) descriptor_token_release(kind, token); else if (pipe) pipe_token_release(token); else objects->release(id); return status; }
  if (target_at != 0 && !p.write_user_u64(target_at, op.address)) return kAccessViolation;      // (the copy stays, as the handle was already made)
  if (options & 1) p.close_descriptor(slot);      // DUPLICATE_CLOSE_SOURCE
  return kSuccess;
}

}  // namespace

uint32_t nt_duplicate_object(Process& p, const SyscallRequest& r) {
  uint64_t target_at = r.args[3], options = 0, attributes = 0;
  uint64_t desired_access = 0;
  if (!argument(p, r, 4, &desired_access) || !argument(p, r, 5, &attributes) || !argument(p, r, 6, &options)) return kAccessViolation;
  if (target_at != 0 && !p.write_user_u64(target_at, 0)) [[unlikely]] return kAccessViolation;      // (*TargetHandle is 0 whenever the call fails)
  const bool source_here = names_own_process(p, r.args[0]);
  const bool target_here = names_own_process(p, r.args[2]);
  if (!source_here) return target_here ? duplicate_from_other(p, r, target_at, desired_access, attributes, options) : duplicate_between_others(p, r, target_at, desired_access, attributes, options);
  if (!target_here) return duplicate_to_other(p, r, target_at, desired_access, attributes, options);
  if (r.args[1] == ~uint64_t{1}) {      // the pseudo handle of the calling thread becomes a real handle to it
    const uint64_t self = p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id();
    if (!p.find_thread(self)) return kInvalidHandle;
    const int64_t slot_for_thread = p.files().open_token(DescriptorKind::Thread, self);
    if (slot_for_thread < 0) return kNoResources;
    if (target_at != 0 && !p.write_user_u64(target_at, (uint64_t(slot_for_thread) + 1) * 4)) {
      p.close_descriptor(uint64_t(slot_for_thread));
      return kAccessViolation;
    }
    return kSuccess;
  }
  if (r.args[1] == ~uint64_t{0}) {      // the pseudo handle of this process becomes a real handle to it
    // Rights that no process has (the reserved bits 21-23 and 26-27) cannot be asked for: STATUS_ACCESS_DENIED.
    if (!(options & 2) && (uint32_t(desired_access) & ~(0x1FFFFFu | 0x01000000u | 0x02000000u | 0xF0000000u))) [[unlikely]] return kAccessDeniedStatus;
    ObjectManager* objects = system_objects();
    if (!objects) return kNotImplemented;
    const ObjectManager::Created c = objects->open_process(p.id(), true);
    if (c.id == 0) return c.status;
    const int64_t slot_for_process = p.files().open_token(DescriptorKind::Process, c.id);
    if (slot_for_process < 0) { objects->release(c.id); return kNoResources; }
    if (target_at != 0 && !p.write_user_u64(target_at, (uint64_t(slot_for_process) + 1) * 4)) {
      p.close_descriptor(uint64_t(slot_for_process));
      return kAccessViolation;
    }
    p.files().set_handle_flags(uint64_t(slot_for_process), (options & 4) ? false : (attributes & 2) != 0, false);      // (the pseudo handle has no attributes to keep)
    return kSuccess;
  }
  uint64_t slot = 0;
  if (!slot_of(r.args[1], &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (!(options & 2) && p.files().kind(slot) == DescriptorKind::File) {      // a file handle cannot be copied with rights the original does not have
    if (const OpenObject* opened = p.files().object(slot)) {
      auto map_file_access = [](uint32_t a) {
        if (a & 0x80000000u) a |= 0x120089u;      // GENERIC_READ
        if (a & 0x40000000u) a |= 0x120116u;      // GENERIC_WRITE
        if (a & 0x20000000u) a |= 0x1200A0u;      // GENERIC_EXECUTE
        if (a & 0x10000000u) a |= 0x1F01FFu;      // GENERIC_ALL
        return a & ~0xF0000000u;
      };
      if (map_file_access(uint32_t(desired_access)) & ~map_file_access(opened->granted_access)) return 0xC0000022u;      // STATUS_ACCESS_DENIED
    }
  }
  if ((options & 1) && !p.files().protected_from_close(slot)) {      // DUPLICATE_CLOSE_SOURCE into this very process: the source goes first, so the handle keeps its number
    if (target_at != 0 && !p.write_user_u64(target_at, r.args[1])) return kAccessViolation;
    const uint32_t original = p.files().denied_access(slot);
    p.files().set_denied_access(slot, (options & 2) ? original : (p.files().kind(slot) == DescriptorKind::File || p.files().kind(slot) == DescriptorKind::Directory ? original : 0u) | ~mapped_access(p.files().kind(slot), uint32_t(desired_access)));
    p.files().set_handle_flags(slot, (options & 4) ? p.files().inheritable(slot) : (attributes & 2) != 0, (options & 4) != 0 && p.files().protected_from_close(slot));
    return kSuccess;
  }
  if (!(options & 2) && caller_reduced(p)) {      // a thread that impersonates may not copy a handle with more rights than the handle holds
    KindAccess a;
    if (kind_access(p.files().kind(slot), &a) && (mapped_access(p.files().kind(slot), uint32_t(desired_access)) & a.valid & p.files().denied_access(slot))) return kAccessDeniedStatus;
  }
  if (!(options & 2) && p.files().kind(slot) == DescriptorKind::Process) {      // more rights to a process than its handle holds: what its descriptor allows
    bool exited = false;
    uint32_t code = 0;
    uint64_t pid = 0;
    ObjectManager* objects = system_objects();
    uint32_t granted = 0;
    if (objects && objects->query_process(uint32_t(p.files().token(slot)), &exited, &code, &pid) && pid < (uint64_t{1} << 20)) {
      KindAccess a;
      if (kind_access(DescriptorKind::Process, &a) && (mapped_access(DescriptorKind::Process, uint32_t(desired_access)) & a.valid & p.files().denied_access(slot)))
        if (const uint32_t refused = open_with_descriptor(p, 'p', pid, uint32_t(desired_access), kProcessMapping, &granted)) return refused;
    }
  }
  if (!(options & 2) && !(desired_access & kMaximumAllowed) && p.files().kind(slot) == DescriptorKind::Section) {
    // A section handle asked for with rights its source does not have: only what the section's descriptor grants (Windows checks the object then). Without one here the
    // rights stay those of the source: Chromium tells a read-only region from a writable one this way (its sections have an empty DACL, which grants nothing more).
    const uint32_t more = mapped_access(DescriptorKind::Section, uint32_t(desired_access)) & p.files().denied_access(slot) & ~uint32_t{0x02000000u};
    if (more) {
      uint32_t wanted = uint32_t(desired_access);
      char key[16];
      ObjectManager* objects = system_objects();
      const uint32_t n = ObjectManager::object_key('s', uint32_t(p.files().token(slot)), key);
      if (!objects || objects->security_size(StringView(key, n)) == 0) return kAccessDeniedStatus;
      if (const uint32_t refused = restrict_by_descriptor(p, uint32_t(p.files().token(slot)), DescriptorKind::Section, &wanted)) return refused;
    }
  }
  const int64_t copy = p.files().duplicate(slot, 0);
  if (copy < 0) return kNoResources;
  if (is_object_kind(p.files().kind(slot))) if (ObjectManager* objects = system_objects()) objects->add_ref(uint32_t(p.files().token(slot)));
  if (p.files().kind(slot) == DescriptorKind::Pipe) pipe_token_add(p.files().token(slot));
  if (p.files().kind(slot) == DescriptorKind::Socket) socket_token_add(p.files().token(slot));
  if (p.files().kind(slot) == DescriptorKind::UnixSocket) descriptor_token_add(DescriptorKind::UnixSocket, p.files().token(slot));
  if (p.files().kind(slot) == DescriptorKind::Mailslot) mailslot_token_add(p.files().token(slot));
  if (p.files().kind(slot) == DescriptorKind::Key) key_token_add(p.files().token(slot));
  if (target_at != 0 && !p.write_user_u64(target_at, (uint64_t(copy) + 1) * 4)) {
    p.close_descriptor(uint64_t(copy));
    return kAccessViolation;
  }
  {      // DUPLICATE_SAME_ACCESS keeps the rights; otherwise the copy has the ones asked for (the rights of a section are the ones MapViewOfFile checks)
    const uint32_t original = p.files().denied_access(slot);
    p.files().set_denied_access(uint64_t(copy), (options & 2) ? original : (p.files().kind(slot) == DescriptorKind::File || p.files().kind(slot) == DescriptorKind::Directory ? original : 0u) | ~mapped_access(p.files().kind(slot), uint32_t(desired_access)));
  }
  const bool same = (options & 4) != 0;      // DUPLICATE_SAME_ATTRIBUTES; otherwise the handle is inheritable if the attributes say OBJ_INHERIT
  p.files().set_handle_flags(uint64_t(copy), same ? p.files().inheritable(slot) : (attributes & 2) != 0, same && p.files().protected_from_close(slot));
  if ((options & 1) && !p.files().protected_from_close(slot)) p.close_descriptor(slot);      // DUPLICATE_CLOSE_SOURCE (a handle that cannot be closed stays)
  return kSuccess;
}

// NtDelayExecution: a sleep that ends early when the thread or its program is ended, and, alertable, for an APC or an alert.
uint32_t delay_execution(Process& p, uint64_t nanoseconds, bool alertable) {
  // (the wait of the objects, for nothing: it ends at the time, or early for whatever ends any wait - the thread or program ended, its job ended
  // (TerminateJobObject wakes the objects' waiters, not a sleep of the program's own), a suspension parks it - and when alertable for an APC or an alert)
  const uint32_t status = wait_for(p, nullptr, 0, false, nanoseconds, alertable);
  return status == kTimeout ? kSuccess : status;
}

uint32_t nt_alert_thread_by_thread_id(Process& p, const SyscallRequest& r) {
  Process::ThreadRecord* record = p.find_thread(r.args[0]);
  if (!record) {      // not a thread of this program: one of another program is there, but not to be alerted from here
    const uint64_t owner = r.args[0] & (kRemoteThreadIdLimit - 1);
    IProcessRuntime* runtime = p.runtime();
    if (r.args[0] != 0 && owner != p.id() && runtime && runtime->process_exists(owner)) {
      IProcessRuntime::RemoteOp check;
      check.kind = IProcessRuntime::RemoteOp::ThreadStatus;
      check.thread_id = r.args[0];
      if (runtime->remote_operation(owner, check) == kSuccess) return 0xC0000022u;      // STATUS_ACCESS_DENIED
    }
    // A thread of another program that has ended (its program too, maybe) is still there while a handle keeps its object, as the one CreateProcess gave out.
    ObjectManager* objects = system_objects();
    if (r.args[0] != 0 && owner != p.id() && is_thread_id(r.args[0]) && objects) {
      const ObjectManager::Created kept = objects->open_process(r.args[0], false);
      if (kept.id != 0) {
        objects->release(kept.id);
        return 0xC0000022u;
      }
    }
    return 0xC000000Bu;      // STATUS_INVALID_CID
  }
  if (record->finished) return kSuccess;      // (a thread that ended, while a handle keeps it: there is nobody to wake, and Windows says so)
  record->alerted = true;
  if (p.runtime()) p.runtime()->notify();
  if (ObjectManager* objects = system_objects()) objects->notify();
  return kSuccess;
}

uint32_t nt_wait_for_alert_by_thread_id(Process& p, const SyscallRequest& r) {
  bool fault = false;
  const uint64_t timeout = timeout_ns_of(p, r.args[1], &fault);
  if (fault) return kAccessViolation;
  Process::ThreadRecord* me = p.find_thread(p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id());
  if (!me) return kInvalidHandle;
  return wait_until(p, timeout, [&]() -> uint64_t {
    if (!me->alerted) return kWaitPending;
    me->alerted = false;
    return 0x101u;      // STATUS_ALERTED
  });
}

// NtSignalAndWaitForSingleObject(SignalHandle, WaitHandle, Alertable, Timeout): sets the event / releases the mutex or semaphore, then waits (one step to the others).
uint32_t nt_signal_and_wait(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  uint64_t slot = 0;
  if (!slot_of(r.args[0], &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  const uint32_t id = uint32_t(p.files().token(slot));
  int32_t previous = 0;
  uint32_t status = kInvalidHandle;
  switch (p.files().kind(slot)) {
    case DescriptorKind::Event: status = objects->set_event(id, &previous); break;
    case DescriptorKind::Mutex: status = objects->release_mutex(id, p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id(), &previous); break;
    case DescriptorKind::Semaphore: status = objects->release_semaphore(id, 1, &previous); break;
    default: return kTypeMismatch;
  }
  if (status != kSuccess) return status;
  Waitable w;
  if (!resolve(p, r.args[1], &w)) return kInvalidHandle;
  bool fault = false;
  const uint64_t timeout = timeout_ns_of(p, r.args[3], &fault);
  if (fault) return kAccessViolation;
  return wait_for(p, &w, 1, false, timeout, (r.args[2] & 0xFF) != 0);
}

// NtCreateTimer(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, TIMER_TYPE (0: notification, 1: synchronization)) and NtOpenTimer(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES).
uint32_t nt_create_timer(Process& p, const SyscallRequest& r) {
  const uint32_t type = uint32_t(r.args[3]);
  if (type > 1) return kInvalidParameter;
  return create_object(p, r, ObjectKind::Timer, type == 0, false, 0, 0);
}
uint32_t nt_open_timer(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::Timer); }

// NtSetTimer(Handle, PLARGE_INTEGER DueTime (negative: relative, 100 ns), PTIMER_APC_ROUTINE, PVOID Context, BOOLEAN ResumeTimer, LONG Period (ms), PBOOLEAN PreviousState)
uint32_t nt_set_timer(Process& p, const SyscallRequest& r) {
  if (!handle_allows(p, r.args[0], 2)) return kAccessDeniedStatus;
  uint64_t resume = 0, period = 0, previous_at = 0;
  if (!argument(p, r, 4, &resume) || !argument(p, r, 5, &period) || !argument(p, r, 6, &previous_at)) return kAccessViolation;
  ObjectManager* objects = system_objects();
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Timer);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  uint64_t raw = 0;
  if (r.args[1] == 0 || !p.read_user_u64(r.args[1], &raw)) return kAccessViolation;
  const int32_t period_ms = int32_t(uint32_t(period));
  if (period_ms < 0) return kInvalidParameter;
  uint64_t delay_ns = 0;
  if (int64_t(raw) < 0) {
    const uint64_t units = uint64_t(0) - raw;
    delay_ns = units > ~uint64_t{0} / 100 ? ~uint64_t{0} / 2 : units * 100;
  } else {
    const uint64_t now = p.host().realtime_ns() / 100 + kUnixToNt;
    delay_ns = raw > now ? (raw - now) * 100 : 0;
  }
  const uint64_t due = objects->sync().now_ns() + delay_ns;
  bool was = false;
  const uint32_t status = objects->set_timer(id, due, uint64_t(period_ms) * 1000000ull, p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id(), r.args[2], r.args[3], &was);
  if (status != kSuccess) [[unlikely]] return status;
  if (previous_at != 0) { const uint8_t v = was ? 1 : 0; if (!p.write_user(previous_at, ConstByteView(&v, 1))) return kAccessViolation; }
  return kSuccess;
}
uint32_t nt_cancel_timer(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  if (r.args[1] != 0 && !p.user_writable(r.args[1], 1)) [[unlikely]] return kAccessViolation;      // (CurrentState is probed before the handle is looked at, as on Windows)
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Timer);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  bool was = false;
  const uint32_t status = objects->cancel_timer(id, &was);
  if (status != kSuccess) [[unlikely]] return status;
  if (r.args[1] != 0) { const uint8_t v = was ? 1 : 0; if (!p.write_user(r.args[1], ConstByteView(&v, 1))) return kAccessViolation; }
  return kSuccess;
}
// NtQueryTimer(Handle, TimerBasicInformation = 0, Buffer, Length, ReturnLength): { LARGE_INTEGER RemainingTime; BOOLEAN TimerState }
uint32_t nt_query_timer(Process& p, const SyscallRequest& r) {
  uint64_t returned = 0;
  if (!argument(p, r, 4, &returned)) return kAccessViolation;
  ObjectManager* objects = system_objects();
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Timer);
  if (!objects || !id) return objects ? bad_object_status(p, r.args[0]) : kNotImplemented;
  if (uint32_t(r.args[1]) != 0) return 0xC0000003u;
  if (uint32_t(r.args[3]) < 16) return 0xC0000004u;
  uint64_t remaining = 0;
  bool signaled = false;
  const uint32_t status = objects->query_timer(id, &remaining, &signaled);
  if (status != kSuccess) [[unlikely]] return status;
  uint8_t out[16] = {};
  const uint64_t units = remaining / 100;
  for (uint32_t i = 0; i < 8; ++i) out[i] = uint8_t(units >> (8 * i));
  out[8] = signaled ? 1 : 0;
  if (!p.write_user(r.args[2], ConstByteView(out, 16))) return kAccessViolation;
  if (returned != 0 && !p.write_user_u32(returned, 16)) return kAccessViolation;
  return kSuccess;
}

// ---- sections (CreateFileMapping, MapViewOfFile)

namespace {

constexpr uint32_t kPageReadOnly = 0x02, kPageReadWrite = 0x04, kPageWriteCopy = 0x08, kPageExecute = 0x10, kPageExecuteRead = 0x20, kPageExecuteReadWrite = 0x40,
                   kPageExecuteWriteCopy = 0x80;
constexpr uint32_t kStatusSectionProtection = 0xC000004Eu, kStatusConflictingAddresses = 0xC0000018u, kStatusNotMappedView = 0xC0000019u;

// The permissions of a PAGE_* constant; `valid` is false for a constant that is none of them. PAGE_NOACCESS is valid (a view that cannot be touched).
uint8_t protection_of_page(uint32_t page, bool* private_copy, bool* valid = nullptr) {
  if (valid) *valid = page == 0x01 || page == kPageReadOnly || page == kPageReadWrite || page == kPageWriteCopy || page == kPageExecute || page == kPageExecuteRead || page == kPageExecuteReadWrite || page == kPageExecuteWriteCopy;
  *private_copy = page == kPageWriteCopy || page == kPageExecuteWriteCopy;
  uint8_t prot = 0;
  if (page == kPageReadOnly || page == kPageExecuteRead || page == kPageReadWrite || page == kPageWriteCopy || page == kPageExecuteReadWrite || page == kPageExecuteWriteCopy) prot |= kProtRead;
  if (page == kPageReadWrite || page == kPageExecuteReadWrite) prot |= kProtWrite;      // (a copy-on-write page is written to only after AddressSpace::break_copy_on_write)
  if (page == kPageExecute || page == kPageExecuteRead || page == kPageExecuteReadWrite || page == kPageExecuteWriteCopy) prot |= kProtExecute;
  return prot;
}

}  // namespace

// What NtCreateSection says about a file that is no image this OS can map: the status the headers call for (0 if the headers are fine).
uint32_t image_header_status(ConstByteView file) {
  auto le16 = [&](uint64_t at) -> uint32_t { return at <= file.size() && file.size() - at >= 2 ? uint32_t(file[at]) | (uint32_t(file[at + 1]) << 8) : 0; };
  auto le32 = [&](uint64_t at) -> uint64_t { return at <= file.size() && file.size() - at >= 4 ? uint64_t(le16(at)) | (uint64_t(le16(at + 2)) << 16) : ~uint64_t{0}; };
  if (file.size() < 0x40 || file[0] != 'M' || file[1] != 'Z') return 0xC000012Fu;      // STATUS_INVALID_IMAGE_NOT_MZ
  const uint64_t nt = le32(0x3C);
  if (nt > file.size() || file.size() - nt < 4) return 0xC0000130u;      // STATUS_INVALID_IMAGE_PROTECT
  if (le16(nt) == 0x454E) {      // "NE": a 16-bit program
    if (nt + 54 >= file.size()) return 0xC000011Bu;
    const uint8_t type = file[nt + 54];      // ne_exetyp
    return type == 2 ? 0xC0000131u : type == 5 ? 0xC0000130u : 0xC000011Bu;      // WIN_16, PROTECT (DOS 4), NE_FORMAT
  }
  if (le32(nt) != 0x4550) return 0xC0000130u;
  return 0;
}

// What NtCreateSection(SEC_IMAGE) says about the file: 0 for a PE32+ x86-64 or PE32 i386 image (the ones Windows maps on this CPU; `pe` is then parsed), else the NT status.
uint32_t image_section_status(ConstByteView file, exe::PeFile& pe) {
  if (const uint32_t header = image_header_status(file)) return header;
  if (!pe.parse(file)) return 0xC000007Bu;
  const bool good_pair = (pe.is_pe32_plus() && pe.machine() == exe::kPeMachineAmd64) || (!pe.is_pe32_plus() && pe.machine() == 0x14C);
  return good_pair ? 0 : 0xC000007Bu;
}

// NtCreateSection(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PLARGE_INTEGER MaximumSize, ULONG PageProtection, ULONG AllocationAttributes, HANDLE FileHandle): memory to map into
// address spaces, shared by name; with a file handle it is the file's contents (written back by FlushViewOfFile, when the last view goes and when the section does).
uint32_t section_rights(uint32_t access);
uint32_t nt_create_section(Process& p, const SyscallRequest& r) {
  uint64_t page_protection = 0, attributes = 0, file_handle = 0;
  if (!argument(p, r, 4, &page_protection) || !argument(p, r, 5, &attributes) || !argument(p, r, 6, &file_handle)) return kAccessViolation;
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  const uint32_t page = uint32_t(page_protection);
  const bool image_section = (uint32_t(attributes) & 0x1000000u) != 0;      // SEC_IMAGE
  bool copy = false;
  // (no access and execute-only data sections do not exist; an image section may be asked for as PAGE_EXECUTE, as Chromium's sandbox does for the DLLs a
  // renderer may load: its pages get their protection from the image)
  if (protection_of_page(page, &copy) == 0 || (page == kPageExecute && !image_section)) return kInvalidParameter;
  if (!p.write_user_u64(r.args[0], 0)) return kAccessViolation;
  Named named(work_allocator(p));
  if (const uint32_t status = resolve_name(p, *objects, r.args[2], true, false, &named)) return status;
  if (named.exists() == objpath::EntryKind::Directory || named.exists() == objpath::EntryKind::Link) return kTypeMismatch;
  uint64_t size = 0;
  if (r.args[3] != 0 && !p.read_user_u64(r.args[3], &size)) return kAccessViolation;
  filesystem::IFileSystem* fs = nullptr;
  String host(work_allocator(p));
  uint64_t file_size = 0;
  if (file_handle != 0 && file_handle != ~uint64_t{0}) {
    uint64_t slot = 0;
    if (!slot_of(file_handle, &slot) || p.files().kind(slot) != DescriptorKind::File) return kInvalidHandle;
    OpenObject* file = p.files().object(slot);
    if (!file || !p.files().host_path_of(file->path.view(), &host)) return kInvalidHandle;
    fs = p.files().file_system();
    // A file that cannot be read cannot be mapped; an image is mapped with execute access to its file (FILE_EXECUTE or GENERIC_EXECUTE) as well.
    const bool executable = image_section && (file->granted_access & (0x20u | 0x20000000u | 0x10000000u)) != 0;
    if ((!file->readable && !executable) || file->no_data_access) return 0xC0000022u;
    if (!file->writable && (page == kPageReadWrite || page == kPageExecuteReadWrite || page == kPageExecuteRead || page == kPageExecuteWriteCopy)) return 0xC0000022u;      // STATUS_ACCESS_DENIED
    file_size = p.files().size_of(*file);
    const bool section_writes = page == kPageReadWrite || page == kPageExecuteReadWrite;      // only a section that can be written grows the file
    if (size > file_size && !section_writes && !(uint32_t(attributes) & 0x1000000u)) return file->writable ? 0xC0000040u /* STATUS_SECTION_TOO_BIG */ : kStatusSectionProtection;
    if (size == 0 && file_size == 0) return (uint32_t(attributes) & 0x1000000u) ? 0xC0000020u /* STATUS_INVALID_FILE_FOR_SECTION */ : 0xC000011Eu /* STATUS_MAPPED_FILE_SIZE_ZERO */;
  } else if (size == 0) {
    return kInvalidParameter;
  }
  constexpr uint32_t kSecFile = 0x800000, kSecImage = 0x1000000, kSecReserve = 0x4000000, kSecCommit = 0x8000000, kSecNoCache = 0x10000000, kSecWriteCombine = 0x40000000, kSecLargePages = 0x80000000u;
  const uint32_t flags = uint32_t(attributes);
  if ((flags & kSecLargePages) || ((flags & kSecReserve) && (flags & kSecCommit))) return kInvalidParameter;
  if (flags & kSecImage) {      // an image section is a PE file; it takes none of the other flags
    if (flags & (kSecReserve | kSecCommit | kSecFile | kSecWriteCombine)) return kInvalidParameter;
    if (!fs) return 0xC000007Bu;      // STATUS_INVALID_IMAGE_FORMAT: there is no file
  }
  if ((flags & (kSecNoCache | kSecWriteCombine)) && !(flags & (kSecReserve | kSecCommit))) return kInvalidParameter;
  if (flags & kSecFile) return kInvalidParameter;
  uint32_t reported = flags & (kSecNoCache | kSecWriteCombine | kSecImage);
  if (fs) reported |= kSecFile;
  else reported |= (flags & kSecReserve) ? kSecReserve : kSecCommit;
  const ObjectManager::Created c = objects->create_section(named.flat(), (flags & kSecImage) ? 0 : size, page, reported, fs, host.view());
  if (c.id != 0 && c.status == kNameExistsStatus && !named.openif) { objects->release(c.id); return objpath::kStatusNameCollision; }
  if (c.id != 0 && c.status == kNameExistsStatus && (uint32_t(r.args[1]) & ~0x01000000u) == 0) [[unlikely]] {      // a section that was there is opened: asking for no rights is refused
    objects->release(c.id);
    return kAccessDeniedStatus;
  }
  if (c.id == 0) return (fs && c.status == kNoResources) ? 0xC0000040u /* STATUS_SECTION_TOO_BIG: more than can be held */ : c.status;
  if (fs && !(flags & kSecImage)) objects->section_set_reported_size(c.id, size != 0 ? size : file_size);      // (a section of a file has the size it was asked for, not the pages')
  if (fs && (flags & kSecReserve) && c.status != kNameExistsStatus) objects->section_set_extendable(c.id);      // (reserved views of it may reach past its end and extend it)
  if (flags & kSecImage) {      // the file has to be a PE image this OS can run
    uint8_t* image = nullptr;
    uint64_t image_size = 0;
    SharedMemory* owner = nullptr;
    exe::PeFile pe(work_allocator(p));
    ObjectManager::SectionInfo info;
    if (!objects->section_memory(c.id, &image, &image_size, &owner) || !objects->section_info(c.id, &info)) { objects->release(c.id); return 0xC000007Bu; }
    uint32_t header = image_section_status(ConstByteView(image, info.size), pe);
    if (header != 0) {
      objects->release(c.id);
      return header;
    }
    uint64_t image_rounded = 0;
    if (!AddressSpace::round_up(pe.size_of_image(), &image_rounded) || size > image_rounded) { objects->release(c.id); return 0xC0000040u; }      // STATUS_SECTION_TOO_BIG
    objects->section_set_reported_size(c.id, size != 0 ? size : image_rounded);
  }
  const uint32_t given = give_handle(p, *objects, ObjectKind::Section, c.id, r.args[0], c.status, wants_inherit(p, r.args[2]));
  uint64_t handle = 0, slot = 0;
  if ((given == kSuccess || given == c.status) && p.read_user_u64(r.args[0], &handle) && slot_of(handle, &slot)) p.files().set_denied_access(slot, ~section_rights(uint32_t(r.args[1])));      // (the handle holds the rights it was made for)
  return given;
}
// The rights an access mask asks for, with the generic ones spelled out (a section: query 1, write 2, read 4, execute 8, extend size 0x10).
uint32_t section_rights(uint32_t access) {
  if (access & 0x02000000u) return 0xF001Fu;      // MAXIMUM_ALLOWED
  if (access & 0x80000000u) access |= 0x20005u;   // GENERIC_READ
  if (access & 0x40000000u) access |= 0x20002u;   // GENERIC_WRITE
  if (access & 0x20000000u) access |= 0x20008u;   // GENERIC_EXECUTE
  if (access & 0x10000000u) access |= 0xF001Fu;   // GENERIC_ALL
  return access;
}
uint32_t nt_open_section(Process& p, const SyscallRequest& r) {
  const uint32_t status = open_object(p, r, ObjectKind::Section);
  uint64_t handle = 0, slot = 0;
  if (status == kSuccess && p.read_user_u64(r.args[0], &handle) && slot_of(handle, &slot)) p.files().set_denied_access(slot, ~section_rights(uint32_t(r.args[1])));
  return status;
}

namespace {
// SECTION_IMAGE_INFORMATION (64 bytes) of an image section: what the PE headers say, as NtQuerySection answers it.
uint32_t query_image_information(Process& p, const SyscallRequest& r, uint32_t id, const ObjectManager::SectionInfo& info, uint64_t length, uint64_t returned_at) {
  if (length < 64) return 0xC0000004u;
  if (!(info.attributes & 0x1000000u)) return length > (uint64_t{1} << 32) ? kAccessViolation : 0xC0000049u;      // STATUS_SECTION_NOT_IMAGE
  ObjectManager* objects = system_objects();
  uint8_t* storage = nullptr;
  uint64_t rounded = 0;
  SharedMemory* owner = nullptr;
  if (!objects->section_memory(id, &storage, &rounded, &owner)) return kInvalidHandle;
  exe::PeFile pe(work_allocator(p));
  if (!pe.parse(ConstByteView(storage, info.size))) return 0xC000007Bu;
  uint8_t out[64];
  describe_pe_image(pe, info.size, out, ConstByteView(storage, info.size));
  if (!p.write_user(r.args[2], ConstByteView(out, 64))) return kAccessViolation;
  if (returned_at != 0 && !p.write_user_u64(returned_at, 64)) return kAccessViolation;
  return kSuccess;
}
}  // namespace

// NtQuerySection(Section, SECTION_INFORMATION_CLASS, PVOID Buffer, SIZE_T Length, PSIZE_T ReturnLength): class 0, SECTION_BASIC_INFORMATION { BaseAddress; Attributes; Size }.
uint32_t nt_query_section(Process& p, const SyscallRequest& r) {
  uint64_t length = 0, returned_at = 0;
  if (!argument(p, r, 3, &length) || !argument(p, r, 4, &returned_at)) return kAccessViolation;
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  const uint32_t id = object_of(p, r.args[0], DescriptorKind::Section);
  if (!id) return kInvalidHandle;
  uint64_t slot = 0;
  if (slot_of(r.args[0], &slot) && (p.files().denied_access(slot) & 1)) return 0xC0000022u;      // SECTION_QUERY
  const uint32_t information_class = uint32_t(r.args[1]);
  if (information_class > 1) return 0xC0000003u;      // STATUS_INVALID_INFO_CLASS
  ObjectManager::SectionInfo info;
  if (!objects->section_info(id, &info)) return kInvalidHandle;
  if (information_class == 1) return query_image_information(p, r, id, info, length, returned_at);      // SectionImageInformation
  if (length < 24) return 0xC0000004u;      // STATUS_INFO_LENGTH_MISMATCH
  uint8_t out[24] = {};
  const uint64_t size = info.reported_size != 0 ? info.reported_size : (info.size + 4095) & ~uint64_t{4095};
  for (uint32_t i = 0; i < 4; ++i) out[8 + i] = uint8_t(info.attributes >> (8 * i));
  for (uint32_t i = 0; i < 8; ++i) out[16 + i] = uint8_t(size >> (8 * i));
  if (!p.write_user(r.args[2], ConstByteView(out, 24))) return kAccessViolation;
  if (returned_at != 0 && !p.write_user_u64(returned_at, 24)) return kAccessViolation;
  return kSuccess;
}
uint32_t nt_create_job_object(Process& p, const SyscallRequest& r) { return create_object(p, r, ObjectKind::Job, false, false, 0, 0); }
// NtCreateDebugObject(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG Flags): the flags are DEBUG_KILL_ON_CLOSE (1) only.
uint32_t nt_create_debug_object(Process& p, const SyscallRequest& r) {
  const uint32_t flags = uint32_t(r.args[3]);
  if (flags & ~uint32_t{1}) return kInvalidParameter;
  const uint32_t status = create_object(p, r, ObjectKind::DebugObject, false, false, 0, 0);
  if (status != kSuccess) [[unlikely]] return status;
  uint64_t handle = 0, slot = 0;
  if (p.read_user_u64(r.args[0], &handle) && slot_of(handle, &slot)) debug_note_created(uint32_t(p.files().token(slot)), flags);
  return status;
}
uint32_t nt_open_job_object(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::Job); }
// NtAllocateReserveObject(PHANDLE, POBJECT_ATTRIBUTES, MEMORY_RESERVE_TYPE: 0 user APC, 1 I/O completion)
uint32_t nt_allocate_reserve_object(Process& p, const SyscallRequest& r) {
  if (r.args[0] == 0 || !p.write_user_u64(r.args[0], 0)) [[unlikely]] return kAccessViolation;      // (the handle's place is checked first)
  if (uint32_t(r.args[2]) > 1) return kInvalidParameter;
  uint64_t name_at = 0;
  if (r.args[1] != 0 && !p.read_user_u64(r.args[1] + 16, &name_at)) [[unlikely]] return kAccessViolation;
  if (name_at != 0) [[unlikely]] return kNameInvalid;      // a reserve object has no name: STATUS_OBJECT_NAME_INVALID
  SyscallRequest forward = r;
  forward.args[2] = r.args[1];      // (create_object takes the attributes from the third argument)
  return create_object(p, forward, ObjectKind::Reserve, false, false, 0, int32_t(r.args[2]));
}
// The reserve object a handle names, for an APC that uses it (kSuccess and *id; STATUS_INVALID_HANDLE; STATUS_OBJECT_TYPE_MISMATCH; STATUS_INVALID_PARAMETER_2 when it is in use).
uint32_t reserve_take_handle(Process& p, uint64_t handle, uint32_t* id) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (p.files().kind(slot) != DescriptorKind::Reserve) return 0xC0000024u;
  ObjectManager* objects = system_objects();
  if (!objects) return kInvalidHandle;
  *id = uint32_t(p.files().token(slot));
  return objects->reserve_take(*id);
}
void reserve_give_back(uint32_t id) { if (ObjectManager* objects = system_objects()) objects->reserve_give_back(id); }
// Keyed events and I/O completion ports are made and found by name here; the waiting and queueing of them is not done yet.
uint32_t nt_create_keyed_event(Process& p, const SyscallRequest& r) { return r.args[3] != 0 ? kInvalidParameter : create_object(p, r, ObjectKind::KeyedEvent, false, false, 0, 0); }      // (PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG Flags)
uint32_t nt_open_keyed_event(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::KeyedEvent); }
uint32_t nt_create_io_completion(Process& p, const SyscallRequest& r) { return create_object(p, r, ObjectKind::IoCompletion, false, false, 0, 0); }      // (PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG Count)
uint32_t nt_open_io_completion(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::IoCompletion); }

// --- directories and symbolic links of the object namespace (see ObjectPath.hpp)
uint32_t nt_create_directory_object(Process& p, const SyscallRequest& r) { return create_object(p, r, ObjectKind::Directory, false, false, 0, 0, StringView(), true); }      // (PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES)
uint32_t nt_open_directory_object(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::Directory); }
uint32_t nt_open_symbolic_link_object(Process& p, const SyscallRequest& r) { return open_object(p, r, ObjectKind::SymbolicLink); }
// (PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PUNICODE_STRING LinkTarget)
uint32_t nt_create_symbolic_link_object(Process& p, const SyscallRequest& r) {
  uint8_t header[4];
  if (r.args[2] == 0 || r.args[3] == 0 || !p.read_user(r.args[3], ByteView(header, sizeof(header)))) return kAccessViolation;
  const uint32_t length = uint32_t(header[0]) | uint32_t(header[1]) << 8, maximum = uint32_t(header[2]) | uint32_t(header[3]) << 8;
  if (length == 0 || maximum < length) return kInvalidParameter;
  String target(work_allocator(p));
  if (const uint32_t status = read_unicode_string(p, r.args[3], &target)) return status;
  return create_object(p, r, ObjectKind::SymbolicLink, false, false, 0, 0, target.view(), true);
}

uint32_t typed_handle(Process& p, uint64_t handle, DescriptorKind kind, uint32_t* id) {
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (p.files().kind(slot) != kind) return kTypeMismatch;
  *id = uint32_t(p.files().token(slot));
  return kSuccess;
}

// NtQuerySymbolicLinkObject(Handle, PUNICODE_STRING LinkTarget, PULONG ReturnedLength): the target as the characters of the string (with an end mark the Length does not count).
uint32_t nt_query_symbolic_link_object(Process& p, const SyscallRequest& r) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  uint32_t id = 0;
  if (const uint32_t status = typed_handle(p, r.args[0], DescriptorKind::SymbolicLink, &id)) return status;
  String text(work_allocator(p));
  ByteBuffer units(work_allocator(p));
  if (!objects->object_text(id, &text) && !text.empty()) [[unlikely]] return kNoMemory;
  if (!append_utf16_units(text.view(), &units) || !units.put16(0)) [[unlikely]] return kNoMemory;      // (the characters and the end mark)
  const uint64_t full = units.size();
  if (full > 0xFFFF) [[unlikely]] return 0xC0000106u;      // STATUS_NAME_TOO_LONG: more than an UNICODE_STRING holds (never made so: the target was one)
  uint8_t header[16];
  if (!p.read_user(r.args[1], ByteView(header, sizeof(header)))) return kAccessViolation;
  const uint32_t maximum = uint32_t(header[2]) | uint32_t(header[3]) << 8;
  uint64_t buffer = 0;
  for (int i = 0; i < 8; ++i) buffer |= uint64_t{header[8 + i]} << (8 * i);
  if (r.args[2] != 0 && !p.write_user_u32(r.args[2], uint32_t(full))) return kAccessViolation;
  if (maximum < full) return 0xC0000023u;      // STATUS_BUFFER_TOO_SMALL
  if (!p.write_user(buffer, units.view())) return kAccessViolation;
  const uint64_t characters = full - 2;
  const uint8_t length[2] = {uint8_t(characters), uint8_t(characters >> 8)};
  return p.write_user(r.args[1], ConstByteView(length, 2)) ? kSuccess : kAccessViolation;
}

const char* object_type_name(ObjectKind kind) {
  switch (kind) {
    case ObjectKind::Event: return "Event";
    case ObjectKind::Mutex: return "Mutant";
    case ObjectKind::Semaphore: return "Semaphore";
    case ObjectKind::Process: return "Process";
    case ObjectKind::Timer: return "Timer";
    case ObjectKind::Section: return "Section";
    case ObjectKind::Job: return "Job";
    case ObjectKind::ChangeNotification: return "ChangeNotification";
    case ObjectKind::Mailslot: case ObjectKind::Pipe: return "File";
    case ObjectKind::DebugObject: return "DebugObject";
    case ObjectKind::Token: return "Token";
    case ObjectKind::KeyedEvent: return "KeyedEvent";
    case ObjectKind::IoCompletion: return "IoCompletion";
    case ObjectKind::Reserve: return "UserApcReserve";
    case ObjectKind::Directory: return "Directory";
    case ObjectKind::SymbolicLink: return "SymbolicLink";
    case ObjectKind::Port: return "ALPC Port";
    case ObjectKind::DxgSharedResource: return "DxgkSharedResource";
    case ObjectKind::DxgSharedSync: return "DxgkSharedSyncObject";
    default: return "Object";
  }
}

// NtQueryDirectoryObject(Handle, Buffer, Length, ReturnSingleEntry, RestartScan, Context, ReturnLength): DIRECTORY_BASIC_INFORMATION entries (name, type name), then an empty
// entry, then the characters. `*Context` is the number of the entry to give next.
uint32_t nt_query_directory_object(Process& p, const SyscallRequest& r) {
  constexpr uint32_t kEntry = 32, kNoMoreEntries = 0x8000001Au, kMoreEntries = 0x105u, kBufferTooSmall = 0xC0000023u;
  uint64_t single_at = 0, restart_at = 0, context_at = 0, returned_at = 0;
  if (!argument(p, r, 3, &single_at) || !argument(p, r, 4, &restart_at) || !argument(p, r, 5, &context_at) || !argument(p, r, 6, &returned_at)) return kAccessViolation;
  const bool single = (single_at & 0xFF) != 0, restart = (restart_at & 0xFF) != 0;
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  uint32_t id = 0;
  if (const uint32_t status = typed_handle(p, r.args[0], DescriptorKind::ObjectDirectory, &id)) return status;
  uint8_t raw[4];
  if (context_at == 0 || !p.read_user(context_at, ByteView(raw, 4))) return kAccessViolation;
  const uint32_t context = uint32_t(raw[0]) | uint32_t(raw[1]) << 8 | uint32_t(raw[2]) << 16 | uint32_t(raw[3]) << 24;
  const uint64_t length = uint32_t(r.args[2]);
  const uint32_t start = restart ? 0 : context;
  allocators::IAllocator& allocator = work_allocator(p);
  String dir_text(allocator), flat(allocator);
  bool have_dir = false;
  if (objects->object_text(id, &dir_text)) {
    objpath::Path path(allocator);
    have_dir = path.parse(dir_text.view()) && path.to_flat(&flat);
  }
  struct Item {
    explicit Item(allocators::IAllocator& a) : name(a), units(a) {}
    String name;
    ObjectKind kind = ObjectKind::None;
    ByteBuffer units;      // the name in UTF-16LE
    StringView type;
  };
  bool out_of_memory = false;
  auto fetch = [&](uint32_t index, Item* item) {
    if (!have_dir || !objects->directory_child(flat.view(), index, &item->name, &item->kind)) return false;
    item->units.clear();
    if (!append_utf16_units(item->name.view(), &item->units)) [[unlikely]] { out_of_memory = true; return false; }
    item->type = StringView(object_type_name(item->kind));
    return true;
  };
  auto strings_of = [](const Item& item) { return uint64_t(item.units.size()) + 2 + 2 * item.type.size() + 2; };
  // How many entries fit: the entries and the empty one are kEntry bytes each, the characters follow.
  Item item(allocator);
  uint32_t count = 0;
  uint64_t string_bytes = 0, first_needed = 0;
  bool more = false;
  while (fetch(start + count, &item)) {
    if (count == 0) first_needed = 2 * kEntry + strings_of(item);
    if (uint64_t{kEntry} * (count + 2) + string_bytes + strings_of(item) > length) { more = true; break; }
    string_bytes += strings_of(item);
    ++count;
    if (single) break;
  }
  if (out_of_memory) [[unlikely]] return kNoMemory;
  auto set_context = [&](uint32_t value) {
    const uint8_t ctx[4] = {uint8_t(value), uint8_t(value >> 8), uint8_t(value >> 16), uint8_t(value >> 24)};
    return p.write_user(context_at, ConstByteView(ctx, 4));
  };
  ByteBuffer out(allocator);      // (what is given: the entries, the empty one, the characters)
  if (!out.put_zeros(uint64_t{kEntry} * (count + 1) + string_bytes)) [[unlikely]] return kNoMemory;
  if (count == 0) {      // nothing to give: the empty entry alone
    uint32_t status = kNoMoreEntries;
    if (more) {
      if (single) {
        if (returned_at != 0 && !p.write_user_u32(returned_at, first_needed > 0xFFFFFFFFu ? 0xFFFFFFFFu : uint32_t(first_needed))) return kAccessViolation;
        return kBufferTooSmall;
      }
      status = kMoreEntries;
    }
    if (length >= kEntry && !p.write_user(r.args[1], out.view().first(kEntry))) return kAccessViolation;
    if (returned_at != 0 && !p.write_user_u32(returned_at, kEntry)) return kAccessViolation;
    if (status == kMoreEntries && !set_context(start)) return kAccessViolation;
    return status;
  }
  const ByteView bytes = out.writable_view();
  auto put16 = [&](uint64_t at, uint32_t v) { bytes[at] = uint8_t(v); bytes[at + 1] = uint8_t(v >> 8); };
  auto put64 = [&](uint64_t at, uint64_t v) { for (uint32_t i = 0; i < 8; ++i) bytes[at + i] = uint8_t(v >> (8 * i)); };
  uint64_t used = uint64_t{kEntry} * (count + 1);
  for (uint32_t i = 0; i < count; ++i) {
    if (!fetch(start + i, &item)) return kBufferTooSmall;      // (the directory changed under us)
    const uint32_t name_bytes = uint32_t(item.units.size()), type_bytes = 2 * uint32_t(item.type.size());
    if (used + name_bytes + type_bytes + 4 > out.size()) return kBufferTooSmall;      // (the directory changed under us)
    put16(i * kEntry, name_bytes); put16(i * kEntry + 2, name_bytes + 2); put64(i * kEntry + 8, r.args[1] + used);
    bytes.subview(used, name_bytes).copy_from(item.units.view());
    used += name_bytes + 2;
    put16(i * kEntry + 16, type_bytes); put16(i * kEntry + 18, type_bytes + 2); put64(i * kEntry + 24, r.args[1] + used);
    for (uint32_t k = 0; k < item.type.size(); ++k) put16(used + 2 * k, uint8_t(item.type[k]));
    used += type_bytes + 2;
  }
  if (!p.write_user(r.args[1], out.view().first(used))) return kAccessViolation;
  if (returned_at != 0 && !p.write_user_u32(returned_at, uint32_t(used))) return kAccessViolation;
  if (!set_context(start + count)) return kAccessViolation;
  return more && !single ? kMoreEntries : kSuccess;
}

namespace {

constexpr uint32_t kStatusMappedAlignment = 0xC0000220u, kStatusInvalidParameter4 = 0xC00000F2u, kStatusInvalidParameter9 = 0xC00000F7u, kStatusNoMemory = 0xC0000017u,
                   kStatusImageNotAtBase = 0x40000003u, kStatusNotSupported = 0xC00000BBu, kStatusImageMachineTypeMismatch = 0x4000000Eu;
constexpr uint64_t kViewGranularity = 0x10000, kUserLimit64 = 0x00007FFFFFFF0000ull;      // (lpMaximumApplicationAddress + 1)

// Where a view goes when the system chooses: the lowest free place on the allocation granularity (64 KiB) - a 32-bit program's from the bottom up, a 64-bit program's from
// the views' own area up - or with MEM_TOP_DOWN the highest; at or above `low` and below `high` (the zero bits' limit, or the address requirements of
// NtMapViewOfSectionEx) when they are given.
bool choose_view_place(AddressSpace& space, uint64_t bytes, uint64_t high, uint64_t low, bool top_down, uint64_t* out) {
  const uint64_t top = space.is_32bit() ? AddressSpace::kWindowsHighest32 : kUserLimit64;
  const uint64_t bottom = low > AddressSpace::kWindowsLowest ? low : AddressSpace::kWindowsLowest;
  if (high != 0 || low != 0 || top_down || space.is_32bit()) return space.find_free_in(bytes, bottom, high != 0 && high < top ? high : top, kViewGranularity, top_down, out);
  return space.find_free_in(bytes, 0x00007FF500000000ull, top, kViewGranularity, false, out) || space.find_free_in(bytes, AddressSpace::kWindowsLowest, top, kViewGranularity, false, out);
}

// A view of an image section: the PE file laid out as the loader would. The contents are those of the image relocated for the section's base (Windows relocates an image
// section once: for the base of its first view, or where that image is loaded already - `loaded_base`, see nt_map_view_of_section); the view goes to the preferred base if
// that is free, else somewhere else. A view at another place than the section's base keeps those contents and is STATUS_IMAGE_NOT_AT_BASE (a success: the loader relocates
// it), as is one that leaves out the start of the image: `offset` (on the 64 KiB granularity) makes the view show the image from there on. Every view has pages of its own,
// copy-on-write where the sections are writable.
uint32_t map_image_in(Process& target, uint32_t section_id, uint64_t offset, uint64_t* base_io, uint64_t* size_out, uint64_t high, uint64_t low, bool top_down, uint64_t loaded_base) {
  ObjectManager* objects = system_objects();
  AddressSpace* space = target.address_space();
  ObjectManager::SectionInfo info;
  uint8_t* file_bytes = nullptr;
  uint64_t stored = 0;
  SharedMemory* owner = nullptr;
  if (!objects || !space) [[unlikely]] return kNotImplemented;
  if (!objects->section_info(section_id, &info) || !objects->section_memory(section_id, &file_bytes, &stored, &owner)) [[unlikely]] return kInvalidHandle;
  const uint64_t file_size = info.size;
  exe::PeFile pe(target.files().allocator());
  if (!pe.parse(ConstByteView(file_bytes, file_size))) [[unlikely]] return 0xC000007Bu;
  // A 64-bit program maps its own (x86-64) images, and 32-bit (i386) ones with the PE32 layout, which it cannot run: Windows maps those and says
  // STATUS_IMAGE_MACHINE_TYPE_MISMATCH (a success) unless the image has no code. A 32-bit program maps its own images.
  const bool own_kind = space->is_32bit() ? !pe.is_pe32_plus() && pe.machine() == exe::kPeMachineI386 : pe.is_pe32_plus() && pe.machine() == exe::kPeMachineAmd64;
  const bool foreign_32bit = !space->is_32bit() && !pe.is_pe32_plus() && pe.machine() == exe::kPeMachineI386;
  if (!pe.is_pe32_plus() && !own_kind && !foreign_32bit) [[unlikely]] return 0xC000007Bu;      // (a PE32+ image of another machine fails in map_pe_image)
  const bool machine_mismatch = foreign_32bit && pe_image_contains_code(pe);
  uint64_t rounded = 0;
  if (!AddressSpace::round_up(pe.size_of_image(), &rounded) || rounded == 0) [[unlikely]] return 0xC000007Bu;
  // A partial view: the section was made smaller than the image (its maximum size), or the caller asked for fewer bytes; the view ends there.
  uint64_t limit = rounded, wanted = 0;
  if (info.reported_size != 0 && info.reported_size < rounded && AddressSpace::round_up(info.reported_size, &limit) && limit > rounded) limit = rounded;
  if (offset >= limit) [[unlikely]] return kInvalidParameter;
  uint64_t length = limit - offset;
  if (*size_out != 0 && AddressSpace::round_up(*size_out, &wanted) && wanted < length) length = wanted;
  const uint64_t base = *base_io;
  uint64_t chosen = base != 0 ? base - offset : 0;
  if (base != 0) {
    if (base % kViewGranularity != 0 || base < offset) [[unlikely]] return kInvalidParameter;
  } else {
    chosen = pe.image_base();
    const bool fits = chosen != 0 && chosen % kViewGranularity == 0 && chosen < AddressSpace::kUserTop && chosen >= low && (high == 0 || (chosen < high && rounded <= high - chosen)) &&
                      offset == 0 && space->find_free(rounded, chosen, &chosen) && chosen == pe.image_base();
    if (!fits) {
      // (a 32-bit program's moved image from the top down, as Windows places them: the middle of its 2 GiB stays free)
      uint64_t at = 0;
      if (!choose_view_place(*space, rounded, high, low, top_down || space->is_32bit() || high != 0, &at)) [[unlikely]] return high != 0 || low != 0 ? kStatusNoMemory : kNoResources;
      chosen = at;
    }
  }
  const bool moved = chosen != pe.image_base();
  const bool dynamic_base = (pe.dll_characteristics() & 0x40) != 0;
  if (moved && (!pe.relocations_ok() || (pe.relocations().count() == 0 && !dynamic_base))) [[unlikely]] return kStatusConflictingAddresses;      // it cannot be moved
  // An image that is not linked for dynamic base keeps the contents of the file (its relocations are left to the loader); one that is, those for the section's base.
  uint64_t relocated_for = pe.image_base();
  if (dynamic_base) (void)objects->section_image_base(section_id, loaded_base != 0 ? loaded_base : chosen, &relocated_for);
  LoadedImage image;
  const LoadStatus loaded = map_pe_image(pe, ConstByteView(file_bytes, file_size), *space, chosen, false, &image, foreign_32bit);
  if (loaded != LoadStatus::Ok) [[unlikely]] {
    space->unmap_allocation(chosen);
    return loaded == LoadStatus::OutOfMemory ? kNoResources : (loaded == LoadStatus::Malformed ? kStatusConflictingAddresses : 0xC000007Bu);
  }
  if (relocated_for != pe.image_base()) {
    if (!apply_relocations(*space, pe, chosen, relocated_for - pe.image_base())) [[unlikely]] {
      space->unmap_allocation(chosen);
      return 0xC000007Bu;
    }
    record_image_base(*space, chosen, relocated_for);
  }
  describe_image_pages(*space, pe, chosen);
  // (the pieces before the offset and after the end of a partial view go; what is left is still one image)
  if ((offset != 0 && !space->unmap(chosen, offset)) || (offset + length < rounded && !space->unmap(chosen + offset + length, rounded - offset - length))) [[unlikely]] {
    space->unmap_allocation(chosen);
    return kNoResources;
  }
  *base_io = chosen + offset;
  *size_out = length;
  if (machine_mismatch) return kStatusImageMachineTypeMismatch;      // (it outranks STATUS_IMAGE_NOT_AT_BASE: the loader would not relocate it anyway)
  return chosen != relocated_for || offset != 0 ? kStatusImageNotAtBase : kSuccess;
}

// Where the image file behind section `id` is loaded already in process `pid` (its module of the same file name): the base an image section of that file is relocated for.
// 0 if it is not loaded there (or the section is not an image's).
uint64_t loaded_image_base(Process& p, uint64_t pid, uint32_t id) {
  ObjectManager* objects = system_objects();
  IProcessRuntime* runtime = p.runtime();
  ObjectManager::SectionInfo info;
  char file[40];
  if (!objects || !runtime || !objects->section_info(id, &info) || !(info.attributes & 0x1000000u) || !objects->section_file_name(id, file)) return 0;
  constexpr uint32_t kMaxModules = 64;
  IProcessRuntime::ModuleEntry modules[kMaxModules];
  const uint32_t count = runtime->list_modules(pid, modules, kMaxModules);
  for (uint32_t i = 0; i < count && i < kMaxModules; ++i) {
    const char* name = modules[i].name;
    uint32_t start = 0, length = 0;
    while (length < sizeof modules[i].name && name[length]) {
      if (name[length] == '/' || name[length] == '\\') start = length + 1;
      ++length;
    }
    uint32_t k = 0;
    bool same = true;
    for (; start + k < length && file[k]; ++k) {
      const char c = name[start + k];
      same &= char(c >= 'A' && c <= 'Z' ? c + 32 : c) == file[k];
    }
    if (same && start + k == length && file[k] == 0) return modules[i].base;
  }
  return 0;
}

// Where a view may go: the zero bits' limit (`high`, 0 for none) and the address requirements of NtMapViewOfSectionEx (`low`, `high`).
struct ViewLimits {
  uint64_t high = 0, low = 0;
  bool extended = false;      // (NtMapViewOfSectionEx: its errors are STATUS_INVALID_PARAMETER)
};

// What NtMapViewOfSection and NtMapViewOfSectionEx share: the section `section` mapped into `process_handle` at *base_at, from *offset_at (0: no offset), *size_at bytes.
uint32_t map_view_common(Process& p, uint64_t section, uint64_t process_handle, uint64_t base_at, uint64_t offset_at, uint64_t size_at, uint64_t type, uint64_t protect, const ViewLimits& limits) {
  ObjectManager* objects = system_objects();
  AddressSpace* space = p.address_space();
  if (!objects || !space) [[unlikely]] return kNotImplemented;
  bool remote = false;
  uint64_t pid = p.id();
  if (!names_own_process(p, process_handle)) {      // a process this one started (or another running program)
    bool exited = false;
    uint32_t code = 0;
    if (!process_handle_info(p, process_handle, &exited, &code, &pid)) [[unlikely]] return kInvalidHandle;
    if (exited) [[unlikely]] return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
    if (!p.runtime()) [[unlikely]] return kNotImplemented;
    remote = true;
  }
  const uint32_t id = object_of(p, section, DescriptorKind::Section);
  if (!id) [[unlikely]] return kInvalidHandle;
  ObjectManager::SectionInfo info;
  uint8_t* storage = nullptr;
  uint64_t rounded = 0;
  SharedMemory* owner = nullptr;
  if (!objects->section_info(id, &info) || !objects->section_memory(id, &storage, &rounded, &owner)) [[unlikely]] return kInvalidHandle;
  bool copy = false, valid = false;
  const uint32_t view_page = uint32_t(protect) ? uint32_t(protect) : kPageReadWrite;
  (void)protection_of_page(view_page, &copy, &valid);
  if (!valid) [[unlikely]] return kInvalidParameter;
  {      // what the view may do must be allowed by the section; a view that cannot be touched needs read access to the section
    const uint8_t wanted = page_access(view_page) ? page_access(view_page) : uint8_t{1};
    if (wanted & ~page_access(info.page ? info.page : kPageReadWrite)) [[unlikely]] return 0xC0000022u;      // STATUS_ACCESS_DENIED: the section was not opened for that
    uint64_t handle_slot = 0;
    const uint32_t denied = slot_of(section, &handle_slot) ? p.files().denied_access(handle_slot) : 0;
    constexpr uint32_t kSectionMapWrite = 2, kSectionMapRead = 4, kSectionMapExecute = 8;
    if (((wanted & 1) && !(wanted & 2) && (denied & kSectionMapRead)) || ((wanted & 2) && (denied & kSectionMapWrite)) || ((wanted & 4) && (denied & kSectionMapExecute) && (denied & 0x20))) [[unlikely]]
      return 0xC0000022u;
  }
  constexpr uint32_t kMemTopDown = 0x100000, kAtRoundToPage = 0x40000000, kMemReserveView = 0x2000;
  if (type & kAtRoundToPage) [[unlikely]] return limits.extended ? kInvalidParameter : kStatusInvalidParameter9;      // (a 32-bit program's only)
  uint64_t offset = 0, view = 0, base = 0;
  if (offset_at != 0 && !p.read_user_u64(offset_at, &offset)) [[unlikely]] return kAccessViolation;
  if (size_at == 0 || !p.read_user_u64(size_at, &view) || !p.read_user_u64(base_at, &base)) [[unlikely]] return kAccessViolation;
  if (base != 0) {
    if (limits.extended && (limits.high != 0 || limits.low != 0)) [[unlikely]] return kInvalidParameter;      // (the caller chose the place)
    if (limits.high != 0 && base >= limits.high) [[unlikely]] return kStatusInvalidParameter4;                  // (the place breaks the zero bits)
    if (base % kViewGranularity != 0) [[unlikely]] return kStatusMappedAlignment;
    uint64_t bytes = 0;
    if (!space->is_32bit() && (base >= kUserLimit64 || (AddressSpace::round_up(view, &bytes) && bytes > kUserLimit64 - base))) [[unlikely]] return kInvalidParameter;      // beyond the user's addresses
  }
  if (offset % kViewGranularity != 0) [[unlikely]] return kStatusMappedAlignment;
  const bool image = (info.attributes & 0x1000000u) != 0;      // SEC_IMAGE
  const uint64_t loaded_base = image ? loaded_image_base(p, pid, id) : 0;
  uint32_t status;
  if (remote) {
    IProcessRuntime::RemoteOp op;
    op.kind = IProcessRuntime::RemoteOp::MapView;
    op.address = base; op.size = view; op.argument = offset; op.thread_id = id; op.protect = view_page;
    op.type = uint32_t(type); op.done = limits.high; op.stack_size = limits.low; op.cpu_time = loaded_base;      // (the allocation type, the limits and the loaded image: see run_remote)
    status = p.runtime()->remote_operation(pid, op);
    base = op.address; view = op.size;
  } else {
    status = map_view_in(p, id, offset, &base, &view, view_page, uint32_t(type) & (kMemTopDown | kMemReserveView), limits.high, limits.low, loaded_base);
  }
  if (status != kSuccess && status != kStatusImageNotAtBase && status != kStatusImageMachineTypeMismatch) [[unlikely]] return status;
  if (!remote) {
    String file(work_allocator(p));
    if (objects->section_file_path(id, &file)) p.note_view_file(base, file.view());
  }
  if (p.write_user_u64(base_at, base) && p.write_user_u64(size_at, view)) {
    // A view of an image in the calling program is a library to its debugger, as Windows reports it (DbgkMapViewOfSection: only for the caller's own process)
    if (image && !remote) debug_module_loaded(p, base);
    return status;
  }
  if (!remote) {
    if (image) unmap_view_in(p, base);
    else if (AddressSpace* own = p.address_space()) own->unmap(base, view);
  }
  return kAccessViolation;
}

}  // namespace

// NtMapViewOfSection(Section, Process, PVOID* BaseAddress, ULONG_PTR ZeroBits, SIZE_T CommitSize, PLARGE_INTEGER SectionOffset, PSIZE_T ViewSize, SECTION_INHERIT, ULONG AllocationType,
// ULONG Protect). ZeroBits limits where the view may lie (as NtAllocateVirtualMemory's; 22 to 31 are STATUS_INVALID_PARAMETER_4); a base of the caller's must keep to it, lie on the
// allocation granularity (STATUS_MAPPED_ALIGNMENT) and below the user's addresses, as must the section offset. MEM_TOP_DOWN takes the highest free place.
uint32_t nt_map_view_of_section(Process& p, const SyscallRequest& r) {
  uint64_t commit = 0, offset_at = 0, size_at = 0, inherit = 0, type = 0, protect = 0;
  if (!argument(p, r, 4, &commit) || !argument(p, r, 5, &offset_at) || !argument(p, r, 6, &size_at) || !argument(p, r, 7, &inherit) || !argument(p, r, 8, &type) || !argument(p, r, 9, &protect))
    [[unlikely]] return kAccessViolation;
  ViewLimits limits;
  if (windowsabi::zero_bits_limit(r.args[3], &limits.high) != kSuccess) [[unlikely]] return kStatusInvalidParameter4;
  return map_view_common(p, r.args[0], r.args[1], r.args[2], offset_at, size_at, type, protect, limits);
}

// NtMapViewOfSectionEx(Section, Process, PVOID* BaseAddress, PLARGE_INTEGER SectionOffset, PSIZE_T ViewSize, ULONG AllocationType, ULONG Protect, PMEM_EXTENDED_PARAMETER Parameters,
// ULONG Count) (MapViewOfFile3): NtMapViewOfSection with extended parameters, each type at most once. Address requirements (1) give the lowest starting address (on the 64 KiB
// granularity) and the highest ending address (the last byte of a page, inside the user's addresses) and cannot go with a base of the caller's; a view takes no alignment of
// its own (any is STATUS_INVALID_PARAMETER). A NUMA node (2), a partition (3) and attribute flags (5) have no effect on this machine's one memory; physical pages (4) are not
// supported. The image machine (6) chooses which architecture of an image is mapped: an image has the one of its file (0 or that machine), any other is STATUS_NOT_SUPPORTED.
// AT_ROUND_TO_PAGE is a 32-bit program's only.
uint32_t nt_map_view_of_section_ex(Process& p, const SyscallRequest& r) {
  uint64_t size_at = 0, type = 0, protect = 0, parameters = 0, count = 0;
  if (!argument(p, r, 4, &size_at) || !argument(p, r, 5, &type) || !argument(p, r, 6, &protect) || !argument(p, r, 7, &parameters) || !argument(p, r, 8, &count)) [[unlikely]]
    return kAccessViolation;
  count = uint32_t(count);
  if (count > 64 || (count != 0 && parameters == 0)) [[unlikely]] return kInvalidParameter;
  ViewLimits limits;
  limits.extended = true;
  uint32_t seen = 0, machine = 0;      // (the types given so far: each may come once)
  for (uint64_t i = 0; i < count; ++i) {
    uint8_t entry[16];
    if (!p.read_user(parameters + i * 16, ByteView(entry))) [[unlikely]] return kAccessViolation;
    const uint8_t kind = entry[0];
    uint64_t value = 0;
    for (int k = 0; k < 8; ++k) value |= uint64_t(entry[8 + k]) << (8 * k);
    if (kind == 0 || kind > 6 || (seen & (1u << kind))) [[unlikely]] return kInvalidParameter;      // (MemExtendedParameterMax is 7)
    seen |= 1u << kind;
    if (kind == 1) {
      uint64_t lowest = 0, highest = 0, alignment = 0;
      if (!p.read_user_u64(value, &lowest) || !p.read_user_u64(value + 8, &highest) || !p.read_user_u64(value + 16, &alignment)) [[unlikely]] return kAccessViolation;
      const uint64_t user_max = (p.address_space() && p.address_space()->is_32bit() ? AddressSpace::kWindowsHighest32 : kUserLimit64) - 1;      // (lpMaximumApplicationAddress)
      if (alignment != 0) [[unlikely]] return kInvalidParameter;
      if ((lowest & (kViewGranularity - 1)) != 0 || lowest > user_max) [[unlikely]] return kInvalidParameter;
      if (highest != 0 && (((highest + 1) & (AddressSpace::kPageSize - 1)) != 0 || highest > user_max || highest < lowest)) [[unlikely]] return kInvalidParameter;
      limits.low = lowest;
      limits.high = highest != 0 ? highest + 1 : 0;
    } else if (kind == 4) {
      return kStatusNotSupported;      // (user physical pages)
    } else if (kind == 6) {
      machine = uint32_t(value & 0xFFFF);
    }
  }
  if (machine != 0) {      // the image machine: only that of the image's file can be had
    ObjectManager* objects = system_objects();
    ObjectManager::SectionInfo info;
    uint8_t* file_bytes = nullptr;
    uint64_t stored = 0;
    SharedMemory* owner = nullptr;
    const uint32_t id = object_of(p, r.args[0], DescriptorKind::Section);
    if (!objects || !id || !objects->section_info(id, &info) || !objects->section_memory(id, &file_bytes, &stored, &owner)) [[unlikely]] return kInvalidHandle;
    if (!(info.attributes & 0x1000000u)) [[unlikely]] return kInvalidParameter;      // (not an image)
    exe::PeFile pe(work_allocator(p));
    if (!pe.parse(ConstByteView(file_bytes, info.size))) [[unlikely]] return 0xC000007Bu;
    if (pe.machine() != machine) [[unlikely]] return kStatusNotSupported;
  }
  return map_view_common(p, r.args[0], r.args[1], r.args[2], r.args[3], size_at, type, protect, limits);
}

// A view of the section `id` in `target`: *base 0 lets the system choose (below `high` if not 0, from the top down with MEM_TOP_DOWN in `type`); *view 0 means up to
// the end of the section. Both come back as they are. An image section is laid out as an image (see map_image_in; `loaded_base`: where that image is loaded in `target`
// already, 0 if it is not). `low` (0 for none) is the lowest place the system may choose. MEM_RESERVE in `type` maps a reserved view: of an extendable section (a file's
// SEC_RESERVE section) it may be longer than the section, and its pages past the section's end are reserved until VirtualAlloc commits them (see vm_allocate).
uint32_t map_view_in(Process& target, uint32_t id, uint64_t offset, uint64_t* base_in_out, uint64_t* view_in_out, uint32_t view_page, uint32_t type, uint64_t high, uint64_t low,
                     uint64_t loaded_base) {
  constexpr uint32_t kMemTopDown = 0x100000, kMemReserveView = 0x2000;
  const bool top_down = (type & kMemTopDown) != 0;
  ObjectManager* objects = system_objects();
  AddressSpace* space = target.address_space();
  if (!objects || !space) return kNotImplemented;
  ObjectManager::SectionInfo info;
  uint8_t* storage = nullptr;
  uint64_t rounded = 0;
  SharedMemory* owner = nullptr;
  if (!objects->section_info(id, &info) || !objects->section_memory(id, &storage, &rounded, &owner)) return kInvalidHandle;
  if (info.attributes & 0x1000000u) return map_image_in(target, id, offset, base_in_out, view_in_out, high, low, top_down, loaded_base);
  bool copy = false, valid = false;
  const uint8_t prot = protection_of_page(view_page, &copy, &valid);
  if (!valid) return kInvalidParameter;
  uint64_t base = *base_in_out, view = *view_in_out;
  if (offset % 4096 != 0 || offset >= info.size) return kInvalidParameter;
  const bool extended_view = (type & kMemReserveView) && view != 0 && objects->section_extendable(id);
  if (!extended_view) {
    const uint64_t limit = info.reported_size != 0 && info.reported_size < info.size ? info.reported_size : info.size;
    if (view > limit - (offset < limit ? offset : limit) && info.reported_size != 0) return 0xC000001Fu;      // STATUS_INVALID_VIEW_SIZE
    if (view == 0 || view > info.size - offset) view = info.size - offset;
  }
  uint64_t bytes = 0;
  if (!AddressSpace::round_up(view, &bytes)) return kInvalidParameter;
  if (extended_view) {
    // The section's memory has to cover the whole view (it grows only while nothing maps it).
    if (bytes > ~uint64_t{0} - offset) [[unlikely]] return kInvalidParameter;
    const uint32_t grown = objects->section_reserve_capacity(id, offset + bytes);
    if (grown != kSuccess) [[unlikely]] return grown;
    if (!objects->section_memory(id, &storage, &rounded, &owner)) [[unlikely]] return kInvalidHandle;
    if (offset + bytes > rounded) [[unlikely]] return kNoResources;
  }
  if (base == 0) {      // views begin on the allocation granularity (64 KiB), as on Windows: programs round a view's address down to it to unmap the view
    if (!choose_view_place(*space, bytes, high, low, top_down, &base)) [[unlikely]] return high != 0 || low != 0 ? kStatusNoMemory : kNoResources;
  } else if (base % 4096 != 0) {
    return kInvalidParameter;
  }
  // A copy-on-write view shares the section's memory until a page is written to (AddressSpace::break_copy_on_write gives that page a copy of its own).
  if (!space->map_shared(base, bytes, prot, storage + offset, owner)) return kStatusConflictingAddresses;
  if (extended_view) {
    // (another view may have grown the section's memory between the look above and the mapping: the view has to show the memory the section has now)
    uint8_t* now = nullptr;
    uint64_t now_rounded = 0;
    SharedMemory* now_owner = nullptr;
    if (!objects->section_memory(id, &now, &now_rounded, &now_owner) || now != storage) [[unlikely]] {
      space->unmap(base, bytes);
      return kNoResources;
    }
  }
  PageAttributes attributes;
  attributes.type = PageAttributes::Mapped;
  attributes.protect = attributes.allocation_protect = view_page | ((info.attributes & 0x10000000u) ? 0x200u : 0u);      // (SEC_NOCACHE shows as PAGE_NOCACHE)
  attributes.file_view = info.file_backed;
  space->set_attributes(base, bytes, attributes);
  if (objects->section_reserved(owner)) {      // pages nobody committed yet cannot be touched (the committed ones show in every view)
    PageAttributes reserved = attributes;
    reserved.protect = 0x01;      // PAGE_NOACCESS
    reserved.reserved = true;
    for (uint64_t at = 0; at < bytes;) {
      const bool committed = objects->section_page_committed(owner, offset + at);
      uint64_t end = at + 4096;
      while (end < bytes && objects->section_page_committed(owner, offset + end) == committed) end += 4096;
      if (!committed) {
        space->protect(base + at, end - at, 0);
        space->set_attributes(base + at, end - at, reserved);
      }
      at = end;
    }
  }
  *base_in_out = base;
  *view_in_out = bytes;
  return kSuccess;
}

uint32_t map_section_handle(Process& p, uint64_t handle, uint64_t offset, uint64_t bytes, uint64_t* view_base, uint64_t* address) {
  const uint32_t id = object_of(p, handle, DescriptorKind::Section);
  if (!id) return kInvalidHandle;
  if (!handle_allows(p, handle, 0x2 /* SECTION_MAP_WRITE */)) return kAccessDeniedStatus;
  ObjectManager* objects = system_objects();
  ObjectManager::SectionInfo info;
  if (!objects || !objects->section_info(id, &info)) return kInvalidHandle;
  const uint64_t page_offset = offset & ~uint64_t{4095}, inside = offset - page_offset;
  if (offset >= info.size || bytes > info.size - offset) return kInvalidParameter;      // (the bits have to fit in the section)
  uint64_t base = 0, view = inside + bytes;
  const uint32_t status = map_view_in(p, id, page_offset, &base, &view, kPageReadWrite);
  if (status != kSuccess) [[unlikely]] return status;
  *view_base = base;
  *address = base + inside;
  return kSuccess;
}

// The whole view that starts at `address` in `target`'s address space.
uint32_t unmap_view_in(Process& target, uint64_t address) {
  AddressSpace* space = target.address_space();
  if (!space) return kNotImplemented;
  uint64_t base = 0, size = 0;
  PageAttributes attributes;
  if (!space->attributes_at(address, &attributes) || attributes.type == PageAttributes::Private) return kStatusNotMappedView;      // (plain memory is not a view)
  if (space->attributes_at(address, &attributes) && attributes.type == PageAttributes::Image) {      // an image goes with all its pieces
    return space->allocation_base(address, &base) && space->unmap_allocation(base) ? kSuccess : kStatusNotMappedView;      // (any address of an image unmaps all of it)
  }
  if (!space->allocation_extent(address, &base, &size)) return kStatusNotMappedView;      // (any address inside the view names it)
  return space->unmap(base, size) ? kSuccess : kStatusNotMappedView;
}

// NtUnmapViewOfSection(Process, BaseAddress): the whole view that starts at BaseAddress (in this process or in one it started).
uint32_t nt_unmap_view_of_section(Process& p, const SyscallRequest& r) {
  if (names_own_process(p, r.args[0])) {
    // An image view going away is an unloaded library to the program's debugger (DbgkUnMapViewOfSection: the caller's own process only)
    uint64_t image_base = 0;
    PageAttributes attributes;
    AddressSpace* space = p.address_space();
    const bool image = space && space->attributes_at(AddressSpace::round_down(r.args[1]), &attributes) && attributes.type == PageAttributes::Image &&
                       space->allocation_base(AddressSpace::round_down(r.args[1]), &image_base);
    const uint32_t status = unmap_view_in(p, r.args[1]);
    if (status == kSuccess && image) debug_module_unloaded(p, image_base);
    return status;
  }
  bool exited = false;
  uint32_t code = 0;
  uint64_t pid = 0;
  if (!process_handle_info(p, r.args[0], &exited, &code, &pid)) return kInvalidHandle;
  if (exited) return 0xC000010Au;      // STATUS_PROCESS_IS_TERMINATING
  if (!p.runtime()) return kNotImplemented;
  IProcessRuntime::RemoteOp op;
  op.kind = IProcessRuntime::RemoteOp::Unmap;
  op.address = r.args[1];
  return p.runtime()->remote_operation(pid, op);
}

// NtAreMappedFilesTheSame(Address1, Address2): both have to lie in a view; the answer is yes for two addresses of one view and NOT_SAME_DEVICE for any other pair.
uint32_t nt_are_mapped_files_the_same(Process& p, const SyscallRequest& r) {
  constexpr uint32_t kInvalidAddress = 0xC0000141u, kConflictingAddresses = 0xC0000018u, kNotSameDevice = 0xC00000D4u;
  AddressSpace* space = p.address_space();
  if (!space) return kNotImplemented;
  if (r.args[0] == 0 || r.args[1] == 0) return kInvalidAddress;
  uint64_t base[2] = {};
  bool image[2] = {};
  char name[2][40] = {};
  bool named[2] = {};
  for (uint32_t i = 0; i < 2; ++i) {
    PageAttributes attributes;
    if (!space->attributes_at(AddressSpace::round_down(r.args[i]), &attributes) || (attributes.type != PageAttributes::Mapped && attributes.type != PageAttributes::Image)) return kConflictingAddresses;
    if (!space->allocation_base(AddressSpace::round_down(r.args[i]), &base[i])) return kConflictingAddresses;
    image[i] = attributes.type == PageAttributes::Image;
    named[i] = p.view_file_name(base[i], name[i]) || (image[i] && p.module_host() && p.module_host()->module_name_at(r.args[i], name[i]));
  }
  if (base[0] == base[1]) return kSuccess;
  // An image can be compared with any view of a file; a view of data only with itself.
  if (image[0] && named[0] && named[1]) {
    uint32_t k = 0;
    while (name[0][k] != 0 && name[0][k] == name[1][k]) ++k;
    if (name[0][k] == 0 && name[1][k] == 0) return kSuccess;
  }
  return kNotSameDevice;
}

// NtFlushVirtualMemory(Process, PVOID* BaseAddress, PSIZE_T RegionSize, PIO_STATUS_BLOCK): a view of a file goes back to the file.
uint32_t nt_flush_virtual_memory(Process& p, const SyscallRequest& r) {
  AddressSpace* space = p.address_space();
  if (!space || !names_own_process(p, r.args[0])) return kNotImplemented;
  uint64_t base = 0;
  if (r.args[1] == 0 || !p.read_user_u64(r.args[1], &base)) return kAccessViolation;
  if (SharedMemory* shared = space->shared_at(base)) shared->flush();
  return kSuccess;
}

// NtQueryObject on a handle of the window manager's (a window station or a desktop: win32k keeps them, Win32kUserStation.cpp): its name, its type, the basic
// information. STATUS_INVALID_HANDLE if the handle is not one of them either.
bool is_window_station_handle(Process& p, uint64_t handle) {
  bool desktop = false;
  char16_t name[160];
  uint32_t count = 0;
  return win32k::user::station_object_name && win32k::user::station_object_name(p.id(), handle, &desktop, name, 160, &count, nullptr);
}

namespace {

// The object types of the object manager, as ObjectTypeInformation and ObjectTypesInformation describe them: the name, the GENERIC_MAPPING and the rights a handle of
// the type can hold (Windows 10's values; the mapping's GenericAll lacks SYNCHRONIZE where the type's valid rights have it). The index of a type is its place here + 2,
// as Windows numbers them (0 and 1 are never types).
struct ObjectTypeEntry {
  const char* name;
  uint32_t read, write, execute, all, valid;
  bool nonpaged;      // the pool the objects of the type are allocated from (PoolType 0 NonPagedPool, else 1 PagedPool)
};
constexpr ObjectTypeEntry kObjectTypes[] = {
  {"Type", 0x20000u, 0x20000u, 0x20000u, 0xF0001u, 0x1F0001u, true},
  {"Directory", 0x20003u, 0x2000Cu, 0x20003u, 0xF000Fu, 0xF000Fu, false},
  {"SymbolicLink", 0x20001u, 0x20000u, 0x20001u, 0xF0001u, 0xF0001u, false},
  {"Token", 0x2001Au, 0x201E0u, 0x20005u, 0xF01FFu, 0x1F01FFu, false},
  {"Job", 0x20004u, 0x2000Bu, 0x120000u, 0x1F003Fu, 0x1F003Fu, true},
  {"Process", 0x20410u, 0x20BEAu, 0x121001u, 0x1FFFFFu, 0x1FFFFFu, true},
  {"Thread", 0x20048u, 0x20437u, 0x121800u, 0x1FFFFFu, 0x1FFFFFu, true},
  {"UserApcReserve", 0x20001u, 0x20002u, 0x20000u, 0xF0003u, 0xF0003u, true},
  {"IoCompletionReserve", 0x20001u, 0x20002u, 0x20000u, 0xF0003u, 0xF0003u, true},
  {"DebugObject", 0x20001u, 0x20002u, 0x120000u, 0x1F000Fu, 0x1F000Fu, true},
  {"Event", 0x20001u, 0x20002u, 0x120000u, 0x1F0003u, 0x1F0003u, true},
  {"Mutant", 0x20001u, 0x20000u, 0x120000u, 0x1F0001u, 0x1F0001u, true},
  {"Semaphore", 0x20001u, 0x20002u, 0x120000u, 0x1F0003u, 0x1F0003u, true},
  {"Timer", 0x20001u, 0x20002u, 0x120000u, 0x1F0003u, 0x1F0003u, true},
  {"KeyedEvent", 0x20001u, 0x20002u, 0x20000u, 0xF0003u, 0x1F0003u, false},
  {"WindowStation", 0x20303u, 0x2001Cu, 0x20060u, 0xF037Fu, 0xF037Fu, true},
  {"Desktop", 0x20041u, 0x200BEu, 0x20100u, 0xF01FFu, 0xF01FFu, true},
  {"Section", 0x20005u, 0x20002u, 0x20008u, 0xF001Fu, 0x1F001Fu, false},
  {"Key", 0x20019u, 0x20006u, 0x20039u, 0xF003Fu, 0x1F003Fu, false},
  {"ALPC Port", 0x20001u, 0x10001u, 0u, 0x1F0001u, 0x1F0001u, true},
  {"IoCompletion", 0x20001u, 0x20002u, 0x120000u, 0x1F0003u, 0x1F0003u, true},
  {"File", 0x120089u, 0x120116u, 0x1200A0u, 0x1F01FFu, 0x1F01FFu, true},
  {"Device", 0x120089u, 0x120116u, 0x1200A0u, 0x1F01FFu, 0x1F01FFu, true},
  {"DxgkSharedResource", 0x120000u, 0x120001u, 0x120000u, 0x1F0001u, 0x1F0001u, true},
  {"DxgkSharedSyncObject", 0x120000u, 0x120001u, 0x120000u, 0x1F0001u, 0x1F0001u, true},
  {"ChangeNotification", 0x20001u, 0x20000u, 0x120000u, 0x1F0001u, 0x1F0001u, true},
};
constexpr uint32_t kObjectTypeRecord = 104;      // sizeof(OBJECT_TYPE_INFORMATION) of the 64-bit layout

// The type of a descriptor kind, by name.
const char* type_name_of(DescriptorKind kind) {
  switch (kind) {
    case DescriptorKind::Thread: return "Thread";
    case DescriptorKind::Process: return "Process";
    case DescriptorKind::Event: return "Event";
    case DescriptorKind::Mutex: return "Mutant";
    case DescriptorKind::Semaphore: return "Semaphore";
    case DescriptorKind::Timer: return "Timer";
    case DescriptorKind::Section: return "Section";
    case DescriptorKind::Job: return "Job";
    case DescriptorKind::DebugObject: return "DebugObject";
    case DescriptorKind::KeyedEvent: return "KeyedEvent";
    case DescriptorKind::IoCompletion: return "IoCompletion";
    case DescriptorKind::Reserve: return "UserApcReserve";
    case DescriptorKind::Token: return "Token";
    case DescriptorKind::ChangeNotification: return "ChangeNotification";
    case DescriptorKind::Key: return "Key";
    case DescriptorKind::ObjectDirectory: return "Directory";
    case DescriptorKind::SymbolicLink: return "SymbolicLink";
    case DescriptorKind::Port: return "ALPC Port";
    case DescriptorKind::DxgSharedResource: return "DxgkSharedResource";
    case DescriptorKind::DxgSharedSync: return "DxgkSharedSyncObject";
    default: return "File";      // files, directories, pipes, mailslots, devices opened as files, the console
  }
}

// Appends one OBJECT_TYPE_INFORMATION (64-bit layout) for the type `index` of kObjectTypes, its name's characters right after it at user address `record_at` + 104
// (with a NUL; MaximumLength counts it). `objects` and `handles` are the counts it reports (the high-water marks are the same).
bool put_type_record(ByteBuffer& out, uint32_t index, uint64_t record_at, uint32_t objects, uint32_t handles) {
  const ObjectTypeEntry& type = kObjectTypes[index];
  uint32_t chars = 0;
  while (type.name[chars]) ++chars;
  const uint64_t text_at = record_at + kObjectTypeRecord;
  const bool header = out.put16(2 * chars) && out.put16(2 * chars + 2) && out.put32(0) && out.put32(uint32_t(text_at)) && out.put32(uint32_t(text_at >> 32));
  if (!header) [[unlikely]] return false;
  // TotalNumberOfObjects, TotalNumberOfHandles, the pool usages (4), HighWaterNumberOfObjects, HighWaterNumberOfHandles, the high-water pool usages (4)
  const uint32_t counts[12] = {objects, handles, 0, 0, 0, 0, objects, handles, 0, 0, 0, 0};
  for (uint32_t value : counts) if (!out.put32(value)) [[unlikely]] return false;
  const bool body = out.put32(0) /* InvalidAttributes */ && out.put32(type.read) && out.put32(type.write) && out.put32(type.execute) && out.put32(type.all) && out.put32(type.valid) &&
                    out.put8(1) /* SecurityRequired */ && out.put8(0) /* MaintainHandleCount */ && out.put8(uint8_t(index + 2)) /* TypeIndex */ && out.put8(0) &&
                    out.put32(type.nonpaged ? 0u : 1u) /* PoolType */ && out.put32(0) && out.put32(0) /* the default charges */;
  if (!body) [[unlikely]] return false;
  for (uint32_t i = 0; i < chars; ++i) if (!out.put16(uint8_t(type.name[i]))) [[unlikely]] return false;
  return out.put16(0);
}

uint32_t type_index_of(const char* name) {
  for (uint32_t i = 0; i < sizeof(kObjectTypes) / sizeof(kObjectTypes[0]); ++i) {
    const char* a = kObjectTypes[i].name;
    const char* b = name;
    while (*a && *a == *b) { ++a; ++b; }
    if (*a == *b) return i;
  }
  return 0;      // (every name type_name_of gives is in the table)
}

// NtQueryObject(ObjectTypeInformation) of an object of the type `name`: the record, its name after it; STATUS_INFO_LENGTH_MISMATCH if the buffer does not hold it all.
uint32_t answer_object_type(Process& p, const SyscallRequest& r, uint64_t returned, const char* name) {
  ByteBuffer record(work_allocator(p));
  if (!put_type_record(record, type_index_of(name), r.args[2], 1, 1)) [[unlikely]] return 0xC0000017u;      // STATUS_NO_MEMORY
  const uint32_t need = uint32_t(record.size());
  if (returned != 0 && !p.write_user_u32(returned, need)) [[unlikely]] return kAccessViolation;
  if (uint32_t(r.args[3]) < need) return 0xC0000004u;      // STATUS_INFO_LENGTH_MISMATCH
  return p.write_user(r.args[2], record.view()) ? kSuccess : kAccessViolation;
}

// NtQueryObject(ObjectTypesInformation): OBJECT_TYPES_INFORMATION { ULONG NumberOfTypes; } and, from the next 8-byte boundary, each type's record with its name after
// it, the next one again on an 8-byte boundary. The handle is not looked at. A buffer that is too small gets STATUS_INFO_LENGTH_MISMATCH and the length needed.
uint32_t answer_object_types(Process& p, const SyscallRequest& r, uint64_t returned) {
  constexpr uint32_t kCount = sizeof(kObjectTypes) / sizeof(kObjectTypes[0]);
  ByteBuffer all(work_allocator(p));
  if (!all.put32(kCount) || !all.put32(0)) [[unlikely]] return 0xC0000017u;
  for (uint32_t i = 0; i < kCount; ++i) {
    if (!put_type_record(all, i, r.args[2] + all.size(), 0, 0)) [[unlikely]] return 0xC0000017u;
    if (!all.put_zeros((8 - all.size() % 8) % 8)) [[unlikely]] return 0xC0000017u;
  }
  const uint32_t need = uint32_t(all.size());
  if (returned != 0 && !p.write_user_u32(returned, need)) [[unlikely]] return kAccessViolation;
  if (uint32_t(r.args[3]) < need) return 0xC0000004u;
  return p.write_user(r.args[2], all.view()) ? kSuccess : kAccessViolation;
}

// NtQueryObject of a pseudo handle: -1 the calling process, -2 the calling thread (no name; every right of the type; no handle flags).
uint32_t query_pseudo_object(Process& p, const SyscallRequest& r, uint64_t returned, bool process) {
  ByteBuffer record(work_allocator(p));
  switch (uint32_t(r.args[1])) {
    case 0:      // OBJECT_BASIC_INFORMATION
      if (!record.put32(0) || !record.put32(0x1FFFFFu) || !record.put32(1) || !record.put32(1) || !record.put_zeros(40)) [[unlikely]] return 0xC0000017u;
      break;
    case 1:      // OBJECT_NAME_INFORMATION: an empty UNICODE_STRING
      if (!record.put_zeros(16)) [[unlikely]] return 0xC0000017u;
      break;
    case 2: return answer_object_type(p, r, returned, process ? "Process" : "Thread");
    case 3: return answer_object_types(p, r, returned);
    case 4:      // OBJECT_HANDLE_FLAG_INFORMATION
      if (!record.put16(0)) [[unlikely]] return 0xC0000017u;
      break;
    default: return 0xC0000003u;      // STATUS_INVALID_INFO_CLASS
  }
  const uint32_t need = uint32_t(record.size());
  if (returned != 0 && !p.write_user_u32(returned, need)) [[unlikely]] return kAccessViolation;
  if (uint32_t(r.args[3]) < need) return 0xC0000004u;
  return p.write_user(r.args[2], record.view()) ? kSuccess : kAccessViolation;
}

}  // namespace

uint32_t query_station_object(Process& p, const SyscallRequest& r, uint64_t returned) {
  bool desktop = false;
  char16_t name[160];
  uint32_t count = 0;
  uint32_t granted = 0;
  if (!win32k::user::station_object_name || !win32k::user::station_object_name(p.id(), r.args[0], &desktop, name, 160, &count, &granted)) [[unlikely]] return kInvalidHandle;
  const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);
  ByteBuffer record(work_allocator(p));
  uint32_t need = 0;
  auto put_string = [&](const char16_t* text, uint32_t units, uint32_t header) {      // a UNICODE_STRING at the start, its characters after `header` bytes
    const uint32_t bytes = 2 * units;
    const uint64_t text_at = r.args[2] + header;
    if (!record.put16(uint16_t(bytes)) || !record.put16(uint16_t(bytes + 2)) || !record.put32(0) || !record.put32(uint32_t(text_at)) || !record.put32(uint32_t(text_at >> 32))) return false;
    if (!record.put_zeros(header - 16)) return false;
    for (uint32_t i = 0; i < units; ++i) if (!record.put16(uint16_t(text[i]))) return false;
    return record.put16(0);
  };
  switch (info_class) {
    case 0:      // OBJECT_BASIC_INFORMATION
      if (!record.put32(0) || !record.put32(granted) || !record.put32(1) || !record.put32(1) || !record.put_zeros(40)) return 0xC0000017u;      // (GrantedAccess: what the handle was made with)
      need = 56;
      break;
    case 1:
      if (!put_string(name, count, 16)) return 0xC0000017u;
      need = uint32_t(record.size());
      break;
    case 2: return answer_object_type(p, r, returned, desktop ? "Desktop" : "WindowStation");
    case 3: return answer_object_types(p, r, returned);
    case 4:      // OBJECT_HANDLE_FLAG_INFORMATION
      if (!record.put16(0)) return 0xC0000017u;
      need = 2;
      break;
    default: return 0xC0000003u;      // STATUS_INVALID_INFO_CLASS
  }
  if (returned != 0 && !p.write_user_u32(returned, need)) return kAccessViolation;
  if (length < need) return 0xC0000004u;      // STATUS_INFO_LENGTH_MISMATCH
  return p.write_user(r.args[2], record.view().first(need)) ? kSuccess : kAccessViolation;
}

// NtQueryObject(Handle, Class, Buffer, Length, ReturnLength): basic information (0), the type's name (2) and the handle flags (4).
uint32_t nt_query_object(Process& p, const SyscallRequest& r) {
  uint64_t returned = 0;
  if (!argument(p, r, 4, &returned)) return kAccessViolation;
  if (uint32_t(r.args[1]) == 3) return answer_object_types(p, r, returned);      // ObjectTypesInformation: whatever the handle
  if (r.args[0] == ~uint64_t{0} || r.args[0] == ~uint64_t{1}) return query_pseudo_object(p, r, returned, r.args[0] == ~uint64_t{0});
  uint64_t slot = 0;
  if (!slot_of(r.args[0], &slot) || p.files().kind(slot) == DescriptorKind::Closed) return query_station_object(p, r, returned);
  const uint32_t info_class = uint32_t(r.args[1]), length = uint32_t(r.args[3]);
  uint8_t out[128] = {};
  auto put32 = [&](uint32_t at, uint32_t v) { for (uint32_t i = 0; i < 4; ++i) out[at + i] = uint8_t(v >> (8 * i)); };
  uint32_t size = 0;
  switch (info_class) {
    case 0: {      // OBJECT_BASIC_INFORMATION
      put32(0, (p.files().inheritable(slot) ? 2u : 0u) | (p.files().protected_from_close(slot) ? 1u : 0u));      // Attributes (OBJ_INHERIT, a protected handle)
      uint32_t granted = 0x001F0FFF;
      KindAccess kind_rights;
      if (kind_access(p.files().kind(slot), &kind_rights)) granted = kind_rights.valid & ~p.files().denied_access(slot);      // what the handle holds of what the kind has
      if (p.files().kind(slot) == DescriptorKind::File || p.files().kind(slot) == DescriptorKind::Directory) if (const OpenObject* opened = p.files().object(slot)) if (opened->granted_access != 0xFFFFFFFFu) {      // a file or directory handle says what it was opened for
        granted = kind_rights.mapping.map(opened->granted_access & ~0x02000000u) & kind_rights.valid & ~p.files().denied_access(slot);
        if (opened->granted_access & 0x02000000u) granted = kind_rights.valid & ~p.files().denied_access(slot);
      }
      put32(4, granted);      // GrantedAccess
      put32(8, 1);               // HandleCount
      put32(12, 1);              // PointerCount
      size = 56;
      break;
    }
    case 1: {    // OBJECT_NAME_INFORMATION: a UNICODE_STRING and its characters; the absolute path of the name an object was made with
      ObjectManager* objects = system_objects();
      String text(work_allocator(p));
      bool kept = true;      // (false: memory ran out)
      const DescriptorKind kind = p.files().kind(slot);
      if (objects && kind == DescriptorKind::ObjectDirectory) {
        if (!objects->object_text(uint32_t(p.files().token(slot)), &text)) text.clear();
      } else if (kind == DescriptorKind::File || kind == DescriptorKind::Directory) {
        // The NT name of a file: "\Device\HarddiskVolume1\dir\file" (drive C:'s volume; FileNameInformation gives the part after it). Chromium's sandbox
        // builds its rules from these names (the DLLs a renderer may load).
        const OpenObject* object = p.files().object(slot);
        if (object) {
          String spelled(work_allocator(p));
          if (!p.files().canonical_path(object->path.view(), &spelled) && !spelled.assign(object->path.view())) return 0xC0000017u;      // STATUS_NO_MEMORY
          kept = text.assign("\\Device\\HarddiskVolume1") && text.reserve(text.size() + spelled.size());
          for (char ch : spelled.view()) kept = kept && text.push_back(ch == '/' ? '\\' : ch);
        }
      } else if (kind == DescriptorKind::Key) {
        if (key_is_deleted(p, p.files().token(slot))) [[unlikely]] return 0xC000017Cu;      // STATUS_KEY_DELETED
        if (!key_full_name(p, p.files().token(slot), &text)) text.clear();
      } else if (kind == DescriptorKind::Pipe || kind == DescriptorKind::Mailslot) {      // "\Device\NamedPipe\name", "\Device\Mailslot\name", the devices and their roots
        const bool named = kind == DescriptorKind::Pipe ? pipe_object_name(p, slot, &text) : mailslot_object_name(p, slot, &text);
        if (!named) return 0xC0000039u;      // STATUS_OBJECT_PATH_INVALID: an anonymous pipe has no path
      } else if (kind == DescriptorKind::Null || kind == DescriptorKind::MountManager) {      // a device opened itself: its name in \Device
        kept = text.assign(kind == DescriptorKind::Null ? StringView("\\Device\\Null") : StringView("\\Device\\MountPointManager"));
      } else if (objects && is_object_kind(kind)) {
        String flat(work_allocator(p));
        objpath::Path path(work_allocator(p));
        if (objects->object_name(uint32_t(p.files().token(slot)), &flat) && objpath::flat_to_path(flat.view(), &path)) kept = text.assign(path.format());
      }
      ByteBuffer units(work_allocator(p));
      if (!kept || !append_utf16_units(text.view(), &units)) [[unlikely]] return 0xC0000017u;      // STATUS_NO_MEMORY
      const uint64_t bytes = units.size();
      if (bytes + 2 > 0xFFFF) [[unlikely]] return 0xC0000106u;      // STATUS_NAME_TOO_LONG: more than an UNICODE_STRING holds
      const uint32_t need = bytes == 0 ? 16 : uint32_t(16 + bytes + 2);      // (an object without a name is an empty string with no characters)
      if (returned != 0 && !p.write_user_u32(returned, need)) return kAccessViolation;
      // The I/O manager answers for a file (a disk file, a pipe, a mailslot): a buffer that holds the UNICODE_STRING but not the whole name gets as much of the name as fits
      // and STATUS_BUFFER_OVERFLOW. The object manager's own objects take all or nothing (STATUS_INFO_LENGTH_MISMATCH).
      const bool file_object = kind == DescriptorKind::File || kind == DescriptorKind::Directory || kind == DescriptorKind::Pipe || kind == DescriptorKind::Mailslot ||
                               kind == DescriptorKind::Null || kind == DescriptorKind::MountManager;
      const bool partial = length < need && file_object && length >= 16;
      if (length < need && !partial) return 0xC0000004u;
      const uint64_t given = partial ? ((length - 16) / 2 < bytes / 2 ? (length - 16) / 2 : bytes / 2) * 2 : bytes;      // the bytes of the characters given
      ByteBuffer answer(work_allocator(p));
      if (!answer.put_zeros(partial ? 16 + given : need)) [[unlikely]] return 0xC0000017u;
      const ByteView view = answer.writable_view();
      if (bytes != 0) {
        const uint64_t maximum = partial ? given : bytes + 2;
        view[0] = uint8_t(given); view[1] = uint8_t(given >> 8); view[2] = uint8_t(maximum); view[3] = uint8_t(maximum >> 8);
        const uint64_t text_at = r.args[2] + 16;
        for (uint32_t i = 0; i < 8; ++i) view[8 + i] = uint8_t(text_at >> (8 * i));
        view.subview(16, given).copy_from(units.view().first(given));
      }
      if (!p.write_user(r.args[2], answer.view())) return kAccessViolation;
      return partial ? 0x80000005u : kSuccess;      // STATUS_BUFFER_OVERFLOW
    }
    case 2: {      // OBJECT_TYPE_INFORMATION (a reserve object is of the type of what it reserves)
      const DescriptorKind kind = p.files().kind(slot);
      ObjectManager* objects = system_objects();
      const bool io_reserve = kind == DescriptorKind::Reserve && objects && objects->reserve_type(uint32_t(p.files().token(slot))) == 1;
      return answer_object_type(p, r, returned, io_reserve ? "IoCompletionReserve" : type_name_of(kind));
    }
    case 4:      // OBJECT_HANDLE_FLAG_INFORMATION { BOOLEAN Inherit, ProtectFromClose }
      out[0] = p.files().inheritable(slot) ? 1 : 0;
      out[1] = p.files().protected_from_close(slot) ? 1 : 0;
      size = 2;
      break;
    default: return 0xC0000003u;
  }
  if (returned != 0 && !p.write_user_u32(returned, size)) return kAccessViolation;
  if (length < size) return 0xC0000004u;
  return p.write_user(r.args[2], ConstByteView(out, size)) ? kSuccess : kAccessViolation;
}

// NtCompareObjects(First, Second): handles of one object have the same kind and the same object behind them (the token of the object manager, the open file, the process or thread).
namespace {
// What a handle stands for, for NtCompareObjects: its kind, and the object (the open file, and the token of the object manager or the device). A process is told by its
// process id and a thread by its thread id, so that the pseudo handles (-1, -2) are the same object as real handles to the caller.
struct ObjectIdentity {
  DescriptorKind kind = DescriptorKind::Closed;
  const void* object = nullptr;
  uint64_t token = 0;
};
bool identity_of(Process& p, uint64_t handle, ObjectIdentity* out) {
  if (handle == ~uint64_t{0}) { out->kind = DescriptorKind::Process; out->token = p.id(); return true; }
  if (handle == ~uint64_t{1}) { out->kind = DescriptorKind::Thread; out->token = p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id(); return true; }
  uint64_t slot = 0;
  if (!slot_of(handle, &slot)) [[unlikely]] return false;
  ProcessFiles& files = p.files();
  out->kind = files.kind(slot);
  if (out->kind == DescriptorKind::Closed) [[unlikely]] return false;
  out->object = files.object(slot);
  out->token = files.token(slot);      // (the terminal descriptors a console starts with have no token; the ones made later each have one)
  if (out->kind == DescriptorKind::Process) {
    bool exited = false;
    uint32_t code = 0;
    uint64_t pid = 0;
    ObjectManager* objects = system_objects();
    if (objects && objects->query_process(uint32_t(out->token), &exited, &code, &pid)) out->token = pid;
  }
  return true;
}
}  // namespace

uint32_t nt_compare_objects(Process& p, const SyscallRequest& r) {
  ObjectIdentity a, b;
  if (!identity_of(p, r.args[0], &a) || !identity_of(p, r.args[1], &b)) [[unlikely]] return kInvalidHandle;
  constexpr uint32_t kNotSameObject = 0xC00001ACu;      // STATUS_NOT_SAME_OBJECT
  const bool same = a.kind == b.kind && a.object == b.object && a.token == b.token;
  return same ? kSuccess : kNotSameObject;
}

// NtSetInformationObject(Handle, Class = 4, Buffer, Length): the handle flags.
uint32_t nt_set_information_object(Process& p, const SyscallRequest& r) {
  uint64_t slot = 0;
  if (!slot_of(r.args[0], &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (uint32_t(r.args[1]) != 4) return 0xC0000003u;
  if (uint32_t(r.args[3]) < 2) return 0xC0000004u;
  uint8_t flags[2];
  if (!p.read_user(r.args[2], ByteView(flags, 2))) return kAccessViolation;
  p.files().set_handle_flags(slot, flags[0] != 0, flags[1] != 0);
  return kSuccess;
}

// --- Objects with a payload (win32k's Direct3D shares) ---------------------------------------------------------------------------------------------------------

uint32_t create_payload_object(Process& p, ObjectKind kind, uint64_t attributes, uint32_t desired, SharedPointer<ObjectPayload> payload, uint64_t handle_at) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  if (kind != ObjectKind::DxgSharedResource && kind != ObjectKind::DxgSharedSync) return kInvalidParameter;
  if (!p.write_user_u64(handle_at, 0)) return kAccessViolation;
  Named n(work_allocator(p));
  if (const uint32_t status = resolve_name(p, *objects, attributes, true, false, &n)) return status;
  if (n.exists() != objpath::EntryKind::None) return n.exists() == objpath::EntryKind::Object ? objpath::kStatusNameCollision : kTypeMismatch;
  const DescriptorKind dk = descriptor_kind_of(kind);
  const uint32_t granted = desired == 0 ? 0x1F0001u : mapped_access(dk, desired);
  if (granted & ~0x1F0001u & ~uint32_t{0x01000000u}) return kAccessDeniedStatus;      // (no rights of other kinds)
  if (granted & 0x01000000u) return kPrivilegeNotHeld;      // ACCESS_SYSTEM_SECURITY
  const ObjectManager::Created c = objects->create_with_payload(kind, n.flat(), util::move(payload));
  if (c.id == 0) return c.status;
  if (c.status == kNameExistsStatus) { objects->release(c.id); return objpath::kStatusNameCollision; }      // (made by another thread meanwhile)
  const uint32_t given = give_handle(p, *objects, kind, c.id, handle_at, kSuccess, wants_inherit(p, attributes));
  if (given == kSuccess) restrict_handle(p, handle_at, granted, kind);
  return given;
}

uint32_t open_payload_object(Process& p, ObjectKind kind, uint64_t attributes, uint32_t desired, uint64_t handle_at) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  if (!p.write_user_u64(handle_at, 0)) return kAccessViolation;
  Named n(work_allocator(p));
  if (const uint32_t status = resolve_name(p, *objects, attributes, false, false, &n)) return status;
  if (n.same_object != 0) return kTypeMismatch;
  if (n.res.entry.kind == objpath::EntryKind::None) return objpath::kStatusNameNotFound;
  if (n.res.entry.kind != objpath::EntryKind::Object || n.res.entry.object_kind != uint8_t(kind)) return kTypeMismatch;
  const DescriptorKind dk = descriptor_kind_of(kind);
  uint32_t granted = mapped_access(dk, desired);
  if (desired & kMaximumAllowed) granted = 0x1F0001u;
  if (granted == 0) return kAccessDeniedStatus;
  if (granted & ~0x1F0001u) return kAccessDeniedStatus;
  const ObjectManager::Created c = objects->open(kind, n.flat());
  if (c.id == 0) return c.status;
  const uint32_t given = give_handle(p, *objects, kind, c.id, handle_at, kSuccess, wants_inherit(p, attributes));
  if (given == kSuccess) restrict_handle(p, handle_at, granted, kind);
  return given;
}

uint32_t payload_of_handle(Process& p, uint64_t handle, ObjectKind kind, uint32_t rights, SharedPointer<ObjectPayload>* out) {
  ObjectManager* objects = system_objects();
  if (!objects) return kNotImplemented;
  uint64_t slot = 0;
  if (!slot_of(handle, &slot) || p.files().kind(slot) == DescriptorKind::Closed) return kInvalidHandle;
  if (p.files().kind(slot) != descriptor_kind_of(kind)) return kTypeMismatch;
  if (p.files().denied_access(slot) & rights) return kAccessDeniedStatus;
  *out = objects->payload(uint32_t(p.files().token(slot)));
  return *out ? kSuccess : kInvalidHandle;
}

}  // namespace process::windowsabi
