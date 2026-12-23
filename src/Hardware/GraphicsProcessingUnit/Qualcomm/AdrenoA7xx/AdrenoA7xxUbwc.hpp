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

// UBWC (bandwidth compression) parameters (docs/Hardware/Qualcomm/AdrenoA7xx.md section 9.4; the A702 follows the A6xx rules of
// AdrenoA6xx.md section 7.5): the values derived from the SoC's encoder version and highest bank bit, the six register values of init step 17,
// and what user space is told (section 17: HIGHEST_BANK_BIT, UBWC_SWIZZLE, MACROTILE_MODE).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a7xx {

struct UbwcValues {
  // Derived (section 9.4).
  uint8_t highest_bank_bit = 0;
  uint8_t hbb = 0, hbb_lo = 0, hbb_hi = 0;
  uint8_t ubwc_mode = 0, min_acc_len_64b = 0, amsbc = 0, rgb565_pred = 0, l2dis = 0, uavflagprd_inv = 0;
  uint8_t macrotile = 0;
  uint8_t swizzle = 0;   // enabled swizzle levels: level 1 = bit 0, level 2 = bit 1, level 3 = bit 2 (user space)
  // Register values of init step 17.
  uint32_t rb_nc_mode_cntl = 0;
  uint32_t tpl1_nc_mode_cntl = 0;
  uint32_t sp_nc_mode_cntl = 0;
  uint32_t gras_nc_mode_cntl = 0;   // written per pipe; not on the A702 (an A6xx design writes no GRAS value)
  uint32_t uche_mode_cntl = 0;
  uint32_t rbbm_nc_mode_cntl = 0;
  bool write_gras = false;
};

// The values for `chip` on the SoC `soc` (normally chip.ubwc). False when the highest bank bit is below 13 (hbb would be negative) or above 20
// (hbb_hi would not fit its one-bit fields).
[[nodiscard]] bool ubwc_values(const ChipConfig& chip, const UbwcSoc& soc, UbwcValues* out);

// Init step 17: RB_NC_MODE_CNTL, TPL1_NC_MODE_CNTL, SP_NC_MODE_CNTL, GRAS_NC_MODE_CNTL (both pipes), UCHE_MODE_CNTL, RBBM_NC_MODE_CNTL, in the
// table's order.
void program_ubwc(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, const UbwcValues& values);

}  // namespace hardware::adreno_a7xx
