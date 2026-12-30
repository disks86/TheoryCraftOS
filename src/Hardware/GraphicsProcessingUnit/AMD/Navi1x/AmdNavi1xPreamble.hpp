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

// The state preamble of docs/Hardware/AMD/Navi1x.md 11.6: the compute and graphics register values written once per context (or at the
// start of every command buffer), as lists of register values for AmdNavi1xStateEmit.
//
// COMPUTE_STATIC_THREAD_MGMT_SE0..3 (a row of the compute table) has no offset in Navi1x.Registers.md or Navi1x.KernelRegisters.md, so
// the compute preamble does not write it (an open gap in the status file); the CU masks stay as the queue's MQD set them (10.2).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"

namespace hardware::amd_navi1x {

struct PreambleSetup {
  uint64_t shader_region = 0;          // the base of the 32-bit-addressable shader region (its bits 47:40 go to the PGM_HI registers)
  uint64_t border_color_table = 0;     // the graphics border-colour table, 256-byte aligned
  uint64_t compute_border_color_table = 0;   // the compute one, 256-byte aligned
  uint32_t pc_lines = 0;               // parameter-cache lines (section 3)
  uint32_t render_backends = 0;        // active render backends of the chip
  bool depth_in_gl2 = false;           // depth, stencil and HTILE are meant to stay in GL2 (LRU instead of stream / no-allocate)
};

inline constexpr uint32_t kMaxPreambleRegisters = 64;
using PreambleList = RegisterList<kMaxPreambleRegisters>;

inline constexpr uint32_t kCoherStartDelay = 0x20;
inline constexpr uint32_t kMaxTessLevelBits = 0x42800000u;   // 64.0f

// The compute table of 11.6. Refused for an unaligned border-colour table or an address above 48 bits.
[[nodiscard]] bool compute_preamble(const PreambleSetup& setup, PreambleList* out);
// The graphics table of 11.6 (the GFX10-only rows included). Refused for bad addresses, no parameter-cache lines, or no render backends.
[[nodiscard]] bool graphics_preamble(const PreambleSetup& setup, PreambleList* out);

// The two cache-control words of 11.6 on their own.
uint32_t db_rmi_l2_cache_control(bool depth_in_gl2);
uint32_t cb_rmi_gl2_cache_control(uint32_t render_backends);

}  // namespace hardware::amd_navi1x
