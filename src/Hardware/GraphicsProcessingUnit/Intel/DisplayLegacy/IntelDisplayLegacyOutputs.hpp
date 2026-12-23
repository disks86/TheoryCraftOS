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

// The outputs a board has (docs/Hardware/Intel/DisplayLegacy.md sections 1.3, 1.5 and 8): what the platform can have (Capabilities,
// with the fused-off parts removed), the port-presence straps of section 1.5 (`DP_DETECTED`, `SDVO_DETECTED` and the HDMI detected bit
// 2 of each port register, `LVDS_DETECTED` bit 1, `SFUSE_STRAP` DDI B to D, `DDI_INIT_DISPLAY_DETECTED`, the CRT fuse), and the VBT's
// child devices (type, DDC pin, AUX channel, HDMI level shift, lane reversal; section 8). The result is the list the engine builds its
// encoders from (P1 of the status file: the first part of the engine's step 9).
//
// Rules (decisions recorded in the status file):
//   - VGA: the platform has it, the VBT does not deny it (int_crt_support) and the CRT fuse is clear; on Haswell/Broadwell it needs DDI
//     E (the FDI link), which DDI_A_4_LANES removes. DDC on the VBT's CRT pin.
//   - LVDS: the platform has it (mobile GMCH, Ironlake to Ivy Bridge), the VBT does not deny it (int_lvds_support), on PCH parts
//     `LVDS_DETECTED`, and when the VBT lists children one of them is an LFP that is neither DP nor MIPI. DDC on the panel pin.
//   - eDP: CPU port A with `DP_DETECTED` (Ironlake to Ivy Bridge), DDI A with `DDI_INIT_DISPLAY_DETECTED` (Haswell/Broadwell), or a
//     Valleyview/Cherryview DP port whose VBT child is eDP.
//   - Ports B to D: GMCH Gen3/i965 SDVO by `SDVO_DETECTED`; G4x HDMI by `SDVO_DETECTED` (an SDVO chip found in the VBT's SDVO mapping
//     makes it SDVO instead) and DP by `DP_DETECTED`; PCH HDMI and DP by their detected bits (PCH SDVO B when the VBT maps an SDVO chip
//     there); Valleyview/Cherryview HDMI and DP by their detected bits; DDI by the straps, as DP, HDMI or both by the VBT child's type
//     (both without a child: a dual-mode port). A port may appear twice (HDMI and DP on one connector); hotplug and the sink decide.
//   - TV: the platform has it and vbt_tv_present(). DVO (i830 to i865): every DVO port the platform has (the chips are probed).
//     DSI (Valleyview/Cherryview): every MIPI child on port A or C.
//   - DDC pin, AUX channel, HDMI level shift and lane reversal come from the VBT child of the port; without one the port's own (pins:
//     B 5, C 4, D 6; AUX: the port).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_legacy {

enum class OutputKind : uint8_t { Vga, Lvds, Edp, DisplayPort, Hdmi, Sdvo, Dvo, Tv, Dsi };
[[nodiscard]] const char* output_kind_name(OutputKind kind);

struct OutputInfo {
  OutputKind kind = OutputKind::Vga;
  uint8_t port = 0;               // 0 A ... 4 E for DP, eDP, HDMI, SDVO (1 B, 2 C), DVO (0 A ... 2 C), DSI (0 A, 2 C); 0 otherwise
  uint8_t ddc_pin = 0;            // GMBUS pin (GmbusPin), 0 none (DP and eDP use AUX)
  uint8_t aux_port = 0;           // DP/eDP: the AUX channel's port
  uint8_t child = kVbtNoValue;    // the VBT child device it came from, kVbtNoValue none
  uint8_t hdmi_level_shift = kVbtNoValue;
  bool lane_reversal = false;
  uint32_t output_bit = 0;        // the Output bit the readout of section 7.8 reports for it
};

inline constexpr uint32_t kMaxOutputs = 16;
struct OutputList {
  uint8_t count = 0;
  OutputInfo outputs[kMaxOutputs];
  [[nodiscard]] ArrayView<const OutputInfo> view() const { return ArrayView<const OutputInfo>(outputs, count); }
  [[nodiscard]] bool has(OutputKind kind, uint8_t port = 0xFF) const;
};

// The port-presence straps of section 1.5 as the port registers hold them.
struct PortStraps {
  bool lvds = false;          // PCH_LVDS LVDS_DETECTED
  bool sdvo[2] = {};          // GEN3_SDVOB/C (G4x: HDMI B/C) SDVO_DETECTED
  bool hdmi[3] = {};          // B, C, D: PCH_HDMIx / VLV_HDMIx / CHV_HDMID detected
  bool dp[4] = {};            // A (CPU eDP), B, C, D: DP_DETECTED
};
// Reads the straps of the platform's port registers (nothing on Gen2 and Haswell/Broadwell, whose presence is in Fuses).
[[nodiscard]] PortStraps read_port_straps(const DisplayIo& io);

// The outputs of the board. `capabilities` is fused_capabilities() of the chip.
[[nodiscard]] OutputList enumerate_outputs(const Chip& chip, const Capabilities& capabilities, const Fuses& fuses, const PortStraps& straps,
                                           const VbtInfo& vbt);

}  // namespace hardware::intel_display_legacy
