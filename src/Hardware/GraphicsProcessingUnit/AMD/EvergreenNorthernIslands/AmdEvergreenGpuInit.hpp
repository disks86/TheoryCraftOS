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

// The graphics engine set-up `gpu_init` of docs/Hardware/AMD/EvergreenNorthernIslands.md 7.5, both paths, with the pieces it is built
// from as separate pure functions: the `tile_config` word (7.5 step 4), the render-backend remap (step 8), the fuse straps (5.3) and the
// PCIe maximum read request fix (7.2).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"

namespace hardware::amd_evergreen {

// What `gpu_init` found, for the INFO values (17) and the later sequences (RLC load balancing, CS checker).
struct GpuTopology {
  uint32_t tile_config = 0;
  uint32_t backend_map = 0;        // the GB_BACKEND_MAP written
  uint32_t disabled_rb_mask = 0;   // after the all-disabled rule
  uint32_t active_simds = 0;       // over all SEs
  uint32_t gb_addr_config = 0;
  uint32_t mem_row_size_kb = 0;
  // Cayman path: decoded from GB_ADDR_CONFIG.
  uint32_t num_tile_pipes = 0;
  uint32_t mem_max_burst_bytes = 0;
  uint32_t shader_engines = 0;
  uint32_t num_gpus = 0;
  uint32_t multi_gpu_tile_size = 0;
};

// 7.5 step 4 (Evergreen path): pipes from `max_tile_pipes`, banks (IGP: 8; else NOOFBANK of MC_ARB_RAMCFG), group 0, row size from
// GB_ADDR_CONFIG bits 29:28.
uint32_t evergreen_tile_config(const AmdEvergreenChip& chip, uint32_t mc_arb_ramcfg, uint32_t gb_addr_config);
// The Cayman-path form: pipes from GB_ADDR_CONFIG bits 2:0, group size from PIPE_INTERLEAVE_SIZE, Aruba always 8 banks.
uint32_t cayman_tile_config(const AmdEvergreenChip& chip, uint32_t mc_arb_ramcfg, uint32_t gb_addr_config);

// 7.5 step 8: the backend map from log2(pipes) `pipes_log2`, the chip's backend count `backends` (1..8) and the disabled mask.
// False when the inputs break the remap's precondition (no usable backend, more usable backends than pipes, or out of range):
// the kernel treats that as a bug, this driver as a failed start.
[[nodiscard]] bool remap_backends(uint32_t pipes_log2, uint32_t backends, uint32_t disabled, uint32_t* map);

// 5.3: the disabled-backend mask of Cedar..Hemlock from eFuse straps 4 (RCU 0x204) and 3 (RCU 0x203).
constexpr uint32_t fuse_disabled_backends(uint32_t strap4, uint32_t strap3) {
  return ((strap4 & 0xF) << 4) | ((strap3 & 0xF0000000u) >> 28);
}

// 7.2: the read request fix. Returns false only when the capability cannot be read or written; a device without the problem is left
// alone (true).
[[nodiscard]] bool fix_max_read_request(IAmdEvergreenPcieCapability& pcie);

// The whole of 7.5 for the chip's path (the Cayman path for Cayman and Aruba). `pcie` may be null (no capability: the fix is skipped).
// False only if the backend remap's precondition fails (nothing has been written past step 7 then).
[[nodiscard]] bool gpu_init(AmdEvergreenHardware& hw, IAmdEvergreenPcieCapability* pcie, GpuTopology* out);

}  // namespace hardware::amd_evergreen
