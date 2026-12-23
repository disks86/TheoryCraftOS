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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiOutput.hpp"
#include "Hardware/Monitor/Edid.hpp"

namespace hardware::qcom_display {

namespace {

HdmiTiming hdmi_timing_of(const DisplayMode& m) {
  HdmiTiming t;
  t.hdisplay = m.hdisplay, t.hsync_start = m.hsync_start, t.hsync_end = m.hsync_end, t.htotal = m.htotal;
  t.vdisplay = m.vdisplay, t.vsync_start = m.vsync_start, t.vsync_end = m.vsync_end, t.vtotal = m.vtotal;
  t.hsync_low = m.hsync_negative, t.vsync_low = m.vsync_negative;
  t.interlaced = false;   // the INTF drives progressive frames only (QcomDisplayModes)
  return t;
}

}  // namespace

const char* hdmi_output_error_name(DpOutputError error) {
  switch (error) {
    case DpOutputError::None: return "none";
    case DpOutputError::Clock: return "HDMI supply or clock failed";
    case DpOutputError::DeviceGone: return "HDMI controller does not answer";
    case DpOutputError::Phy: return "HDMI PHY or PLL failed";
    case DpOutputError::NotConnected: return "nothing connected";
    case DpOutputError::NoMode: return "mode outside the HDMI range";
    case DpOutputError::SinkPower: return "sink did not wake";
    case DpOutputError::Link: return "HDMI timing refused";
    case DpOutputError::Stream: return "AVI infoframe refused";
    case DpOutputError::NotStarted: return "not started";
  }
  return "unknown";
}

DpOutputError HdmiOutput::start() {
  if (started_) return DpOutputError::None;
  // 7.8 steps 1 and 2 (HdmiHpd releases what it took on failure), step 3.
  hdmi_error_ = hpd_.enable();
  if (hdmi_error_ != HdmiError::None) [[unlikely]] return DpOutputError::Clock;
  ddc_.init();
  started_ = true;
  return DpOutputError::None;
}

void HdmiOutput::stop() {
  if (!started_) return;
  if (streaming_) end_disable();
  hpd_.disable();
  forget_sink();
  started_ = false;
}

void HdmiOutput::forget_sink() {
  connected_ = false;
  hdmi_sink_ = false;
  edid_bytes_ = 0;
}

bool HdmiOutput::detect() {
  if (!started_) [[unlikely]] return false;
  const bool was = connected_;
  if (!hpd_.connected()) {
    forget_sink();
    return was;
  }
  const uint32_t old_bytes = edid_bytes_;
  uint8_t old_edid[kEdidCapacity];
  (void)ByteView(old_edid, kEdidCapacity).copy_from(ConstByteView(edid_, kEdidCapacity));
  uint32_t blocks = 0;
  const DdcResult read = ddc_.read_edid(ArrayView<uint8_t>(edid_, kEdidCapacity), &blocks);
  // A failure after block 0 keeps what was read (the base block's timings still apply); a monitor without a readable EDID gets the
  // fail-safe mode only and is driven as DVI (no infoframes it might not understand).
  hdmi_error_ = read.error;
  edid_bytes_ = blocks * kEdidBlockBytes;
  hdmi_sink_ = false;
  if (edid_bytes_ != 0) {
    EdidInfo info;
    if (parse_edid(ConstByteView(edid_, edid_bytes_), &info)) hdmi_sink_ = info.hdmi;
  }
  connected_ = true;
  return !was || old_bytes != edid_bytes_ || !ConstByteView(old_edid, old_bytes).equals(ConstByteView(edid_, edid_bytes_));
}

bool HdmiOutput::mode_fits(const OutputMode& mode) const {
  if (mode.pixel_khz < kMinTmdsKhz || mode.pixel_khz > max_tmds_khz_) return false;
  if (!phy_.rate_supported(uint64_t{mode.pixel_khz} * 1000)) return false;
  HdmiTimingRegisters registers;
  return hdmi_timing_registers(hdmi_timing_of(mode.timing), &registers);
}

DpOutputError HdmiOutput::enable(const OutputMode& mode) {
  if (!started_) [[unlikely]] return DpOutputError::NotStarted;
  if (!connected_) [[unlikely]] return DpOutputError::NotConnected;
  if (!mode_fits(mode)) [[unlikely]] return DpOutputError::NoMode;
  if (streaming_) end_disable();
  // 7.8 step 4: the TMDS clock, the PHY and its PLL, the timing and infoframe (12.5), then the controller on.
  hdmi_error_ = tx_.power_on(mode.pixel_khz);
  if (hdmi_error_ != HdmiError::None) [[unlikely]] return DpOutputError::Clock;
  phy_error_ = phy_.power_on(uint64_t{mode.pixel_khz} * 1000);
  if (phy_error_ != HdmiPhyError::None) [[unlikely]] {
    tx_.power_off();
    return DpOutputError::Phy;
  }
  hdmi_error_ = tx_.set_timing(hdmi_timing_of(mode.timing));
  DpOutputError error = hdmi_error_ == HdmiError::None ? DpOutputError::None : DpOutputError::Link;
  if (error == DpOutputError::None) {
    if (hdmi_sink_) {
      HdmiMode avi;
      avi.clock_khz = mode.pixel_khz;
      avi.hdisplay = mode.timing.hdisplay, avi.vdisplay = mode.timing.vdisplay;
      avi.htotal = mode.timing.htotal, avi.vtotal = mode.timing.vtotal;
      hdmi_error_ = tx_.write_avi_for_mode(avi);
      if (hdmi_error_ != HdmiError::None) [[unlikely]] error = DpOutputError::Stream;
    } else {
      tx_.clear_avi_infoframe();   // a DVI sink takes no data islands
    }
  }
  if (error != DpOutputError::None) [[unlikely]] {
    tx_.power_off();
    phy_.power_off();
    return error;
  }
  tx_.set_mode(true, hdmi_sink_);
  streaming_ = true;
  return DpOutputError::None;
}

void HdmiOutput::end_disable() {
  if (!streaming_) return;
  // 12.5 "Power off": HDMI_CTRL back to the HDMI bit, 20 ms, `extp` off (HdmiTx::power_off), then the PHY.
  tx_.power_off();
  phy_.power_off();
  streaming_ = false;
}

bool HdmiOutput::handle_interrupt() {
  // Both sources share the HDMI child line: each acknowledges only its own pending, enabled interrupt.
  const bool hpd = hpd_.handle_interrupt();
  const bool ddc = ddc_.handle_interrupt();
  return hpd || ddc;
}

DpServiceResult HdmiOutput::service() {
  DpServiceResult result;
  if (!started_) return result;
  if (!delivered_) (void)hpd_.handle_interrupt();   // polled: the same acknowledge and re-arm the interrupt routine would do
  const uint32_t events = hpd_.take_events();
  if (events == 0) return result;
  const bool changed = detect();
  // A disconnect and connect between two looks is a replug: the monitor may be another one, and the sink lost its TMDS state.
  result.connector_changed = changed || (events & HdmiHpd::kEventDisconnect) != 0;
  return result;
}

}  // namespace hardware::qcom_display
