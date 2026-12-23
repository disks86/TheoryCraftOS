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


// The connectors of a display device and what their monitors say (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.4, 8.6.6, 12.5.6,
// 12.16.1; the EDID and CTA-861 layouts the DisplayPort and HDMI standards define):
//
//   skl_build_connectors   one connector per VBT child device (8.6.4, or the defaults of 8.6.6) that names a DDI: eDP and DP children
//                          (dual-mode DP++ ports keep their TMDS side as a fallback), HDMI and DVI children. MIPI DSI children are not
//                          connectors of this device (12.15: the DSI layers drive them). Each gets its AUX channel (the child's, else
//                          the port's own), its GMBUS pin, its hot-plug pin, its Type-C index and a name ("eDP-1", "DP-2", "HDMI-1").
//   skl_edid_timings       the detailed timing descriptors of an EDID: the base block's four descriptors (the first one is the
//                          preferred timing on EDID 1.3 and later) and those of each CTA-861 extension, progressive ones only
//   skl_edid_hdmi          the HDMI Forum vendor block of a CTA extension: SCDC present and the maximum TMDS character rate
//
// Everything here reads untrusted bytes through bounds-checked views and is a pure function.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTranscoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

inline constexpr uint32_t kSklMaxConnectors = 16;

enum class SklOutputKind : uint8_t { Edp, Dp, Hdmi, Dvi };
const char* skl_output_kind_name(SklOutputKind kind);

struct SklConnector {
  uint8_t child = 0;                 // the VBT child (index into IntelDisplaySklVbt::children())
  uint8_t port = kPortA;
  SklOutputKind kind = SklOutputKind::Dp;
  bool dual_mode = false;            // a DP child that also lists TMDS (DP++): an HDMI/DVI sink is driven over the same DDI
  ConnectorType type = ConnectorType::Unknown;
  char name[16] = {};
  uint8_t aux_channel = kNoPort;     // DP/eDP (and DP++): the AUX channel
  uint8_t gmbus_pin = 0;             // HDMI/DVI (and DP++): the DDC pin, 0 = none
  uint8_t hpd_pin = kHpdNone;
  uint8_t tc = 0xFF;                 // the Type-C index (TC1 = 0), 0xFF for a port that is not Type-C
  bool lane_reversal = false;
  uint8_t dp_max_lanes = 4;
  uint32_t dp_max_rate_khz = 0;      // 0: no cap from the VBT
  uint32_t hdmi_max_tmds_khz = 0;    // 0: no cap from the VBT
  bool lspcon = false;
  bool is_dp() const { return kind == SklOutputKind::Dp || kind == SklOutputKind::Edp; }
};

// The connectors of `children` (at most out.size(); the rest are left out). Children without a DDI, MIPI children and a second child
// on a port already taken are skipped.
// 12.16.1 pin pairs: the GMBUS pin wired to `port` on this platform and PCH, for the defaults of 8.6.6, which name none (0: no pin).
[[nodiscard]] uint8_t skl_default_gmbus_pin(const DisplayInfo& info, PchType pch, uint8_t port);

[[nodiscard]] uint32_t skl_build_connectors(const DisplayInfo& info, PchType pch, ArrayView<const VbtChild> children, ArrayView<SklConnector> out);

// The refresh rate of a timing in thousandths of a hertz (0 for a timing without totals or clock).
[[nodiscard]] uint32_t skl_refresh_millihz(const ModeTiming& mode);
// A DTD (8.6.7 decode) as the transcoder takes it: blank equal to the active size, totals, sync, clock.
[[nodiscard]] ModeTiming skl_mode_from_dtd(const VbtPanelTiming& timing);

// A detailed timing with its sync polarities (digital separate sync, DTD byte 17 bits 2 and 1; analog and composite sync: negative).
struct SklEdidTiming {
  ModeTiming mode;
  bool hsync_high = false, vsync_high = false;
};
// The detailed timings of an EDID into `out`; *preferred gets the index of the preferred one (0xFFFFFFFF: none). Interlaced and
// stereo descriptors and descriptors that do not decode to a usable mode are skipped. Returns the count.
[[nodiscard]] uint32_t skl_edid_timings(ConstByteView edid, ArrayView<SklEdidTiming> out, uint32_t* preferred);

struct SklHdmiSink {
  bool hdmi = false;                 // an HDMI vendor block (IEEE OUI 00-0C-03) is present
  bool scdc = false;                 // HF-VSDB (OUI C4-5D-D8) SCDC_Present
  uint32_t max_tmds_khz = 0;         // HF-VSDB Max_TMDS_Character_Rate x 5 MHz (0: not given: 340 MHz is the HDMI 1.4 limit)
};
[[nodiscard]] SklHdmiSink skl_edid_hdmi(ConstByteView edid);

}  // namespace hardware::intel_display_skl
