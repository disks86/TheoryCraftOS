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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPanelFitter.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr driver::RegisterField kTransClkSelField{29, 3};   // TRANS_CLK_SEL(trans) 31:29: 0 disabled, port + 1

[[nodiscard]] bool valid_lanes(uint32_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

[[nodiscard]] Optional<uint32_t> bpc_code(uint32_t bpc) {
  switch (bpc) {
    case 8: return 0u;
    case 10: return 1u;
    case 6: return 2u;
    case 12: return 3u;
    default: return {};
  }
}

DisplayStatus transcoder_off(const DisplayIo& io, uint8_t transcoder) { return ddi_transcoder_off(io, transcoder); }

// The transcoders a platform has, with the eDP transcoder as 3.
[[nodiscard]] bool valid_transcoder(const DisplayIo& io, uint8_t transcoder) {
  return transcoder < io.map().pipes() || (transcoder == kTranscoderEdp && io.map().has_edp_transcoder());
}

void keep_first(DisplayStatus* result, DisplayStatus s) {
  if (*result == DisplayStatus::Ok) *result = s;
}

}  // namespace

// TRANSCONF off and its state bit clear (section 12.8 disable).
DisplayStatus ddi_transcoder_off(const DisplayIo& io, uint8_t transcoder) {
  io.modify(reg::kTransconf, reg::kTransconfEnable, 0, transcoder);
  const bool off = io.wait(reg::kTransconf, reg::kTransconfStateEnable, 0, kTranscoderOffTimeoutUs, 1000, transcoder);
  return off ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

Optional<uint8_t> ddi_dp_level(const DpDrive& d) {
  // Levels 0 to 9 of section 12.8: 0/0 0/1 0/2 0/3 1/0 1/1 1/2 2/0 2/1 3/0 (swing/pre-emphasis).
  static constexpr uint8_t kFirstOfSwing[4] = {0, 4, 7, 9};
  if (d.swing > 3 || d.pre_emphasis > 3 || d.swing + d.pre_emphasis > 3) [[unlikely]] return {};
  const uint8_t level = static_cast<uint8_t>(kFirstOfSwing[d.swing] + d.pre_emphasis);
  if (level >= kDdiTranslationEntries) [[unlikely]] return {};
  return level;
}

DpDrive clamp_ddi_drive(uint8_t lane_set) {
  uint8_t pre = static_cast<uint8_t>((lane_set & Dpcd::kTrainPreEmphasisMask) >> Dpcd::kTrainPreEmphasisShift);
  uint8_t swing = static_cast<uint8_t>(lane_set & Dpcd::kTrainVoltageMask);
  pre = pre > kDdiDriveLimits.max_pre_emphasis ? kDdiDriveLimits.max_pre_emphasis : pre;
  const uint8_t room = static_cast<uint8_t>(3 - pre);
  const uint8_t swing_max = room < kDdiDriveLimits.max_swing ? room : kDdiDriveLimits.max_swing;
  swing = swing > swing_max ? swing_max : swing;
  return DpDrive{swing, pre};
}

ArrayView<const tables::DdiBufferTranslation> ddi_dp_translations(Platform platform, bool edp_low_swing) {
  if (platform == Platform::Haswell) return tables::kHswDp;
  if (platform == Platform::Broadwell) return edp_low_swing ? ArrayView<const tables::DdiBufferTranslation>(tables::kBdwEdp) : tables::kBdwDp;
  return {};
}

ArrayView<const tables::DdiBufferTranslation> ddi_fdi_translations(Platform platform) {
  if (platform == Platform::Haswell) return tables::kHswFdi;
  if (platform == Platform::Broadwell) return tables::kBdwFdi;
  return {};
}

Optional<tables::DdiBufferTranslation> ddi_hdmi_translation(Platform platform, int32_t vbt_level_shift) {
  ArrayView<const tables::DdiBufferTranslation> table;
  uint8_t fallback = 0;
  if (platform == Platform::Haswell) {
    table = tables::kHswHdmi;
    fallback = tables::kHswHdmiDefault;
  } else if (platform == Platform::Broadwell) {
    table = tables::kBdwHdmi;
    fallback = tables::kBdwHdmiDefault;
  } else [[unlikely]] {
    return {};
  }
  tables::DdiBufferTranslation entry{};
  if (vbt_level_shift >= 0 && table.try_get(static_cast<uint64_t>(vbt_level_shift), &entry)) return entry;
  return table[fallback];
}

DisplayStatus ddi_write_translations(const DisplayIo& io, uint8_t port, ArrayView<const tables::DdiBufferTranslation> entries) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (port >= kDdiPorts || entries.size() != kDdiTranslationEntries) [[unlikely]] return DisplayStatus::InvalidArgument;
  uint32_t i = 0;
  for (const tables::DdiBufferTranslation& entry : entries) {
    io.write(reg::kDdiBufTransLo, entry.low, port, i);
    io.write(reg::kDdiBufTransHi, entry.high, port, i);
    ++i;
  }
  return DisplayStatus::Ok;
}

DisplayStatus ddi_write_hdmi_translation(const DisplayIo& io, uint8_t port, const tables::DdiBufferTranslation& entry) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (port >= kDdiPorts) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kDdiBufTransLo, entry.low, port, kDdiHdmiTranslationSlot);
  io.write(reg::kDdiBufTransHi, entry.high, port, kDdiHdmiTranslationSlot);
  return DisplayStatus::Ok;
}

Optional<uint32_t> ddi_dp_port_clock(uint32_t link_khz) {
  switch (link_khz) {
    case 162000: return reg::kPortClkSelLcpll810;
    case 270000: return reg::kPortClkSelLcpll1350;
    case 540000: return reg::kPortClkSelLcpll2700;
    default: return {};
  }
}

Optional<uint32_t> ddi_pll_port_clock(uint8_t pll) {
  switch (pll) {
    case 0: return reg::kPortClkSelWrpll1;
    case 1: return reg::kPortClkSelWrpll2;
    case 2: return reg::kPortClkSelSpll;
    default: return {};
  }
}

Optional<uint32_t> trans_ddi_func_ctl(uint8_t transcoder, const DdiFunction& f) {
  const Optional<uint32_t> bpc = bpc_code(f.bpc);
  if (!bpc || f.port >= kDdiPorts || transcoder > kTranscoderEdp) [[unlikely]] return {};
  const bool lanes_field = f.mode == DdiMode::DpSst || f.mode == DdiMode::DpMst || f.mode == DdiMode::Fdi;
  if (lanes_field && !valid_lanes(f.lanes)) [[unlikely]] return {};
  uint32_t v = reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.place(f.port) | reg::kTransDdiModeSelectMask.place(static_cast<uint32_t>(f.mode)) |
               reg::kTransDdiBpcMask.place(*bpc) | (f.vsync_high ? reg::kTransDdiPvsync : 0u) | (f.hsync_high ? reg::kTransDdiPhsync : 0u);
  if (lanes_field) v |= reg::kTransDdiPortWidthMask.place(f.lanes - 1);
  if (transcoder == kTranscoderEdp) {
    switch (f.edp_pipe) {
      case kPipeA: v |= f.edp_pipe_a_onoff ? reg::kTransDdiEdpInputAOnoff : reg::kTransDdiEdpInputAOn; break;
      case kPipeB: v |= reg::kTransDdiEdpInputBOnoff; break;
      case kPipeC: v |= reg::kTransDdiEdpInputCOnoff; break;
      default: return {};
    }
  }
  return v;
}

Optional<uint32_t> trans_msa_misc(uint32_t bpc, bool limited_range) {
  uint32_t code = 0;
  switch (bpc) {
    case 6: code = 0; break;
    case 8: code = 1; break;
    case 10: code = 2; break;
    case 12: code = 3; break;
    default: return {};
  }
  return 1u /* synchronous clock */ | code << 5 | (limited_range ? 1u << 3 : 0u);
}

// --- DP and eDP

DisplayStatus IntelDisplayLegacyDdiDp::pre_enable(IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link,
                                                  const DdiDpSettings& s, const DpPanel& panel, DpLinkTrainer::Outcome* outcome) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const bool port_a = s.port == kPortA;
  const bool shape_ok = s.port < kDdiPorts && valid_lanes(s.lanes) && valid_transcoder(io_, s.transcoder) && s.pipe < io_.map().pipes() &&
                        port_a == (s.transcoder == kTranscoderEdp) && (!port_a || s.lanes < 4 || s.a_4_lanes) &&
                        (s.port != kPortE || (!s.a_4_lanes && s.lanes <= 2)) && link.lanes == s.lanes &&
                        (!s.mst || (s.port >= kPortB && s.port <= kPortD));   // MST: ports B to D only (12.24)
  const Optional<uint32_t> clock = ddi_dp_port_clock(link.rate_khz);
  const Optional<uint32_t> msa = trans_msa_misc(s.bpc, s.limited_range);
  const ArrayView<const tables::DdiBufferTranslation> table = ddi_dp_translations(io_.platform(), s.edp_low_swing && port_a);
  if (!shape_ok || !clock || !msa || !bpc_code(s.bpc)) [[unlikely]] return DisplayStatus::InvalidArgument;
  settings_ = s;
  ready_ = false;
  // 1. The buffer value: width, level 0, reversal, DDI_A_4_LANES.
  level_ = 0;
  buffer_ = reg::kDdiPortWidthMask.place(s.lanes - 1) | reg::kDdiBufEmpMask.place(0) | (s.reversal ? reg::kDdiBufPortReversal : 0u) |
            (port_a && s.a_4_lanes ? reg::kDdiA4Lanes : 0u);
  // 2. eDP: panel on.
  if (panel.pps) {
    panel.pps->vdd_enable();
    const DisplayStatus on = panel.pps->power_on();
    panel.pps->vdd_disable();
    if (on != DisplayStatus::Ok) [[unlikely]] return on;
  }
  // 3. to 5. The port clock, the translations, the buffer at the first level (not yet enabled).
  io_.write(reg::kPortClkSel, *clock, s.port);
  if (const DisplayStatus t = ddi_write_translations(io_, s.port, table); t != DisplayStatus::Ok) [[unlikely]] {
    teardown(panel);
    return t;
  }
  io_.write(reg::kDdiBufCtl, buffer_, s.port);
  // 6. and 7. SET_POWER D0 and training; pattern 3 only at 5.4 Gbit/s.
  Dpcd::Capabilities source_caps = caps;
  source_caps.tps3 = caps.tps3 && link.rate_khz == 540000;
  const DpLinkTrainer::Outcome trained = DpLinkTrainer::train(aux, *this, source_caps, link.bandwidth_code(), link.lanes, link.rate_index);
  if (outcome) *outcome = trained;
  if (!trained.trained()) [[unlikely]] {
    teardown(panel);
    return DisplayStatus::LinkFailed;
  }
  // 8. and 9. (MST: per stream.)
  if (s.mst) {
    ready_ = true;
    return DisplayStatus::Ok;
  }
  if (s.transcoder != kTranscoderEdp) io_.write(reg::kTransClkSel, kTransClkSelField.place(s.port + 1u), s.transcoder);
  io_.write(reg::kTransMsaMisc, *msa, s.transcoder);
  ready_ = true;
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyDdiDp::teardown(const DpPanel& panel) {
  buffer_ &= ~reg::kDdiBufCtlEnable;
  io_.write(reg::kDdiBufCtl, buffer_, settings_.port);
  tp_ = 0;
  io_.write(reg::kDpTpCtl, 0, settings_.port);
  io_.write(reg::kPortClkSel, reg::kPortClkSelNone, settings_.port);
  if (panel.pps) {
    panel.pps->vdd_enable();
    (void)panel.pps->power_off();   // best effort: the error that led here is the one reported
  }
}

DisplayStatus IntelDisplayLegacyDdiDp::enable(const DpPanel& panel) {
  if (!ready_) [[unlikely]] return DisplayStatus::WrongState;
  DdiFunction f;
  f.port = settings_.port;
  f.mode = DdiMode::DpSst;
  f.bpc = settings_.bpc;
  f.hsync_high = settings_.hsync_high;
  f.vsync_high = settings_.vsync_high;
  f.lanes = settings_.lanes;
  f.edp_pipe = settings_.pipe;
  f.edp_pipe_a_onoff = settings_.edp_pipe_a_onoff;
  const Optional<uint32_t> func = trans_ddi_func_ctl(settings_.transcoder, f);
  if (!func) [[unlikely]] return DisplayStatus::InvalidArgument;
  io_.write(reg::kTransDdiFuncCtl, *func, settings_.transcoder);
  io_.modify(reg::kTransconf, 0, reg::kTransconfEnable, settings_.transcoder);
  // Port A sends the idle pattern until the pipe runs (a hardware issue), then normal pixels.
  if (settings_.port == kPortA) {
    tp_ = (tp_ & ~reg::kDpTpCtlLinkTrainMask.mask()) | reg::kDpTpCtlLinkTrainNormal;
    io_.write(reg::kDpTpCtl, tp_, settings_.port);
  }
  if (panel.pps) panel.pps->backlight_enable();
  if (panel.backlight) return panel.backlight->enable(panel.level);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDdiDp::disable(IDpcdAux* aux, const DpPanel& panel, bool* sink_powered_down) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const DdiDpSettings& s = settings_;
  DisplayStatus result = DisplayStatus::Ok;
  if (panel.backlight) panel.backlight->disable();
  if (panel.pps) panel.pps->backlight_disable();
  // The port into idle (section 12.4).
  tp_ = (io_.read(reg::kDpTpCtl, s.port) & ~reg::kDpTpCtlLinkTrainMask.mask()) | reg::kDpTpCtlLinkTrainIdle;
  io_.write(reg::kDpTpCtl, tp_, s.port);
  keep_first(&result, transcoder_off(io_, s.transcoder));
  io_.modify(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask() | reg::kTransDdiDpVcPayloadAlloc, 0, s.transcoder);
  keep_first(&result, disable_panel_fitter(io_, s.pipe));
  bool told = false;
  if (aux) {
    const uint8_t d3 = Dpcd::kPowerD3;
    told = aux->dpcd_write(Dpcd::kSetPower, ConstByteView(&d3, 1));
  }
  if (sink_powered_down) *sink_powered_down = told;
  if (s.transcoder != kTranscoderEdp) io_.write(reg::kTransClkSel, reg::kTransClkSelDisabled, s.transcoder);
  buffer_ = io_.read(reg::kDdiBufCtl, s.port) & ~reg::kDdiBufCtlEnable;
  io_.write(reg::kDdiBufCtl, buffer_, s.port);
  tp_ &= ~reg::kDpTpCtlEnable;
  io_.write(reg::kDpTpCtl, tp_, s.port);
  if (!io_.wait(reg::kDdiBufCtl, reg::kDdiBufIsIdle, reg::kDdiBufIsIdle, kDdiBufferIdleTimeoutUs, 100, s.port)) [[unlikely]] {
    keep_first(&result, DisplayStatus::Timeout);
  }
  if (panel.pps) {
    panel.pps->vdd_enable();
    keep_first(&result, panel.pps->power_off());
  }
  io_.write(reg::kPortClkSel, reg::kPortClkSelNone, s.port);
  ready_ = false;
  return result;
}

DisplayStatus IntelDisplayLegacyDdiDp::disable_port(IDpcdAux* aux, bool* sink_powered_down) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t port = settings_.port;
  DisplayStatus result = DisplayStatus::Ok;
  bool told = false;
  if (aux) {
    const uint8_t d3 = Dpcd::kPowerD3;
    told = aux->dpcd_write(Dpcd::kSetPower, ConstByteView(&d3, 1));
  }
  if (sink_powered_down) *sink_powered_down = told;
  buffer_ = io_.read(reg::kDdiBufCtl, port) & ~reg::kDdiBufCtlEnable;
  io_.write(reg::kDdiBufCtl, buffer_, port);
  tp_ = 0;
  io_.write(reg::kDpTpCtl, 0, port);
  if (!io_.wait(reg::kDdiBufCtl, reg::kDdiBufIsIdle, reg::kDdiBufIsIdle, kDdiBufferIdleTimeoutUs, 100, port)) [[unlikely]] {
    keep_first(&result, DisplayStatus::Timeout);
  }
  io_.write(reg::kPortClkSel, reg::kPortClkSelNone, port);
  ready_ = false;
  return result;
}

// --- IDpSource

bool IntelDisplayLegacyDdiDp::start_training() {
  // MST mode is selected before training (section 12.24); an MST link always uses enhanced framing (the DisplayPort standard).
  tp_ = reg::kDpTpCtlEnable | reg::kDpTpCtlLinkTrainPat1 | (settings_.mst ? reg::kDpTpCtlModeMst : reg::kDpTpCtlModeSst) |
        (settings_.enhanced_framing || settings_.mst ? reg::kDpTpCtlEnhancedFrameEnable : 0u);
  io_.write(reg::kDpTpCtl, tp_, settings_.port);
  io_.post(reg::kDpTpCtl, settings_.port);
  buffer_ |= reg::kDdiBufCtlEnable;
  io_.write(reg::kDdiBufCtl, buffer_, settings_.port);
  io_.post(reg::kDdiBufCtl, settings_.port);
  io_.delay_us(kDdiBufferActiveUs);
  return true;
}

bool IntelDisplayLegacyDdiDp::set_pattern(uint8_t pattern) {
  uint32_t bits = 0;
  switch (pattern) {
    case Dpcd::kTrainingPattern1: bits = reg::kDpTpCtlLinkTrainPat1; break;
    case Dpcd::kTrainingPattern2: bits = reg::kDpTpCtlLinkTrainPat2; break;
    case Dpcd::kTrainingPattern3: bits = reg::kDpTpCtlLinkTrainPat3; break;
    default: return false;
  }
  tp_ = (tp_ & ~reg::kDpTpCtlLinkTrainMask.mask()) | bits;
  io_.write(reg::kDpTpCtl, tp_, settings_.port);
  io_.post(reg::kDpTpCtl, settings_.port);
  return true;
}

bool IntelDisplayLegacyDdiDp::complete_training() {
  tp_ = (tp_ & ~reg::kDpTpCtlLinkTrainMask.mask()) | reg::kDpTpCtlLinkTrainIdle;
  io_.write(reg::kDpTpCtl, tp_, settings_.port);
  if (settings_.port == kPortA) return true;   // port A goes to normal pixels once the pipe runs (enable())
  if (!io_.wait(reg::kDpTpStatus, reg::kDpTpStatusIdleDone, reg::kDpTpStatusIdleDone, kDdiIdleDoneTimeoutUs, 10, settings_.port)) [[unlikely]] {
    return false;
  }
  tp_ = (tp_ & ~reg::kDpTpCtlLinkTrainMask.mask()) | reg::kDpTpCtlLinkTrainNormal;
  io_.write(reg::kDpTpCtl, tp_, settings_.port);
  return true;
}

bool IntelDisplayLegacyDdiDp::set_drive(uint8_t lane_set) {
  const Optional<uint8_t> level = ddi_dp_level(clamp_ddi_drive(lane_set));
  if (!level) [[unlikely]] return false;
  level_ = *level;
  buffer_ = (buffer_ & ~reg::kDdiBufEmpMask.mask()) | reg::kDdiBufEmpMask.place(level_);
  io_.write(reg::kDdiBufCtl, buffer_, settings_.port);
  io_.post(reg::kDdiBufCtl, settings_.port);
  return true;
}

// --- HDMI and DVI

namespace {
[[nodiscard]] bool hdmi_shape_ok(const DisplayIo& io, const DdiHdmiSettings& s) {
  return s.port >= kPortB && s.port < kDdiPorts && s.transcoder < io.map().pipes() && s.pipe < io.map().pipes();
}
}  // namespace

DisplayStatus ddi_hdmi_pre_enable(const DisplayIo& io, const DdiHdmiSettings& s) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<uint32_t> clock = ddi_pll_port_clock(s.pll);
  if (!hdmi_shape_ok(io, s) || !clock || s.pll > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kPortClkSel, *clock, s.port);
  io.write(reg::kTransClkSel, kTransClkSelField.place(s.port + 1u), s.transcoder);
  return DisplayStatus::Ok;
}

DisplayStatus ddi_hdmi_enable(const DisplayIo& io, const DdiHdmiSettings& s) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<tables::DdiBufferTranslation> entry = ddi_hdmi_translation(io.platform(), s.vbt_level_shift);
  DdiFunction f;
  f.port = s.port;
  f.mode = s.dvi ? DdiMode::Dvi : DdiMode::Hdmi;
  f.bpc = s.bpc;
  f.hsync_high = s.hsync_high;
  f.vsync_high = s.vsync_high;
  const Optional<uint32_t> func = trans_ddi_func_ctl(s.transcoder, f);
  if (!hdmi_shape_ok(io, s) || !entry || !func) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (const DisplayStatus w = ddi_write_hdmi_translation(io, s.port, *entry); w != DisplayStatus::Ok) [[unlikely]] return w;
  // DDI_BUF_TRANS_SELECT stays 0: HDMI uses slot 9 whatever the field says.
  io.write(reg::kDdiBufCtl, reg::kDdiBufCtlEnable | (s.reversal ? reg::kDdiBufPortReversal : 0u), s.port);
  io.post(reg::kDdiBufCtl, s.port);
  io.delay_us(kDdiBufferActiveUs);
  io.write(reg::kTransDdiFuncCtl, *func, s.transcoder);
  io.modify(reg::kTransconf, 0, reg::kTransconfEnable, s.transcoder);
  return DisplayStatus::Ok;
}

DisplayStatus ddi_hdmi_disable(const DisplayIo& io, const DdiHdmiSettings& s) {
  if (!is_ddi(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!hdmi_shape_ok(io, s)) [[unlikely]] return DisplayStatus::InvalidArgument;
  DisplayStatus result = transcoder_off(io, s.transcoder);
  io.modify(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask() | reg::kTransDdiDpVcPayloadAlloc, 0, s.transcoder);
  keep_first(&result, disable_panel_fitter(io, s.pipe));
  io.write(reg::kTransClkSel, reg::kTransClkSelDisabled, s.transcoder);
  io.modify(reg::kDdiBufCtl, reg::kDdiBufCtlEnable, 0, s.port);
  if (!io.wait(reg::kDdiBufCtl, reg::kDdiBufIsIdle, reg::kDdiBufIsIdle, kDdiBufferIdleTimeoutUs, 100, s.port)) [[unlikely]] {
    keep_first(&result, DisplayStatus::Timeout);
  }
  io.write(reg::kPortClkSel, reg::kPortClkSelNone, s.port);
  return result;
}

}  // namespace hardware::intel_display_legacy
