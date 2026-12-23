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

// The Mali-450/470 broadcast unit (BCAST) and load balancer (DLBU) (docs/Hardware/Arm/MaliUtgard.md 5.6, 5.7, 7.7, 10.6 and 15.3).
//
// BCAST selects which PPs (bits 7:0 of BROADCAST_MASK) and which PP MMUs (bits 23:16) receive the writes made to the PP broadcast region (0x16000) and
// the PP MMU broadcast region (0x15000), and which PPs drive the merged `pp` line (INTERRUPT_MASK). The DLBU hands tiles to the PPs of its enable mask
// from one 4 KiB working page that is mapped at 0xFFF00000 in every address space.
//
// Not synchronized: the device calls these under its PP pipe lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

class MaliUtgardBroadcast {
 public:
  explicit MaliUtgardBroadcast(driver::IRegisterSpace& bcast) : bcast_(bcast) {}

  // 7.7 (also the reset of the unit, and 15.3 step 4): BROADCAST_MASK = present << 16 (every present PP MMU, no PP), INTERRUPT_MASK = present.
  void initialize(uint32_t present_pp_mask);
  // 15.3 step 2: both registers 0 (silences the merged interrupt).
  void disable();
  // 10.6 step 2: BROADCAST_MASK = (current & 0xFFFF0000) | `pp_mask` (the PPs of the job), keeping the MMU half.
  void select_pps(uint32_t pp_mask);
  // The value last written to BROADCAST_MASK.
  uint32_t broadcast_mask() const { return mask_; }

 private:
  driver::IRegisterSpace& bcast_;
  uint32_t mask_ = 0;
};

// The four DLBU words of a job (5.7): TLLIST_VBASEADDR, FB_DIM, TLLIST_CONF, START_TILE_POS.
struct DlbuJob {
  uint32_t plb_va = 0;      // bits 31:12: the PLB of the job (4 KiB aligned)
  uint32_t fb_dim = 0;      // (tiles_h - 1) << 16 | (tiles_w - 1)
  uint32_t conf = 0;        // block size code << 28 | shift_h << 16 | shift_w
  uint32_t start_tiles = 0;
};

class MaliUtgardDlbu {
 public:
  static constexpr uint32_t kPageVa = 0xFFF00000;
  static constexpr uint32_t kEnable = 1u << 0;

  explicit MaliUtgardDlbu(driver::IRegisterSpace& dlbu) : dlbu_(dlbu) {}

  // The vendor driver's reset (5.7): MASTER_TLLIST_PHYS_ADDR = page | 1, MASTER_TLLIST_VADDR = 0xFFF00000, the four job words 0, PP_ENABLE_MASK = 0.
  // False for a page that is not 4 KiB aligned below 4 GiB.
  [[nodiscard]] bool initialize(uint64_t page_physical);
  // 10.6 step 1 with the DLBU: PP_ENABLE_MASK = `pp_mask`, then the four job words. False for a PLB that is not 4 KiB aligned.
  [[nodiscard]] bool configure(const DlbuJob& job, uint32_t pp_mask);
  // Without it: PP_ENABLE_MASK = 0.
  void unused() { dlbu_.write32(reg::kDlbuPpEnableMask, 0); }

 private:
  driver::IRegisterSpace& dlbu_;
};

}  // namespace hardware::mali_utgard
