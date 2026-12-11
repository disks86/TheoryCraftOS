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

// What Remote Desktop remembers between runs (docs/RemoteDesktop.md): the computers connected to last - the protocol, the computer as it was
// typed and the user name, never a password - most recent first, and whether the remote screen is shown at its actual size or scaled to the
// window. Kept in /AppStore/RemoteDesktop/settings.txt (filesystem::layout::kRemoteDesktopSettings), a text file of tab-separated lines:
//
//   TheoryCraftOS Remote Desktop settings 1
//   view<TAB>scaled                        (or "actual")
//   recent<TAB>VNC<TAB>vnc.example<TAB>    (protocol RDP or VNC, the computer, the user name; empty if none)
//   program<TAB>RDP<TAB>apps.example<TAB>alice<TAB>||notepad<TAB>C:\notes.txt
//                                          (a RemoteApp program started there: RDP, the computer, the user, the program, its arguments)
//
// The file is read with limits on everything (its size, the line length, the number of entries, the length of each field) and checked text
// (UTF-8, no control characters): a line that is damaged is left out and the rest still count; a file that is not one of these at all is
// ignored. It is written to a new file that then takes the old one's place, so a save that is cut short leaves the old settings.
#pragma once
#include "FileSystem/IFileSystem.hpp"
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace desktop {

struct RemoteRecent {
  explicit RemoteRecent(allocators::IAllocator& allocator) : computer(allocator), user(allocator), program(allocator), arguments(allocator) {}
  network::remote::Protocol protocol = network::remote::Protocol::Rdp;
  String computer, user;
  String program, arguments;   // a RemoteApp program (RDP; empty: the remote desktop)
};

class RemoteDesktopSettings {
 public:
  static constexpr uint32_t kMaxRecent = 10;
  static constexpr uint64_t kMaxFileBytes = 32768;
  static constexpr uint64_t kMaxLineBytes = 2048;
  static constexpr uint64_t kMaxComputerBytes = 300, kMaxUserBytes = 256;   // (what the window's boxes take)
  static constexpr uint64_t kMaxProgramBytes = 780, kMaxArgumentsBytes = 1000;   // (Start Remote Program's boxes: 260 characters, 1000 bytes)

  explicit RemoteDesktopSettings(allocators::IAllocator& allocator) : allocator_(allocator), recent_(allocator) {}

  // --- The recent connections, most recent first.
  uint32_t recent_count() const { return static_cast<uint32_t>(recent_.count()); }
  // (nullptr past the end)
  const RemoteRecent* recent(uint32_t index) const { return recent_.get(index); }
  // A connection was made: it goes to the front (one that was there already, the same protocol and computer whatever the case of its letters,
  // moves there with the user name given now), and the oldest beyond kMaxRecent drop off. False, with nothing changed, if a text cannot be kept
  // (empty computer, too long, control characters, not UTF-8) or memory ran out.
  // With a program: a RemoteApp program started on the computer (RDP only), an entry of its own (the same computer with another program, or with
  // its desktop, is another entry); arguments only with a program.
  [[nodiscard]] bool add_recent(network::remote::Protocol protocol, StringView computer, StringView user, StringView program = StringView(),
                                StringView arguments = StringView());
  void clear_recent() { recent_.clear(); }

  // --- The view: the remote screen scaled to the window (true) or at its actual size.
  bool scaled() const { return scaled_; }
  void set_scaled(bool scaled) { scaled_ = scaled; }

  // --- The text of the file. encode() replaces what `out` held; false if memory ran out.
  [[nodiscard]] bool encode(ByteBuffer* out) const;
  // Takes the settings from `data` (what was there before is replaced). False, with the settings as they are when nothing was saved, if it is
  // not a settings file (no header, too large) or memory ran out; lines that are damaged or not known are left out.
  [[nodiscard]] bool decode(ConstByteView data);

  // --- The file (filesystem::layout::kRemoteDesktopSettings). load(): false (and the settings as when nothing was saved) if there is none or
  // it could not be read. save(): false if it could not be written; the old file is then as it was.
  [[nodiscard]] bool load(filesystem::IFileSystem& files);
  [[nodiscard]] bool save(filesystem::IFileSystem& files) const;

  // A text that may be kept (a computer or user name): no more than `limit` bytes of UTF-8 without control characters (or tabs).
  static bool storable(StringView text, uint64_t limit);

 private:
  void reset() {
    recent_.clear();
    scaled_ = false;
  }
  // A line of the file (after the header).
  void decode_line(StringView line);

  allocators::IAllocator& allocator_;
  List<RemoteRecent> recent_;
  bool scaled_ = false;
};

}  // namespace desktop
