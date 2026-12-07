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
#include "Process/WindowsRegistry.hpp"
#include "Process/AddressSpace.hpp"
#include "Utility/Move.hpp"
#include "Process/Objects.hpp"
#include "Process/RegistryStore.hpp"
#include "Process/RegistryTree.hpp"
#include "Kernel/Sync.hpp"
#include "Process/WindowsFiles.hpp"
#include "Process/WindowsIo.hpp"
#include "Process/WindowsSyscalls.hpp"
#include "Process/WindowsTokens.hpp"
#include "Process/WindowsWait.hpp"
#include "Process/WindowsObjects.hpp"
#include "Utility/Utf16.hpp"
#include <new>

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0, kAccessViolation = 0xC0000005u, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kBufferTooSmall = 0xC0000023u,
                   kBufferOverflow = 0x80000005u, kNoMemory = 0xC0000017u, kNoResources = 0xC000009Au, kObjectTypeMismatch = 0xC0000024u, kNoMoreEntries = 0x8000001Au;
constexpr uint64_t kUnixToNt = 11644473600ull * 10000000ull;

// The tree lives in static storage and is never destroyed (a global with a destructor would need atexit, which the kernel does not have).
alignas(RegistryTree) uint8_t g_storage[sizeof(RegistryTree)];
RegistryTree* g_tree = nullptr;

// Where the tree is saved (RegistryStore.hpp): null until registry_attach_storage(), and again after registry_detach_storage().
filesystem::IFileSystem* g_store = nullptr;
uint64_t g_saved_changes = 0;      // RegistryTree::changes() as of the image last saved or read back
kernel::Mutex g_store_writer;      // one save at a time: the image is taken under the registry lock, the file is written outside it (and g_store read under this)

// The registry is shared by all the programs: one lock (the object manager's) covers it.
struct Guard {
  ISystemSync* sync;
  Guard() : sync(system_objects() ? &system_objects()->sync() : nullptr) { if (sync) sync->lock(); }
  ~Guard() { if (sync) sync->unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

uint64_t now_filetime(Process& p) { return p.host().realtime_ns() / 100 + kUnixToNt; }

// With the lock held.
RegistryTree* tree(Process& p) {
  if (!g_tree) {
    allocators::IAllocator& allocator = p.files().allocator();
    g_tree = new (static_cast<void*>(g_storage)) RegistryTree(allocator, now_filetime(p));
  }
  return g_tree;
}

// A change to the registry reaches the watches of NtNotifyChangeKey (Objects.hpp: create_key_watch) under a name of the object manager's own: "\\REGISTRY\\MACHINE\\X" is
// "/:registry/MACHINE/X". Called with the registry lock released (the watches take the same lock).
constexpr uint32_t kNotifyName = 1, kNotifyAttributes = 2, kNotifyLastSet = 4, kNotifySecurity = 8;
void registry_watch_path(StringView full_name, bool value_leaf, String* out) {
  out->assign("/:registry");
  const uint64_t first = full_name.find('\\', 1);
  if (first != StringView::npos) {
    for (uint64_t i = first; i < full_name.size(); ++i) out->append(full_name[i] == '\\' ? StringView("/") : full_name.substr(i, 1));
  }
  if (value_leaf) out->append("/\x01");
}
void notify_key_changed(Process& p, uint32_t id, bool value_leaf, uint32_t filter) {
  ObjectManager* objects = system_objects();
  if (!objects) return;
  String full(p.files().allocator()), path(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t || !t->full_name(id, &full)) return;
  }
  registry_watch_path(full.view(), value_leaf, &path);
  objects->notify_entry_changed(path.view(), value_leaf ? 3 : 1, filter);
}

bool key_of(Process& p, uint64_t handle, uint32_t* id) {
  if (handle == 0 || (handle & 3) != 0) return false;
  const uint64_t slot = handle / 4 - 1;
  if (slot >= ProcessFiles::kMaxDescriptors || p.files().kind(slot) != DescriptorKind::Key) return false;
  *id = static_cast<uint32_t>(p.files().token(slot));
  return true;
}

// The UTF-16 units of a key's name as UTF-8 (a character NUL stays a byte 0, a surrogate that is not one of a pair is kept as its three bytes).
uint32_t key_name_text(ConstByteView units, String* out) {
  out->clear();
  if (!out->reserve(units.size() / 2 * 3)) [[unlikely]] return kNoMemory;
  for (uint64_t i = 0; i + 1 < units.size(); i += 2) {
    uint32_t cp = uint32_t(units[i]) | uint32_t(units[i + 1]) << 8;
    if (cp - 0xD800u < 0x400u && i + 3 < units.size()) {
      const uint32_t low = uint32_t(units[i + 2]) | uint32_t(units[i + 3]) << 8;
      if (low - 0xDC00u < 0x400u) { cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00); i += 2; }
    }
    char bytes[4];
    uint32_t n = 0;
    if (cp < 0x80) { bytes[n++] = char(cp); }
    else if (cp < 0x800) { bytes[n++] = char(0xC0 | (cp >> 6)); bytes[n++] = char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { bytes[n++] = char(0xE0 | (cp >> 12)); bytes[n++] = char(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = char(0x80 | (cp & 0x3F)); }
    else { bytes[n++] = char(0xF0 | (cp >> 18)); bytes[n++] = char(0x80 | ((cp >> 12) & 0x3F)); bytes[n++] = char(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = char(0x80 | (cp & 0x3F)); }
    if (!out->append(StringView(bytes, n))) [[unlikely]] return kNoMemory;
  }
  return kSuccess;
}

// A value name (a UNICODE_STRING) as UTF-8, of any length a UNICODE_STRING has: the registry's own limit (16383 characters) is for the services to apply - a longer name
// is not found, and cannot be set (STATUS_INVALID_PARAMETER).
uint32_t read_value_name(Process& p, uint64_t address, String* out) {
  out->clear();
  if (address == 0) return kSuccess;
  uint8_t header[16] = {};      // (the x64 layout: a 32-bit program's structures are widened by its ntdll's WoW64 layer)
  if (!p.read_user(address, ByteView(header, 16))) [[unlikely]] return kAccessViolation;
  const uint32_t bytes = (uint32_t(header[0]) | uint32_t(header[1]) << 8) & ~1u;
  uint64_t buffer = 0;
  for (uint32_t i = 0; i < 8; ++i) buffer |= uint64_t{header[8 + i]} << (8 * i);
  if (bytes == 0) return kSuccess;
  ByteBuffer units(p.files().allocator());
  if (!units.put_zeros(bytes)) [[unlikely]] return kNoMemory;
  if (!p.read_user(buffer, units.writable_view())) [[unlikely]] return kAccessViolation;
  return util::append_utf8_from_utf16le(out, units.view()) ? kSuccess : kNoMemory;
}

// What an OBJECT_ATTRIBUTES (Length (4), RootDirectory (8, at 8), ObjectName (8, at 16), Attributes (4, at 24)) of a key call says: the key the name starts from and
// the path below it, after the parse of the object manager: a name without a root must be absolute, and only the part below \REGISTRY belongs to the registry - the
// rest of the namespace answers as the object manager does (STATUS_OBJECT_TYPE_MISMATCH for "\" or "\Device\Null", the walk's own errors for a missing directory).
struct KeyName {
  explicit KeyName(allocators::IAllocator& allocator) : path(allocator) {}
  uint32_t base = RegistryTree::kRoot;
  String path;
  bool inherit = false, open_link = false;
};
constexpr uint32_t kObjInherit = 0x2, kObjCaseInsensitive = 0x40, kObjOpenLink = 0x100;
constexpr uint32_t kNameInvalid = 0xC0000033u, kPathNotFound = 0xC000003Au, kNameNotFound = 0xC0000034u, kDatatypeMisalignment = 0x80000002u;

uint32_t read_key_name(Process& p, uint64_t attributes, KeyName* out) {
  if (attributes == 0) [[unlikely]] return kAccessViolation;
  uint8_t raw[48];
  if (!p.read_user(attributes, ByteView(raw, sizeof(raw)))) [[unlikely]] return kAccessViolation;
  auto u32 = [&](const uint8_t* at) { return uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24; };
  auto u64 = [&](const uint8_t* at) { return uint64_t(u32(at)) | uint64_t(u32(at + 4)) << 32; };
  if (u32(raw) != sizeof(raw)) [[unlikely]] return kInvalidParameter;      // Length is sizeof(OBJECT_ATTRIBUTES)
  const uint64_t root = u64(raw + 8), name_at = u64(raw + 16);
  const uint32_t flags = u32(raw + 24);
  out->inherit = (flags & kObjInherit) != 0;
  out->open_link = (flags & kObjOpenLink) != 0;
  if (name_at == 0) [[unlikely]] return kAccessViolation;      // (a key is always opened by a name, even an empty one below a root)
  uint8_t string[16];
  if (!p.read_user(name_at, ByteView(string, sizeof(string)))) [[unlikely]] return kAccessViolation;
  const uint32_t bytes = uint32_t(string[0]) | uint32_t(string[1]) << 8;
  const uint64_t buffer = u64(string + 8);
  if (bytes % 2 != 0 || bytes >= 65534) [[unlikely]] return kNameInvalid;
  if (bytes != 0 && buffer % 2 != 0) [[unlikely]] return kDatatypeMisalignment;
  ByteBuffer units(p.files().allocator());
  if (!units.put_zeros(bytes)) [[unlikely]] return kNoMemory;
  if (bytes != 0 && !p.read_user(buffer, units.writable_view())) [[unlikely]] return kAccessViolation;
  String name(p.files().allocator());
  if (const uint32_t status = key_name_text(units.view(), &name)) [[unlikely]] return status;
  if (root != 0) {
    if (!key_of(p, root, &out->base)) [[unlikely]] return kInvalidHandle;
    if (name.view().starts_with('\\')) [[unlikely]] return kRegPathSyntax;      // below a key the name is relative
    return out->path.assign(name.view()) ? kSuccess : kNoMemory;
  }
  const StringView text = name.view();
  if (!text.starts_with('\\')) [[unlikely]] return kRegPathSyntax;      // without a parent key the name has to be a full path (an empty one too)
  uint64_t end = text.find('\\', 1);
  if (end == StringView::npos) end = text.size();
  static constexpr StringView kRegistry = "REGISTRY";
  const StringView first = text.substr(1, end - 1);
  if (!RegistryTree::names_equal(first, kRegistry)) {      // somewhere else in the object namespace: what is there is no key
    objpath::EntryKind kind = objpath::EntryKind::None;
    uint8_t object_kind = 0;
    if (const uint32_t status = object_namespace_kind(text, (flags & kObjCaseInsensitive) != 0, &kind, &object_kind)) return status;
    return kind == objpath::EntryKind::None ? kNameNotFound : kObjectTypeMismatch;
  }
  out->base = RegistryTree::kRoot;
  return out->path.assign(text.without_prefix(end)) ? kSuccess : kNoMemory;
}

// The same for the hive services (NtLoadKey, NtUnloadKey, ...): the key the name starts from and the path below it (no backslash in front).
uint32_t read_attributes(Process& p, uint64_t attributes, uint32_t* base, String* path, bool* inherit) {
  KeyName name(p.files().allocator());
  const uint32_t status = read_key_name(p, attributes, &name);
  if (status != kSuccess) [[unlikely]] return status;
  *base = name.base;
  *inherit = name.inherit;
  StringView rest = name.path.view();
  while (rest.starts_with('\\')) rest = rest.without_prefix(1);
  return path->assign(rest) ? kSuccess : kNoMemory;
}

uint32_t give_handle(Process& p, uint32_t id, bool inherit, uint64_t* handle) {
  const int64_t slot = p.files().open_token(DescriptorKind::Key, id);
  if (slot < 0) return kNoResources;
  p.files().set_handle_flags(uint64_t(slot), inherit, false);
  *handle = (uint64_t(slot) + 1) * 4;
  return kSuccess;
}

// The registry view of a key call (RegistryTree::OpenRequest). As on Windows, the NT services take KEY_WOW64_32KEY and KEY_WOW64_64KEY from a 32-bit program
// only (its WoW64 layer redirects; the default view is the 32-bit one), and ignore both from a 64-bit one. A 64-bit advapi32 that is asked for KEY_WOW64_32KEY
// passes kOptionWow64View32 among the create or open options instead (TCOS_REG_OPTION_WOW64_32KEY in tcos_syscalls.h, which Windows does in advapi32 itself).
constexpr uint32_t kKeyWow64View64 = 0x100, kKeyWow64View32 = 0x200;
constexpr uint64_t kOptionWow64View32 = 0x80000000u;
void choose_view(Process& p, uint32_t access, uint64_t options, RegistryTree::OpenRequest* request) {
  const AddressSpace* space = p.address_space();
  if (space && space->is_32bit()) {
    request->view32 = (access & kKeyWow64View64) == 0;
    request->explicit32 = request->view32 && (access & kKeyWow64View32) != 0;
  } else {
    request->view32 = request->explicit32 = (options & kOptionWow64View32) != 0;
  }
}

// NtCreateKey / NtOpenKey: `create_link` (REG_OPTION_CREATE_LINK) makes the key a symbolic link; `options` are the create or open options (for the view). The
// handle is 0 whenever the call fails.
uint32_t open_or_create(Process& p, const SyscallRequest& r, bool create, bool create_link, uint64_t options, uint32_t* disposition) {
  if (r.args[0] == 0) [[unlikely]] return kAccessViolation;
  if (r.args[2] == 0) [[unlikely]] return kAccessViolation;
  if (!p.write_user_u64(r.args[0], 0)) [[unlikely]] return kAccessViolation;
  // No rights asked for (KEY_WOW64_64KEY and KEY_WOW64_32KEY choose a view, they are no rights) is STATUS_ACCESS_DENIED: at once for an open, and for a create when the
  // key is already there (a key that is made gives its creator a handle whatever it asked for).
  const bool no_rights = (r.args[1] & 0xFFFFFCFFu) == 0;
  if (no_rights && !create) [[unlikely]] return 0xC0000022u;
  KeyName name(p.files().allocator());
  uint32_t status = read_key_name(p, r.args[2], &name);
  if (status != kSuccess) [[unlikely]] return status;
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) [[unlikely]] return kNoMemory;
  RegistryTree::OpenRequest request;
  request.create = create;
  request.create_link = create && create_link;
  request.open_link = name.open_link;
  request.now = now_filetime(p);
  choose_view(p, uint32_t(r.args[1]), options, &request);
  uint32_t id = 0;
  bool created = false;
  status = t->open_path(name.base, name.path.view(), request, &id, &created);
  if (status != kSuccess) return status;
  if (no_rights && !created) [[unlikely]] return 0xC0000022u;
  uint64_t handle = 0;
  status = give_handle(p, id, name.inherit, &handle);
  if (status != kSuccess) [[unlikely]] return status;
  t->add_handle(id);
  if (!p.write_user_u64(r.args[0], handle)) [[unlikely]] { p.close_descriptor(handle / 4 - 1); return kAccessViolation; }
  if (disposition) *disposition = created ? 1u : 2u;      // REG_CREATED_NEW_KEY / REG_OPENED_EXISTING_KEY
  return kSuccess;
}

void put32(ByteBuffer& b, uint32_t v) { b.put32(v); }
void put64(ByteBuffer& b, uint64_t v) { b.put32(static_cast<uint32_t>(v)); b.put32(static_cast<uint32_t>(v >> 32)); }

// Copies a finished record to the caller: nothing and STATUS_BUFFER_TOO_SMALL if even the fixed part does not fit, the part that fits and STATUS_BUFFER_OVERFLOW if the
// variable part is cut, else all of it. *result is always the size needed.
uint32_t deliver(Process& p, uint64_t buffer, uint32_t length, uint64_t result, const ByteBuffer& record, uint32_t fixed) {
  const uint64_t size = record.size();
  if (result != 0 && !p.write_user_u32(result, static_cast<uint32_t>(size))) return kAccessViolation;
  if (length < fixed) return kBufferTooSmall;
  const uint64_t n = size < length ? size : length;
  if (n != 0 && !p.write_user(buffer, record.view().first(n))) return kAccessViolation;
  return size > length ? kBufferOverflow : kSuccess;
}

bool utf16_of(ByteBuffer& out, StringView text) { return util::append_utf16le(&out, text); }

}  // namespace

void key_token_add(uint64_t token) {
  Guard guard;
  if (g_tree) g_tree->add_handle(static_cast<uint32_t>(token));
}
void key_token_release(uint64_t token) {
  Guard guard;
  if (g_tree) g_tree->release_handle(static_cast<uint32_t>(token));
}

uint32_t nt_create_key(Process& p, const SyscallRequest& r) {
  if ((r.args[1] & 0x01000000u) && !caller_privilege_enabled(p, 8 /* SeSecurityPrivilege */)) return 0xC0000061u;
  // NtCreateKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, PULONG Disposition)
  uint64_t disposition_at = 0, options = 0;
  if (!argument(p, r, 6, &disposition_at) || !argument(p, r, 5, &options)) return kAccessViolation;
  uint32_t disposition = 0;
  const uint32_t status = open_or_create(p, r, true, (options & 2) != 0, options, &disposition);
  if (status == kSuccess && disposition_at != 0 && !p.write_user_u32(disposition_at, disposition)) return kAccessViolation;
  uint64_t handle = 0;
  if (status == kSuccess && disposition == 1 && p.read_user_u64(r.args[0], &handle) && handle != 0) {
    uint32_t made = 0;
    if (key_of(p, handle, &made)) {
      if (options & 1) {      // REG_OPTION_VOLATILE: the key (and what is made under it) is not saved to disk
        Guard guard;
        if (RegistryTree* t = tree(p)) t->set_volatile(made, true);
      }
      notify_key_changed(p, made, false, kNotifyName);
    }
  }
  if (status == kSuccess && p.read_user_u64(r.args[0], &handle) && handle != 0) {      // the handle holds the rights asked for
    static const security::GenericMapping kKeyMapping = {0x20019, 0x20006, 0x20019, 0xF003F};
    uint32_t want = uint32_t(r.args[1]) & ~0x300u;      // (KEY_WOW64_64KEY, KEY_WOW64_32KEY: a view, no rights)
    uint32_t rights = (want & 0x02000000u) ? kKeyMapping.all : kKeyMapping.map(want);
    p.files().set_denied_access(handle / 4 - 1, ~rights);
  }
  return status;
}
// A key that was opened is held to its descriptor (if it has one): the rights asked for must be allowed to the calling thread; if not, the handle is closed again.
uint32_t open_key_checked(Process& p, const SyscallRequest& r, uint64_t options) {
  if (const uint32_t gate = impersonation_gate(p)) return gate;
  if ((r.args[1] & 0x01000000u) && !caller_privilege_enabled(p, 8 /* SeSecurityPrivilege */)) return 0xC0000061u;      // STATUS_PRIVILEGE_NOT_HELD
  uint32_t status = open_or_create(p, r, false, false, options, nullptr);
  uint64_t handle = 0;
  if (status != kSuccess || !p.read_user_u64(r.args[0], &handle) || handle == 0) return status;
  const uint64_t slot = handle / 4 - 1;
  uint32_t granted = 0;
  static const security::GenericMapping kKeyMapping = {0x20019, 0x20006, 0x20019, 0xF003F};
  if (const uint32_t refused = open_with_descriptor(p, 'k', p.files().token(slot), uint32_t(r.args[1]) & ~0x300u /* (the WOW64 view flags are no rights) */, kKeyMapping, &granted)) {
    p.close_descriptor(slot);
    p.write_user_u64(r.args[0], 0);
    return refused;
  }
  p.files().set_denied_access(slot, ~granted);
  return kSuccess;
}
uint32_t nt_open_key(Process& p, const SyscallRequest& r) { return open_key_checked(p, r, 0); }
// NtOpenKeyEx(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG OpenOptions)
uint32_t nt_open_key_ex(Process& p, const SyscallRequest& r) { return open_key_checked(p, r, r.args[3]); }

bool key_is_deleted(Process& p, uint64_t token) {
  Guard guard;
  RegistryTree* t = tree(p);
  const RegKey* k = t ? t->key(static_cast<uint32_t>(token)) : nullptr;
  return k && k->deleted;
}

void key_handle_closed(Process& p, uint64_t handle) {
  if (ObjectManager* objects = system_objects()) objects->close_key_watch(p.id(), handle);
}

bool key_full_name(Process& p, uint64_t token, String* out) {
  Guard guard;
  RegistryTree* t = tree(p);
  return t && t->full_name(static_cast<uint32_t>(token), out);
}

uint32_t nt_query_key(Process& p, const SyscallRequest& r) {
  // NtQueryKey(HANDLE, KEY_INFORMATION_CLASS, PVOID, ULONG Length, PULONG ResultLength)
  uint64_t result = 0;
  if (!argument(p, r, 4, &result)) return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  const uint32_t info_class = static_cast<uint32_t>(r.args[1]), length = static_cast<uint32_t>(r.args[3]);
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  const RegKey* k = t->key(id);
  if (!k) return kInvalidHandle;
  if (k->deleted) return kRegKeyDeleted;
  const RegistryTree::Statistics s = t->statistics(id);
  const uint32_t name_bytes = utf16_units(k->name.view()) * 2;
  ByteBuffer record(p.files().allocator());
  uint32_t fixed = 0;
  switch (info_class) {
    case 0:      // KeyBasicInformation
      put64(record, k->write_time); put32(record, 0); put32(record, name_bytes);
      fixed = 16;
      if (!utf16_of(record, k->name.view())) return kNoMemory;
      break;
    case 1:      // KeyNodeInformation
      put64(record, k->write_time); put32(record, 0); put32(record, 20 + name_bytes); put32(record, 0); put32(record, name_bytes);
      fixed = 20;
      if (!utf16_of(record, k->name.view())) return kNoMemory;
      break;
    case 2:      // KeyFullInformation
      put64(record, k->write_time); put32(record, 0); put32(record, 44); put32(record, 0); put32(record, s.subkeys); put32(record, s.max_subkey_name_bytes);
      put32(record, 0); put32(record, s.values); put32(record, s.max_value_name_bytes); put32(record, s.max_value_data_bytes);
      fixed = 44;
      break;
    case 3: {    // KeyNameInformation: the whole path
      String full(p.files().allocator());
      if (!t->full_name(id, &full)) return kNoMemory;
      put32(record, utf16_units(full.view()) * 2);
      fixed = 4;
      if (!utf16_of(record, full.view())) return kNoMemory;
      break;
    }
    case 4:      // KeyCachedInformation: the length of the name, not the name
      put64(record, k->write_time); put32(record, 0); put32(record, s.subkeys); put32(record, s.max_subkey_name_bytes); put32(record, s.values); put32(record, s.max_value_name_bytes);
      put32(record, s.max_value_data_bytes); put32(record, name_bytes); put32(record, 0);
      fixed = 40;
      break;
    case 5:      // KeyFlagsInformation
      put32(record, 0); put32(record, k->volatile_key ? 1 : 0); put32(record, 0);
      fixed = 12;
      break;
    default: return kInvalidParameter;
  }
  return deliver(p, r.args[2], length, result, record, fixed);
}

uint32_t nt_enumerate_key(Process& p, const SyscallRequest& r) {
  // NtEnumerateKey(HANDLE, ULONG Index, KEY_INFORMATION_CLASS, PVOID, ULONG Length, PULONG ResultLength)
  uint64_t length_arg = 0, result = 0;
  if (!argument(p, r, 4, &length_arg) || !argument(p, r, 5, &result)) return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  const uint32_t index = static_cast<uint32_t>(r.args[1]), info_class = static_cast<uint32_t>(r.args[2]), length = static_cast<uint32_t>(length_arg);
  if (info_class > 3) return kInvalidParameter;
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  const RegKey* k = t->key(id);
  if (!k) return kInvalidHandle;
  if (k->deleted) return kRegKeyDeleted;
  uint32_t seen = 0;
  const RegKey* child = nullptr;
  for (uint64_t i = 0; i < k->subkeys.count(); ++i) {
    const RegKey* c = t->key(k->subkeys[i]);
    if (!c || c->deleted) continue;
    if (seen++ == index) { child = c; break; }
  }
  if (!child) return kNoMoreEntries;
  const uint32_t name_bytes = utf16_units(child->name.view()) * 2;
  ByteBuffer record(p.files().allocator());
  uint32_t fixed = 0;
  switch (info_class) {
    case 0: put64(record, child->write_time); put32(record, 0); put32(record, name_bytes); fixed = 16; break;
    case 1: put64(record, child->write_time); put32(record, 0); put32(record, 20 + name_bytes); put32(record, 0); put32(record, name_bytes); fixed = 20; break;
    case 2: return kInvalidParameter;
    default: put32(record, name_bytes); fixed = 4; break;      // KeyNameInformation
  }
  if (!utf16_of(record, child->name.view())) return kNoMemory;
  return deliver(p, r.args[3], length, result, record, fixed);
}

namespace {
// KEY_VALUE_*_INFORMATION for a value: 0 basic, 1 full, 2 partial (3 and 4 are the 64-bit aligned forms of 1 and 2; KEY_VALUE_PARTIAL_INFORMATION_ALIGN64 has no
// TitleIndex: { ULONG Type; ULONG DataLength; UCHAR Data[]; }).
uint32_t value_record(Process& p, const RegValue& v, uint32_t info_class, ByteBuffer& record, uint32_t* fixed) {
  const uint32_t name_bytes = utf16_units(v.name.view()) * 2, data_bytes = static_cast<uint32_t>(v.data.size());
  switch (info_class) {
    case 0:
      put32(record, 0); put32(record, v.type); put32(record, name_bytes);
      *fixed = 12;
      if (!utf16_of(record, v.name.view())) return kNoMemory;
      return kSuccess;
    case 1: case 3: {
      const uint32_t offset = (20 + name_bytes + 7) & ~7u;
      put32(record, 0); put32(record, v.type); put32(record, offset); put32(record, data_bytes); put32(record, name_bytes);
      *fixed = 20;
      if (!utf16_of(record, v.name.view())) return kNoMemory;
      if (!record.put_zeros(offset - record.size()) || !record.append(v.data.view())) return kNoMemory;
      return kSuccess;
    }
    case 2:
      put32(record, 0); put32(record, v.type); put32(record, data_bytes);
      *fixed = 12;
      if (!record.append(v.data.view())) return kNoMemory;
      return kSuccess;
    case 4:
      put32(record, v.type); put32(record, data_bytes);
      *fixed = 8;
      if (!record.append(v.data.view())) return kNoMemory;
      return kSuccess;
    default: return kInvalidParameter;
  }
  (void)p;
}
}  // namespace

uint32_t nt_enumerate_value_key(Process& p, const SyscallRequest& r) {
  // NtEnumerateValueKey(HANDLE, ULONG Index, KEY_VALUE_INFORMATION_CLASS, PVOID, ULONG Length, PULONG ResultLength)
  uint64_t length_arg = 0, result = 0;
  if (!argument(p, r, 4, &length_arg) || !argument(p, r, 5, &result)) return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  const uint32_t index = static_cast<uint32_t>(r.args[1]), info_class = static_cast<uint32_t>(r.args[2]), length = static_cast<uint32_t>(length_arg);
  if (info_class > 4) return kInvalidParameter;
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  const RegKey* k = t->key(id);
  if (!k) return kInvalidHandle;
  if (k->deleted) return kRegKeyDeleted;
  if (index >= k->values.count() || !k->values[index]) return kNoMoreEntries;
  ByteBuffer record(p.files().allocator());
  uint32_t fixed = 0;
  const uint32_t status = value_record(p, *k->values[index], info_class, record, &fixed);
  if (status != kSuccess) [[unlikely]] return status;
  return deliver(p, r.args[3], length, result, record, fixed);
}

uint32_t nt_query_value_key(Process& p, const SyscallRequest& r) {
  // NtQueryValueKey(HANDLE, PUNICODE_STRING ValueName, KEY_VALUE_INFORMATION_CLASS, PVOID, ULONG Length, PULONG ResultLength)
  uint64_t length_arg = 0, result = 0;
  if (!argument(p, r, 4, &length_arg) || !argument(p, r, 5, &result)) return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  const uint32_t info_class = static_cast<uint32_t>(r.args[2]), length = static_cast<uint32_t>(length_arg);
  if (info_class > 4) return kInvalidParameter;
  String name(p.files().allocator());
  if (const uint32_t s = read_value_name(p, r.args[1], &name); s != kSuccess) [[unlikely]] return s;
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  const RegKey* k = t->key(id);
  if (!k) return kInvalidHandle;
  if (k->deleted) return kRegKeyDeleted;
  const RegValue* v = t->find_value(id, name.view());
  if (!v) return kRegNameNotFound;
  ByteBuffer record(p.files().allocator());
  uint32_t fixed = 0;
  const uint32_t status = value_record(p, *v, info_class, record, &fixed);
  if (status != kSuccess) [[unlikely]] return status;
  return deliver(p, r.args[3], length, result, record, fixed);
}

uint32_t nt_query_license_value(Process& p, const SyscallRequest& r) {
  // NtQueryLicenseValue(PUNICODE_STRING Name, PULONG Type, PVOID Data, ULONG DataSize, PULONG ResultDataSize): a value of the licence policy, the REG_BINARY ProductPolicy of
  // \Registry\Machine\System\CurrentControlSet\Control\ProductOptions (its layout: RegistryTree::make_defaults).
  uint64_t result_at = 0;
  if (!argument(p, r, 4, &result_at)) [[unlikely]] return kAccessViolation;
  const uint64_t name_at = r.args[0], type_at = r.args[1], data_at = r.args[2];
  const uint32_t length = static_cast<uint32_t>(r.args[3]);
  if (name_at == 0 || result_at == 0) [[unlikely]] return kInvalidParameter;
  uint8_t header[16] = {};
  if (!p.read_user(name_at, ByteView(header, 16))) [[unlikely]] return kAccessViolation;
  uint64_t buffer_at = 0;
  for (uint32_t i = 0; i < 8; ++i) buffer_at |= uint64_t{header[8 + i]} << (8 * i);
  if ((header[0] | header[1]) == 0 || buffer_at == 0) [[unlikely]] return kInvalidParameter;      // an empty name
  String name(p.files().allocator());
  if (const uint32_t s = read_value_name(p, name_at, &name); s != kSuccess) [[unlikely]] return s;
  ByteBuffer policy(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) [[unlikely]] return kNoMemory;
    uint32_t id = 0;
    bool created = false;
    if (t->resolve(RegistryTree::kRoot, StringView("MACHINE\\SYSTEM\\CurrentControlSet\\Control\\ProductOptions"), false, 0, &id, &created) != kSuccess) return kRegNameNotFound;
    const RegValue* v = t->find_value(id, StringView("ProductPolicy"));
    if (!v || !policy.append(v->data.view())) return kRegNameNotFound;
  }
  ByteReader reader(policy.view());
  (void)reader.le32();      // Size
  const uint32_t data_size = reader.le32();
  if (!reader.skip(12) || data_size > reader.remaining()) [[unlikely]] return kRegNameNotFound;
  ByteReader values(reader.take(data_size));
  String entry_name(p.files().allocator());
  while (values.remaining() >= 16) {
    ByteReader entry(values.rest());
    const uint32_t size = entry.le16(), name_size = entry.le16(), type = entry.le16(), value_size = entry.le16();
    if (size < 16 || size > values.remaining() || 16u + name_size + value_size > size) [[unlikely]] break;      // a damaged policy ends the search
    if (!entry.skip(8)) [[unlikely]] break;
    const ConstByteView name_units = entry.take(name_size), data = entry.take(value_size);
    if (!entry.ok()) [[unlikely]] break;
    if (key_name_text(name_units, &entry_name) != kSuccess) [[unlikely]] return kNoMemory;
    if (RegistryTree::names_equal(entry_name.view(), name.view())) {
      if (type_at != 0 && !p.write_user_u32(type_at, type)) return kAccessViolation;
      if (!p.write_user_u32(result_at, value_size)) return kAccessViolation;
      if (length < value_size) return kBufferTooSmall;
      if (value_size != 0 && !p.write_user(data_at, data)) return kAccessViolation;
      return kSuccess;
    }
    if (!values.skip(size)) [[unlikely]] break;
  }
  return kRegNameNotFound;
}

uint32_t nt_set_value_key(Process& p, const SyscallRequest& r) {
  // NtSetValueKey(HANDLE, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type, PVOID Data, ULONG DataSize)
  uint64_t type = 0, data_at = 0, size = 0;
  if (!argument(p, r, 3, &type) || !argument(p, r, 4, &data_at) || !argument(p, r, 5, &size)) return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  size &= 0xFFFFFFFFu;
  if (size > kRegMaxValueBytes) return kInvalidParameter;
  String name(p.files().allocator());
  if (const uint32_t s = read_value_name(p, r.args[1], &name); s != kSuccess) [[unlikely]] return s;
  ByteBuffer data(p.files().allocator());
  if (size != 0) {
    if (!data.put_zeros(size)) return kNoMemory;
    if (!p.read_user(data_at, data.writable_view())) return kAccessViolation;
  }
  uint32_t status;
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) return kNoMemory;
    const RegKey* k = t->key(id);
    if (k && k->link && !(RegistryTree::names_equal(name.view(), "SymbolicLinkValue") && uint32_t(type) == kRegLinkType)) return 0xC0000022u;      // a link key holds its target and nothing else: STATUS_ACCESS_DENIED
    status = t->set_value(id, name.view(), static_cast<uint32_t>(type), data.view(), now_filetime(p));
  }
  if (status == kSuccess) notify_key_changed(p, id, true, kNotifyLastSet);
  return status;
}

uint32_t nt_delete_key(Process& p, const SyscallRequest& r) {
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  uint32_t status;
  String gone(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) [[unlikely]] return kNoMemory;
    if (const RegKey* k = t->key(id); k && k->deleted) return kSuccess;      // (deleted already, through this handle or another: nothing more to do)
    t->full_name(id, &gone);
    status = t->delete_key(id);
  }
  if (status == kSuccess && !gone.empty()) if (ObjectManager* objects = system_objects()) {      // the watches of the key above hear of it
    String path(p.files().allocator());
    registry_watch_path(gone.view(), false, &path);
    objects->notify_entry_changed(path.view(), 2, kNotifyName);
  }
  if (status == kSuccess) if (ObjectManager* objects = system_objects()) {      // the descriptor kept for the key goes with it
    char key[16];
    objects->security_forget(StringView(key, ObjectManager::object_key('k', id, key)));
  }
  return status;
}

uint32_t nt_delete_value_key(Process& p, const SyscallRequest& r) {
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  String name(p.files().allocator());
  if (const uint32_t s = read_value_name(p, r.args[1], &name); s != kSuccess) [[unlikely]] return s;
  uint32_t status;
  {
    Guard guard;
    RegistryTree* t = tree(p);
    status = t ? t->delete_value(id, name.view(), now_filetime(p)) : kNoMemory;
  }
  if (status == kSuccess) notify_key_changed(p, id, true, kNotifyLastSet);
  return status;
}

uint32_t nt_flush_key(Process& p, const SyscallRequest& r);


// ---- renaming, several values at once, information, notifications, hive files ---------------------------------------------------------------------------------------

namespace {
constexpr uint32_t kPrivilegeNotHeld = 0xC0000061u, kAccessDenied = 0xC0000022u, kPending = 0x103u, kObjectNameCollision = 0xC0000035u, kObjectNameNotFound = 0xC0000034u;
constexpr uint32_t kSeBackupPrivilege = 17, kSeRestorePrivilege = 18;
constexpr uint64_t kMaxHiveBytes = 64ull << 20;

// IO_STATUS_BLOCK { Status (4), Information (8, at 8) }.
void set_io_status(Process& p, uint64_t address, uint32_t status) {
  if (address != 0 && p.arch() == UserArch::X86_32) { p.write_user_u32(address, status); p.write_user_u32(address + 4, 0); }      // (a 32-bit program's: two 32-bit fields)
  else if (address != 0) { p.write_user_u32(address, status); p.write_user_u64(address + 8, 0); }
}

// The file behind a handle that was opened for the hive services; null if it is not a file.
OpenObject* file_of(Process& p, uint64_t handle) {
  if (handle == 0 || (handle & 3) != 0) return nullptr;
  const uint64_t slot = handle / 4 - 1;
  if (slot >= ProcessFiles::kMaxDescriptors || p.files().kind(slot) != DescriptorKind::File) return nullptr;
  OpenObject* o = p.files().object(slot);
  return o && o->file ? o : nullptr;
}

// Reads a whole file into `out` (at most kMaxHiveBytes).
uint32_t read_all(Process& p, OpenObject& file, ByteBuffer* out) {
  const uint64_t size = p.files().size_of(file);
  if (size > kMaxHiveBytes) return kInvalidParameter;
  if (size == 0) return kSuccess;
  if (!out->put_zeros(size)) return kNoMemory;
  uint64_t got = 0;
  if (p.files().read(file, 0, out->writable_view(), &got) != filesystem::Status::Ok || got != size) return 0xC0000185u;      // STATUS_IO_DEVICE_ERROR
  return kSuccess;
}

// The file an OBJECT_ATTRIBUTES names, read whole. `path` (if not null) gets the cleaned virtual path.
uint32_t read_file_by_attributes(Process& p, uint64_t attributes, ByteBuffer* out, String* path) {
  String name(p.files().allocator()), virtual_path(p.files().allocator());
  if (attributes == 0) return kAccessViolation;
  uint8_t raw[32];
  if (!p.read_user(attributes, ByteView(raw, 32))) return kAccessViolation;
  uint64_t name_at = 0;
  for (int i = 0; i < 8; ++i) name_at |= uint64_t{raw[16 + i]} << (8 * i);
  if (name_at == 0) return kInvalidParameter;
  uint32_t status = read_unicode_string_argument(p, name_at, &name);
  if (status != kSuccess) [[unlikely]] return status;
  if (p.files().resolve(name.view(), &virtual_path) != PathResult::Ok) return 0xC0000033u;      // STATUS_OBJECT_NAME_INVALID
  OpenFlags flags;
  flags.read = true;
  flags.must_not_be_directory = true;
  uint32_t slot = 0;
  const filesystem::Status opened = p.files().open(virtual_path.view(), flags, &slot);
  if (opened != filesystem::Status::Ok) return opened == filesystem::Status::NotFound ? kObjectNameNotFound : 0xC0000001u;
  OpenObject* file = p.files().object(slot);
  status = file ? read_all(p, *file, out) : kInvalidHandle;
  p.files().close(slot);
  if (status == kSuccess && path) path->assign(virtual_path.view());
  return status;
}

// Writes `image` as the whole content of the file at a virtual path (made if it is not there).
uint32_t write_file_at(Process& p, StringView virtual_path, ConstByteView image) {
  OpenFlags flags;
  flags.write = true;
  flags.create = true;
  flags.truncate = true;
  uint32_t slot = 0;
  if (p.files().open(virtual_path, flags, &slot) != filesystem::Status::Ok) return kAccessDenied;
  OpenObject* file = p.files().object(slot);
  uint64_t done = 0;
  const bool ok = file && p.files().write(*file, 0, image, &done) == filesystem::Status::Ok && done == image.size();
  p.files().close(slot);
  return ok ? kSuccess : 0xC0000185u;
}

uint32_t save_image(Process& p, uint32_t id, ByteBuffer* image) {
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  if (!t->alive(id)) return kRegKeyDeleted;
  return t->save(id, image) ? kSuccess : kNoMemory;
}
}  // namespace

uint32_t nt_rename_key(Process& p, const SyscallRequest& r) {
  // NtRenameKey(HANDLE KeyHandle, PUNICODE_STRING NewName): the handle must hold KEY_WRITE; a name another subkey of the parent has (the key's own name too) is
  // STATUS_CANNOT_DELETE, as the old name cannot be given up for it.
  if (r.args[1] == 0) [[unlikely]] return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) [[unlikely]] return kInvalidHandle;
  String name(p.files().allocator());
  uint32_t status = read_unicode_string_argument(p, r.args[1], &name);
  if (status != kSuccess) [[unlikely]] return status;
  if (!RegistryTree::valid_key_name(name.view())) [[unlikely]] return kInvalidParameter;      // (an empty name, or one too long, before the rights)
  if (p.files().denied_access(r.args[0] / 4 - 1) & 0x20006u) [[unlikely]] return kAccessDenied;      // KEY_WRITE
  String old_name(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) return kNoMemory;
    t->full_name(id, &old_name);
    status = t->rename_key(id, name.view(), now_filetime(p));
  }
  if (status == kSuccess) {
    notify_key_changed(p, id, false, kNotifyName);
    if (ObjectManager* objects = system_objects()) if (!old_name.empty()) {
      String path(p.files().allocator());
      registry_watch_path(old_name.view(), false, &path);
      objects->notify_entry_changed(path.view(), 2, kNotifyName);
    }
  }
  return status;
}

uint32_t nt_query_multiple_value_key(Process& p, const SyscallRequest& r) {
  // NtQueryMultipleValueKey(HANDLE, PKEY_VALUE_ENTRY ValueEntries, ULONG EntryCount, PVOID ValueBuffer, PULONG BufferLength, PULONG RequiredBufferLength)
  // KEY_VALUE_ENTRY { PUNICODE_STRING ValueName (0); ULONG DataLength (8); ULONG DataOffset (12); ULONG Type (16); } = 24 bytes
  uint64_t length_at = 0, required_at = 0;
  if (!argument(p, r, 4, &length_at) || !argument(p, r, 5, &required_at)) return kAccessViolation;
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  const uint32_t count = static_cast<uint32_t>(r.args[2]);
  if (count == 0 || count > 1024 || length_at == 0) return kInvalidParameter;
  uint8_t four[4];
  if (!p.read_user(length_at, ByteView(four, 4))) return kAccessViolation;
  const uint64_t capacity = four[0] | (four[1] << 8) | (four[2] << 16) | (uint64_t{four[3]} << 24);
  ByteBuffer entries(p.files().allocator());
  if (!entries.put_zeros(uint64_t{count} * 24) || !p.read_user(r.args[1], entries.writable_view())) return kAccessViolation;
  ByteBuffer data(p.files().allocator());
  ByteBuffer meta(p.files().allocator());      // per entry: data length, offset, type
  uint32_t status = kSuccess;
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) return kNoMemory;
    if (!t->alive(id)) return kRegKeyDeleted;
    for (uint32_t i = 0; i < count && status == kSuccess; ++i) {
      uint64_t name_at = 0;
      for (int b = 0; b < 8; ++b) name_at |= uint64_t{entries.view()[uint64_t{i} * 24 + b]} << (8 * b);
      String name(p.files().allocator());
      if (name_at != 0) { status = read_unicode_string_argument(p, name_at, &name); if (status != kSuccess) break; }
      const RegValue* v = t->find_value(id, name.view());
      if (!v) { status = kRegNameNotFound; break; }
      if (!data.put_zeros((8 - (data.size() & 7)) & 7)) { status = kNoMemory; break; }
      const uint64_t offset = data.size();
      if (!data.append(v->data.view()) || !meta.put32(static_cast<uint32_t>(v->data.size())) || !meta.put32(static_cast<uint32_t>(offset)) || !meta.put32(v->type)) status = kNoMemory;
    }
  }
  if (status != kSuccess) [[unlikely]] return status;
  if (required_at != 0 && !p.write_user_u32(required_at, static_cast<uint32_t>(data.size()))) return kAccessViolation;
  for (uint32_t i = 0; i < count; ++i) {      // the entries tell where each value goes, also when the buffer is too small for them
    uint8_t out[12];
    for (int b = 0; b < 12; ++b) out[b] = meta.view()[uint64_t{i} * 12 + b];
    if (!p.write_user(r.args[1] + uint64_t{i} * 24 + 8, ConstByteView(out, 12))) return kAccessViolation;
  }
  if (data.size() > capacity) return kBufferOverflow;
  if (data.size() != 0 && !p.write_user(r.args[3], data.view())) return kAccessViolation;
  if (!p.write_user_u32(length_at, static_cast<uint32_t>(data.size()))) return kAccessViolation;
  return kSuccess;
}

uint32_t nt_set_information_key(Process& p, const SyscallRequest& r) {
  // NtSetInformationKey(HANDLE, KEY_SET_INFORMATION_CLASS, PVOID, ULONG Length): 0 write time; 1 Wow64 flags, 2 control flags, 3 virtualization, 4 debug, 5 handle tags (checked, not kept)
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  const uint32_t info_class = static_cast<uint32_t>(r.args[1]), length = static_cast<uint32_t>(r.args[3]);
  if (info_class > 5) return kInvalidParameter;
  if (length < (info_class == 0 ? 8u : 4u)) return 0xC0000004u;      // STATUS_INFO_LENGTH_MISMATCH
  if (info_class == 0) {
    uint64_t when = 0;
    if (!p.read_user_u64(r.args[2], &when)) return kAccessViolation;
    Guard guard;
    RegistryTree* t = tree(p);
    RegKey* k = t ? t->key(id) : nullptr;
    if (!k) return kInvalidHandle;
    if (k->deleted) return kRegKeyDeleted;
    k->write_time = when;
  }
  return kSuccess;
}

namespace {
// NtNotifyChangeKey and ..MultipleKeys. `event`: a handle or 0. With `asynchronous` and an event the watch belongs to the kernel, which signals the event at the first change;
// STATUS_PENDING comes back. Without, the call waits for a change, and the IO_STATUS_BLOCK says STATUS_SUCCESS when it comes.
uint32_t notify_change(Process& p, uint64_t key_handle, uint64_t event, uint64_t status_block, uint32_t filter, bool subtree, bool asynchronous) {
  uint32_t id = 0;
  if (!key_of(p, key_handle, &id)) return kInvalidHandle;
  if ((filter & ~0xFu) != 0) [[unlikely]] return kInvalidParameter;      // REG_NOTIFY_CHANGE_* (0 is taken: a request that no change answers, as on Windows)
  ObjectManager* objects = system_objects();
  if (!objects) return 0xC0000002u;
  uint32_t event_object = 0;
  if (event != 0) {
    if ((event & 3) != 0 || event / 4 - 1 >= ProcessFiles::kMaxDescriptors || p.files().kind(event / 4 - 1) != DescriptorKind::Event) return kObjectTypeMismatch;
    event_object = static_cast<uint32_t>(p.files().token(event / 4 - 1));
  }
  String full(p.files().allocator()), path(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) return kNoMemory;
    if (!t->alive(id)) return kRegKeyDeleted;
    t->full_name(id, &full);
  }
  registry_watch_path(full.view(), false, &path);
  if (asynchronous) {      // the handle's own notification: made by its first request (whose filter and subtree it keeps), joined by the later ones
    const uint32_t status = objects->arm_key_watch(path.view(), subtree, filter, event_object, p.id(), key_handle);
    if (status != kSuccess) [[unlikely]] return status;
    set_io_status(p, status_block, kPending);
    return kPending;
  }
  const ObjectManager::Created c = objects->create_key_watch(path.view(), subtree, filter, 0, p.id());
  if (c.id == 0) [[unlikely]] return c.status != 0 ? c.status : kNoMemory;
  const uint32_t watch = c.id;
  const uint32_t status = wait_until(p, ~uint64_t{0}, [&]() -> uint64_t { return objects->key_watch_fired_locked(watch) ? uint64_t{kSuccess} : kWaitPending; });
  objects->release(watch);
  if (status == kSuccess && event_object != 0) objects->set_event(event_object, nullptr);
  set_io_status(p, status_block, status);
  return status;
}
}  // namespace

uint32_t nt_notify_change_key(Process& p, const SyscallRequest& r) {
  // NtNotifyChangeKey(HANDLE KeyHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, ULONG CompletionFilter, BOOLEAN WatchTree,
  //                   PVOID Buffer, ULONG BufferSize, BOOLEAN Asynchronous)
  uint64_t filter = 0, tree_flag = 0, async = 0;
  if (!argument(p, r, 5, &filter) || !argument(p, r, 6, &tree_flag) || !argument(p, r, 9, &async)) return kAccessViolation;
  return notify_change(p, r.args[0], r.args[1], r.args[4], static_cast<uint32_t>(filter), (tree_flag & 0xFF) != 0, (async & 0xFF) != 0);
}

uint32_t nt_notify_change_multiple_keys(Process& p, const SyscallRequest& r) {
  // NtNotifyChangeMultipleKeys(HANDLE MasterKeyHandle, ULONG Count, OBJECT_ATTRIBUTES SlaveObjects[], HANDLE Event, PIO_APC_ROUTINE, PVOID ApcContext, PIO_STATUS_BLOCK,
  //                            ULONG CompletionFilter, BOOLEAN WatchTree, PVOID Buffer, ULONG BufferSize, BOOLEAN Asynchronous)
  uint64_t status_block = 0, filter = 0, tree_flag = 0, async = 0;
  if (!argument(p, r, 6, &status_block) || !argument(p, r, 7, &filter) || !argument(p, r, 8, &tree_flag) || !argument(p, r, 11, &async)) return kAccessViolation;
  if ((r.args[1] & 0xFFFFFFFFu) != 0) return kInvalidParameter;      // (only the master key can be watched here)
  return notify_change(p, r.args[0], r.args[3], status_block, static_cast<uint32_t>(filter), (tree_flag & 0xFF) != 0, (async & 0xFF) != 0);
}

namespace {
uint32_t save_to_handle(Process& p, uint64_t key_handle, uint64_t file_handle) {
  uint32_t id = 0;
  if (!key_of(p, key_handle, &id)) return kInvalidHandle;
  if (!caller_privilege_enabled(p, kSeBackupPrivilege)) return kPrivilegeNotHeld;
  OpenObject* file = file_of(p, file_handle);
  if (!file) return kInvalidHandle;
  if (!file->writable) return kAccessDenied;
  ByteBuffer image(p.files().allocator());
  const uint32_t status = save_image(p, id, &image);
  if (status != kSuccess) [[unlikely]] return status;
  uint64_t done = 0;
  if (p.files().resize(*file, 0) != filesystem::Status::Ok || p.files().write(*file, 0, image.view(), &done) != filesystem::Status::Ok || done != image.size()) return 0xC0000185u;
  return kSuccess;
}
}  // namespace

uint32_t nt_save_key(Process& p, const SyscallRequest& r) { return save_to_handle(p, r.args[0], r.args[1]); }      // NtSaveKey(HANDLE KeyHandle, HANDLE FileHandle)
uint32_t nt_save_key_ex(Process& p, const SyscallRequest& r) {      // NtSaveKeyEx(HANDLE KeyHandle, HANDLE FileHandle, ULONG Format): 1 standard, 2 latest, 3 no compression; one format here
  const uint32_t format = static_cast<uint32_t>(r.args[2]);
  if (format < 1 || format > 3) return kInvalidParameter;
  return save_to_handle(p, r.args[0], r.args[1]);
}

namespace {
uint32_t restore_image(Process& p, uint32_t id, const ByteBuffer& image, bool force) {
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  if (!t->alive(id)) return kRegKeyDeleted;
  if (!force && t->count_open_keys(id) > 1) return kAccessDenied;      // (the caller's own handle is the one)
  return t->restore(id, image.view(), true, now_filetime(p));
}
}  // namespace

uint32_t nt_restore_key(Process& p, const SyscallRequest& r) {
  // NtRestoreKey(HANDLE KeyHandle, HANDLE FileHandle, ULONG Flags): 1 whole hive volatile, 2 refresh hive, 4 no lazy flush, 8 force restore
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  if (!caller_privilege_enabled(p, kSeRestorePrivilege)) return kPrivilegeNotHeld;
  OpenObject* file = file_of(p, r.args[1]);
  if (!file) return kInvalidHandle;
  if (!file->readable) return kAccessDenied;
  if ((r.args[2] & 0xFFFFFFFFu & ~0xFu) != 0) return kInvalidParameter;
  ByteBuffer image(p.files().allocator());
  uint32_t status = read_all(p, *file, &image);
  if (status != kSuccess) [[unlikely]] return status;
  status = restore_image(p, id, image, (r.args[2] & 8) != 0);
  if (status == kSuccess) { notify_key_changed(p, id, false, kNotifyName | kNotifyLastSet); notify_key_changed(p, id, true, kNotifyLastSet); }
  return status;
}

uint32_t nt_replace_key(Process& p, const SyscallRequest& r) {
  // NtReplaceKey(POBJECT_ATTRIBUTES NewFile, HANDLE TargetHandle, POBJECT_ATTRIBUTES BackupFile): the key becomes what the new file holds, now (a real one waits for the next
  // boot); what it held is kept in the backup file.
  uint32_t id = 0;
  if (!key_of(p, r.args[1], &id)) return kInvalidHandle;
  if (!caller_privilege_enabled(p, kSeRestorePrivilege)) return kPrivilegeNotHeld;
  ByteBuffer image(p.files().allocator());
  uint32_t status = read_file_by_attributes(p, r.args[0], &image, nullptr);
  if (status != kSuccess) [[unlikely]] return status;
  if (!RegistryTree::valid_image(image.view())) return kInvalidParameter;
  if (r.args[2] != 0) {
    uint8_t raw[32];
    uint64_t name_at = 0;
    if (!p.read_user(r.args[2], ByteView(raw, 32))) return kAccessViolation;
    for (int i = 0; i < 8; ++i) name_at |= uint64_t{raw[16 + i]} << (8 * i);
    String name(p.files().allocator()), virtual_path(p.files().allocator());
    if (name_at == 0) return kInvalidParameter;
    status = read_unicode_string_argument(p, name_at, &name);
    if (status != kSuccess) [[unlikely]] return status;
    if (p.files().resolve(name.view(), &virtual_path) != PathResult::Ok) return 0xC0000033u;
    ByteBuffer old(p.files().allocator());
    status = save_image(p, id, &old);
    if (status == kSuccess) status = write_file_at(p, virtual_path.view(), old.view());
    if (status != kSuccess) [[unlikely]] return status;
  }
  status = restore_image(p, id, image, true);
  if (status == kSuccess) notify_key_changed(p, id, false, kNotifyName | kNotifyLastSet);
  return status;
}

namespace {
// The key a hive is loaded as: a new key directly below \Registry\Machine or \Registry\User.
uint32_t load_hive(Process& p, uint64_t target_attributes, uint64_t source_attributes) {
  if (!caller_privilege_enabled(p, kSeRestorePrivilege)) return kPrivilegeNotHeld;
  uint32_t base = 0;
  bool inherit = false;
  String path(p.files().allocator());
  uint32_t status = read_attributes(p, target_attributes, &base, &path, &inherit);
  if (status != kSuccess) [[unlikely]] return status;
  ByteBuffer image(p.files().allocator());
  String file_path(p.files().allocator());
  status = read_file_by_attributes(p, source_attributes, &image, &file_path);
  if (status != kSuccess) [[unlikely]] return status;
  if (!RegistryTree::valid_image(image.view())) return kInvalidParameter;
  uint32_t id = 0;
  bool created = false;
  Guard guard;
  RegistryTree* t = tree(p);
  if (!t) return kNoMemory;
  // The parent must be a hive container: split off the last component and look at what is above it.
  const uint64_t cut = path.view().rfind('\\');
  if (cut == StringView::npos) return kInvalidParameter;
  uint32_t parent = 0;
  status = t->resolve(base, path.view().first(cut), false, now_filetime(p), &parent, &created);
  if (status != kSuccess) [[unlikely]] return status;
  String parent_name(p.files().allocator());
  t->full_name(parent, &parent_name);
  if (!RegistryTree::names_equal(parent_name.view(), "\\REGISTRY\\MACHINE") && !RegistryTree::names_equal(parent_name.view(), "\\REGISTRY\\USER")) return kInvalidParameter;
  status = t->resolve(base, path.view(), true, now_filetime(p), &id, &created);
  if (status != kSuccess) [[unlikely]] return status;
  if (!created) return kObjectNameCollision;
  status = t->restore(id, image.view(), true, now_filetime(p));
  if (status != kSuccess) [[unlikely]] { t->delete_tree(id); return status; }
  RegKey* k = t->key(id);
  k->loaded_hive = true;
  k->hive_file.assign(file_path.view());
  return kSuccess;
}
}  // namespace

uint32_t nt_load_key(Process& p, const SyscallRequest& r) { return load_hive(p, r.args[0], r.args[1]); }      // NtLoadKey(POBJECT_ATTRIBUTES TargetKey, POBJECT_ATTRIBUTES SourceFile [, ULONG Flags])
uint32_t nt_load_key_ex(Process& p, const SyscallRequest& r) { return load_hive(p, r.args[0], r.args[1]); }   // NtLoadKeyEx(TargetKey, SourceFile, ULONG Flags, HANDLE TrustClassKey, ...): the rest is not used

uint32_t nt_unload_key(Process& p, const SyscallRequest& r) {
  // NtUnloadKey(POBJECT_ATTRIBUTES TargetKey): the hive is written back to its file, then goes. Only a loaded hive, and not while a handle is open in it.
  if (!caller_privilege_enabled(p, kSeRestorePrivilege)) return kPrivilegeNotHeld;
  uint32_t base = 0;
  bool inherit = false;
  String path(p.files().allocator());
  uint32_t status = read_attributes(p, r.args[0], &base, &path, &inherit);
  if (status != kSuccess) [[unlikely]] return status;
  ByteBuffer image(p.files().allocator());
  String file(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) return kNoMemory;
    uint32_t id = 0;
    bool created = false;
    status = t->resolve(base, path.view(), false, now_filetime(p), &id, &created);
    if (status != kSuccess) [[unlikely]] return status;
    const RegKey* k = t->key(id);
    if (!k || !k->loaded_hive) return kInvalidParameter;
    if (t->has_open_handles(id)) return kAccessDenied;
    file.assign(k->hive_file.view());
    if (!t->save(id, &image)) return kNoMemory;
    status = t->delete_tree(id);
    if (status != kSuccess) [[unlikely]] return status;
  }
  if (!file.empty()) status = write_file_at(p, file.view(), image.view());
  return status;
}

uint32_t nt_query_open_sub_keys(Process& p, const SyscallRequest& r) {
  // NtQueryOpenSubKeys(POBJECT_ATTRIBUTES TargetKey, PULONG HandleCount)
  uint32_t base = 0;
  bool inherit = false;
  String path(p.files().allocator());
  uint32_t status = read_attributes(p, r.args[0], &base, &path, &inherit);
  if (status != kSuccess) return status;
  uint32_t count = 0;
  {
    Guard guard;
    RegistryTree* t = tree(p);
    if (!t) return kNoMemory;
    uint32_t id = 0;
    bool created = false;
    status = t->resolve(base, path.view(), false, now_filetime(p), &id, &created);
    if (status != kSuccess) return status;
    count = t->count_open_keys(id);
  }
  return p.write_user_u32(r.args[1], count) ? kSuccess : kAccessViolation;
}

uint32_t nt_compact_keys(Process& p, const SyscallRequest& r) {
  // NtCompactKeys(ULONG Count, HANDLE KeyArray[]): nothing is kept apart that could be packed
  const uint32_t count = static_cast<uint32_t>(r.args[0]);
  if (count == 0 || count > 1024) return kInvalidParameter;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t handle = 0;
    uint32_t id = 0;
    if (!p.read_user_u64(r.args[1] + uint64_t{i} * 8, &handle)) return kAccessViolation;
    if (!key_of(p, handle, &id)) return kInvalidHandle;
  }
  return kSuccess;
}

uint32_t nt_lock_registry_key(Process& p, const SyscallRequest& r) {
  uint32_t id = 0;
  return key_of(p, r.args[0], &id) ? kSuccess : kInvalidHandle;      // NtLockRegistryKey(HANDLE): (nothing here changes a key behind a program's back)
}

uint32_t nt_create_key_transacted(Process& p, const SyscallRequest& r) {
  // NtCreateKeyTransacted(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, ULONG TitleIndex, PUNICODE_STRING Class, ULONG CreateOptions, HANDLE TransactionHandle, PULONG Disposition):
  // every change is made at once, so the transaction only has to be a handle.
  uint64_t transaction = 0, disposition_at = 0, options = 0;
  if (!argument(p, r, 5, &options) || !argument(p, r, 6, &transaction) || !argument(p, r, 7, &disposition_at)) return kAccessViolation;
  if (transaction == 0) return kInvalidHandle;
  uint32_t disposition = 0;
  const uint32_t status = open_or_create(p, r, true, (options & 2) != 0, options, &disposition);
  if (status == kSuccess && disposition_at != 0 && !p.write_user_u32(disposition_at, disposition)) return kAccessViolation;
  uint64_t handle = 0;
  if (status == kSuccess && disposition == 1 && p.read_user_u64(r.args[0], &handle) && handle != 0) { uint32_t made = 0; if (key_of(p, handle, &made)) notify_key_changed(p, made, false, kNotifyName); }
  return status;
}

uint32_t nt_open_key_transacted(Process& p, const SyscallRequest& r) {
  // NtOpenKeyTransacted(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, HANDLE TransactionHandle); NtOpenKeyTransactedEx(..., ULONG OpenOptions, HANDLE TransactionHandle)
  uint64_t transaction = r.args[3], last = 0, options = 0;
  if (r.number == static_cast<uint64_t>(WindowsSyscallNumber::NtOpenKeyTransactedEx)) { if (!argument(p, r, 4, &last)) return kAccessViolation; transaction = last; options = r.args[3]; }
  if (transaction == 0) return kInvalidHandle;
  return open_key_checked(p, r, options);
}


uint32_t nt_flush_key(Process& p, const SyscallRequest& r) {
  uint32_t id = 0;
  if (!key_of(p, r.args[0], &id)) return kInvalidHandle;
  ByteBuffer image(p.files().allocator());
  String file(p.files().allocator());
  {
    Guard guard;
    RegistryTree* t = tree(p);
    const RegKey* k = t ? t->key(id) : nullptr;
    if (k && k->loaded_hive && !k->hive_file.empty()) {
      file.assign(k->hive_file.view());
      if (!t->save(id, &image)) return kNoMemory;
    }
  }
  if (file.empty()) return registry_save(true) ? kSuccess : 0xC000014Cu;      // the registry's own file (RegFlushKey: written when it returns); STATUS_REGISTRY_IO_FAILED
  return write_file_at(p, file.view(), image.view());
}

namespace {
// A string value (REG_SZ, REG_EXPAND_SZ: UTF-16 with its end) as UTF-8. "" if the key has no such value.
bool string_value(const RegistryTree& t, uint32_t id, StringView name, String* out) {
  out->clear();
  const RegValue* value = t.find_value(id, name);
  if (!value || (value->type != 1 && value->type != 2)) return true;
  ConstByteView units = value->data.view();
  units = units.first(units.size() & ~uint64_t{1});
  for (uint64_t i = 0; i + 1 < units.size(); i += 2)
    if (units[i] == 0 && units[i + 1] == 0) {
      units = units.first(i);
      break;
    }
  return util::append_utf8_from_utf16le(out, units);
}

// With the lock held: the subkeys of the Uninstall key at `path`.
bool append_uninstall_keys(RegistryTree& t, StringView path, allocators::IAllocator& allocator, List<UniquePointer<RegistryUninstallEntry>>* out) {
  uint32_t id = 0;
  bool created = false;
  if (t.resolve(RegistryTree::kRoot, path, false, 0, &id, &created) != kRegSuccess) return true;
  const RegKey* key = t.key(id);
  if (!key) return true;
  for (const uint32_t child : key->subkeys.view()) {
    if (!t.alive(child)) continue;
    UniquePointer<RegistryUninstallEntry> entry = UniquePointer<RegistryUninstallEntry>::make(allocator, allocator);
    if (!entry || !t.full_name(child, &entry->key) || !string_value(t, child, "DisplayName", &entry->display_name) || !string_value(t, child, "DisplayVersion", &entry->display_version) ||
        !string_value(t, child, "UninstallString", &entry->uninstall) || !string_value(t, child, "QuietUninstallString", &entry->quiet_uninstall) || !out->push_back(util::move(entry)))
      return false;
  }
  return true;
}
}  // namespace

bool list_uninstall_entries(allocators::IAllocator& allocator, List<UniquePointer<RegistryUninstallEntry>>* out) {
  Guard guard;
  if (!g_tree) return true;
  RegistryTree& t = *g_tree;
  static constexpr StringView kUninstall = "\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
  String path(allocator);
  static constexpr StringView kSoftware[] = {"\\REGISTRY\\MACHINE\\SOFTWARE", "\\REGISTRY\\MACHINE\\SOFTWARE\\WOW6432Node"};
  for (const StringView software : kSoftware) {
    if (!path.assign(software) || !path.append(kUninstall) || !append_uninstall_keys(t, path.view(), allocator, out)) [[unlikely]] return false;
  }
  // Each user's own.
  uint32_t users = 0;
  bool created = false;
  if (t.resolve(RegistryTree::kRoot, "\\REGISTRY\\USER", false, 0, &users, &created) == kRegSuccess && t.key(users)) {
    for (const uint32_t user : t.key(users)->subkeys.view()) {
      if (!t.alive(user)) continue;
      if (!t.full_name(user, &path) || !path.append("\\Software") || !path.append(kUninstall) || !append_uninstall_keys(t, path.view(), allocator, out)) return false;
    }
  }
  return true;
}

namespace {
// With the lock held: the full name of `key` under `hive`.
bool hive_path(RegistryHive hive, StringView key, String* out) {
  static constexpr StringView kRoots[] = {"\\REGISTRY\\MACHINE\\SOFTWARE\\Classes", kRegistryUserKey, "\\REGISTRY\\MACHINE", "\\REGISTRY\\USER"};
  const uint32_t index = static_cast<uint32_t>(hive);
  if (index >= 4 || !out->assign(kRoots[index])) return false;
  while (key.starts_with('\\')) key = key.without_prefix(1);
  while (key.ends_with('\\')) key = key.without_suffix(1);
  return key.empty() || (out->push_back('\\') && out->append(key));
}
}  // namespace

bool registry_set_value(allocators::IAllocator& allocator, RegistryHive hive, StringView key, StringView name, uint32_t type, ConstByteView data) {
  Guard guard;
  if (!g_tree) g_tree = new (static_cast<void*>(g_storage)) RegistryTree(allocator, kUnixToNt);
  String path(allocator);
  uint32_t id = 0;
  bool created = false;
  if (!hive_path(hive, key, &path)) return false;
  // The tree makes only the last key of a path, so the keys are made one level at a time ("\\REGISTRY" itself is there).
  const StringView full = path.view();
  for (uint64_t end = full.find('\\', 1); end != StringView::npos;) {
    end = full.find('\\', end + 1);
    if (g_tree->resolve(RegistryTree::kRoot, end == StringView::npos ? full : full.first(end), true, kUnixToNt, &id, &created) != kRegSuccess) return false;
  }
  return g_tree->set_value(id, name, type, data, kUnixToNt) == kRegSuccess;
}

bool registry_get_value(RegistryHive hive, StringView key, StringView name, uint32_t* type, ByteBuffer* data) {
  Guard guard;
  if (!g_tree) return false;
  String path(data->allocator());
  uint32_t id = 0;
  bool created = false;
  if (!hive_path(hive, key, &path) || g_tree->resolve(RegistryTree::kRoot, path.view(), false, 0, &id, &created) != kRegSuccess) return false;
  const RegValue* value = g_tree->find_value(id, name);
  if (!value) return false;
  *type = value->type;
  data->clear();
  return data->append(value->data.view());
}

bool registry_key_exists(allocators::IAllocator& allocator, RegistryHive hive, StringView key) {
  Guard guard;
  if (!g_tree) return false;
  String path(allocator);
  uint32_t id = 0;
  bool created = false;
  if (!hive_path(hive, key, &path)) [[unlikely]] return false;
  return g_tree->resolve(RegistryTree::kRoot, path.view(), false, 0, &id, &created) == kRegSuccess && g_tree->alive(id);
}

void registry_delete_value(RegistryHive hive, StringView key, StringView name) {
  Guard guard;
  if (!g_tree) return;
  String path(g_tree->allocator());
  uint32_t id = 0;
  bool created = false;
  if (hive_path(hive, key, &path) && g_tree->resolve(RegistryTree::kRoot, path.view(), false, 0, &id, &created) == kRegSuccess) (void)g_tree->delete_value(id, name, kUnixToNt);
}

void registry_delete_key(RegistryHive hive, StringView key, bool only_if_empty) {
  Guard guard;
  if (!g_tree || key.empty()) return;      // (never a whole root)
  String path(g_tree->allocator());
  uint32_t id = 0;
  bool created = false;
  if (!hive_path(hive, key, &path) || g_tree->resolve(RegistryTree::kRoot, path.view(), false, 0, &id, &created) != kRegSuccess) return;
  const RegKey* found = g_tree->key(id);
  if (!found) return;
  if (!only_if_empty) (void)g_tree->delete_tree(id);
  else if (found->values.count() == 0) (void)g_tree->delete_key(id);      // (which refuses a key that has keys under it)
}

RegistryLoad registry_attach_storage(allocators::IAllocator& allocator, filesystem::IFileSystem& fs, uint64_t unix_seconds) {
  kernel::ScopedMutex writer(g_store_writer);
  const uint64_t now = unix_seconds * 10000000ull + kUnixToNt;
  ByteBuffer image(allocator);
  const RegistryLoad read = read_saved_registry(fs, &image);      // (read outside the registry lock: it is file I/O)
  Guard guard;
  if (!g_tree) g_tree = new (static_cast<void*>(g_storage)) RegistryTree(allocator, now);
  if (read == RegistryLoad::Loaded) {
    const bool merged = g_tree->restore(RegistryTree::kRoot, image.view(), false, now) == kRegSuccess;
    g_tree->make_defaults(now);      // (the system's own values are this system's: RegistryStore.hpp)
    if (!merged) return RegistryLoad::NotMerged;      // (not attached: a save now would put part of the registry in place of the whole one on disk)
  }
  g_saved_changes = read == RegistryLoad::Loaded ? g_tree->changes() : ~0ull;      // (nothing saved yet, or a bad file: the next save writes a good one)
  g_store = &fs;
  return read;
}

bool registry_save(bool only_if_changed) {
  kernel::ScopedMutex writer(g_store_writer);
  if (!g_store || !g_tree) return true;      // (no storage: the registry lives in memory only. g_tree, once made, stays)
  ByteBuffer image(g_tree->allocator());
  uint64_t changes = 0;
  {
    Guard guard;
    changes = g_tree->changes();
    if (only_if_changed && changes == g_saved_changes) return true;
    if (!g_tree->save_persistent(&image)) return false;
  }
  if (!write_saved_registry(*g_store, image.view())) [[unlikely]] return false;
  g_saved_changes = changes;
  return true;
}

bool registry_detach_storage() {
  const bool saved = registry_save(true);
  kernel::ScopedMutex writer(g_store_writer);
  g_store = nullptr;
  return saved;
}

}  // namespace process::windowsabi
