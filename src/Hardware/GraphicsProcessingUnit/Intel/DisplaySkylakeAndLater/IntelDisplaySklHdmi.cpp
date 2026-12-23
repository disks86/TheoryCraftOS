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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdmi.hpp"

namespace hardware::intel_display_skl {

// ------------------------------------------------------------------ SCDC

bool IntelDisplaySklScdc::read(uint8_t offset, uint8_t* value) {
  uint8_t index = offset;
  II2cBus::Message messages[2];
  messages[0].address = kAddress, messages[0].read = false, messages[0].data = ByteView(&index, 1);
  messages[1].address = kAddress, messages[1].read = true, messages[1].data = ByteView(value, 1);
  return ddc_.transfer(ArrayView<II2cBus::Message>(messages, 2));
}

bool IntelDisplaySklScdc::write(uint8_t offset, uint8_t value) {
  uint8_t bytes[2] = {offset, value};
  II2cBus::Message message;
  message.address = kAddress, message.read = false, message.data = ByteView(bytes, 2);
  return ddc_.transfer(ArrayView<II2cBus::Message>(&message, 1));
}

bool IntelDisplaySklScdc::set_tmds(bool scrambling, bool ratio_40) {
  uint8_t config = 0;
  if (!read(kTmdsConfig, &config)) [[unlikely]] return false;
  config = uint8_t((config & ~(kScramblingEnable | kBitClockRatio40)) | (scrambling ? kScramblingEnable : 0u) | (ratio_40 ? kBitClockRatio40 : 0u));
  return write(kTmdsConfig, config);
}

bool IntelDisplaySklScdc::scrambling_live(bool* live) {
  uint8_t status = 0;
  if (!read(kScramblerStatus, &status)) [[unlikely]] return false;
  *live = (status & kScramblingStatus) != 0;
  return true;
}

// ------------------------------------------------------------------ HDMI

const char* hdmi_status_name(HdmiStatus status) {
  constexpr const char* kNames[] = {"ok", "bad configuration", "no SCDC", "clock", "IO power", "Type-C DP mode", "transcoder clock", "infoframes",
                                    "TRANS_DDI_FUNC_CTL", "transcoder", "SCDC", "signal levels", "D2D", "lane power", "buffer",
                                    "scrambling not live"};
  return uint32_t(status) < sizeof(kNames) / sizeof(kNames[0]) ? kNames[uint32_t(status)] : "?";
}

DdiLink IntelDisplaySklHdmi::link_of(const HdmiPortConfig& c, uint32_t buf_ctl) const {
  DdiLink l;
  l.port = c.port, l.transcoder = c.transcoder, l.thunderbolt = c.thunderbolt, l.buf_ctl = buf_ctl, l.lanes = c.lanes;
  l.lane_reversal = c.lane_reversal;
  return l;
}

HdmiStatus IntelDisplaySklHdmi::enable(const HdmiPortConfig& c, const BufTransView& table, IDdiHooks& hooks, IntelDisplaySklScdc* scdc,
                                       IPhyLevels* phy_levels) {
  if (!output_is_hdmi(c.output) || (c.lanes == 4 && info_.version < 14)) [[unlikely]] return HdmiStatus::BadConfig;
  const bool scramble = hdmi_needs_scrambling(c.port_clock) && c.output == DdiOutput::Hdmi;
  if (hdmi_needs_scrambling(c.port_clock) && (scdc == nullptr || !c.sink_scrambling)) [[unlikely]] return HdmiStatus::NoScdc;
  DdiPortConfig d;
  d.port = c.port, d.output = c.output, d.lanes = c.lanes, d.port_clock = c.port_clock, d.lane_reversal = c.lane_reversal;
  d.ddi_a_4_lanes = c.ddi_a_4_lanes, d.thunderbolt = c.thunderbolt;
  uint32_t buf_ctl = 0;
  if (!ddi_buf_ctl_value(info_, d, &buf_ctl)) [[unlikely]] return HdmiStatus::BadConfig;
  TransDdiConfig f;
  f.transcoder = c.transcoder, f.port = c.port, f.mode = c.output == DdiOutput::Dvi ? DdiMode::Dvi : DdiMode::Hdmi, f.bpc = c.bpc;
  f.hsync_high = c.hsync_high, f.vsync_high = c.vsync_high, f.lanes = c.lanes;
  f.hdmi_scrambling = scramble, f.high_tmds_char_rate = scramble;
  uint32_t ctl = 0, ctl2 = 0;
  if (trans_ddi_func_ctl(info_, f, &ctl, &ctl2) != FuncCtlStatus::Ok) [[unlikely]] return HdmiStatus::BadConfig;
  const DdiLink link = link_of(c, buf_ctl);

  // Pre-enable.
  enum : uint32_t { kClock = 1, kIo = 2, kTransClock = 4, kExtras = 8, kFunc = 16, kTranscoder = 32, kScdc = 64, kBuffer = 128 };
  uint32_t done = 0;
  const auto fail = [&](HdmiStatus s) {
    if (done & kBuffer) (void)ddi_.disable_buffer(link, false);
    if (done & kScdc) (void)scdc->set_tmds(false, false);
    if (done & kTranscoder) hooks.transcoder_disable();
    if (done & kFunc) ddi_.write_func_ctl(c.transcoder, 0, 0);
    if (done & kExtras) (void)hooks.stream_extras(false);
    if (done & kTransClock) (void)hooks.trans_clock(false);
    if (done & kIo) (void)hooks.io_power(false);
    if (done & kClock) (void)hooks.route_clock(false);
    return s;
  };
  if (info_.version >= 14 && ddi_.set_io_select_tbt(c.port, c.thunderbolt) == DdiStatus::NoSuchPort) [[unlikely]] return HdmiStatus::BadConfig;
  if (!hooks.route_clock(true)) [[unlikely]] return fail(HdmiStatus::Clock);
  done |= kClock;
  if (!hooks.io_power(true)) [[unlikely]] return fail(HdmiStatus::IoPower);
  done |= kIo;
  if (info_.version >= 11 && info_.version <= 13 && c.type_c && !c.thunderbolt) {
    const DdiStatus s = ddi_.write_tc_dp_mode(c.port, PinAssignment::None, c.lanes == 3 ? 4 : c.lanes);
    if (s != DdiStatus::Ok && s != DdiStatus::NotApplicable) [[unlikely]] return fail(HdmiStatus::DpMode);
  }
  if (!hooks.trans_clock(true)) [[unlikely]] return fail(HdmiStatus::TransClock);
  done |= kTransClock;
  if (c.output == DdiOutput::Hdmi) {
    if (!hooks.stream_extras(true)) [[unlikely]] return fail(HdmiStatus::Infoframes);
    done |= kExtras;
  }
  // The transcoder.
  ddi_.write_func_ctl(c.transcoder, ctl | (1u << 31), ctl2);
  done |= kFunc;
  if (!hooks.transcoder_enable(ctl | (1u << 31))) [[unlikely]] return fail(HdmiStatus::Transcoder);
  done |= kTranscoder;
  // The sink, then the port.
  if (scdc != nullptr && c.sink_scrambling) {
    if (!scdc->set_tmds(scramble, scramble)) [[unlikely]] return fail(HdmiStatus::Scdc);
    done |= kScdc;
  }
  const bool skylake_class = info_.version == 9 && info_.platform != Platform::Broxton && info_.platform != Platform::GeminiLake;
  if (skylake_class && levels_.load_hdmi_buffer(c.port, table, c.level, c.vbt_iboost) != SignalStatus::Ok) [[unlikely]]
    return fail(HdmiStatus::SignalLevels);
  if (info_.version >= 14 && ddi_.d2d_enable(c.port) != DdiStatus::Ok) [[unlikely]] return fail(HdmiStatus::D2d);
  SignalLevelRequest q;
  q.port = c.port, q.output = c.output, q.port_clock = c.port_clock, q.lanes = 4, q.thunderbolt = c.thunderbolt;
  q.vbt_iboost = c.vbt_iboost, q.vbt_iboost_value = c.vbt_iboost_value, q.ddi_a_4_lanes = c.ddi_a_4_lanes;
  for (uint8_t& level : q.level) level = c.level;
  SignalStatus ls = levels_.apply(table, q);
  if (ls == SignalStatus::NotThisLayer) ls = phy_levels != nullptr && phy_levels->set_levels(table, q) ? SignalStatus::Ok : ls;
  if (ls != SignalStatus::Ok) [[unlikely]] return fail(HdmiStatus::SignalLevels);
  if (skylake_class) (void)ddi_.hdmi_training_override(c.port);
  if (port_phy_kind(info_, c.port) == PhyKind::Combo && !hooks.lane_power_up()) [[unlikely]] return fail(HdmiStatus::LanePower);
  done |= kBuffer;
  if (ddi_.enable_buffer(link) != DdiStatus::Ok) [[unlikely]] return fail(HdmiStatus::Buffer);
  // The sink's scrambling status: everything stays enabled, the caller learns that the sink did not follow.
  if (scramble) {
    bool live = false;
    const bool ok = driver::IRegisterSpace::poll(time_, kScramblingTimeoutUs, kScramblingPollUs, [&] { return scdc->scrambling_live(&live) && live; });
    if (!ok) [[unlikely]] return HdmiStatus::ScramblingNotLive;
  }
  return HdmiStatus::Ok;
}

void IntelDisplaySklHdmi::disable(const HdmiPortConfig& c, IDdiHooks& hooks, IntelDisplaySklScdc* scdc) {
  const DdiLink link = link_of(c, 0);
  if (c.output == DdiOutput::Hdmi) (void)hooks.stream_extras(false);
  hooks.transcoder_disable();
  ddi_.write_func_ctl(c.transcoder, 0, 0);
  if (c.sink_needs_delay) time_.delay_us(kQuirkDelayUs);
  (void)ddi_.disable_buffer(link, false);
  if (scdc != nullptr && c.sink_scrambling) (void)scdc->set_tmds(false, false);
  (void)hooks.trans_clock(false);
  (void)hooks.io_power(false);
  (void)hooks.route_clock(false);
  if (info_.version >= 14) (void)ddi_.set_io_select_tbt(c.port, false);
}

}  // namespace hardware::intel_display_skl
