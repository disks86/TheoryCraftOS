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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"

namespace hardware::adreno_a6xx {

Optional<UbwcConfig> ubwc_for_machine(ArrayView<const StringView> machine, uint8_t smem_hbb) {
  for (const StringView& compatible : machine) {
    for (const tables::UbwcSocRow& row : tables::kUbwcSocs) {
      if (!compatible.equals(row.soc)) continue;
      UbwcConfig config;
      config.version = row.version;
      config.highest_bank_bit = smem_hbb != 0 ? smem_hbb : row.highest_bank_bit;
      config.flags = row.flags;
      return config;
    }
  }
  return Optional<UbwcConfig>();
}

Optional<UbwcProgram> ubwc_program(const UbwcConfig& config, const ChipEntry& chip) {
  const uint32_t v = config.version;
  const bool known = v == kUbwcNone || v == kUbwc10 || v == kUbwc20 || v == kUbwc30 || v == kUbwc31 || v == kUbwc40;
  if (!known) [[unlikely]] return Optional<UbwcProgram>();
  if (config.highest_bank_bit < kMinHighestBankBit || config.highest_bank_bit > kMaxHighestBankBit) [[unlikely]] return Optional<UbwcProgram>();
  const uint32_t hbb = config.highest_bank_bit - kMinHighestBankBit;
  const uint32_t hbb_lo = hbb & 3, hbb_hi = hbb >> 2;
  const bool none = v == kUbwcNone;
  const uint32_t ubwc_mode = v == kUbwc10;
  const uint32_t min_acc_len_64b = v == kUbwc10;
  const uint32_t amsbc = !none && v >= kUbwc30;
  const uint32_t rgb565_predicator = !none && v >= kUbwc40;
  uint8_t swizzle = 0;
  if (v == kUbwc10) {
    swizzle = kSwizzleLevel1 | kSwizzleLevel2 | kSwizzleLevel3;
  } else if (!none) {
    swizzle = kSwizzleLevel3;
    if ((config.flags & tables::kUbwcFlagDisableSwizzleLevel2) == 0) swizzle |= kSwizzleLevel2;
  }
  const uint32_t level2_swizzling_dis = (swizzle & kSwizzleLevel2) == 0;
  const uint32_t uavflagprd_inv = is_a650_family(chip) ? 2 : 0;
  const uint32_t macrotile = !none && v >= kUbwc31;

  UbwcProgram p;
  p.rb_nc_mode_cntl = level2_swizzling_dis << 12 | rgb565_predicator << 11 | hbb_hi << 10 | amsbc << 4 | min_acc_len_64b << 3 | hbb_lo << 1 | ubwc_mode;
  p.tpl1_nc_mode_cntl = level2_swizzling_dis << 6 | hbb_hi << 4 | min_acc_len_64b << 3 | hbb_lo << 1 | ubwc_mode;
  p.sp_nc_mode_cntl = level2_swizzling_dis << 12 | hbb_hi << 10 | uavflagprd_inv << 4 | min_acc_len_64b << 3 | hbb_lo << 1 | ubwc_mode;
  p.uche_mode_cntl = min_acc_len_64b << 23 | hbb_lo << 21;
  p.rbbm_nc_mode_cntl = macrotile;
  p.highest_bank_bit = config.highest_bank_bit;
  p.swizzle = swizzle;
  p.macrotile_mode = static_cast<uint8_t>(macrotile);
  return p;
}

void write_ubwc(driver::IRegisterSpace& gpu, const UbwcProgram& program) {
  using namespace reg::gpu;
  gpu.write32(uint64_t{kRbNcModeCntl} * 4, program.rb_nc_mode_cntl);
  gpu.write32(uint64_t{kTpl1NcModeCntl} * 4, program.tpl1_nc_mode_cntl);
  gpu.write32(uint64_t{kSpNcModeCntl} * 4, program.sp_nc_mode_cntl);
  gpu.write32(uint64_t{kUcheModeCntl} * 4, program.uche_mode_cntl);
  gpu.write32(uint64_t{kRbbmNcModeCntl} * 4, program.rbbm_nc_mode_cntl);
}

}  // namespace hardware::adreno_a6xx
