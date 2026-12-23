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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GtSteps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

bool apply_l2_host_ways(IntelXe2Steering& steering, Gt gt, const Xe2GtWorkarounds& primary_wa, const Xe2GtWorkarounds& gt_wa) {
  bool wrote = false;
  if (gt == Gt::Primary && primary_wa.l2_ways_16023588340) {
    (void)steering.update_multicast(Gt::Primary, reg::kXe2GamreqstrmCtrl, 0, reg::kCgDisCntlbus);
    wrote = true;
  }
  if (gt_wa.l2_ways_16023588340) {
    steering.write_multicast(gt, kL3ClosMask3, kL3ClosMaskHostWays);
    wrote = true;
  }
  return wrote;
}

bool clear_l2_host_ways(IntelXe2Steering& steering, const Xe2GtWorkarounds& primary_wa) {
  if (!primary_wa.l2_ways_16023588340) return false;
  (void)steering.update_multicast(Gt::Primary, reg::kXe2GamreqstrmCtrl, reg::kCgDisCntlbus, 0);
  return true;
}

bool apply_compressed_one_way_coherency(IntelXe2Steering& steering, IntelXe2Mmio& mmio, Gt gt, uint16_t graphics_version,
                                        bool flat_ccs) {
  if (graphics_version < 3000 || !flat_ccs) return false;
  (void)steering.update_multicast(gt, reg::kXe2GamreqstrmCtrl, 0, reg::kEnCmp1wcoh);
  if (gt == Gt::Primary) {
    (void)steering.update_multicast(Gt::Primary, reg::kXe2GamwalkCtrl3d, 0, reg::kEnCmp1wcohGw);
  } else {
    const uint32_t old = mmio.read32(reg::kXe2GamwalkCtrlMedia);
    mmio.write32(reg::kXe2GamwalkCtrlMedia, old | reg::kEnCmp1wcohGw);
  }
  return true;
}

bool apply_l2_compute_side(IntelXe2Steering& steering, Gt gt, const Xe2DeviceWorkarounds& device_wa) {
  if (gt != Gt::Primary || !device_wa.l2_compute_side_14026539277) return false;
  (void)steering.update_multicast(Gt::Primary, reg::kL2computesidectrl, kL2ComputeSideMask, 0);
  return true;
}

Xe2GtStepsApplied apply_gt_workaround_steps(IntelXe2Steering& steering, IntelXe2Mmio& mmio, const Xe2Identity& identity, Gt gt,
                                            bool flat_ccs) {
  Xe2GtStepsApplied applied;
  const Xe2GtWorkarounds primary = gt_workarounds(identity, Gt::Primary);
  const Xe2GtWorkarounds this_gt = gt == Gt::Primary ? primary : gt_workarounds(identity, Gt::Media);
  applied.l2_host_ways = apply_l2_host_ways(steering, gt, primary, this_gt);
  applied.one_way_coherency = apply_compressed_one_way_coherency(steering, mmio, gt, identity.graphics_version(), flat_ccs);
  applied.l2_compute_side = apply_l2_compute_side(steering, gt, device_workarounds(identity));
  return applied;
}

}  // namespace hardware::intel_xe2
