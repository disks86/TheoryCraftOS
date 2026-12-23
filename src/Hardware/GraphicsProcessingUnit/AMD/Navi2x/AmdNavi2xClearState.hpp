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

// The PM4 streams that carry the GFX10.3 clear state and the cleaner shader (docs/Hardware/AMD/Navi2x.md sections 7.6, 7.7 and 7.10):
//   - the clear-state buffer the RLC points at (RLC_CSIB_*): PREAMBLE_CNTL begin, CONTEXT_CONTROL, one SET_CONTEXT_REG per extent of
//     Navi2x.ClearState.md, PA_SC_TILE_STEERING_OVERRIDE = 0, PREAMBLE_CNTL end, CLEAR_STATE;
//   - the same stream followed by SET_BASE (CE partition) for the first graphics ring (7.7 step 3);
//   - the cleaner-shader image and its RUN_CLEANER_SHADER packet (7.10).
// Pure functions writing into a caller's view: nothing is written past it, and a view that is too small is refused untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint8_t kOpcodeSetBase = 0x11;
inline constexpr uint8_t kOpcodeClearState = 0x12;
inline constexpr uint8_t kOpcodeContextControl = 0x28;
inline constexpr uint8_t kOpcodePreambleCntl = 0x4A;
inline constexpr uint8_t kOpcodeSetContextReg = 0x69;
inline constexpr uint8_t kOpcodeRunCleanerShader = 0xD2;
inline constexpr uint32_t kContextRegBase = 0xA000;
inline constexpr uint32_t kPaScTileSteeringOverride = 0xA0D7;   // context register number (MMIO 0x2835C)
inline constexpr uint32_t kPreambleBeginClearState = 0x20000000;
inline constexpr uint32_t kPreambleEndClearState = 0x30000000;
inline constexpr uint32_t kContextControlLoad = 0x80000000;
inline constexpr uint32_t kSetBaseCePartition = 3;
inline constexpr uint32_t kCePartitionBase = 0x8000;

// Words of the clear-state buffer: 2 + 3 + (2 + count) per extent + 3 + 2 + 2.
uint32_t clear_state_buffer_words();
// Words of the ring stream: the buffer plus SET_BASE (4 words).
uint32_t clear_state_ring_words();

// Writes the buffer into the start of `out`. False (nothing written) when `out` is shorter than clear_state_buffer_words().
[[nodiscard]] bool build_clear_state_buffer(ArrayView<uint32_t> out);
// Writes the ring stream into the start of `out`.
[[nodiscard]] bool build_clear_state_ring_stream(ArrayView<uint32_t> out);

// 7.10: the 256-byte-aligned buffer holds the machine words; SET_RESOURCES takes address >> 8 as low and high dwords.
inline constexpr uint32_t kCleanerShaderAlignment = 256;
[[nodiscard]] bool copy_cleaner_shader(ArrayView<uint32_t> out);
struct CleanerShaderAddress {
  uint32_t low, high;
};
// False when the address is not 256-byte aligned.
[[nodiscard]] bool cleaner_shader_address(uint64_t gpu_address, CleanerShaderAddress* out);
// RUN_CLEANER_SHADER: header with count 0 and one reserved dword 0. False when `out` holds fewer than 2 words.
[[nodiscard]] bool build_run_cleaner_shader(ArrayView<uint32_t> out);

}  // namespace hardware::amd_navi2x
