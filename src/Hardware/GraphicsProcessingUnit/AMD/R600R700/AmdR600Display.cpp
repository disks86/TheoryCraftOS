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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Display.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

const char* dither_status_name(AmdR600DitherStatus status) {
  switch (status) {
    case AmdR600DitherStatus::Ok: return "ok";
    case AmdR600DitherStatus::NoFmtBlock: return "no FMT block (DCE2)";
    case AmdR600DitherStatus::LeftToAtom: return "panel depth left to ATOM";
    case AmdR600DitherStatus::BadCrtc: return "bad CRTC";
    case AmdR600DitherStatus::BadDepth: return "unsupported bits per colour";
  }
  return "unknown";
}

bool fmt_bit_depth_value(uint32_t bits_per_colour, bool dither, uint32_t* out) {
  using namespace r6;
  switch (bits_per_colour) {
    case 6:
      *out = dither ? kFmtBitDepthControl_FmtSpatialDitherEn.mask() : kFmtBitDepthControl_FmtTruncateEn.mask();
      return true;
    case 8:
      *out = dither ? kFmtBitDepthControl_FmtSpatialDitherEn.mask() | kFmtBitDepthControl_FmtSpatialDitherDepth.mask()
                    : kFmtBitDepthControl_FmtTruncateEn.mask() | kFmtBitDepthControl_FmtTruncateDepth.mask();
      return true;
    case 10:
    case 12:
    case 16:
      *out = 0;
      return true;
    default:
      return false;
  }
}

AmdR600DitherStatus program_output_depth(AmdR600Mmio& mmio, uint32_t crtc, uint32_t bits_per_colour, bool dither,
                                         AmdR600OutputKind kind) {
  if (mmio.chip().display() == AmdR600Display::Dce2) [[unlikely]] return AmdR600DitherStatus::NoFmtBlock;
  if (crtc > 1) [[unlikely]] return AmdR600DitherStatus::BadCrtc;
  uint32_t value = 0;
  if (!fmt_bit_depth_value(bits_per_colour, dither, &value)) [[unlikely]] return AmdR600DitherStatus::BadDepth;
  if (kind == AmdR600OutputKind::Panel) return AmdR600DitherStatus::LeftToAtom;
  mmio.write(r6::kFmtBitDepthControl + crtc * display_reg::kCrtc2Offset, value);
  return AmdR600DitherStatus::Ok;
}

}  // namespace hardware::amd_r600
