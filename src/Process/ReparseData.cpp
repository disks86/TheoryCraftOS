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
#include "Process/ReparseData.hpp"
#include "Utility/ByteStream.hpp"

namespace process::windowsabi {

namespace {

constexpr uint32_t kSuccess = 0;

// A character no name of an NT file system may have (the control characters, the wildcards, the separators that are not '\').
bool bad_name_character(char c) {
  const uint8_t u = static_cast<uint8_t>(c);
  return u < 0x20 || c == '*' || c == '?' || c == '<' || c == '>' || c == '"' || c == '|' || c == '/';
}

bool bad_name(StringView name) {
  for (const char c : name) if (bad_name_character(c)) return true;
  return false;
}

// The next name of a '\'-separated path from *at (which moves past it and its separator). *last: nothing follows it; *trailing: only its separator does.
StringView next_name(StringView path, uint64_t* at, bool* last, bool* trailing) {
  uint64_t end = *at;
  while (end < path.size() && path[end] != '\\') ++end;
  const StringView name = path.substr(*at, end - *at);
  *last = end >= path.size() || end + 1 == path.size();
  *trailing = end + 1 == path.size();
  *at = end + 1;
  return name;
}

}  // namespace

uint32_t reparse_tag_of(ConstByteView data) {
  ByteReader r(data);
  const uint32_t tag = r.le32();
  return r.ok() ? tag : 0;
}

uint32_t reparse_check_set(ConstByteView buffer) {
  if (buffer.empty()) [[unlikely]] return kStatusInvalidBufferSize;
  if (buffer.size() < kReparseHeaderSize || buffer.size() > kMaxReparseDataSize) [[unlikely]] return kStatusIoReparseDataInvalid;
  ByteReader r(buffer);
  const uint32_t tag = r.le32();
  const uint32_t data_length = r.le16();
  if (!reparse_tag_valid(tag)) [[unlikely]] return kStatusIoReparseTagInvalid;
  const uint64_t header = reparse_tag_microsoft(tag) ? kReparseHeaderSize : kReparseGuidHeaderSize;
  if (buffer.size() < header || data_length != buffer.size() - header) [[unlikely]] return kStatusIoReparseDataInvalid;
  if (tag != kReparseTagMountPoint && tag != kReparseTagSymlink) return kSuccess;
  ReparseLink link;
  if (!reparse_parse_link(buffer, &link) || link.substitute.empty()) [[unlikely]] return kStatusIoReparseDataInvalid;
  if (tag == kReparseTagMountPoint) {
    // NTFS takes a mount point only as it lays one out itself: the substitute name at 0, the print name after its null, each null-terminated, and nothing after.
    ByteReader names(buffer.subview(kReparseHeaderSize));
    const uint64_t substitute_at = names.le16(), substitute_size = names.le16(), print_at = names.le16(), print_size = names.le16();
    const ConstByteView path_buffer = names.rest();
    if (substitute_at != 0 || print_at != substitute_size + 2 || path_buffer.size() != substitute_size + 2 + print_size + 2) [[unlikely]] return kStatusIoReparseDataInvalid;
    if (path_buffer[substitute_size] != 0 || path_buffer[substitute_size + 1] != 0 || path_buffer[print_at + print_size] != 0 || path_buffer[print_at + print_size + 1] != 0)
      [[unlikely]] return kStatusIoReparseDataInvalid;
  }
  return kSuccess;
}

uint32_t reparse_check_delete(ConstByteView buffer, uint32_t* tag) {
  *tag = 0;
  if (buffer.empty()) [[unlikely]] return kStatusInvalidBufferSize;
  ByteReader r(buffer);
  const uint32_t value = r.le32();
  const uint32_t data_length = r.le16();
  if (!r.ok()) [[unlikely]] return kStatusIoReparseDataInvalid;
  const bool header_only = buffer.size() == kReparseGuidHeaderSize || (reparse_tag_microsoft(value) && buffer.size() == kReparseHeaderSize);
  if (data_length != 0 || !header_only) [[unlikely]] return kStatusIoReparseDataInvalid;
  if (!reparse_tag_valid(value)) [[unlikely]] return kStatusIoReparseTagInvalid;
  *tag = value;
  return kSuccess;
}

bool reparse_same_guid(ConstByteView a, ConstByteView b) {
  ConstByteView guid_a, guid_b;
  if (!a.try_subview(Slice(8, 16), &guid_a) || !b.try_subview(Slice(8, 16), &guid_b)) [[unlikely]] return false;
  return guid_a.equals(guid_b);
}

bool reparse_parse_link(ConstByteView data, ReparseLink* link) {
  ByteReader r(data);
  link->tag = r.le32();
  r.skip(4);      // ReparseDataLength, Reserved (the buffer's own size counts: it was checked when it was set)
  const uint64_t substitute_at = r.le16(), substitute_size = r.le16(), print_at = r.le16(), print_size = r.le16();
  link->flags = 0;
  if (link->tag == kReparseTagSymlink) link->flags = r.le32();
  else if (link->tag != kReparseTagMountPoint) return false;
  if (!r.ok()) [[unlikely]] return false;
  const ConstByteView names = r.rest();
  if ((substitute_size | print_size | substitute_at | print_at) & 1) [[unlikely]] return false;      // (UTF-16: whole units)
  return names.try_subview(Slice(substitute_at, substitute_size), &link->substitute) && names.try_subview(Slice(print_at, print_size), &link->print);
}

uint32_t reparse_relative_target(StringView directory, StringView substitute, String* out, bool* trailing_separator) {
  *trailing_separator = false;
  if (!out->assign(directory)) [[unlikely]] return 0xC0000017u;      // STATUS_NO_MEMORY
  if (substitute.empty()) [[unlikely]] return kStatusIoReparseDataInvalid;
  uint64_t at = 0;
  while (at < substitute.size()) {
    bool last = false, trailing = false;
    const StringView name = next_name(substitute, &at, &last, &trailing);
    if (name.empty()) [[unlikely]] return kStatusObjectNameInvalidReparse;      // ("\x", "a\\b": a name with nothing in it)
    if (bad_name(name)) [[unlikely]] return kStatusObjectNameInvalidReparse;
    if (trailing) *trailing_separator = true;
    if (name == StringView(".")) continue;
    if (name == StringView("..")) {
      if (out->view() == StringView("/")) [[unlikely]] return kStatusIoReparseDataInvalid;      // (above the root of the volume)
      const uint64_t cut = out->view().rfind('/');
      out->truncate(cut == 0 ? 1 : cut);
      continue;
    }
    if ((out->view() != StringView("/") && !out->push_back('/')) || !out->append(name)) [[unlikely]] return 0xC0000017u;
    if (last) break;
  }
  return kSuccess;
}

uint32_t reparse_check_absolute_names(StringView rest) {
  uint64_t at = 0;
  while (at < rest.size()) {
    bool last = false, trailing = false;
    const StringView name = next_name(rest, &at, &last, &trailing);
    if (name.empty() || name == StringView("..") || bad_name(name)) [[unlikely]] return kStatusObjectNameInvalidReparse;
    if (name == StringView(".")) [[unlikely]] return kStatusObjectPathNotFoundReparse;      // (NTFS looks for a name "." and finds none)
    if (last) break;
  }
  return kSuccess;
}

}  // namespace process::windowsabi
