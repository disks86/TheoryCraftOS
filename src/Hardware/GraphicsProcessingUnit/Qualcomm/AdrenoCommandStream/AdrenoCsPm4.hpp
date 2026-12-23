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

// PM4 packet headers of every Adreno generation (docs/Hardware/Qualcomm/AdrenoCommandStream.md 10.2): the odd-parity function, the encoders of
// types 0, 2, 3 (A2xx to A4xx) and 4, 7 (A5xx and later), and the decoder that recognises a header and checks it by the rules of its generation.
//
// Counts are PAYLOAD dwords; a packet is count + 1 dwords long (type 2: 1). The encoders are constexpr and take values that fit (see the
// *_fits() checks); StreamWriter (AdrenoCsWriter.hpp) checks before it encodes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_cs {

// Odd parity over `value`: the bit that makes the number of ones in the value plus the bit odd. Fold to a nibble, then look it up in 0x9669.
constexpr uint32_t odd_parity(uint32_t value) {
  uint32_t nibble = value ^ (value >> 4) ^ (value >> 8) ^ (value >> 12) ^ (value >> 16) ^ (value >> 20) ^ (value >> 24) ^ (value >> 28);
  return (0x9669u >> (nibble & 0xF)) & 1u;
}

inline constexpr uint32_t kPkt0MaxCount = 0x4000;    // bits 29:16 hold count - 1
inline constexpr uint32_t kPkt0MaxRegister = 0x7FFF; // bits 14:0
inline constexpr uint32_t kPkt3MaxCount = 0x4000;
inline constexpr uint32_t kPkt3MaxOpcode = 0x7F;     // bit 15 of a type-3 header must be 0
inline constexpr uint32_t kPkt4MaxCount = 127;       // bits 6:0
inline constexpr uint32_t kPkt4MaxRegister = 0x3FFFF;// bits 25:8 (18 bits)
inline constexpr uint32_t kPkt7MaxCount = 0x3FFF;    // bits 13:0 (bit 14 is assigned by no source and kept 0)
inline constexpr uint32_t kPkt7MaxOpcode = 0x7F;
inline constexpr uint32_t kPkt2 = 0x80000000u;

constexpr bool pkt0_fits(uint32_t reg, uint32_t count) { return reg <= kPkt0MaxRegister && count >= 1 && count <= kPkt0MaxCount; }
constexpr bool pkt3_fits(uint32_t opcode, uint32_t count) { return opcode <= kPkt3MaxOpcode && count >= 1 && count <= kPkt3MaxCount; }
constexpr bool pkt4_fits(uint32_t reg, uint32_t count) { return reg <= kPkt4MaxRegister && count >= 1 && count <= kPkt4MaxCount; }
constexpr bool pkt7_fits(uint32_t opcode, uint32_t count) { return opcode <= kPkt7MaxOpcode && count <= kPkt7MaxCount; }

// Type 0: write `count` dwords to consecutive registers from `reg`, or all of them to `reg` with `same_register` (bit 15).
constexpr uint32_t pkt0(uint32_t reg, uint32_t count, bool same_register = false) {
  return (((count - 1) & 0x3FFFu) << 16) | (same_register ? 1u << 15 : 0u) | (reg & 0x7FFFu);
}
// Type 3: opcode in bits 15:8, `predicate` in bit 0 (run only when the A2xx bin test passes).
constexpr uint32_t pkt3(uint32_t opcode, uint32_t count, bool predicate = false) {
  return 0xC0000000u | (((count - 1) & 0x3FFFu) << 16) | ((opcode & 0x7Fu) << 8) | (predicate ? 1u : 0u);
}
// Type 4: register write of `count` dwords from `reg`, parity of the register in bit 27 and of the count in bit 7.
constexpr uint32_t pkt4(uint32_t reg, uint32_t count) {
  return 0x40000000u | (odd_parity(reg & 0x3FFFFu) << 27) | ((reg & 0x3FFFFu) << 8) | (odd_parity(count & 0x7Fu) << 7) | (count & 0x7Fu);
}
// Type 7: opcode in bits 22:16 with its parity in bit 23, count in bits 13:0 with its parity in bit 15.
constexpr uint32_t pkt7(uint32_t opcode, uint32_t count) {
  return 0x70000000u | (odd_parity(opcode & 0x7Fu) << 23) | ((opcode & 0x7Fu) << 16) | (odd_parity(count & 0x3FFFu) << 15) | (count & 0x3FFFu);
}

static_assert(pkt7(op::kCpNop, 0) == 0x70108000u);
static_assert(pkt7(op::kCpIndirectBuffer, 3) == 0x70bf8003u);
static_assert(pkt7(op::kCpMeInit, 8) == 0x70c80008u);
static_assert(pkt4(0x885, 1) == 0x48088501u);
static_assert(pkt3(op::kCpIndirectBufferPfd, 2) == 0xc0013700u);
static_assert(pkt0(0x57a, 1) == 0x0000057au);

enum class PacketType : uint8_t { Type0, Type2, Type3, Type4, Type7, Invalid };

enum class HeaderError : uint8_t {
  None,
  WrongGeneration,   // a type this generation's CP does not take (type 0/2/3 on A5xx+, type 4/7 on A2xx-A4xx: what the CP does with them is unknown)
  Type1,             // type-1 header (A2xx-A4xx): no driver emits one and the sources disagree on its layout (refused)
  BadFiller,         // a type-2 header other than 0x80000000
  ReservedBits,      // type 3: bit 15 or bits 7:1 set; type 4: bit 26; type 7: bits 27:24 or bit 14
  BadParity,         // type 4 or 7 parity bit wrong
  BadTopNibble,      // A5xx+: top nibble other than 4 or 7
};
const char* header_error_name(HeaderError error);

struct PacketHeader {
  uint32_t word = 0;
  PacketType type = PacketType::Invalid;
  HeaderError error = HeaderError::None;
  uint32_t count = 0;        // payload dwords
  uint32_t reg = 0;          // type 0 and 4: first register
  uint8_t opcode = 0;        // type 3 and 7
  bool predicate = false;    // type 3 bit 0
  bool same_register = false;// type 0 bit 15
  bool ok() const { return error == HeaderError::None; }
  bool is_register_write() const { return type == PacketType::Type0 || type == PacketType::Type4; }
  bool is_opcode() const { return type == PacketType::Type3 || type == PacketType::Type7; }
  uint32_t total_dwords() const { return type == PacketType::Type2 ? 1 : count + 1; }
};
// Recognises and checks one header by the rules of `generation`. A header with an error has type Invalid when not even the type is known.
PacketHeader decode_header(Generation generation, uint32_t word);

// The database entry for `opcode` in `generation` (the first one when the database lists two names for one number), or nullptr.
const OpcodeInfo* opcode_info(Generation generation, uint8_t opcode);
// Its name, or nullptr for a number the database has no packet for in that generation.
const char* opcode_name(Generation generation, uint8_t opcode);
// The pipeline event's name in `generation`, or nullptr.
const char* event_name(Generation generation, uint8_t event);

// One header as text for a dump: "CP_EVENT_WRITE (0x46) count 4", "WRITE 0x885 x1", "WRITE 0x57a x3 (same register)", "FILLER",
// "INVALID 0x12345678: bad parity".
void format_header(Generation generation, const PacketHeader& header, FixedString<128>& out);

}  // namespace hardware::adreno_cs
