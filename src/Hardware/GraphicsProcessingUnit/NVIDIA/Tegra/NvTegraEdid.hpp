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

// What the platform display needs from a monitor's EDID (VESA E-EDID 1.4, CTA-861; not in docs/Hardware/Nvidia/Tegra.md, which leaves the sink side to
// the DRM core): the detailed timing descriptors as NvTegraMode values (the timings the DC, the HDMI block and the SOR are programmed with), whether the
// sink is HDMI (the vendor data block with the IEEE OUI 00-0C-03), whether it has SCDC (the HDMI Forum data block, OUI C4-5D-D8, SCDC_Present), its colour
// depth (EDID 1.4 digital input) and, for a sink with audio, the ELD that the HDMI block and the SOR write for the HDA codec (High Definition Audio
// specification 7.3.3.34.1, the layout DRM's drm_edid_to_eld fills).
//
// The EDID is an untrusted device's bytes: every block is checked (header, checksum), every data block and descriptor length is bounded by its block,
// and a block that does not check is left out. A timing that is interlaced or whose blanking does not hold its sync is left out (the DC is programmed
// progressive: Tegra.md 7.2 step 8).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kEdidBlockBytes = 128;
inline constexpr uint32_t kSinkMaxModes = 24;
inline constexpr uint32_t kSinkEldBytes = 96;

struct NvTegraSinkMode {
  NvTegraMode mode;
  uint32_t refresh_millihz = 0;
  bool preferred = false;   // the base block's first detailed timing (EDID 1.3+: the preferred timing mode)
};

struct NvTegraSinkInfo {
  NvTegraSinkMode modes[kSinkMaxModes];
  uint32_t mode_count = 0;
  bool hdmi = false;              // an HDMI vendor-specific data block: infoframes and audio may be sent (else DVI)
  bool scdc = false;              // HF-VSDB SCDC_Present (needed from 340 MHz on)
  uint32_t max_tmds_khz = 0;      // HF-VSDB Max_TMDS_Character_Rate x 5 MHz (0: not said; 340 MHz then)
  bool audio = false;             // CTA basic audio, or short audio descriptors
  uint32_t bpc = 8;               // EDID 1.4 digital colour depth when 6 or 8, else 8
  uint8_t eld[kSinkEldBytes] = {};
  uint32_t eld_size = 0;          // 0: no audio, no ELD
};

// One 18-byte detailed timing descriptor. False for a display descriptor (pixel clock 0), an interlaced timing, or one whose fields do not make an
// ordered mode (active, blanking or sync of 0, sync offset plus width beyond the blanking).
[[nodiscard]] bool decode_detailed_timing(ConstByteView descriptor, NvTegraMode* out);
// The refresh rate of a mode in thousandths of a hertz (0 for an empty mode).
uint32_t mode_refresh_millihz(const NvTegraMode& mode);
// The whole EDID (block 0 and its extension blocks, as many as `edid` holds). False when block 0 does not check; the extension blocks that do not are
// skipped. `connector_dp` sets the ELD's connection type.
[[nodiscard]] bool parse_sink(ConstByteView edid, bool connector_dp, NvTegraSinkInfo* out);
// The 640x480 at 59.94 Hz mode (CTA-861 VIC 1, DMT 0x04) that every DisplayPort and HDMI sink must take.
NvTegraMode failsafe_mode();

}  // namespace hardware::nv_tegra
