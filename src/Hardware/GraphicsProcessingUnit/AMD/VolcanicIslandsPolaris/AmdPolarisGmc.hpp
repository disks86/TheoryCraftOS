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
// The GFX8 memory controller, first part (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.2 steps 1 and 2, 7.8 GMC 7.4 steps 1 and 2):
// the golden tables and the address map (`mc_program`). The MC firmware, the GART and the VM contexts follow in later passes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kHdpSurfaceGroups = 32;   // 7.2 step 2.1: dwords 0xB05 + 6 i .. 0xB09 + 6 i
inline constexpr uint32_t kHdpSurfaceFirst = 0xB05;
inline constexpr uint32_t kHdpSurfaceStride = 6;
inline constexpr uint32_t kHdpSurfaceWords = 5;

// What the address map is built from (GPU physical addresses, bytes).
struct McAddressMap {
  uint64_t vram_start = 0, vram_end = 0;   // inclusive end
  uint64_t scratch_page = 0;               // a VRAM page for MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR
  // The default is an empty AGP range (bottom above top).
  uint64_t agp_start = 0xFFFFFFFFFFull, agp_end = 0;
  bool sriov = false;                      // a virtual function: no BIOS set up MC_VM_FB_LOCATION and the HDP non-surface range
};

enum class McProgramResult : uint8_t { Ok, NotIdleBefore, NotIdleAfter };
const char* mc_program_result_name(McProgramResult result);

// SRBM_STATUS: MCB_BUSY, MCB_NON_DISPLAY_BUSY, MCC_BUSY, MCD_BUSY, VMC_BUSY, VMC1_BUSY all clear (usec_timeout).
[[nodiscard]] bool wait_mc_idle(AmdPolarisAccess& access);

// 7.2 step 1 (7.8 step 1 on Topaz).
void gmc_golden_init(AmdPolarisAccess& access);

// 7.2 step 2 (7.8 step 2 on Topaz, which has no display controllers): zero the HDP surface groups and HDP_REG_COHERENCY_FLUSH_CNTL,
// wait for MC idle, lock VGA out of memory (chips with display controllers), the system aperture, under SR-IOV the frame-buffer
// location and HDP non-surface range, the AGP aperture, wait for idle, BIF_FB_EN read and write, clear the HDP flush-invalidate bit and
// rewrite HDP_HOST_PATH_CNTL. A timeout of the first wait stops before the aperture is touched.
[[nodiscard]] McProgramResult mc_program(AmdPolarisAccess& access, const McAddressMap& map);

}  // namespace hardware::amd_polaris
