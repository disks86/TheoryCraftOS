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

// The Midgard (v4, v5) shader ABI of docs/Hardware/Arm/MaliShaderIsa.md sections 5.1, 11.1 ("Descriptor fields that come from the compiler") and
// 11.2: where pushed uniforms live in the register file, how many work registers remain, the thread limits the work register count sets, the
// fragment writeout registers and argument, the blend shader limits, the vertex and instance ID attributes, and the LD_SPECIAL selectors.
//
// Work registers and uniforms: n pushed vec4 uniforms (at most 16) occupy r23 down to r(24 - n); the work registers are r0 up to
// min(16, 24 - n) - 1. Below 8 uniforms the registers between r15 and the lowest uniform are neither (section 5.1 shrinks the work registers only
// from 8 uniforms on, and the renderer state counts work registers from r0): they are refused.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::midgard::abi {

inline constexpr uint32_t kMaxUniforms = 16;          // vec4 uniforms pushed into registers
inline constexpr uint8_t kFirstUniformRegister = 23;  // uniform u is r(23 - u)
inline constexpr uint32_t kMaxWorkRegisters = 16;
inline constexpr uint32_t kRegisterFileRegisters = 24;   // r0 to r23 are work or uniform registers; r24 and above are special

// The register uniform `uniform` lives in when `pushed` vec4 uniforms are pushed. Empty when uniform >= pushed or pushed > 16.
[[nodiscard]] Optional<uint8_t> uniform_register(uint32_t uniform, uint32_t pushed);
// Bit n set for each register rn holding a pushed uniform. 0 for more than 16.
uint32_t uniform_register_mask(uint32_t pushed);
// The renderer state's uniform count for `push_words` 32-bit push words: ceil(words / 4). Empty above 64 words.
[[nodiscard]] Optional<uint32_t> uniform_count_field(uint32_t push_words);
// The work registers left with `pushed` uniforms: min(16, 24 - pushed). 0 for more than 16 uniforms.
uint32_t max_work_registers(uint32_t pushed);
// The work register count of a shader that touches the registers in `used` (bit n for rn, r0 to r23; uniform registers are allowed only for
// reading): the highest work register + 1. Empty when a register outside the work and uniform ranges is used.
[[nodiscard]] Optional<uint32_t> work_register_count(uint32_t used, uint32_t pushed);

// Threads per core a work register count allows: more than 4 registers 128, more than 8 registers 64. 0 when the register count sets no limit.
uint32_t thread_limit(uint32_t work_registers);
// Whether a workgroup of `invocations` threads that must be resident at once (barriers, shared memory) fits the thread limit.
inline bool workgroup_resident(uint32_t work_registers, uint32_t invocations) {
  const uint32_t limit = thread_limit(work_registers);
  return limit == 0 || invocations <= limit;
}

// ---- fragment output (section 11.2)

inline constexpr uint8_t kColourRegister = 0;             // r0: the colour to write
inline constexpr uint8_t kWriteoutRegister = 1;           // r1: x depth, y stencil, z writeout argument, w blend return address
inline constexpr uint8_t kDualSourceColourRegister = 2;   // r2: the second colour of dual-source blending
inline constexpr uint8_t kDepthComponent = 0, kStencilComponent = 1, kArgumentComponent = 2, kReturnComponent = 3;
inline constexpr uint16_t kDepthStencilOnlyArgument = 0xFF;
// The writeout argument (render_target << 8) | sample. Empty for a render target above 255 or sample 255 (0xFF is the depth/stencil-only argument).
[[nodiscard]] Optional<uint16_t> writeout_argument(uint32_t render_target, uint32_t sample);

// ---- blend shaders (sections 5.1, 11.2)

inline constexpr uint32_t kBlendMaxRegisters = 8;
inline constexpr uint32_t kBlendClobberedRegisters = 0xF;   // r0 to r3

// ---- vertex inputs (section 11.2)

inline constexpr uint32_t kVertexIdAttribute = 16, kInstanceIdAttribute = 17;

// ---- LD_SPECIAL selectors (sections 7.6, 11.2), stored in signed_offset bits 17:9 with index_reg 7

namespace special {
inline constexpr uint32_t kTileColour = 1;      // LD_SPECIAL_32F / 16F: converted tile buffer colour
inline constexpr uint32_t kTileRaw = 16;        // LD_SPECIAL_32U: raw tile buffer data
inline constexpr uint32_t kSampleMaskIn = 96;   // LD_SPECIAL_32U: gl_SampleMaskIn
inline constexpr uint32_t kSampleId = 97;       // LD_SPECIAL_32U: sample ID
}  // namespace special
// Whether an LD_SPECIAL opcode (0x9C to 0x9F) with this selector is one a source documents. Any other pair is refused (section 19).
bool special_selector_valid(uint8_t opcode, uint32_t selector);
// The signed_offset value of a selector.
inline int32_t special_offset(uint32_t selector) { return static_cast<int32_t>((selector & 0x1FFu) << 9); }

}  // namespace hardware::mali_isa::midgard::abi
