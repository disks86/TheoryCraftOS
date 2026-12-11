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

#include "Desktop/RemoteDesktopSettings.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/UniquePointer.hpp"

namespace desktop {

using network::remote::Protocol;

namespace {

constexpr StringView kHeader("TheoryCraftOS Remote Desktop settings 1");

// Strict UTF-8 (no overlong forms, no surrogates, nothing past U+10FFFF) with no control characters: what a computer or user name may hold.
bool plain_utf8(StringView text) {
  const ConstByteView bytes = text.bytes();
  uint64_t i = 0;
  while (i < bytes.size()) {
    const uint8_t b = bytes[i];
    if (b < 0x80) {
      if (b < 0x20 || b == 0x7F) [[unlikely]] return false;
      ++i;
      continue;
    }
    // The length from the first byte, and the smallest code point that length may carry.
    const uint32_t length = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 0;
    if (length == 0 || b > 0xF4 || length > bytes.size() - i) [[unlikely]] return false;
    uint32_t cp = b & (0x7Fu >> length);
    for (uint32_t k = 1; k < length; ++k) {
      const uint8_t c = bytes[i + k];
      if ((c & 0xC0) != 0x80) [[unlikely]] return false;
      cp = (cp << 6) | (c & 0x3F);
    }
    const uint32_t smallest = length == 2 ? 0x80 : length == 3 ? 0x800 : 0x10000;
    if (cp < smallest || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000) || (cp >= 0x80 && cp < 0xA0)) [[unlikely]] return false;
    i += length;
  }
  return true;
}

const char* protocol_word(Protocol protocol) { return protocol == Protocol::Vnc ? "VNC" : "RDP"; }

bool protocol_of(StringView word, Protocol* out) {
  if (word.equals("RDP")) {
    *out = Protocol::Rdp;
    return true;
  }
  if (word.equals("VNC")) {
    *out = Protocol::Vnc;
    return true;
  }
  return false;
}

}  // namespace

bool RemoteDesktopSettings::storable(StringView text, uint64_t limit) { return text.size() <= limit && plain_utf8(text); }

bool RemoteDesktopSettings::add_recent(Protocol protocol, StringView computer, StringView user, StringView program, StringView arguments) {
  if (computer.empty() || !storable(computer, kMaxComputerBytes) || !storable(user, kMaxUserBytes)) [[unlikely]] return false;
  if (!storable(program, kMaxProgramBytes) || !storable(arguments, kMaxArgumentsBytes) || (program.empty() && !arguments.empty()) ||
      (!program.empty() && protocol != Protocol::Rdp)) [[unlikely]]
    return false;
  RemoteRecent entry(allocator_);
  entry.protocol = protocol;
  if (!entry.computer.assign(computer) || !entry.user.assign(user) || !entry.program.assign(program) || !entry.arguments.assign(arguments)) [[unlikely]]
    return false;
  // (The new entry is made before anything is taken out, so running out of memory changes nothing.)
  if (!recent_.reserve(recent_.count() + 1)) [[unlikely]] return false;
  for (uint64_t i = 0; i < recent_.count(); ++i) {
    if (recent_[i].protocol == protocol && recent_[i].computer.view().equals_ignore_case(computer) && recent_[i].program.view().equals_ignore_case(program)) {
      (void)recent_.remove_at(i);
      break;
    }
  }
  if (!recent_.insert(0, util::move(entry))) [[unlikely]] return false;
  while (recent_.count() > kMaxRecent) (void)recent_.remove_at(recent_.count() - 1);
  return true;
}

bool RemoteDesktopSettings::encode(ByteBuffer* out) const {
  out->clear();
  auto put = [out](StringView text) { return out->append(text.bytes()); };
  bool ok = put(kHeader) && put("\nview\t") && put(scaled_ ? "scaled" : "actual") && put("\n");
  for (const RemoteRecent& r : recent_.view()) {
    ok = ok && put(r.program.empty() ? "recent\t" : "program\t") && put(protocol_word(r.protocol)) && put("\t") && put(r.computer.view()) && put("\t") &&
         put(r.user.view());
    if (!r.program.empty()) ok = ok && put("\t") && put(r.program.view()) && put("\t") && put(r.arguments.view());
    ok = ok && put("\n");
  }
  if (!ok) [[unlikely]] out->clear();
  return ok;
}

void RemoteDesktopSettings::decode_line(StringView line) {
  if (line.size() > kMaxLineBytes) [[unlikely]] return;
  if (!line.empty() && line[line.size() - 1] == '\r') line = line.first(line.size() - 1);   // (a file that went through another system)
  StringView key;
  if (!line.next_token('\t', &key)) return;
  if (key.equals("view")) {
    if (line.equals("scaled")) scaled_ = true;
    else if (line.equals("actual")) scaled_ = false;
    return;
  }
  const bool program_line = key.equals("program");
  if ((!key.equals("recent") && !program_line) || recent_.count() >= kMaxRecent) return;
  // recent <protocol> <computer> <user>: exactly three fields (the user may be empty, so the last one is what follows the second tab).
  // program <protocol> <computer> <user> <program> <arguments>: five (the arguments may be empty); RDP only.
  StringView word, computer, user, program, arguments;
  if (!line.split_once('\t', &word, &line) || !line.split_once('\t', &computer, &user)) [[unlikely]] return;
  if (program_line && (!user.split_once('\t', &user, &program) || !program.split_once('\t', &program, &arguments) || program.empty())) [[unlikely]] return;
  Protocol protocol;
  if (!protocol_of(word, &protocol) || computer.empty() || user.contains('\t') || arguments.contains('\t') || (program_line && protocol != Protocol::Rdp)) [[unlikely]]
    return;
  if (!storable(computer, kMaxComputerBytes) || !storable(user, kMaxUserBytes) || !storable(program, kMaxProgramBytes) || !storable(arguments, kMaxArgumentsBytes))
      [[unlikely]]
    return;
  for (const RemoteRecent& r : recent_.view())   // (a second of the same: the first counts)
    if (r.protocol == protocol && r.computer.view().equals_ignore_case(computer) && r.program.view().equals_ignore_case(program)) return;
  RemoteRecent entry(allocator_);
  entry.protocol = protocol;
  if (!entry.computer.assign(computer) || !entry.user.assign(user) || !entry.program.assign(program) || !entry.arguments.assign(arguments)) [[unlikely]] return;
  (void)recent_.push_back(util::move(entry));
}

bool RemoteDesktopSettings::decode(ConstByteView data) {
  reset();
  if (data.size() > kMaxFileBytes) [[unlikely]] return false;
  StringView rest(data);
  StringView header;
  if (!rest.next_token('\n', &header)) [[unlikely]] return false;
  if (!header.empty() && header[header.size() - 1] == '\r') header = header.first(header.size() - 1);
  if (!header.equals(kHeader)) [[unlikely]] return false;
  StringView line;
  while (rest.next_token('\n', &line)) decode_line(line);
  return true;
}

bool RemoteDesktopSettings::load(filesystem::IFileSystem& files) {
  reset();
  UniquePointer<filesystem::IFile> file;
  // The file, or the new one of a save that was cut short before it took the old one's place.
  if (files.open_file(StringView(filesystem::layout::kRemoteDesktopSettings), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) {
    file = UniquePointer<filesystem::IFile>();
    if (files.open_file(StringView(filesystem::layout::kRemoteDesktopSettingsNew), filesystem::OpenMode::Read, &file) != filesystem::Status::Ok || !file) return false;
  }
  const uint64_t size = file->size();
  if (size == 0 || size > kMaxFileBytes) [[unlikely]] return false;
  ByteBuffer data(allocator_);
  if (!data.put_zeros(size)) [[unlikely]] return false;
  uint64_t got = 0;
  if (file->read(0, data.writable_view(), &got) != filesystem::Status::Ok || got != size) [[unlikely]] return false;
  return decode(data.view());
}

bool RemoteDesktopSettings::save(filesystem::IFileSystem& files) const {
  ByteBuffer data(allocator_);
  if (!encode(&data)) [[unlikely]] return false;
  const char* const folders[] = {filesystem::layout::kAppStore, filesystem::layout::kRemoteDesktopFolder};
  for (const char* folder : folders) {
    const filesystem::Status s = files.create_directory(StringView(folder));
    if (s != filesystem::Status::Ok && s != filesystem::Status::AlreadyExists) [[unlikely]] return false;
  }
  const StringView path(filesystem::layout::kRemoteDesktopSettings), fresh(filesystem::layout::kRemoteDesktopSettingsNew);
  {
    UniquePointer<filesystem::IFile> file;
    if (files.open_file(fresh, filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok || !file) [[unlikely]] return false;
    uint64_t put = 0;
    if (file->write(0, data.view(), &put) != filesystem::Status::Ok || put != data.size() || file->flush() != filesystem::Status::Ok) [[unlikely]] {
      file = UniquePointer<filesystem::IFile>();
      (void)files.remove(fresh);
      return false;
    }
  }
  // (rename() does not replace: the old file goes first. Between the two, load() finds the new one.)
  const filesystem::Status removed = files.remove(path);
  if (removed != filesystem::Status::Ok && removed != filesystem::Status::NotFound) [[unlikely]] return false;
  if (files.rename(fresh, path) != filesystem::Status::Ok) [[unlikely]] return false;
  return files.flush() == filesystem::Status::Ok;
}

}  // namespace desktop
