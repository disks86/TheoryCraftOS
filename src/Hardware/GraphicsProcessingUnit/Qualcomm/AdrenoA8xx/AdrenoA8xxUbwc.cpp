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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {
namespace {

constexpr uint32_t version(uint8_t major, uint8_t minor) { return (uint32_t{major} << 8) | minor; }

}  // namespace

uint32_t ubwc_version_tag(uint8_t major, uint8_t minor) {
  const uint32_t v = version(major, minor);
  if (v < version(3, 0)) return 0;
  if (v < version(4, 0)) return 1;
  if (v < version(4, 3)) return 2;
  if (v < version(5, 0)) return 3;
  if (v < version(6, 0)) return 4;
  if (v < version(7, 0)) return 5;
  return 6;
}

UbwcStatus ubwc_registers(const UbwcPlatform& p, UbwcRegisters* out) {
  *out = UbwcRegisters{};
  if (p.highest_bank_bit < kMinHighestBankBit || p.highest_bank_bit > kMaxHighestBankBit) [[unlikely]] return UbwcStatus::BadBankBit;
  const uint32_t v = version(p.major, p.minor);
  const uint32_t hbb = p.highest_bank_bit - 13;
  const uint32_t hbb_hi = hbb >> 2, hbb_lo = hbb & 3;
  const uint32_t l2dis = p.level2_swizzle ? 0u : 1u;
  const uint32_t l3dis = p.level3_swizzle ? 0u : 1u;
  const uint32_t amsbc = v >= version(3, 0);
  const uint32_t ubwc_mode = v == version(1, 0);
  const uint32_t min_acc = p.min_access_64b ? 1u : 0u;
  const uint32_t tag = ubwc_version_tag(p.major, p.minor);
  const uint32_t yuvnotcomptofc = uint32_t{v == version(6, 0)} | uint32_t{v == version(7, 0)};
  const uint32_t rgba8888_lossless = uint32_t{v >= version(4, 0)} & uint32_t{v < version(5, 0)};
  const uint32_t fp16compoptdis = v < version(4, 3);
  const uint32_t rgb565_predicator = v >= version(4, 0);

  out->gras_nc_mode_cntl = (hbb << 5) | (l3dis << 4) | (l2dis << 3);
  out->rb_ccu_nc_mode_cntl = (yuvnotcomptofc << 6) | (l3dis << 5) | (l2dis << 4) | (hbb_hi << 3) | (hbb_lo << 1);
  out->rb_cmp_nc_mode_cntl = (tag << 15) | (yuvnotcomptofc << 6) | (rgba8888_lossless << 4) | (fp16compoptdis << 3) | (rgb565_predicator << 2) |
                             (amsbc << 1) | min_acc;
  out->sp_nc_mode_cntl = (l3dis << 13) | (l2dis << 12) | (hbb_hi << 10) | (2u << 4) | (min_acc << 3) | (hbb_lo << 1) | ubwc_mode;
  out->tpl1_nc_mode_cntl = (l3dis << 7) | (l2dis << 6) | (hbb_hi << 4) | (min_acc << 3) | (hbb_lo << 1) | ubwc_mode;
  out->version_out_of_range = v < version(3, 0) || v > version(7, 0);
  return UbwcStatus::Ok;
}

void program_ubwc(AdrenoA8xxAperture::Scope& scope, const UbwcRegisters& values) {
  using namespace reg::gpu;
  scope.select(Pipe::Bv);
  scope.write(kGrasNcModeCntl, values.gras_nc_mode_cntl);
  scope.select(Pipe::Br);
  scope.write(kGrasNcModeCntl, values.gras_nc_mode_cntl);
  scope.write(kRbCcuNcModeCntl, values.rb_ccu_nc_mode_cntl);
  scope.write(kRbCmpNcModeCntl, values.rb_cmp_nc_mode_cntl);
  scope.clear();
  scope.write(kSpNcModeCntl, values.sp_nc_mode_cntl);
  scope.write(kTpl1NcModeCntl, values.tpl1_nc_mode_cntl);
}

}  // namespace hardware::adreno_a8xx
