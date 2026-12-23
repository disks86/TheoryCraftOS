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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"

namespace hardware::adreno_a7xx {

bool ubwc_values(const ChipConfig& chip, const UbwcSoc& soc, UbwcValues* out) {
  if (!out) [[unlikely]] return false;
  if (soc.highest_bank_bit < 13 || soc.highest_bank_bit > 20) [[unlikely]] return false;
  UbwcValues v;
  v.highest_bank_bit = soc.highest_bank_bit;
  v.hbb = static_cast<uint8_t>(soc.highest_bank_bit - 13);
  v.hbb_lo = v.hbb & 3;
  v.hbb_hi = v.hbb >> 2;
  const bool none = soc.version == kUbwcNone;
  const bool v1 = soc.version == kUbwc10;
  v.ubwc_mode = v1;
  v.min_acc_len_64b = v1;
  v.amsbc = soc.version >= kUbwc30;
  v.rgb565_pred = soc.version >= kUbwc40;
  v.macrotile = soc.version >= kUbwc31;
  // Swizzle levels: UBWC 1.0 all three; later versions 2 and 3 unless the SoC disables level 2; no UBWC none.
  if (none) {
    v.swizzle = 0;
  } else if (v1) {
    v.swizzle = 7;
  } else {
    v.swizzle = soc.level2_disabled ? 4 : 6;
  }
  v.l2dis = (v.swizzle & 2) == 0;
  // A7xx: uavflagprd_inv = 2 (section 9.4); the A702 is an A6xx gen1 part, where it is 0 (AdrenoA6xx.md 7.5).
  v.uavflagprd_inv = has_bv_pipe(chip) ? 2 : 0;

  v.rb_nc_mode_cntl = uint32_t{v.l2dis} << 12 | uint32_t{v.rgb565_pred} << 11 | uint32_t{v.hbb_hi} << 10 | uint32_t{v.amsbc} << 4 |
                      uint32_t{v.min_acc_len_64b} << 3 | uint32_t{v.hbb_lo} << 1 | v.ubwc_mode;
  v.tpl1_nc_mode_cntl = uint32_t{v.l2dis} << 6 | uint32_t{v.hbb_hi} << 4 | uint32_t{v.min_acc_len_64b} << 3 | uint32_t{v.hbb_lo} << 1 | v.ubwc_mode;
  v.sp_nc_mode_cntl = uint32_t{v.l2dis} << 12 | uint32_t{v.hbb_hi} << 10 | uint32_t{v.uavflagprd_inv} << 4 | uint32_t{v.min_acc_len_64b} << 3 |
                      uint32_t{v.hbb_lo} << 1 | v.ubwc_mode;
  v.write_gras = has_bv_pipe(chip);
  v.gras_nc_mode_cntl = v.write_gras ? uint32_t{v.hbb_lo} << 5 : 0;
  v.uche_mode_cntl = uint32_t{v.min_acc_len_64b} << 23 | uint32_t{v.hbb_lo} << 21;
  v.rbbm_nc_mode_cntl = v.macrotile;
  *out = v;
  return true;
}

void program_ubwc(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, const UbwcValues& values) {
  using namespace reg::gpu;
  map.gpu_write(kRbNcModeCntl, values.rb_nc_mode_cntl);
  map.gpu_write(kTpl1NcModeCntl, values.tpl1_nc_mode_cntl);
  map.gpu_write(kSpNcModeCntl, values.sp_nc_mode_cntl);
  if (values.write_gras) write_both_pipes(map, chip, kGrasNcModeCntl, values.gras_nc_mode_cntl);
  map.gpu_write(kUcheModeCntl, values.uche_mode_cntl);
  map.gpu_write(kRbbmNcModeCntl, values.rbbm_nc_mode_cntl);
}

}  // namespace hardware::adreno_a7xx
