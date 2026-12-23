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

// The clear-state buffer and the graphics ring preamble of docs/Hardware/AMD/Vega.md 7.9:
//   - the clear-state indirect buffer (CSB) the RLC is given (7.7 step 4): PREAMBLE_CNTL begin, CONTEXT_CONTROL, one SET_CONTEXT_REG per
//     extent of the generated table (AmdGfx9ClearStateTable.hpp, from Vega.GoldenRegisters.md), PREAMBLE_CNTL end, CLEAR_STATE;
//   - the preamble after the graphics ring is first started: CP_MAX_CONTEXT / CP_DEVICE_ID, the graphics pipe started, then on the ring
//     the CSB words, SET_BASE for the CE RAM partition and SET_UCONFIG_REG VGT_INDEX_TYPE = 0 with the INDEX_TYPE flag.
// No state of its own; the writer belongs to the caller (the ring's lock or a buffer only the caller sees).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ClearStateTable.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint32_t kCsbContextControl = 0x80000000u;   // 7.9 step 2: load enable and shadow enable
inline constexpr uint32_t kCeRamPartition = 0x8000;            // 7.9 preamble step 3: SET_BASE dwords
inline constexpr uint32_t kMaxHardwareContexts = 8;            // 7.9 preamble step 1 (CP_MAX_CONTEXT = 8 - 1)

// The words of the CSB: 2 (PREAMBLE_CNTL) + 3 (CONTEXT_CONTROL) + per extent 2 + values + 2 (PREAMBLE_CNTL) + 2 (CLEAR_STATE).
constexpr uint32_t clear_state_words() {
  uint32_t words = 2 + 3 + 2 + 2;
  for (uint32_t values : clear_state::kExtentSizes) words += 2 + values;
  return words;
}
inline constexpr uint32_t kClearStateWords = clear_state_words();
inline constexpr uint32_t kClearStateBytes = kClearStateWords * 4;
// The preamble's ring words: the CSB, SET_BASE (4) and SET_UCONFIG_REG (3).
inline constexpr uint32_t kGfxPreambleWords = kClearStateWords + 4 + 3;

// 7.9 steps 1-5 into `writer` (a buffer of at least kClearStateWords). False, with the writer failed, when it has no room.
[[nodiscard]] bool emit_clear_state(amd_core::AmdCorePm4Writer& writer);
// The CSB into `buffer` (exactly the CSB, at least kClearStateWords words). The number of words written, 0 when `buffer` is too small
// (nothing is then written).
uint32_t build_clear_state_buffer(ArrayView<uint32_t> buffer);

// 7.9 preamble steps 1-2: CP_MAX_CONTEXT = 7, CP_DEVICE_ID = 1, then the graphics pipe started (7.6). kBadArgument (nothing written) on
// a chip without a graphics pipe.
[[nodiscard]] GcStatus start_gfx_preamble(AmdGfx9Gc& gc);
// 7.9 preamble step 3, the ring words (kGfxPreambleWords). The caller commits the ring. False, with the writer failed, without room.
[[nodiscard]] bool emit_gfx_preamble(AmdGfx9Gc& gc, amd_core::AmdCorePm4Writer& writer);

}  // namespace hardware::amd_gfx9
