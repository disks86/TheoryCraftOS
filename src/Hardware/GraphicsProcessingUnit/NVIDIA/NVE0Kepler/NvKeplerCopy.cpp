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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCopy.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint32_t kCeBase = 0x104000;
constexpr uint32_t kCeStride = 0x1000;
constexpr uint32_t kCeIntrEnable = 0x904;
constexpr uint32_t kCeIntrStatus = 0x908;
constexpr uint32_t kCeLaunchError = 0xf14;

}  // namespace

const char* nvk_ce_launch_error_name(uint32_t code) {
  static constexpr const char* kNames[12] = {
      "NO_ERR",
      "2D_LAYER_EXCEEDS_DEPTH",
      "INVALID_ARGUMENT",
      "MEM2MEM_RECT_OUT_OF_BOUNDS",
      "SRC_LINE_EXCEEDS_PITCH",
      "SRC_LINE_EXCEEDS_NEG_PITCH",
      "DST_LINE_EXCEEDS_PITCH",
      "DST_LINE_EXCEEDS_NEG_PITCH",
      "BAD_SRC_PIXEL_COMP_REF",
      "INVALID_VALUE",
      "UNUSED_FIELD",
      "INVALID_OPERATION",
  };
  return code < 12 ? kNames[code] : nullptr;
}

NvKeplerStatus nvk_ce_intr(driver::IRegisterSpace& bar0, uint32_t instance, NvKeplerCeIntr* out) {
  if (out == nullptr || instance >= kNvKeplerCopyEngines) [[unlikely]] return NvKeplerStatus::BadArgument;
  const uint32_t base = kCeBase + instance * kCeStride;
  NvKeplerCeIntr r;
  const uint32_t raw = bar0.read32(base + kCeIntrStatus);
  if (raw == 0xffffffffu) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::DeviceLost;
  }
  r.status = raw & bar0.read32(base + kCeIntrEnable);
  r.blockpipe = (r.status & kNvKeplerCeBlockpipe) != 0;
  r.nonblockpipe = (r.status & kNvKeplerCeNonblockpipe) != 0;
  if (r.status & kNvKeplerCeLaunchError) {
    r.launch_error = true;
    r.launch_code = bar0.read32(base + kCeLaunchError) & 0xf;
    bar0.write32(base + kCeLaunchError, 0);
  }
  r.other = r.status & ~(kNvKeplerCeBlockpipe | kNvKeplerCeNonblockpipe | kNvKeplerCeLaunchError);
  if (r.status != 0) bar0.write32(base + kCeIntrStatus, r.status);
  *out = r;
  return NvKeplerStatus::Ok;
}

}  // namespace hardware::nv_kepler
