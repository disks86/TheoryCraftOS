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

// The operand model of Valhall (v9 to v14) and v15 instructions (docs/Hardware/Arm/MaliShaderIsa.md sections 9.3 to 9.6): source operands and
// their FAU page, the small constant table, the special FAU values, the flow-control field, and the per-instruction FAU limits.
//
// v15 sources are 9 bits. Arm's description fixes how constants and special values are coded (bit 8 set and bits 7:5 = 110 or 111, as v9 to v14
// plus the ninth bit); how registers r0 to r127, the last-use flag and uniforms are coded is not settled by any source (section 19). This file
// codes them as the document infers (bit 8 clear: register in bits 6:0, last use in bit 7; bit 8 set and bits 7:6 = 10: uniform), and
// kV15SourceCodingInferred says so wherever a caller must know.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_isa::valhall {

// True: the v15 register and uniform source coding is the document's inference, not a fact (MaliShaderIsa.md 9.6, "Needs a hardware test").
inline constexpr bool kV15SourceCodingInferred = true;

enum class SourceKind : uint8_t {
  Register,   // index: r0 to r63 (v15: r0 to r127); last_use
  Uniform,    // index: the 64-bit uniform slot 0 to 127 (page x 32 + slot in page); word: the 32-bit half
  Constant,   // index: the small constant 0 to 31
  Special,    // index: 0 to 15 within `page`; word: the 32-bit half
  Unknown,    // a v15 source value no coding is known for (bit 8 set, bits 7:6 = 00 or 01): raw
};

struct Source {
  SourceKind kind = SourceKind::Constant;
  uint8_t index = 0;
  uint8_t page = 0;       // Special: its page. Uniform: index / 32
  uint8_t word = 0;       // Uniform, Special: bit 0 of the field (the half of a 64-bit value; for a 64-bit source on v14, 1 is .zext)
  bool last_use = false;  // Register
  uint16_t raw = 0;       // Unknown
  bool wide = false;      // read as a 64-bit operand (SourceEncoding64): a register pair, or both words of a uniform slot (one word with .zext)
};

inline Source register_source(uint8_t r, bool last_use = false) { return Source{SourceKind::Register, r, 0, 0, last_use, 0, false}; }
inline Source uniform_source(uint8_t slot, uint8_t word) { return Source{SourceKind::Uniform, slot, static_cast<uint8_t>(slot >> 5), word, false, 0, false}; }
inline Source constant_source(uint8_t index) { return Source{SourceKind::Constant, index, 0, 0, false, 0, false}; }
inline Source special_source(uint8_t page, uint8_t index, uint8_t word) { return Source{SourceKind::Special, index, page, word, false, 0, false}; }

// A source field (8 bits on v9 to v14, 9 on v15) as an operand, given the instruction's FAU page field.
[[nodiscard]] Source decode_source(uint16_t field, uint8_t fau_page, bool v15);
// The field for an operand. `fau_page` is the instruction's page so far (0xFF: not fixed yet); a uniform or special value fixes it, and one on another
// page than an earlier operand is refused (all FAU reads of an instruction come from one page). False also for an index out of range.
[[nodiscard]] bool encode_source(const Source& source, bool v15, uint16_t* field, uint8_t* fau_page);

// The 32 small constants (section 9.5). Index 21 is zero on v9 and v10 and 0x272428E0 from v11 on. `arch`: major << 4 | minor.
uint32_t small_constant(uint8_t index, uint8_t arch);
// The first index holding `value` on `arch`.
[[nodiscard]] Optional<uint8_t> find_small_constant(uint32_t value, uint8_t arch);

// The name of a special FAU value (section 9.4: warp_id, fb_extent, atest_datum, sample_positions, blend_descriptor_0 to _7, tls_ptr, wls_ptr,
// resource_table, lane_id, core_id, shader_output_mask, prepass_state, program_counter), or empty for an index no source names.
StringView special_name(uint8_t page, uint8_t index);
[[nodiscard]] bool find_special(StringView name, uint8_t* page, uint8_t* index);
// Whether the special value exists on `arch` (shader_output_mask from v12, prepass_state from v13).
bool special_exists(uint8_t page, uint8_t index, uint8_t arch);

// ---- flow control (section 9.3)

namespace flow {
inline constexpr uint8_t kNone = 0, kWait0 = 1, kWait1 = 2, kWait01 = 3, kWait2 = 4, kWait02 = 5, kWait12 = 6, kWait012 = 7, kWait0126 = 8,
                         kWaitAll = 9, kReconverge = 10, kReserved = 11, kWaitResource = 12, kDiscard = 13, kContinue = 14, kEnd = 15;
}
// The scoreboard slots a flow value waits for: bit n for slot n (0, 1, 2, 6, 7). End waits for every slot but 7.
uint8_t flow_waits(uint8_t flow);
// The smallest wait value covering the slots in `slots` (bit n slot n): 0 for none, 1 to 7 for slots 0 to 2, 8 with slot 6, 9 with slot 7.
uint8_t flow_for_waits(uint8_t slots);
// One flow value that does what both do, or empty when two are needed (put the second on a NOP). Two waits combine as their union; end absorbs
// every wait but one on slot 7; reconverge, discard, wait-resource and continue combine only with none or themselves.
[[nodiscard]] Optional<uint8_t> combine_flow(uint8_t a, uint8_t b, uint8_t arch);
// Whether a flow value exists on `arch` (12 from v10, 14 from v14; 11 never).
bool flow_exists(uint8_t flow, uint8_t arch);

// ---- FAU limits of one instruction (section 9.5)

enum class FauUse : uint8_t { Arithmetic, Message, AtestOrBlend };
enum class FauError : uint8_t {
  None,
  TwoPages,            // uniforms or specials from two FAU pages
  TwoUniformSlots,     // more than one 64-bit uniform slot (before v14; or more than 64 bits of them)
  TwoSpecials,         // more than one special value
  UniformAndSpecial,   // an arithmetic instruction (or ATEST/BLEND) names a uniform slot and a special value
  TooManyWords,        // more than 64 bits of FAU and small constants
  MessageSpecial,      // a message-unit instruction reads warp_id or a page-3 special value
};
const char* fau_error_name(FauError error);
// Checks the sources of one instruction: `sources` are its decoded source operands.
[[nodiscard]] FauError check_fau(ArrayView<const Source> sources, FauUse use, uint8_t arch);

}  // namespace hardware::mali_isa::valhall
