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

// Scaling and underscan of the ATOM display path (docs/Hardware/AMD/RadeonKmsCore.md 12.9): the 20.12 scale ratios, the EnableScaler
// mode, the underscan borders with the SetCRTC_OverScan arguments they produce, and the interleave bit of DATA_FORMAT for interlaced
// modes. The table calls themselves are the family unit's (12.5); this computes their arguments.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_radeon {

// 20.12 fixed point source / destination; 0 for a zero destination.
uint32_t scale_ratio(uint32_t source, uint32_t destination);

// The EnableScaler modes (AtomBios.Constants ATOM_SCALER_DISABLE 0, ATOM_SCALER_CENTER 1, ATOM_SCALER_EXPANSION 2,
// ATOM_SCALER_MULTI_EX 3).
enum class ScalerMode : uint8_t { Disable = 0, Centre = 1, Expansion = 2, MultiTap = 3 };
enum class RmxType : uint8_t { Off, Full, Aspect, Centre };
enum class UnderscanType : uint8_t { Off, On, Auto };

struct ScalingRequest {
  RmxType rmx = RmxType::Off;
  bool native_mode = false;            // the mode equals the panel's native mode
  bool tv_output = false;              // TV or component output
  UnderscanType underscan = UnderscanType::Off;
  bool hdmi_sink = false;              // automatic underscan applies to HDMI sinks
  uint32_t user_hborder = 0, user_vborder = 0;   // 0: computed
  uint32_t hdisplay = 0, vdisplay = 0;
};

struct ScalingResult {
  ScalerMode scaler = ScalerMode::Disable;
  uint32_t hborder = 0, vborder = 0;   // SetCRTC_OverScan: left = right = hborder, top = bottom = vborder
  bool underscan_active = false;
};

// Whether the timing is one automatic underscan applies to (720x480, and 576, 720 and 1080 lines).
bool hdtv_timing(uint32_t hdisplay, uint32_t vdisplay);
// 12.9. False when the borders would leave no picture (2 * border >= the display size).
[[nodiscard]] bool compute_scaling(const ScalingRequest& request, ScalingResult* out);

// 12.9: DATA_FORMAT bit 0 (interleave) of an AVIVO or DCE CRTC. False for a CRTC the chip does not have or a legacy chip.
[[nodiscard]] bool write_interleave(AmdRadeonRegisterAccess& access, uint32_t crtc, bool interlaced);

}  // namespace hardware::amd_radeon
