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

// What a host scan is told about this computer (see EndpointInfo.hpp).
#include "Network/Vpn/EndpointInfo.hpp"
#include "FileSystem/IDirectory.hpp"
#include "FileSystem/IFile.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Utility/Crc32.hpp"
#include "Utility/Utf16.hpp"

namespace network::vpn {

namespace {

constexpr uint64_t kMaxPath = 4096;
constexpr uint32_t kRegSz = 1, kRegExpandSz = 2, kRegDword = 4, kRegQword = 11;

// `text` with each %NAME% replaced by the variable's value from `environment` (any case, as Windows does). *known is false if a name is
// not there; a lone '%' stays as it is.
[[nodiscard]] bool expand_variables(StringView text, ArrayView<const StringView> environment, String* out, bool* known) {
  *known = true;
  out->clear();
  uint64_t at = 0;
  while (at < text.size()) {
    const uint64_t open = text.find('%', at);
    if (open == StringView::npos) return out->append(text.substr(at));
    const uint64_t close = text.find('%', open + 1);
    if (close == StringView::npos) return out->append(text.substr(at));
    if (!out->append(text.substr(at, open - at))) [[unlikely]] return false;
    const StringView name = text.substr(open + 1, close - open - 1);
    bool found = false;
    for (const StringView& entry : environment) {
      StringView key, value;
      if (!entry.split_once('=', &key, &value) || !key.equals_ignore_case(name)) continue;
      if (!out->append(value)) [[unlikely]] return false;
      found = true;
      break;
    }
    if (!found) {
      *known = false;
      return true;
    }
    at = close + 1;
  }
  return true;
}

// The components of `rest` ('\' or '/' separated) appended to `out` as "/a/b". "." and empty ones are passed over; *found is false for "..".
[[nodiscard]] bool append_components(StringView rest, String* out, bool* found) {
  uint64_t start = 0;
  for (uint64_t i = 0; i <= rest.size(); ++i) {
    const bool end = i == rest.size();
    if (!end && rest[i] != '\\' && rest[i] != '/') continue;
    const StringView part = rest.substr(start, i - start);
    start = i + 1;
    if (part.empty() || part.equals(".")) continue;
    if (part.equals("..")) {
      *found = false;   // (never outside the world the path belongs to)
      return true;
    }
    for (char c : part)
      if (static_cast<uint8_t>(c) < 0x20) {
        *found = false;
        return true;
      }
    if (!out->push_back('/') || !out->append(part)) [[unlikely]] return false;
  }
  if (out->size() > kMaxPath) *found = false;
  return true;
}

[[nodiscard]] bool read_crc32(filesystem::IFileSystem& files, StringView path, uint64_t size, uint32_t* crc) {
  UniquePointer<filesystem::IFile> file;
  if (files.open_file(path, filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return false;
  uint8_t chunk[16 * 1024];
  uint32_t value = 0;
  uint64_t offset = 0;
  while (offset < size) {
    const uint64_t want = size - offset < sizeof chunk ? size - offset : sizeof chunk;
    uint64_t got = 0;
    if (file->read(offset, ByteView(chunk, want), &got) != filesystem::Status::Ok || got == 0) [[unlikely]] return false;
    value = crc32(ConstByteView(chunk, got), value);
    offset += got;
  }
  *crc = value;
  return true;
}

// `path` (under /Windows) with each component matched without regard to case, as Windows programs see their files. *found false if a
// component is in no case there.
[[nodiscard]] bool resolve_ignoring_case(filesystem::IFileSystem& files, StringView path, String* out, bool* found) {
  *found = false;
  StringView rest = path;
  if (!rest.starts_with('/')) return true;
  rest = rest.without_prefix(1);
  out->clear();
  StringView part;
  while (rest.next_token('/', &part)) {
    if (part.empty()) continue;
    const uint64_t base = out->size();
    if (!out->push_back('/') || !out->append(part)) [[unlikely]] return false;
    filesystem::DirectoryEntry entry;
    if (files.stat(out->view(), &entry) == filesystem::Status::Ok) continue;
    out->truncate(base);
    UniquePointer<filesystem::IDirectory> directory;
    if (files.open_directory(out->empty() ? StringView("/") : out->view(), &directory) != filesystem::Status::Ok || !directory) return true;
    bool matched = false;
    while (!matched && directory->next(&entry) == filesystem::Status::Ok) {
      if (!entry.name.view().equals_ignore_case(part)) continue;
      if (!out->push_back('/') || !out->append(entry.name.view())) [[unlikely]] return false;
      matched = true;
    }
    if (!matched) return true;
  }
  *found = true;
  return true;
}

}  // namespace

bool endpoint_system_path(StringView path, ArrayView<const StringView> windows_environment, String* out, bool* found) {
  allocators::IAllocator& a = out->allocator();
  *found = false;
  out->clear();
  path = path.trimmed();
  if (path.empty() || path.size() > kMaxPath) return true;
  String expanded(a);
  bool known = true;
  if (!expand_variables(path, windows_environment, &expanded, &known)) [[unlikely]] return false;
  if (!known) return true;
  const StringView p = expanded.view();
  *found = true;
  char second = 0;
  if (p.try_get(1, &second) && second == ':') {
    // A drive: Windows programs have only C:, which is /Windows
    if ((p[0] | 0x20) != 'c') {
      *found = false;
      return true;
    }
    const StringView rest = p.substr(2);
    if (!rest.empty() && rest[0] != '\\' && rest[0] != '/') {   // ("C:foo", relative to the drive's current folder)
      *found = false;
      return true;
    }
    if (!out->assign(filesystem::layout::kWindows)) [[unlikely]] return false;
    return append_components(rest, out, found);
  }
  if (p.starts_with("\\\\") || p.starts_with('\\')) {   // (a network share, or a path on whichever drive is current)
    *found = false;
    return true;
  }
  if (p.starts_with('/')) {
    if (!out->assign(filesystem::layout::kLinux)) [[unlikely]] return false;
    return append_components(p, out, found);
  }
  if (p.starts_with("~/")) {
    if (!out->assign(filesystem::layout::kLinux) || !out->append("/root")) [[unlikely]] return false;
    return append_components(p.substr(1), out, found);
  }
  *found = false;   // (relative: to nothing the server could mean)
  return true;
}

bool split_registry_path(StringView path, EndpointRegistryRoot* root, StringView* key) {
  path = path.trimmed();
  StringView head = path, rest;
  if (!path.split_once('\\', &head, &rest)) rest = StringView();
  struct Name {
    const char* name;
    EndpointRegistryRoot root;
  };
  static constexpr Name kRoots[] = {{"HKEY_LOCAL_MACHINE", EndpointRegistryRoot::LocalMachine}, {"HKLM", EndpointRegistryRoot::LocalMachine},
                                    {"HKEY_CURRENT_USER", EndpointRegistryRoot::CurrentUser},   {"HKCU", EndpointRegistryRoot::CurrentUser},
                                    {"HKEY_CLASSES_ROOT", EndpointRegistryRoot::ClassesRoot},   {"HKCR", EndpointRegistryRoot::ClassesRoot},
                                    {"HKEY_USERS", EndpointRegistryRoot::Users},                {"HKU", EndpointRegistryRoot::Users}};
  for (const Name& n : kRoots) {
    if (!head.equals_ignore_case(n.name)) continue;
    *root = n.root;
    while (rest.ends_with('\\')) rest = rest.without_suffix(1);
    *key = rest;
    return true;
  }
  return false;
}

uint32_t SystemEndpointInfo::mac_addresses(ArrayView<hardware::MacAddress> out) const {
  if (!stacks_) return 0;
  uint32_t n = 0;
  const uint32_t count = stacks_->count();
  for (uint32_t i = 0; i < count && n < out.size(); ++i) {
    if (stacks_->kind(i) != NetworkStackSet::StackKind::Physical) continue;
    const NetworkStack* stack = stacks_->at(i);
    if (!stack) continue;
    const hardware::MacAddress mac = stack->interface().mac_address();
    bool zero = true, seen = false;
    for (uint8_t b : mac.bytes) zero &= b == 0;
    for (uint32_t k = 0; k < n; ++k) seen |= out[k] == mac;
    if (zero || seen) continue;
    out[n++] = mac;
  }
  return n;
}

bool SystemEndpointInfo::file(StringView path, EndpointFile* out) {
  *out = EndpointFile();
  if (!files_) [[unlikely]] return false;
  String mapped(allocator_);
  bool found = false;
  if (!endpoint_system_path(path, environment_, &mapped, &found)) [[unlikely]] return false;
  if (!found) return true;
  filesystem::DirectoryEntry entry;
  filesystem::Status status = files_->stat(mapped.view(), &entry);
  if (status == filesystem::Status::NotFound && mapped.view().starts_with(filesystem::layout::kWindows)) {
    String exact(allocator_);
    if (!resolve_ignoring_case(*files_, mapped.view(), &exact, &found)) [[unlikely]] return false;
    if (!found) return true;
    if (!mapped.assign(exact.view())) [[unlikely]] return false;
    status = files_->stat(mapped.view(), &entry);
  }
  if (status == filesystem::Status::NotFound || status == filesystem::Status::NotADirectory) return true;
  if (status != filesystem::Status::Ok) [[unlikely]] return false;
  if (entry.type != filesystem::NodeType::File) return true;   // (a folder of that name is not the file asked about)
  out->exists = true;
  out->size = entry.size;
  out->modified = entry.modified;
  if (entry.size <= EndpointFile::kMaxChecksummedFile) out->has_crc32 = read_crc32(*files_, mapped.view(), entry.size, &out->crc32);
  return true;
}

bool SystemEndpointInfo::registry(StringView path, EndpointRegistry* out) {
  out->kind = EndpointRegistry::Kind::Missing;
  out->number = 0;
  out->text.clear();
  if (!hooks_.registry_key_exists || !hooks_.registry_value) [[unlikely]] return false;
  EndpointRegistryRoot root;
  StringView key;
  if (!split_registry_path(path, &root, &key)) return true;   // (no such root: nothing there)
  if (hooks_.registry_key_exists(hooks_.context, root, key)) {
    out->kind = EndpointRegistry::Kind::Key;
    return true;
  }
  const uint64_t slash = key.rfind('\\');
  const StringView parent = slash == StringView::npos ? StringView() : key.first(slash);
  const StringView name = slash == StringView::npos ? key : key.substr(slash + 1);
  uint32_t type = 0;
  ByteBuffer data(allocator_);
  if (name.empty() || !hooks_.registry_value(hooks_.context, root, parent, name, &type, &data)) return true;
  const ConstByteView bytes = data.view();
  if ((type == kRegDword && bytes.size() >= 4) || (type == kRegQword && bytes.size() >= 8)) {
    uint64_t v = 0;
    const uint64_t n = type == kRegDword ? 4 : 8;
    for (uint64_t i = 0; i < n; ++i) v |= uint64_t{bytes[i]} << (8 * i);
    out->kind = EndpointRegistry::Kind::Number;
    out->number = v;
    return true;
  }
  if (type == kRegSz || type == kRegExpandSz) {
    ConstByteView units = bytes.first(bytes.size() & ~uint64_t{1});
    while (units.size() >= 2 && units[units.size() - 1] == 0 && units[units.size() - 2] == 0) units = units.first(units.size() - 2);
    if (!util::append_utf8_from_utf16le(&out->text, units)) [[unlikely]] return false;
    out->kind = EndpointRegistry::Kind::Text;
    return true;
  }
  out->kind = EndpointRegistry::Kind::Other;
  return true;
}

bool SystemEndpointInfo::process(StringView name, bool* running) {
  *running = false;
  if (!hooks_.process_running) [[unlikely]] return false;
  name = name.trimmed();
  if (name.empty()) return true;
  *running = hooks_.process_running(hooks_.context, name);
  return true;
}

}  // namespace network::vpn
