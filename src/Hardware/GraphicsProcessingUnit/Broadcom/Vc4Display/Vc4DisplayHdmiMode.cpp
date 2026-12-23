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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiMode.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"

namespace hardware::vc4_display {

namespace {

constexpr uint64_t kBvbHigh = 300'000'000, kBvbMid = 150'000'000, kBvbLow = 75'000'000;
constexpr uint64_t kBvbHighAbove = 297'000'000, kBvbMidAbove = 148'500'000;
constexpr uint32_t kWifiLowKhz = 2'400'000, kWifiHighKhz = 2'422'000;   // 10 x the pixel clock, in kHz
constexpr uint64_t kTmdsStepHz = 5'000'000;                              // both EDID rate fields count in 5 MHz steps

bool odd(uint32_t v) { return (v & 1) != 0; }

}  // namespace

uint64_t hdmi_tmds_rate(const DisplayMode& mode, const HdmiOutput& output) {
  uint64_t rate = uint64_t{mode.clock_khz} * 1000;
  if (output.format != HdmiFormat::Yuv422) rate = rate * output.bpc / 8;
  if (mode.double_clock) rate *= 2;
  return rate;
}

uint64_t hdmi_hsm_rate(uint64_t tmds_hz) {
  const uint64_t needed = (tmds_hz / 100) * 101;
  return needed > kHsmMinimumHz ? needed : kHsmMinimumHz;
}

uint64_t hdmi_bvb_rate(uint64_t tmds_hz) {
  if (tmds_hz > kBvbHighAbove) return kBvbHigh;
  if (tmds_hz > kBvbMidAbove) return kBvbMid;
  return kBvbLow;
}

uint32_t mode_refresh_hz(const DisplayMode& mode) {
  const uint64_t pixels = uint64_t{mode.htotal} * mode.vtotal;
  if (pixels == 0) [[unlikely]] return 0;
  uint64_t numerator = uint64_t{mode.clock_khz} * 1000;
  if (mode.interlaced) numerator *= 2;
  return static_cast<uint32_t>((numerator + pixels / 2) / pixels);
}

const char* hdmi_mode_status_name(HdmiModeStatus status) {
  switch (status) {
    case HdmiModeStatus::Ok: return "ok";
    case HdmiModeStatus::BadMode: return "mode values out of order";
    case HdmiModeStatus::BadFormat: return "output format or depth not supported";
    case HdmiModeStatus::ClockTooHigh: return "TMDS rate too high";
    case HdmiModeStatus::NeedsCoreClock: return "firmware core clock too low for the mode";
    case HdmiModeStatus::NeedsScrambling: return "sink cannot be told to scramble";
    case HdmiModeStatus::OddTiming: return "odd horizontal timing";
  }
  return "?";
}

HdmiModeStatus hdmi_check_mode(reg::HdmiVariant variant, const HdmiLimits& limits, const HdmiOutput& output, DisplayMode& mode) {
  if (!mode_is_ordered(mode) || mode.clock_khz == 0) [[unlikely]] return HdmiModeStatus::BadMode;
  const bool bcm2835 = variant == reg::HdmiVariant::Bcm2835;
  const bool bcm2711 = variant == reg::HdmiVariant::Bcm2711Hdmi0 || variant == reg::HdmiVariant::Bcm2711Hdmi1;
  // Output formats and depths.
  if (bcm2835) {
    if (output.format != HdmiFormat::Rgb || output.bpc != 8) [[unlikely]] return HdmiModeStatus::BadFormat;
  } else if (output.bpc != 8 && output.bpc != 10 && output.bpc != 12) [[unlikely]] {
    return HdmiModeStatus::BadFormat;
  }

  DisplayMode adjusted = mode;
  // Wi-Fi coexistence: a TMDS bit rate (10 x the pixel clock) of 2.400 to 2.422 GHz moves to 238.56 MHz.
  if (limits.wifi_coexistence) {
    const uint64_t bit_rate_khz = uint64_t{adjusted.clock_khz} * 10;
    if (bit_rate_khz >= kWifiLowKhz && bit_rate_khz <= kWifiHighKhz) adjusted.clock_khz = kWifiAvoidClockKhz;
  }
  // BCM2711 cannot send odd horizontal timings.
  if (bcm2711) {
    if (adjusted.double_clock) {
      if (odd(adjusted.hsync_start - adjusted.hdisplay)) --adjusted.hsync_start;
      if (odd(adjusted.hsync_end - adjusted.hsync_start)) --adjusted.hsync_end;
    }
    if (odd(adjusted.hdisplay) || odd(adjusted.hsync_start) || odd(adjusted.hsync_end) || odd(adjusted.htotal)) [[unlikely]]
      return HdmiModeStatus::OddTiming;
    if (!mode_is_ordered(adjusted)) [[unlikely]] return HdmiModeStatus::OddTiming;
  }

  const uint64_t tmds = hdmi_tmds_rate(adjusted, output);
  if (tmds > limits.max_tmds_hz) [[unlikely]] return HdmiModeStatus::ClockTooHigh;
  const uint64_t sink_max = limits.sink_max_tmds_hz;
  if (sink_max != 0 && tmds > sink_max) [[unlikely]] return HdmiModeStatus::ClockTooHigh;
  if (tmds > kHdmi14MaxTmdsHz) {
    if (limits.firmware_max_core_hz < kCoreClockForScramblingHz) [[unlikely]] return HdmiModeStatus::NeedsCoreClock;
    if (!limits.sink_scrambling) [[unlikely]] return HdmiModeStatus::NeedsScrambling;
  }
  if (!bcm2835 && adjusted.hdisplay > 3840 && adjusted.vdisplay >= 2160 && mode_refresh_hz(adjusted) >= 50 &&
      limits.firmware_max_core_hz < kCoreClockFor4k50Hz) [[unlikely]]
    return HdmiModeStatus::NeedsCoreClock;
  mode = adjusted;
  return HdmiModeStatus::Ok;
}

HdmiCsc hdmi_csc_for(const HdmiOutput& output) {
  const uint32_t range = output.limited_range ? 1 : 0;
  if (output.format == HdmiFormat::Rgb) return {table::kHdmiCscRgbToRgb[range], {0, 1, 2}, kXbarRgb};
  const uint16_t(*rows)[4] = table::kHdmiCscRgbToYuvBt709[range];
  if (output.colorimetry == HdmiColorimetry::Bt601) rows = table::kHdmiCscRgbToYuvBt601[range];
  else if (output.colorimetry == HdmiColorimetry::Bt2020) rows = table::kHdmiCscRgbToYuvBt2020[range];
  if (output.format == HdmiFormat::Yuv444) return {rows, {1, 2, 0}, kXbarDefault};
  return {rows, {0, 1, 2}, kXbarDefault};
}

HdmiSinkCaps hdmi_sink_caps(ConstByteView edid) {
  constexpr uint32_t kBlock = 128;
  constexpr uint8_t kCtaTag = 0x02;
  constexpr uint32_t kOuiHdmi14 = 0x000c03, kOuiHdmiForum = 0xc45dd8;
  constexpr uint8_t kTagVendor = 3, kTagExtended = 7, kExtendedHfScdb = 0x79;
  HdmiSinkCaps caps;
  for (uint64_t start = kBlock; start <= edid.size() && edid.size() - start >= kBlock; start += kBlock) {
    const ConstByteView block = edid.subview(start, kBlock);
    uint8_t sum = 0;
    for (uint8_t b : block) sum = static_cast<uint8_t>(sum + b);
    if (block[0] != kCtaTag || sum != 0) continue;
    const uint32_t dtd_offset = block[2];
    // The data block collection runs from byte 4 to the first detailed timing (or to the checksum byte when the offset is 0 or out of range).
    const uint32_t end = (dtd_offset >= 4 && dtd_offset < kBlock - 1) ? dtd_offset : (dtd_offset == 0 ? 4 : kBlock - 1);
    uint32_t at = 4;
    while (at < end) {
      const uint8_t header = block[at];
      const uint32_t tag = header >> 5, length = header & 0x1f;
      if (length > end - at - 1) break;   // a block that runs past the collection ends it
      const ConstByteView payload = block.subview(at + 1, length);
      ConstByteView forum;
      if (tag == kTagVendor && length >= 3) {
        const uint32_t oui = uint32_t{payload[0]} | uint32_t{payload[1]} << 8 | uint32_t{payload[2]} << 16;
        if (oui == kOuiHdmi14) {
          caps.hdmi = true;
          // The CEC physical address follows the OUI (HDMI 1.4 section 8.6): the first vendor block that carries one wins.
          if (length >= 5 && caps.cec_physical_address == 0xffff) caps.cec_physical_address = static_cast<uint16_t>(payload[3] << 8 | payload[4]);
          // Max_TMDS_Clock is byte 7 of the block (payload byte 6) when present; it does not override the HDMI Forum rate.
          if (length >= 7 && payload[6] != 0 && caps.max_tmds_hz == 0) caps.max_tmds_hz = payload[6] * kTmdsStepHz;
        } else if (oui == kOuiHdmiForum) {
          forum = payload.subview(3);
        }
      } else if (tag == kTagExtended && length >= 1 && payload[0] == kExtendedHfScdb && length >= 3) {
        forum = payload.subview(3);   // extended tag, then two reserved bytes, then the same fields as the HF-VSDB after its OUI
      }
      // forum[0] version, forum[1] Max_TMDS_Character_Rate, forum[2] flags (bit 7 SCDC_Present, bit 3 LTE_340Mcsc_scramble).
      if (forum.size() >= 3) {
        if (forum[1] != 0) caps.max_tmds_hz = forum[1] * kTmdsStepHz;
        caps.scdc = caps.scdc || (forum[2] & 0x80) != 0;
        caps.scrambling_below_340 = caps.scrambling_below_340 || (forum[2] & 0x08) != 0;
      }
      at += 1 + length;
    }
  }
  return caps;
}

}  // namespace hardware::vc4_display
