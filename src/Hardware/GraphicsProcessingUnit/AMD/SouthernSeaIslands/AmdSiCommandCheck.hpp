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

// The GFX6 user command-stream check of docs/Hardware/AMD/SouthernSeaIslands.md section 10.10. A user indirect buffer runs in a VMID from
// 1 to 15, but on GFX6 a register write from it is not stopped by the hardware, so every user IB is walked before it is submitted:
//   - type-0 packets are refused, type-2 fillers accepted, type-1 headers refused;
//   - type-3 packets must be on the list of the IB's kind (constant engine, graphics ring 0, compute rings 1 and 2);
//   - register-setting packets may touch only context registers (0x28000 and above), shader registers (0xB000 - 0xBFFF) and the
//     configuration registers 10.10 lists;
//   - packets that write a register through an address (WRITE_DATA, COPY_DATA, COND_WRITE, COPY_DW, CP_DMA) are checked so that a register
//     destination is in the same set (and, for CP_DMA, a register source as well).
// A packet whose body runs past the end of the buffer, or that is shorter than its fixed layout, is refused: the CP would take the words
// that follow as part of it.
//
// The packet lists and the body layouts of COPY_DATA, COND_WRITE, COPY_DW are not in the document; they were resolved from the radeon
// kernel driver's GFX6 checker and its Evergreen predecessor (facts only, see the status file), with two corrections: the COND_WRITE and
// COPY_DW destinations are checked when their space bit selects a register (radeon's GFX6 checker tests the opposite polarity), and
// SET_SH_REG must stay inside the shader range (10.10: "shader registers (0xB000 to 0xBFFF)").
//
// GFX7 relies on the VM (10.10): its user IBs are not walked.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// Which engine runs the IB: the constant engine (INDIRECT_BUFFER_CONST), the graphics ring 0 (draw engine) or the compute rings 1 and 2.
enum class Gfx6IbKind : uint8_t { Constant, Graphics, Compute };

enum class CommandCheck : uint8_t {
  Ok,
  Empty,             // no words
  Type0,             // a type-0 packet: kernel use only (10.1)
  Type1,             // no such packet type
  Truncated,         // the body runs past the end of the IB
  BadLength,         // shorter than the packet's fixed layout
  OpcodeRefused,     // not on the list of the IB's kind
  RegisterRefused,   // a register outside the allowed set (register_offset says which)
  RangeRefused,      // SET_CONFIG_REG / SET_SH_REG outside the packet's own range
};
const char* command_check_name(CommandCheck check);

struct CommandCheckResult {
  CommandCheck status = CommandCheck::Ok;
  uint32_t word = 0;              // index of the refused packet's header
  uint8_t opcode = 0;             // its opcode (type 3)
  uint64_t register_offset = 0;   // RegisterRefused: the first refused register (byte offset)
  bool ok() const { return status == CommandCheck::Ok; }
};

// 10.10: whether a user IB may write the register (byte offset).
[[nodiscard]] bool gfx6_user_register_allowed(uint64_t offset);
// Every register `first`, `first + 4`, ... (`count` of them). False with the first refused one in `refused`. A `first` that is not a
// multiple of 4 is refused.
[[nodiscard]] bool gfx6_user_registers_allowed(uint64_t first, uint64_t count, uint64_t* refused);
// Whether a type-3 packet with `opcode` may appear in a user IB of `kind`.
[[nodiscard]] bool gfx6_user_opcode_allowed(Gfx6IbKind kind, uint8_t opcode);

// Walks the whole IB; the first refusal is returned.
[[nodiscard]] CommandCheckResult check_gfx6_user_commands(Gfx6IbKind kind, ArrayView<const uint32_t> words);

}  // namespace hardware::amd_si
