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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScaling.hpp"

namespace hardware::amd_radeon {

namespace {
constexpr uint32_t kDce4CrtcOffsets[6] = {0x0000, 0x0c00, 0x9800, 0xa400, 0xb000, 0xbc00};
constexpr uint32_t kDce4DataFormat = 0x6b00, kAvivoDataFormat = 0x6528, kAvivoCrtcDelta = 0x800;
}  // namespace

uint32_t scale_ratio(uint32_t source, uint32_t destination) {
  if (destination == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{source} << 12) / destination);
}

bool hdtv_timing(uint32_t hdisplay, uint32_t vdisplay) {
  return (vdisplay == 480 && hdisplay == 720) || vdisplay == 576 || vdisplay == 720 || vdisplay == 1080;
}

bool compute_scaling(const ScalingRequest& r, ScalingResult* out) {
  ScalingResult s;
  const bool underscan = r.underscan == UnderscanType::On ||
                         (r.underscan == UnderscanType::Auto && r.hdmi_sink && hdtv_timing(r.hdisplay, r.vdisplay));
  if (underscan) {
    s.hborder = r.user_hborder != 0 ? r.user_hborder : (r.hdisplay >> 5) + 16;
    s.vborder = r.user_vborder != 0 ? r.user_vborder : (r.vdisplay >> 5) + 16;
    // The borders come off each side: some picture must be left.
    if (uint64_t{s.hborder} * 2 >= r.hdisplay || uint64_t{s.vborder} * 2 >= r.vdisplay) [[unlikely]] return false;
    s.underscan_active = true;
    s.scaler = ScalerMode::Expansion;
  } else if (r.tv_output) {
    s.scaler = ScalerMode::MultiTap;
  } else if (r.native_mode) {
    s.scaler = ScalerMode::Disable;
  } else {
    switch (r.rmx) {
      case RmxType::Full:
      case RmxType::Aspect: s.scaler = ScalerMode::Expansion; break;
      case RmxType::Centre: s.scaler = ScalerMode::Centre; break;
      case RmxType::Off: s.scaler = ScalerMode::Disable; break;
    }
  }
  *out = s;
  return true;
}

bool write_interleave(AmdRadeonRegisterAccess& access, uint32_t crtc, bool interlaced) {
  const AmdRadeonChip& chip = access.chip();
  if (!chip.avivo() || !chip.has_display() || crtc >= chip.crtc_count() || crtc >= (chip.dce4() ? 6u : 2u)) [[unlikely]] {
    return false;
  }
  const uint32_t reg = chip.dce4() ? kDce4DataFormat + kDce4CrtcOffsets[crtc] : kAvivoDataFormat + crtc * kAvivoCrtcDelta;
  access.write(reg, interlaced ? 1u : 0u);
  return true;
}

}  // namespace hardware::amd_radeon
