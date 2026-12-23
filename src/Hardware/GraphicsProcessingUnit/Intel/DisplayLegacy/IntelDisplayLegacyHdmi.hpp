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

// HDMI and DVI on G4x, the PCH platforms, Valleyview and Cherryview (docs/Hardware/Intel/DisplayLegacy.md section 12.12), and the data
// island packets (infoframes) of every platform including the Haswell/Broadwell DDI transcoders: the port register of each layout, the
// TMDS clock limits, the prepared value, the enable sequences (G4x/Valleyview/Cherryview with the DPIO PHY of section 12.21, the Ibex
// Peak double write and its 12 bpc pixel-multiplier repeat, the Cougar Point 12 bpc switch through TRANS_CHICKEN1), the disable with
// the Ibex Peak transcoder-A workaround, and the infoframe units (G4x's one shared unit, the IBX/CPT/Valleyview/Cherryview per-pipe
// units with GCP, the Haswell/Broadwell per-transcoder data buffers).
//
// The packets themselves (CEA-861: type, version, length, checksum, payload) are built by the caller, for example with
// hardware::Hdmi::avi_infoframe (AMD/HdmiInfoframe.hpp). The DPIO steps before the PLL is enabled and after it is disabled
// (vlv_phy_pre_pll_enable, chv_phy_pre_pll_enable, chv_phy_post_pll_disable) belong to the mode set (IntelDisplayLegacyDpio.hpp).
//
// Ports by number: 1 B, 2 C, 3 D. One IntelDisplayLegacyHdmiPort per port, used by one thread at a time (the mode-set lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

enum class HdmiPortLayout : uint8_t {
  G4x,   // GEN4_HDMIB/C (shared with SDVO), pipe select bit 30, limited-range bit
  Ibx,   // PCH_HDMIB/C/D on Ibex Peak, pipe select bit 30, 12 bpc
  Cpt,   // the same registers on Cougar Point, pipe select 30:29, 12 bpc
  Vlv,   // VLV_HDMIB/C, pipe select bit 30, DPIO PHY
  Chv,   // VLV_HDMIB/C and CHV_HDMID, pipe select 25:24, DPIO PHY
};
[[nodiscard]] Optional<HdmiPortLayout> hdmi_port_layout(const Chip& chip, uint8_t port);
[[nodiscard]] Optional<reg::Reg> hdmi_port_register(const Chip& chip, uint8_t port);

// The source's TMDS clock limit: 165 MHz before Ironlake, 225 MHz Ironlake to Ivy Bridge, Valleyview and Cherryview, 300 MHz on
// Haswell/Broadwell; a VBT limit (non-zero) lowers it.
[[nodiscard]] uint32_t hdmi_max_tmds_khz(Platform platform, uint32_t vbt_limit_khz = 0);
enum class HdmiModeCheck : uint8_t { Ok, ClockTooHigh, WrongBpc };
// 8 bpc everywhere; 12 bpc (TMDS clock 1.5 times the pixel clock) only on the PCH and DDI ports.
[[nodiscard]] HdmiModeCheck hdmi_mode_valid(const Chip& chip, uint32_t pixel_clock_khz, uint32_t bpc, uint32_t vbt_limit_khz = 0);

struct HdmiPortSettings {
  uint8_t pipe = 0;
  bool hdmi_sink = true;           // HDMI_MODE_SELECT_HDMI (data islands); false for a DVI sink
  uint32_t bpc = 8;                // 8 or 12 (PCH only)
  bool limited_range = false;      // HDMI_COLOR_RANGE_16_235 (G4x, Valleyview, Cherryview; the PCH takes the range from TRANSCONF)
  bool hsync_high = false;
  bool vsync_high = false;
  bool audio = false;              // HDMI_AUDIO_ENABLE with the port enable
  uint32_t pixel_multiplier = 1;   // IBX: 12 bpc with a multiplier repeats the enable
  uint32_t port_clock_khz = 0;     // Cherryview: the TMDS clock, for the lane stagger
};
// The value of section 12.12 "Prepare" (without SDVO_ENABLE). Empty for a pipe the layout cannot select or a bpc it does not have.
[[nodiscard]] Optional<uint32_t> hdmi_port_value(HdmiPortLayout layout, const HdmiPortSettings& settings);

// --- Infoframes

enum class InfoframeType : uint8_t { Avi, Vendor, Gamut, Spd };
inline constexpr uint32_t kInfoframeBufferBytes = 32;      // VIDEO_DIP_DATA_SIZE (the Haswell gamut buffer: 36)
inline constexpr uint32_t kHswGamutBufferBytes = 36;

struct GcpSettings {
  bool send = false;               // the general control packet (not on G4x)
  bool color_indication = false;   // deep colour
  bool default_phase = false;
  bool av_mute = false;
};
// The packets to send (an empty view: not sent). Each is a whole CEA-861 packet: header bytes, then (for infoframes, type bit 7 set) the
// checksum, then the payload; at most 32 bytes (the Haswell gamut packet 36).
struct InfoframeSet {
  ConstByteView avi;
  ConstByteView vendor;
  ConstByteView gamut;
  ConstByteView spd;
  GcpSettings gcp;
};
// The unit that sends a port's packets: G4x's shared unit (`port` selects it), the per-pipe units of IBX/CPT/Valleyview/Cherryview, or
// a Haswell/Broadwell transcoder (A to C; `port` unused).
struct InfoframeTarget {
  uint8_t port = 1;
  uint8_t pipe = 0;
};
// Turns the unit on for the target with exactly the packets in `set`: master enable and port select, every type enable cleared, GCP
// programmed before its enable, then each packet by the write procedure of section 12.12 (select and offset reset or the type's own
// buffer, type enable off, the words, zero padding, type enable on with "every vsync"). WrongState when G4x's shared unit is on for
// another port; InvalidArgument for an oversized packet, an infoframe with a bad checksum, a GCP on G4x, or a target the platform lacks.
[[nodiscard]] DisplayStatus infoframes_set(const DisplayIo& io, const InfoframeTarget& target, const InfoframeSet& set);
// Turns the target's packets off (G4x: only when the shared unit serves this port).
[[nodiscard]] DisplayStatus infoframes_off(const DisplayIo& io, const InfoframeTarget& target);
// Whether the target's unit is on (and, on G4x, serving its port).
[[nodiscard]] bool infoframes_enabled(const DisplayIo& io, const InfoframeTarget& target);

// --- The port

class IntelDisplayLegacyHdmiPort {
 public:
  IntelDisplayLegacyHdmiPort(const DisplayIo& io, uint8_t port);
  IntelDisplayLegacyHdmiPort(const IntelDisplayLegacyHdmiPort&) = delete;
  IntelDisplayLegacyHdmiPort& operator=(const IntelDisplayLegacyHdmiPort&) = delete;

  [[nodiscard]] bool exists() const { return exists_; }
  [[nodiscard]] HdmiPortLayout layout() const { return layout_; }
  [[nodiscard]] uint32_t value() const { return value_; }
  // The strap: a display is attached to the port (SDVO_DETECTED).
  [[nodiscard]] bool detected() const;
  [[nodiscard]] bool enabled() const;

  // Prepare: writes the value of hdmi_port_value (posting read). InvalidArgument when it refuses the settings; WrongState with the
  // port already enabled. The caller sets the infoframes next (infoframes_set with this port and pipe).
  [[nodiscard]] DisplayStatus prepare(const HdmiPortSettings& settings);
  // Enable after the transcoder runs. Valleyview: the PHY before the port (used clock channel, the HDMI signal levels), Cherryview
  // likewise (lane stagger for port_clock_khz, de-emphasis 128 / margin 102); then the port with SDVO_ENABLE and the audio enable, and
  // on Valleyview/Cherryview the wait for the lanes. IBX writes twice (and repeats at 12 bpc with a pixel multiplier); CPT at 12 bpc
  // enables at 8 bpc with HDMIUNIT_GC_DISABLE, then switches to 12 bpc. WrongState before prepare().
  [[nodiscard]] DisplayStatus enable();
  // Disable: SDVO_ENABLE and the audio enable off (posting read); IBX with the port on pipe B: switched to pipe A and enabled (two
  // writes) and disabled again, a vblank on pipe A, with the underrun reporting of CPU pipe A and PCH transcoder A off meanwhile (when
  // `irq` is given; switched back on after if pipe A reported before); the infoframes off; Valleyview: the PHY lanes reset.
  [[nodiscard]] DisplayStatus disable(DisplayInterrupts* irq = nullptr);

 private:
  void write_value(uint32_t value);

  DisplayIo io_;
  uint8_t port_;
  bool exists_ = false;
  HdmiPortLayout layout_ = HdmiPortLayout::G4x;
  reg::Reg reg_{};
  uint32_t value_ = 0;
  HdmiPortSettings settings_;
  bool prepared_ = false;
};

}  // namespace hardware::intel_display_legacy
