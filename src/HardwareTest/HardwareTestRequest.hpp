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

#pragma once
#include <stdint.h>
#include "Network/NetworkTypes.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware_test {

// What scripts/hil-run.py asks of a kernel it starts on a real machine (docs/HardwareTesting.md): the file \hardware-test\request.txt on the boot
// volume, read through the firmware before anything else runs. Without the file nothing here is active, so an ordinary installation never
// connects anywhere. Lines of "name=value" after the line kFirstLine; a name this kernel does not know is ignored, a bad value refuses the file.
struct Request {
  static constexpr StringView kFirstLine = "tcos-hardware-test 1";
  static constexpr uint32_t kMaxFileBytes = 4096;
  static constexpr uint32_t kMinTokenBytes = 16, kMaxTokenBytes = 64;

  network::Ipv4Address host = network::kAnyAddress;   // host=: where the runner listens for the log
  uint16_t port = 0;                                  // port=
  FixedString<kMaxTokenBytes + 1> token;              // token=: letters and digits; tells the runner that this is the machine it started
  bool restart_at_end = true;                         // end=restart|poweroff: what an ended test does to the machine
  bool boot_disk_only = true;                         // disks=boot|all: "boot" leaves every other disk of the machine unmounted
  uint32_t panic_restart_seconds = 60;                // panic-restart=: how long a panic stays on the screen before the machine restarts (0: for ever)
};

// The request in `text` (the whole file); empty if it is not one, or lacks the host, port or token.
[[nodiscard]] Optional<Request> parse_request(StringView text);

// "a.b.c.d" with each part 0 to 255 and nothing else around it.
[[nodiscard]] Optional<network::Ipv4Address> parse_dotted_quad(StringView text);

// What the runner may tell the machine over the log's connection, one word a line.
enum class HostCommand : uint8_t { None, Restart, PowerOff, Picture };

// Puts the runner's bytes together into commands. A line that is no command, or is too long to be one, is dropped.
class HostCommandReader {
 public:
  // Takes one byte; the command it completed, or None.
  HostCommand take(char c);

 private:
  FixedString<32> line_;
  bool overlong_ = false;
};

}  // namespace hardware_test
