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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

static_assert(csc_reg::kCsc10MatrixOffset == dpu_reg::cdm::kCdmCsc10MatrixCoeff0 && csc_reg::kCsc10Enable == dpu_reg::cdm::kCdmCsc10OpModeEn &&
              csc_reg::kCsc10SourceYuv == dpu_reg::cdm::kCdmCsc10OpModeSrcFmtYuv);

namespace {
// 5.8, DPU tables (BT.601 limited range).
constexpr CscMatrix kYuvToRgb8 = {
    {0x254, 0x000, 0x331, 0x254, 0x1f37, 0x1e60, 0x254, 0x409, 0x000},
    {0x10, 0xeb, 0x10, 0xf0, 0x10, 0xf0},
    {0x00, 0xff, 0x00, 0xff, 0x00, 0xff},
    {0xfff0, 0xff80, 0xff80},
    {0, 0, 0},
};
constexpr CscMatrix kYuvToRgb10 = {
    {0x254, 0x000, 0x331, 0x254, 0x1f37, 0x1e60, 0x254, 0x409, 0x000},
    {0x40, 0x3ac, 0x40, 0x3c0, 0x40, 0x3c0},
    {0x00, 0x3ff, 0x00, 0x3ff, 0x00, 0x3ff},
    {0xffc0, 0xfe00, 0xfe00},
    {0, 0, 0},
};
constexpr CscMatrix kRgbToYuv10 = {
    {0x083, 0x102, 0x032, 0x1fb5, 0x1f6c, 0x0e1, 0x0e1, 0x1f45, 0x1fdc},
    {0x00, 0x3ff, 0x00, 0x3ff, 0x00, 0x3ff},
    {0x40, 0x3ac, 0x40, 0x3c0, 0x40, 0x3c0},
    {0, 0, 0},
    {0x40, 0x200, 0x200},
};
}  // namespace

const CscMatrix& csc_yuv_to_rgb_8bit() { return kYuvToRgb8; }
const CscMatrix& csc_yuv_to_rgb_10bit() { return kYuvToRgb10; }
const CscMatrix& csc_rgb_to_yuv_10bit() { return kRgbToYuv10; }

void write_csc(driver::IRegisterSpace& space, uint32_t base, const CscMatrix& m, CscPrecision precision) {
  constexpr uint32_t mask = csc_reg::kCoefficientMask;
  for (uint32_t pair = 0; pair < 4; ++pair) {
    const uint32_t value = (m.coefficient[2 * pair] & mask) | (m.coefficient[2 * pair + 1] & mask) << 16;
    space.write32(base + csc_reg::kMatrix + 4 * pair, value);
  }
  space.write32(base + csc_reg::kMatrix + 16, m.coefficient[8] & mask);
  const uint32_t shift = precision == CscPrecision::Bits10 ? csc_reg::kClampShift10 : csc_reg::kClampShift8;
  for (uint32_t c = 0; c < 3; ++c)
    space.write32(base + csc_reg::kPreClamp + 4 * c, uint32_t{m.pre_clamp[2 * c]} << shift | m.pre_clamp[2 * c + 1]);
  for (uint32_t c = 0; c < 3; ++c)
    space.write32(base + csc_reg::kPostClamp + 4 * c, uint32_t{m.post_clamp[2 * c]} << shift | m.post_clamp[2 * c + 1]);
  for (uint32_t c = 0; c < 3; ++c) space.write32(base + csc_reg::kPreBias + 4 * c, m.pre_bias[c]);
  for (uint32_t c = 0; c < 3; ++c) space.write32(base + csc_reg::kPostBias + 4 * c, m.post_bias[c]);
}

}  // namespace hardware::qcom_display
