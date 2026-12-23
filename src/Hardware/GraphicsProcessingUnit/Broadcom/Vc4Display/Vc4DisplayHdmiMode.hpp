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

// The arithmetic of the HDMI encoder that needs no hardware (docs/Hardware/Broadcom/Vc4Display.md section 12.7 "Clocks for a mode", the mode checks,
// "CSC", section 8 "Core clock"): the TMDS character rate, the HSM and BVB clock rates, the checks and adjustments a mode goes through, the choice of the
// CSC matrix and its row order, and the sink's HDMI Forum capabilities read from its EDID (SCDC, the largest TMDS rate).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_display {

enum class HdmiFormat : uint8_t { Rgb, Yuv444, Yuv422 };
// The colorimetry the connector's colorspace property asks for, as the CSC choice of 12.7 groups it: BT.601 for SMPTE 170M / xvYCC601 / sYCC601 /
// opYCC601 / BT.601 YCC, BT.2020 for the BT.2020 variants, BT.709 for everything else (Default included).
enum class HdmiColorimetry : uint8_t { Default, Bt601, Bt709, Bt2020 };

// What the display device chose for the output (from the sink's EDID and the user's settings).
struct HdmiOutput {
  HdmiFormat format = HdmiFormat::Rgb;
  uint8_t bpc = 8;                       // 8, 10 or 12 (BCM2835: 8 only); YUV 4:2:2 always goes out in the 12-bit container
  bool limited_range = false;            // RGB: limited (16..235) quantization; YUV: limited range (the usual case)
  HdmiColorimetry colorimetry = HdmiColorimetry::Default;
  bool hdmi_sink = true;                 // false: a DVI sink (no infoframes, no audio, MODE_HDMI cleared)
  bool rgb_quant_selectable = false;     // the sink's video capability QS bit: the AVI infoframe then says which RGB range is sent
  uint8_t hdmi_vic = 0;                  // the HDMI VIC of the vendor-specific infoframe (1..4 for the 4K modes of HDMI 1.4), 0 for none
};

// What limits the modes of one port.
struct HdmiLimits {
  uint64_t max_tmds_hz = 0;              // the port's maximum (ChipInfo::hdmi_max_tmds_hz)
  uint64_t firmware_max_core_hz = 0;     // GET_MAX_CLOCK_RATE(CORE); 0: unknown (only rates up to 340 MHz and no 4K at 50 Hz or more)
  bool wifi_coexistence = false;         // DT `wifi-2.4ghz-coexistence`
  uint64_t sink_max_tmds_hz = 0;         // from the EDID (HdmiSinkCaps); 0: not stated
  bool sink_scrambling = false;          // the sink has SCDC and the DDC bus is there to reach it
};

inline constexpr uint64_t kHdmi14MaxTmdsHz = 340'000'000;
inline constexpr uint64_t kHsmMinimumHz = 120'000'000;
inline constexpr uint64_t kCoreClockForScramblingHz = 550'000'000;
inline constexpr uint64_t kCoreClockFor4k50Hz = 600'000'000;
inline constexpr uint32_t kWifiAvoidClockKhz = 238'560;

// The TMDS character rate in Hz: clock * bpc / 8 for RGB and YUV 4:4:4, the clock for YUV 4:2:2, doubled for a double-clocked mode.
uint64_t hdmi_tmds_rate(const DisplayMode& mode, const HdmiOutput& output);
// The minimum HSM rate for a TMDS rate: max(120 MHz, (tmds / 100) * 101).
uint64_t hdmi_hsm_rate(uint64_t tmds_hz);
// The BVB minimum (BCM2711/2712): 300 MHz above 297 MHz, 150 MHz above 148.5 MHz, else 75 MHz.
uint64_t hdmi_bvb_rate(uint64_t tmds_hz);
// The mode's refresh rate rounded to a whole hertz (the field rate of an interlaced mode).
uint32_t mode_refresh_hz(const DisplayMode& mode);

enum class HdmiModeStatus : uint8_t {
  Ok,
  BadMode,             // values out of order or zero
  BadFormat,           // an output format or depth the variant cannot send (BCM2835: RGB 8 bpc only; others 8, 10, 12 bpc)
  ClockTooHigh,        // above the port's maximum or the sink's
  NeedsCoreClock,      // the firmware's core clock is below 550 MHz (TMDS above 340 MHz) or 600 MHz (4K at 50 Hz or more)
  NeedsScrambling,     // above 340 MHz but the sink cannot be told to descramble (no SCDC, or no DDC bus)
  OddTiming,           // BCM2711: an odd horizontal timing that cannot be made even
};
const char* hdmi_mode_status_name(HdmiModeStatus status);

// The mode filter and atomic check of 12.7: applies the Wi-Fi clock change and the BCM2711 odd-timing fixes to `mode` in place, then checks rate, format
// and the core clock. `mode` is left as it was when the answer is not Ok.
[[nodiscard]] HdmiModeStatus hdmi_check_mode(reg::HdmiVariant variant, const HdmiLimits& limits, const HdmiOutput& output, DisplayMode& mode);

// --- CSC (BCM2711/2712)
struct HdmiCsc {
  const uint16_t (*rows)[4];   // three rows of c0, c1, c2, offset
  uint8_t order[3];            // which matrix row goes into register row 1, 2, 3
  uint32_t xbar;               // HDMI_VEC_INTERFACE_XBAR
};
HdmiCsc hdmi_csc_for(const HdmiOutput& output);
inline constexpr uint32_t kXbarRgb = 0x354021, kXbarDefault = 0x543210;

// --- The sink's capabilities from its EDID (the CTA-861 extension blocks).
struct HdmiSinkCaps {
  bool hdmi = false;              // an HDMI 1.4 vendor block (OUI 00-0C-03)
  bool scdc = false;              // an HDMI Forum vendor block or sink capability block with SCDC_Present
  bool scrambling_below_340 = false;   // LTE_340Mcsc_scramble
  uint64_t max_tmds_hz = 0;       // the HDMI Forum Max_TMDS_Character_Rate, else the HDMI 1.4 Max_TMDS_Clock; 0 when neither says
  uint16_t cec_physical_address = 0xffff;   // A.B.C.D of the HDMI 1.4 vendor block (bytes 4 and 5); 0xffff (invalid) when absent
};
// Never reads outside `edid`; blocks whose checksum or tag is wrong are skipped.
HdmiSinkCaps hdmi_sink_caps(ConstByteView edid);

}  // namespace hardware::vc4_display
