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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpOutput.hpp"

namespace hardware::qcom_display {

namespace {

constexpr StringView kCoreIface = "core_iface", kCoreAux = "core_aux";
// DPCD 0x200..0x205 (DisplayPort): SINK_COUNT [5:0] (bit 6 CP_READY), the service IRQ vector, the lane status nibbles (CR_DONE 1,
// CHANNEL_EQ_DONE 2, SYMBOL_LOCKED 4) and LANE_ALIGN_STATUS_UPDATED bit 0 INTERLANE_ALIGN_DONE.
constexpr uint8_t kSinkCountMask = 0x3f, kLaneOk = 0x7, kInterlaneAlignDone = 0x01;
// EDID byte 20 (video input definition, EDID 1.4): bit 7 digital, bits 6:4 the colour bit depth (001 = 6 bits).
constexpr uint32_t kEdidInputByte = 20;
constexpr uint8_t kEdidDigital = 0x80, kEdidDepthMask = 0x70, kEdidDepth6 = 0x10;

// A clock the platform cannot switch (Unsupported) runs as the firmware left it; anything else that is not Ok fails.
bool clock_usable(driver::ResourceStatus status) { return status == driver::ResourceStatus::Ok || status == driver::ResourceStatus::Unsupported; }

}  // namespace

const char* dp_output_error_name(DpOutputError error) {
  switch (error) {
    case DpOutputError::None: return "none";
    case DpOutputError::Clock: return "controller clock failed";
    case DpOutputError::DeviceGone: return "controller does not answer";
    case DpOutputError::Phy: return "PHY init failed";
    case DpOutputError::NotConnected: return "nothing connected";
    case DpOutputError::NoMode: return "mode does not fit the link";
    case DpOutputError::SinkPower: return "sink did not wake";
    case DpOutputError::Link: return "link training failed";
    case DpOutputError::Stream: return "stream did not start";
    case DpOutputError::NotStarted: return "not started";
  }
  return "unknown";
}

DpOutputError DpOutput::start() {
  if (started_) return DpOutputError::None;
  // 12.7.1 step 1.
  driver::ResourceStatus status = resources_.clock_enable(device_, kCoreIface);
  if (!clock_usable(status)) [[unlikely]] return DpOutputError::Clock;
  iface_on_ = status == driver::ResourceStatus::Ok;
  status = resources_.clock_enable(device_, kCoreAux);
  if (!clock_usable(status)) [[unlikely]] {
    stop();
    return DpOutputError::Clock;
  }
  aux_clock_on_ = status == driver::ResourceStatus::Ok;
  if (controller_.reset() == 0) [[unlikely]] {
    stop();
    return DpOutputError::DeviceGone;
  }
  // The PHY before the first AUX request: the AUX lines run through it (15.8 step 1).
  if (!phy_.init()) [[unlikely]] {
    stop();
    return DpOutputError::Phy;
  }
  phy_on_ = true;
  controller_.enable_hpd();                       // step 2 (nothing on eDP)
  controller_.enable_interrupts(false);           // step 3
  aux_.init();                                    // step 4, 13.4 step 1
  aux_.set_transfers_enabled(false);
  started_ = true;
  return DpOutputError::None;
}

void DpOutput::stop() {
  if (link_.streaming() || link_.trained()) {
    begin_disable();
    end_disable();
  }
  if (aux_.initialized()) aux_.deinit();
  if (started_) {
    controller_.disable_interrupts();
    controller_.disable_hpd();
  }
  if (phy_on_) phy_.exit();
  if (aux_clock_on_) (void)resources_.clock_disable(device_, kCoreAux);
  if (iface_on_) (void)resources_.clock_disable(device_, kCoreIface);
  phy_on_ = aux_clock_on_ = iface_on_ = started_ = false;
  forget_sink();
}

void DpOutput::forget_sink() {
  connected_ = false;
  caps_ = DpSinkCaps{};
  edid_bytes_ = 0;
  bpc_ = 8;
}

bool DpOutput::read_sink() {
  DpSinkCaps caps{};
  if (!read_dp_sink_caps(aux_, edp(), &caps)) [[unlikely]] return false;
  caps_ = caps;
  uint32_t bytes = 0;
  if (!aux_.read_edid(ByteView(edid_, kEdidCapacity), &bytes)) bytes = 0;   // a sink without an EDID gets the fail-safe mode
  edid_bytes_ = bytes;
  bpc_ = 8;
  if (bytes > kEdidInputByte) {
    const uint8_t input = edid_[kEdidInputByte];
    if ((input & kEdidDigital) && (input & kEdidDepthMask) == kEdidDepth6) bpc_ = 6;
  }
  return true;
}

bool DpOutput::detect() {
  if (!started_) [[unlikely]] return false;
  if (!delivered_) (void)controller_.handle_interrupt();
  const DpHpdState state = controller_.hpd_state();
  const bool present = state == DpHpdState::Connected || state == DpHpdState::Other;
  const bool was = connected_;
  const uint32_t old_bytes = edid_bytes_;
  uint8_t old_edid[kEdidCapacity];
  (void)ByteView(old_edid, kEdidCapacity).copy_from(ConstByteView(edid_, kEdidCapacity));
  if (!present) {
    aux_.set_transfers_enabled(false);
    forget_sink();
    return was;
  }
  aux_.set_transfers_enabled(true);
  // A sink that does not answer its DPCD is treated as absent (an adapter without a monitor behind it, a sink still waking up).
  connected_ = read_sink();
  if (!connected_) forget_sink();
  if (connected_ != was) return true;
  return old_bytes != edid_bytes_ || !ConstByteView(old_edid, old_bytes).equals(ConstByteView(edid_, edid_bytes_));
}

bool DpOutput::mode_fits(const OutputMode& mode) const {
  if (!connected_) return false;
  const DpRateList rates = dp_rate_list(caps_, settings_.source_max_rate_khz);
  DpLinkChoice choice{};
  return choose_dp_link(rates, dp_max_lanes(caps_, settings_.source_lanes), mode.pixel_khz, 3u * bpc_, false, &choice);
}

DpMode DpOutput::dp_mode(const OutputMode& mode) const {
  DpMode m;
  const DisplayMode& t = mode.timing;
  m.pixel_khz = mode.pixel_khz;
  m.hdisplay = t.hdisplay, m.hsync_start = t.hsync_start, m.hsync_end = t.hsync_end, m.htotal = t.htotal;
  m.vdisplay = t.vdisplay, m.vsync_start = t.vsync_start, m.vsync_end = t.vsync_end, m.vtotal = t.vtotal;
  m.hsync_low = t.hsync_negative;
  m.vsync_low = t.vsync_negative;
  m.bpc = bpc_;
  m.wide_bus = wide_bus_;
  return m;
}

bool DpOutput::wake_sink(bool on) {
  // SET_POWER exists from DPCD 1.1 (DisplayPort 1.1); older sinks are always on.
  if (caps_.revision < 0x11) return true;
  uint8_t value = 0;
  if (!aux_.dpcd_read(kSetPower, ByteView(&value, 1))) [[unlikely]] return false;
  value = static_cast<uint8_t>((value & ~kSetPowerMask) | (on ? kSetPowerD0 : kSetPowerD3));
  if (!aux_.dpcd_write(kSetPower, ConstByteView(&value, 1))) [[unlikely]] return false;
  if (on) time_.delay_us(kSinkWakeUs);
  return true;
}

DpOutputError DpOutput::enable(const OutputMode& mode) {
  if (!started_) [[unlikely]] return DpOutputError::NotStarted;
  if (!connected_) [[unlikely]] return DpOutputError::NotConnected;
  if (!mode_fits(mode)) [[unlikely]] return DpOutputError::NoMode;
  if (link_.streaming() || link_.trained()) {
    begin_disable();
    end_disable();
  }
  link_error_ = DpLinkError::None;
  if (!wake_sink(true)) [[unlikely]] return DpOutputError::SinkPower;
  link_error_ = link_.bring_up(caps_, settings_, mode.pixel_khz, 3u * bpc_);
  if (link_error_ != DpLinkError::None) [[unlikely]] {
    (void)wake_sink(false);
    return DpOutputError::Link;
  }
  link_error_ = link_.stream_on(dp_mode(mode));
  if (link_error_ != DpLinkError::None) [[unlikely]] {
    link_.link_off();
    (void)wake_sink(false);
    return DpOutputError::Stream;
  }
  return DpOutputError::None;
}

void DpOutput::begin_disable() {
  if (link_.streaming()) (void)link_.push_idle();   // a time-out still continues (12.7.5)
}

void DpOutput::end_disable() {
  if (link_.trained() || link_.streaming()) link_.link_off();
  if (connected_) (void)wake_sink(false);
}

bool DpOutput::link_ok() {
  uint8_t status[6] = {};
  if (!aux_.dpcd_read(kSinkCount, ByteView(status, 6))) [[unlikely]] return false;
  const uint8_t lanes = link_.lanes();
  for (uint8_t lane = 0; lane < lanes && lane < 4; ++lane) {
    const uint8_t nibble = static_cast<uint8_t>(status[2 + lane / 2] >> (4 * (lane & 1)));
    if ((nibble & kLaneOk) != kLaneOk) return false;
  }
  return (status[4] & kInterlaneAlignDone) != 0;
}

DpServiceResult DpOutput::service() {
  DpServiceResult result;
  if (!started_) [[unlikely]] return result;
  if (!delivered_) (void)controller_.handle_interrupt();
  const uint32_t events = controller_.take_hpd_events();
  if (events & (dp_hpd_event::kUnplug | dp_hpd_event::kPlug | dp_hpd_event::kReplug)) {
    if (events & dp_hpd_event::kUnplug) {
      // The sink is gone: the link and stream are torn down (nothing to push idle to); the next detect finds it again on a plug.
      if (link_.streaming() || link_.trained()) link_.link_off();
    }
    result.connector_changed = detect() || (events & dp_hpd_event::kReplug) != 0;
    return result;
  }
  if ((events & dp_hpd_event::kIrqHpd) == 0 || !connected_) return result;
  // 14.4: sink attention.
  uint8_t head[2] = {};
  if (!aux_.dpcd_read(kSinkCount, ByteView(head, 2))) [[unlikely]] return result;
  if (head[1] != 0) (void)aux_.dpcd_write(kDeviceServiceIrqVector, ConstByteView(&head[1], 1));   // write-one-to-clear
  if ((head[0] & kSinkCountMask) == 0) {
    if (link_.streaming() || link_.trained()) link_.link_off();
    forget_sink();
    result.connector_changed = true;
    return result;
  }
  if (!link_.trained() || link_ok()) return result;
  link_error_ = link_.retrain();
  result.retrained = link_error_ == DpLinkError::None;
  result.link_lost = !result.retrained;
  return result;
}

}  // namespace hardware::qcom_display
