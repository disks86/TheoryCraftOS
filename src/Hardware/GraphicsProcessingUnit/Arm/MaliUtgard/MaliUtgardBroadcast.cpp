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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardBroadcast.hpp"

namespace hardware::mali_utgard {

void MaliUtgardBroadcast::initialize(uint32_t present_pp_mask) {
  mask_ = (present_pp_mask & 0xFFu) << 16;
  bcast_.write32(reg::kBcastBroadcastMask, mask_);
  bcast_.write32(reg::kBcastInterruptMask, present_pp_mask & 0xFFu);
}

void MaliUtgardBroadcast::disable() {
  mask_ = 0;
  bcast_.write32(reg::kBcastBroadcastMask, 0);
  bcast_.write32(reg::kBcastInterruptMask, 0);
}

void MaliUtgardBroadcast::select_pps(uint32_t pp_mask) {
  mask_ = (mask_ & 0xFFFF0000u) | (pp_mask & 0xFFu);
  bcast_.write32(reg::kBcastBroadcastMask, mask_);
}

bool MaliUtgardDlbu::initialize(uint64_t page_physical) {
  if (page_physical == 0 || (page_physical & 0xFFF) != 0 || page_physical > 0xFFFFF000u) [[unlikely]] return false;
  dlbu_.write32(reg::kDlbuMasterTllistPhysAddr, static_cast<uint32_t>(page_physical) | kEnable);
  dlbu_.write32(reg::kDlbuMasterTllistVaddr, kPageVa);
  dlbu_.write32(reg::kDlbuTllistVbaseaddr, 0);
  dlbu_.write32(reg::kDlbuFbDim, 0);
  dlbu_.write32(reg::kDlbuTllistConf, 0);
  dlbu_.write32(reg::kDlbuStartTilePos, 0);
  dlbu_.write32(reg::kDlbuPpEnableMask, 0);
  return true;
}

bool MaliUtgardDlbu::configure(const DlbuJob& job, uint32_t pp_mask) {
  if ((job.plb_va & 0xFFF) != 0) [[unlikely]] return false;
  dlbu_.write32(reg::kDlbuPpEnableMask, pp_mask & 0xFFu);
  dlbu_.write32(reg::kDlbuTllistVbaseaddr, job.plb_va);
  dlbu_.write32(reg::kDlbuFbDim, job.fb_dim);
  dlbu_.write32(reg::kDlbuTllistConf, job.conf);
  dlbu_.write32(reg::kDlbuStartTilePos, job.start_tiles);
  return true;
}

}  // namespace hardware::mali_utgard
