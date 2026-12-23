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

// The user-side initialisation of a fresh render or compute context (docs/Hardware/Intel/Gen8Broadwell.md 11.2, 16.3): what a driver sends
// once at the start of every context, and again after anything that may have lost the state.
//
// Render (11.2 steps 1 to 8): PIPELINE_SELECT 3D behind the flushes of 11.4 rule 8; the L3 configuration through the 11.3 change sequence;
// STATE_BASE_ADDRESS (every modify-enable bit, MOCS for every base, buffer sizes 0xfffff pages, general state base 0) between the flushes
// of rule 9, then STATE_SIP 0; INSTPM with "constant buffer address offset disable"; the maximum drawing rectangle; the sample pattern; the
// zeroed AA line, chroma-key, HiZ-op and stipple-offset packets; the push-constant allocation with a 3DSTATE_CONSTANT_xS per stage.
//
// Compute (11.2 last paragraph): PIPELINE_SELECT GPGPU behind the empty 3DSTATE_CC_STATE_POINTERS of 16.3, the compute L3
// configuration, STATE_BASE_ADDRESS.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8L3Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"

namespace hardware::intel_gen8 {

// STATE_BASE_ADDRESS inputs. Bases are 4 KiB aligned 48-bit graphics addresses; the general state base is always 0 (11.2 step 3).
struct Gen8StateBases {
  uint64_t surface = 0;
  uint64_t dynamic = 0;
  uint64_t indirect_object = 0;
  uint64_t instruction = 0;
  uint32_t mocs = 0;   // the 7-bit MOCS for every base and for stateless data-port access; must be non-zero (9.7, gen8_mocs())
};

// Buffer size written to every size field: 0xfffff pages of 4 KiB (the whole 4 GiB window).
inline constexpr uint32_t kStateBufferPages = 0xfffff;

// The 16 dwords of STATE_BASE_ADDRESS. BadArgument for an unaligned or non-canonical (above 48 bits) base or a MOCS of 0 or wider than 7
// bits; NoSpace if the writer is full.
[[nodiscard]] MemStatus emit_state_base_address(IntelMemCommandWriter& w, const Gen8StateBases& bases);

// One sample position in pixel units times 16 (the unsigned 0.4 fields).
struct Gen8SamplePosition {
  uint8_t x16, y16;
};
// The positions of 11.2 for 1, 2, 4 or 8 samples. Null for another count.
const Gen8SamplePosition* gen8_sample_positions(uint32_t samples);
// The 9 dwords of 3DSTATE_SAMPLE_PATTERN with every mode of 11.2 (DW1 to DW4, the 16x slots, are 0 on Gen8).
void gen8_sample_pattern(uint32_t (&dwords)[9]);

struct Gen8RenderContextSetup {
  Gen8Pipeline current = Gen8Pipeline::Render3D;   // the pipeline the commands are emitted under (unknown in a fresh context: either works)
  uint32_t l3_cntlreg = 0;                         // from IntelGen8L3Urb::cntlreg (11.3 row 1 by default)
  Gen8StateBases bases;
  uint64_t scratch = 0;                            // 8-byte aligned address the end-of-pipe syncs write to
};

struct Gen8ComputeContextSetup {
  Gen8Pipeline current = Gen8Pipeline::Render3D;
  uint32_t l3_cntlreg = 0;                         // 11.3 row 6 (SLM) by default
  Gen8StateBases bases;
  uint64_t scratch = 0;
};

class IntelGen8ContextSetup {
 public:
  // The render-context sequence of 11.2 steps 1 to 8.
  [[nodiscard]] static MemStatus emit_render(IntelMemCommandWriter& w, const Gen8RenderContextSetup& setup);
  // The compute-context sequence.
  [[nodiscard]] static MemStatus emit_compute(IntelMemCommandWriter& w, const Gen8ComputeContextSetup& setup);
  // STATE_BASE_ADDRESS between the flushes of 11.4 rule 9 (end-of-pipe sync with render target, depth and DC flush; then texture,
  // constant and state cache invalidate). The render sequence follows it with STATE_SIP 0 (3 dwords).
  [[nodiscard]] static MemStatus emit_bases(IntelMemCommandWriter& w, Gen8Pipeline pipeline, const Gen8StateBases& bases, uint64_t scratch);
  // 11.2 step 8: the five 3DSTATE_PUSH_CONSTANT_ALLOC_xS of push_constant_split() and a zeroed 3DSTATE_CONSTANT_xS for VS, HS, DS, GS, PS.
  [[nodiscard]] static MemStatus emit_push_constant_allocation(IntelMemCommandWriter& w);

  // INSTPM value of step 4: constant buffer address offset disable (bit 6) with its mask bit 22.
  static constexpr uint32_t kInstpmValue = 0x00400040;
};

}  // namespace hardware::intel_gen8
