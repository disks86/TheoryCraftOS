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
// The steps of GT initialisation that a workaround or a feature adds (docs/Hardware/Intel/Xe2Xe3.md 7.2 steps 4, 5, 9 and 10), and
// their undo at unload and suspend.
//
//   step 4   workaround 16023588340: CG_DIS_CNTLBUS (bit 6 of XE2_GAMREQSTRM_CTRL) on the primary GT, then 0xF to
//            XEHPC_L3CLOS_MASK(3) (0xB1AC) on every GT where the workaround matches; CG_DIS_CNTLBUS is cleared again at unload,
//            system suspend and runtime suspend (the class-of-service mask is left alone);
//   step 5   graphics 30 and later with flat CCS: one-way coherency for compressed pages (bit 15 of XE2_GAMREQSTRM_CTRL on each GT,
//            bit 14 of XE2_GAMWALK_CTRL: multicast on the primary GT, a plain read-modify-write at 0x3847E4 on the media GT);
//   step 9   XEHP_FUSE4 bit 20: decoded with the fuses (Xe2Topology::mid_thread_preemption_fused_off) and used by the default context;
//   step 10  workaround 14026539277: L2COMPUTESIDECTRL bits 2:1 = 0 on the primary GT.
//
// The replicated registers go through the steering protocol (read any instance, write multicast). The caller holds the GT's
// forcewake GT well. These steps are part of the restart order after a reset or a resume that lost state (7.2, last paragraph).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint32_t kL3ClosMask3 = 0xB194 + 3 * 8;   // XEHPC_L3CLOS_MASK(3) = 0xB1AC
inline constexpr uint32_t kL3ClosMaskHostWays = 0xF;
inline constexpr uint32_t kL2ComputeSideMask = 0x3u << 1;   // L2COMPUTESIDECTRL bits 2:1

// Step 4 on one GT. Returns whether anything was written (the workaround matches).
bool apply_l2_host_ways(IntelXe2Steering& steering, Gt gt, const Xe2GtWorkarounds& primary_wa, const Xe2GtWorkarounds& gt_wa);
// The undo of step 4 at unload, system suspend and runtime suspend: CG_DIS_CNTLBUS cleared on the primary GT. Returns whether it
// wrote (only where the workaround matches).
bool clear_l2_host_ways(IntelXe2Steering& steering, const Xe2GtWorkarounds& primary_wa);

// Step 5 on one GT. `flat_ccs` is the probed state (7.1 step 15), not the platform's claim. Returns whether it applied.
[[nodiscard]] bool apply_compressed_one_way_coherency(IntelXe2Steering& steering, IntelXe2Mmio& mmio, Gt gt, uint16_t graphics_version,
                                        bool flat_ccs);

// Step 10 (primary GT only). Returns whether it applied.
bool apply_l2_compute_side(IntelXe2Steering& steering, Gt gt, const Xe2DeviceWorkarounds& device_wa);

// Steps 4, 5 and 10 of one GT in their order.
struct Xe2GtStepsApplied {
  bool l2_host_ways = false;
  bool one_way_coherency = false;
  bool l2_compute_side = false;
};
Xe2GtStepsApplied apply_gt_workaround_steps(IntelXe2Steering& steering, IntelXe2Mmio& mmio, const Xe2Identity& identity, Gt gt,
                                            bool flat_ccs);

}  // namespace hardware::intel_xe2
