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


#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {

using power::Domain;

// The power domains an output holds (bits of held_).
constexpr uint32_t kHoldPipe = 1u << 0, kHoldTranscoder = 1u << 1, kHoldIo = 1u << 2, kHoldAux = 1u << 3;

constexpr uint32_t kDpRates[] = {162000, 270000, 540000, 810000};
constexpr uint32_t kHdmi14MaxKhz = 340000;

constexpr Domain kLetterIo[6] = {Domain::PortDdiIoA, Domain::PortDdiIoB, Domain::PortDdiIoC, Domain::PortDdiIoD, Domain::PortDdiIoE,
                                 Domain::PortDdiIoF};
constexpr Domain kTcIo[6] = {Domain::PortDdiIoTc1, Domain::PortDdiIoTc2, Domain::PortDdiIoTc3, Domain::PortDdiIoTc4, Domain::PortDdiIoTc5,
                             Domain::PortDdiIoTc6};
constexpr Domain kLetterAux[6] = {Domain::AuxA, Domain::AuxB, Domain::AuxC, Domain::AuxD, Domain::AuxE, Domain::AuxF};
constexpr Domain kUsbcAux[6] = {Domain::AuxUsbc1, Domain::AuxUsbc2, Domain::AuxUsbc3, Domain::AuxUsbc4, Domain::AuxUsbc5, Domain::AuxUsbc6};
constexpr Domain kTbtAux[6] = {Domain::AuxTbt1, Domain::AuxTbt2, Domain::AuxTbt3, Domain::AuxTbt4, Domain::AuxTbt5, Domain::AuxTbt6};

// 13 XELPD: ports D and E have indices 7 and 8 but the letter domains (PowerWells companion, xelpd).
uint8_t letter_of(const DisplayInfo& info, uint8_t port) {
  if (info.version == 13 && (port == kPortDXelpd || port == kPortEXelpd)) return uint8_t(port - kPortDXelpd + kPortD);
  return port;
}

DdiOutput ddi_output(SklOutputKind kind) {
  switch (kind) {
    case SklOutputKind::Edp: return DdiOutput::Edp;
    case SklOutputKind::Dp: return DdiOutput::Dp;
    case SklOutputKind::Hdmi: return DdiOutput::Hdmi;
    case SklOutputKind::Dvi: return DdiOutput::Dvi;
  }
  return DdiOutput::Dp;
}

}  // namespace

const char* output_status_name(OutputStatus status) {
  switch (status) {
    case OutputStatus::Ok: return "ok";
    case OutputStatus::BadMode: return "the mode cannot be scanned out";
    case OutputStatus::LinkTooSlow: return "the link cannot carry the mode";
    case OutputStatus::NoSink: return "the sink's capabilities could not be read";
    case OutputStatus::NoTranscoder: return "no transcoder for the pipe";
    case OutputStatus::CdClock: return "the CD clock could not be raised";
    case OutputStatus::Watermarks: return "the watermarks do not fit";
    case OutputStatus::ModeSet: return "a mode-set step failed";
    case OutputStatus::Plane: return "the plane refused the framebuffer";
    case OutputStatus::PowerWell: return "a power well did not come on";
  }
  return "?";
}

bool skl_ddi_io_domain(const DisplayInfo& info, uint8_t port, Domain* out) {
  if (!info.has_port(port)) [[unlikely]] return false;
  const uint8_t tc = port_to_tc(info, port);
  if (info.version >= 12 && tc < 6) {
    *out = kTcIo[tc];
    return true;
  }
  const uint8_t letter = letter_of(info, port);
  if (letter >= 6) [[unlikely]] return false;
  // Versions 9-10: DDI A and E share one well (the companion's DDI_IO_A_E); the domain names stay apart.
  *out = kLetterIo[letter];
  return true;
}

bool skl_aux_domain(const DisplayInfo& info, uint8_t channel, bool thunderbolt, Domain* out) {
  if (!info.has_port(channel)) [[unlikely]] return false;
  const uint8_t tc = port_to_tc(info, channel);
  if (tc < 6 && thunderbolt) {
    *out = kTbtAux[tc];
    return true;
  }
  if (info.version >= 12 && tc < 6) {
    *out = kUsbcAux[tc];
    return true;
  }
  const uint8_t letter = letter_of(info, channel);
  if (letter >= 6) [[unlikely]] return false;
  *out = kLetterAux[letter];
  return true;
}

bool skl_pipe_domain(uint8_t pipe, Domain* out) {
  constexpr Domain kPipes[4] = {Domain::PipeA, Domain::PipeB, Domain::PipeC, Domain::PipeD};
  if (pipe >= 4) [[unlikely]] return false;
  *out = kPipes[pipe];
  return true;
}

bool skl_transcoder_domain(uint8_t transcoder, Domain* out) {
  constexpr Domain kTranscoders[4] = {Domain::TranscoderA, Domain::TranscoderB, Domain::TranscoderC, Domain::TranscoderD};
  if (transcoder >= 4) return false;   // EDP and the DSI transcoders sit in PG1 (always on while the display is)
  *out = kTranscoders[transcoder];
  return true;
}

uint32_t skl_source_max_dp_rate(const DisplayInfo& info) {
  if (info.version == 9 && info.platform != Platform::GeminiLake) return 540000;
  return 810000;
}

uint32_t skl_source_max_tmds_khz(const DisplayInfo& info, bool dvi) {
  if (dvi) return 165000;
  if (info.version == 9 && info.platform != Platform::GeminiLake) return 300000;
  return 594000;
}

OutputStatus skl_output_plan(const DisplayInfo& info, const SklConnector& connector, SklOutputKind drive, const ModeTiming& mode, bool hsync_high,
                             bool vsync_high, const DpSinkCaps* sink, const SklHdmiSink& hdmi, uint8_t pipe, SklOutputPlan* out) {
  SklOutputPlan p;
  p.connector = connector;
  p.drive = drive;
  p.pipe = pipe;
  p.hsync_high = hsync_high, p.vsync_high = vsync_high;
  if (mode.clock_khz == 0 || mode.hdisplay == 0 || mode.vdisplay == 0 || mode.interlace) [[unlikely]] return OutputStatus::BadMode;
  if (!info.has_pipe(pipe)) [[unlikely]] return OutputStatus::NoTranscoder;
  // 5: port A's eDP runs on transcoder EDP below version 12 (it has none from 12; transcoder n then drives pipe n).
  const bool edp_transcoder = drive == SklOutputKind::Edp && info.has_transcoder(kTranscoderEdp) && info.version < 12;
  p.transcoder = edp_transcoder ? uint8_t(kTranscoderEdp) : pipe;
  if (!info.has_transcoder(p.transcoder)) [[unlikely]] return OutputStatus::NoTranscoder;
  p.bpc = 8;
  const bool dp = drive == SklOutputKind::Dp || drive == SklOutputKind::Edp;
  ModesetConfig& m = p.modeset;
  m.pipe = pipe, m.transcoder = p.transcoder;
  m.joiner.pipes = 1;
  m.src_width = mode.hdisplay, m.src_height = mode.vdisplay;
  m.mode = mode;
  m.dp = dp;
  PipeMiscRequest misc;
  misc.pipe_bpp = 24;
  if (!pipe_misc(info, misc, &m.pipe_misc)) [[unlikely]] return OutputStatus::BadMode;
  TimingRegisters encoded;
  if (encode_timings(info, p.transcoder, mode, m.options, &encoded) != TimingStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
  if (mode.hdisplay > max_pipe_width(info)) [[unlikely]] return OutputStatus::BadMode;   // one pipe: the joiner is not used
  if (dp) {
    if (sink == nullptr || sink->max_lanes == 0) [[unlikely]] return OutputStatus::NoSink;
    p.sink = *sink;
    uint32_t max_rate = skl_source_max_dp_rate(info);
    if (connector.dp_max_rate_khz != 0 && connector.dp_max_rate_khz < max_rate) max_rate = connector.dp_max_rate_khz;
    const uint32_t sink_rate = sink->max_port_clock();
    if (sink_rate < max_rate) max_rate = sink_rate;
    uint8_t max_lanes = sink->max_lanes < connector.dp_max_lanes ? sink->max_lanes : connector.dp_max_lanes;
    if (max_lanes > 4) max_lanes = 4;
    // The lowest rate, then the fewest lanes, that carries 24 bpp (12.1.2: M <= N). eDP 1.4 rate tables are used when the sink has
    // one: its rates replace the standard ones.
    bool found = false;
    const bool table = drive == SklOutputKind::Edp && sink->edp_rate_count != 0;
    const uint32_t count = table ? sink->edp_rate_count : uint32_t(sizeof(kDpRates) / sizeof(kDpRates[0]));
    for (uint32_t i = 0; i < count && !found; ++i) {
      const uint32_t rate = table ? sink->edp_rates[i] : kDpRates[i];
      if (rate == 0 || rate > max_rate) continue;
      for (uint8_t lanes = 1; lanes <= max_lanes && !found; lanes = uint8_t(lanes * 2)) {
        DpMn mn;
        if (!compute_dp_m_n(mode.clock_khz, 24u * 16u, dp_bw_overhead_ppm(false, false, false), rate, lanes, false, &mn)) continue;
        p.port_clock = rate, p.lanes = lanes, m.m_n = mn;
        found = true;
      }
    }
    if (!found) [[unlikely]] return OutputStatus::LinkTooSlow;
  } else {
    const bool dvi = drive == SklOutputKind::Dvi;
    uint32_t limit = skl_source_max_tmds_khz(info, dvi);
    if (connector.hdmi_max_tmds_khz != 0 && connector.hdmi_max_tmds_khz < limit) limit = connector.hdmi_max_tmds_khz;
    if (!dvi) {
      // Above 340 MHz only with SCDC and up to the sink's maximum character rate (HF-VSDB).
      const uint32_t sink_limit = hdmi.scdc ? (hdmi.max_tmds_khz != 0 ? hdmi.max_tmds_khz : kHdmi14MaxKhz) : kHdmi14MaxKhz;
      if (sink_limit < limit) limit = sink_limit;
    }
    if (mode.clock_khz > limit) [[unlikely]] return OutputStatus::LinkTooSlow;
    p.port_clock = mode.clock_khz;
    p.lanes = 4;
    p.hdmi_scrambling = !dvi && mode.clock_khz > kHdmi14MaxKhz;
    p.hdmi_infoframes = !dvi && hdmi.hdmi;
  }
  *out = p;
  return OutputStatus::Ok;
}

// ------------------------------------------------------------------ the commit

PllOutput IntelDisplaySklOutput::pll_output() const {
  switch (plan_.drive) {
    case SklOutputKind::Edp: return PllOutput::Edp;
    case SklOutputKind::Dp: return PllOutput::Dp;
    case SklOutputKind::Hdmi:
    case SklOutputKind::Dvi: return PllOutput::Hdmi;
  }
  return PllOutput::Dp;
}

bool IntelDisplaySklOutput::power_get(bool (*domain_of)(const DisplayInfo&, uint8_t, Domain*), uint8_t index, uint32_t bit) {
  Domain d;
  if (domain_of(p_.info, index, &d) && p_.wells.get(d) != PowerWellStatus::Ok) [[unlikely]] return false;
  held_ |= bit;
  return true;
}

void IntelDisplaySklOutput::power_put(bool (*domain_of)(const DisplayInfo&, uint8_t, Domain*), uint8_t index, uint32_t bit) {
  if (!(held_ & bit)) return;
  held_ &= ~bit;
  Domain d;
  if (domain_of(p_.info, index, &d)) (void)p_.wells.put(d);
}

bool IntelDisplaySklOutput::select_table(BufTransView* out) const {
  BufTransRequest q;
  q.output = ddi_output(plan_.drive);
  q.port = plan_.connector.port;
  q.port_clock = plan_.port_clock;
  const auto children = p_.vbt.children();
  const VbtChild* child = plan_.connector.child < children.size() ? &children[plan_.connector.child] : nullptr;
  return select_buf_trans_with_vbt(p_.info, port_phy_kind(p_.info, plan_.connector.port), q, &p_.vbt, child, out);
}

void IntelDisplaySklOutput::fill_port_configs() {
  const SklConnector& c = plan_.connector;
  const auto children = p_.vbt.children();
  const VbtChild* child = c.child < children.size() ? &children[c.child] : nullptr;
  const bool tbt = p_.typec != nullptr && c.tc != 0xFF && p_.typec->mode(c.tc) == TcMode::Tbt;
  const bool dp_alt = p_.typec != nullptr && c.tc != 0xFF && p_.typec->mode(c.tc) == TcMode::DpAlt;
  const PinAssignment pins = dp_alt ? p_.typec->pin_assignment(c.tc) : PinAssignment::None;
  // HDMI / DVI.
  hdmi_ = HdmiPortConfig{};
  hdmi_.port = c.port;
  hdmi_.transcoder = plan_.transcoder;
  hdmi_.output = ddi_output(plan_.drive);
  hdmi_.lanes = 3;
  hdmi_.port_clock = plan_.port_clock;
  hdmi_.bpc = plan_.bpc;
  hdmi_.hsync_high = plan_.hsync_high, hdmi_.vsync_high = plan_.vsync_high;
  hdmi_.lane_reversal = c.lane_reversal;
  hdmi_.type_c = c.tc != 0xFF;
  hdmi_.thunderbolt = tbt;
  hdmi_.sink_scrambling = plan_.hdmi_scrambling;
  const int32_t vbt_level = vbt_hdmi_level(p_.info, p_.vbt.bdb_version(), child);
  hdmi_.level = table_.valid() ? hdmi_signal_level(table_, vbt_level) : 0;
  hdmi_.vbt_iboost = child != nullptr && child->iboost;
  hdmi_.vbt_iboost_value = child != nullptr ? child->hdmi_iboost : 0;
  // DP.
  dp_ = DpPortConfig{};
  DdiPortConfig buf;
  buf.port = c.port, buf.output = ddi_output(plan_.drive), buf.lanes = plan_.lanes, buf.port_clock = plan_.port_clock;
  buf.lane_reversal = c.lane_reversal, buf.thunderbolt = tbt;
  uint32_t buf_ctl = 0;
  (void)ddi_buf_ctl_value(p_.info, buf, &buf_ctl);   // checked by the plan: the port and lane count exist
  dp_.link.port = c.port;
  dp_.link.transcoder = plan_.transcoder;
  dp_.link.enhanced_framing = plan_.sink.enhanced_framing;
  dp_.link.thunderbolt = tbt;
  dp_.link.buf_ctl = buf_ctl;
  dp_.link.lanes = plan_.lanes;
  dp_.link.lane_reversal = c.lane_reversal;
  dp_.func.transcoder = plan_.transcoder;
  dp_.func.port = c.port;
  dp_.func.mode = DdiMode::DpSst;
  dp_.func.bpc = plan_.bpc;
  dp_.func.hsync_high = plan_.hsync_high, dp_.func.vsync_high = plan_.vsync_high;
  dp_.func.pipe = plan_.pipe;
  dp_.func.edp_a_on = plan_.transcoder == kTranscoderEdp && plan_.pipe == kPipeA;
  dp_.func.lanes = plan_.lanes;
  dp_.output = ddi_output(plan_.drive);
  dp_.port_clock = plan_.port_clock;
  dp_.pixel_clock_hz = uint64_t(plan_.modeset.mode.clock_khz) * 1000u;
  dp_.type_c = c.tc != 0xFF;
  dp_.pin_assignment = pins;
  (void)msa_misc_value(plan_.bpc, MsaColor::RgbFull, false, &dp_.msa_misc);   // 8 bpc RGB is always encodable
  dp_.training.port_clock = plan_.port_clock;
  dp_.training.lanes = plan_.lanes;
  for (uint32_t i = 0; i < plan_.sink.edp_rate_count; ++i) {
    if (plan_.drive == SklOutputKind::Edp && plan_.sink.edp_rates[i] == plan_.port_clock) dp_.training.rate_index = uint8_t(i);
  }
  dp_.training.enhanced_framing = plan_.sink.enhanced_framing;
  dp_.training.max_swing = table_.valid() ? dp_max_voltage_swing(table_.count) : 3;
  dp_.training.source_tps4 = p_.info.version >= 10;
  dp_.sink = plan_.sink;
  // The PHY of 14+.
  phy_ = Cx0PortConfig{};
  phy_.port = c.port;
  phy_.output = pll_output();
  phy_.port_clock = plan_.port_clock;
  phy_.lanes = is_dp() ? plan_.lanes : uint8_t(4);
  phy_.reversal = c.lane_reversal;
  phy_.dp_alt = dp_alt;
  phy_.pin_assignment_d = pins == PinAssignment::D;
  phy_.tc_legacy = c.tc != 0xFF && p_.typec != nullptr && p_.typec->mode(c.tc) == TcMode::Legacy;
}

namespace {

bool plan_is_dp(const SklOutputPlan& plan) { return plan.drive == SklOutputKind::Dp || plan.drive == SklOutputKind::Edp; }

// 12.8.4: the CD clock one pipe's plan needs (one linear plane at the pixel rate) and the voltage level its port clock needs.
void plan_cdclk_need(const DisplayInfo& info, const SklOutputPlan& plan, uint32_t* need_khz, uint8_t* voltage) {
  CdclkPlaneLoad plane;
  CdclkPipeLoad load;
  load.pixel_rate_khz = plan.modeset.mode.clock_khz;
  load.planes = ArrayView<const CdclkPlaneLoad>(&plane, 1);
  load.dp_hbr2_4_lanes = plan_is_dp(plan) && plan.port_clock >= 540000 && plan.lanes == 4;
  *need_khz = cdclk_pipe_minimum(info, load);
  *voltage = ddi_min_voltage_level(info, plan.port_clock);
}

// The configuration for at least `need` kHz and `voltage` from the current one, for `pipes` active pipes. False when nothing fits.
bool cdclk_want(const DisplayInfo& info, const CdclkConfig& now, uint32_t need, uint8_t voltage, uint32_t pipes, CdclkConfig* want) {
  const uint32_t ref = now.ref_khz != 0 ? now.ref_khz : cdclk_reference_khz(info);
  const uint32_t vco = now.vco_khz != 0 ? now.vco_khz : 8100000;
  if (!cdclk_choose(info, ref, need > now.cdclk_khz ? need : now.cdclk_khz, pipes, vco, want)) [[unlikely]] return false;
  if (want->voltage < voltage) want->voltage = voltage;
  if (want->voltage < now.voltage) want->voltage = now.voltage;   // a raise never lowers the level another user asked for
  return true;
}

}  // namespace

OutputStatus skl_layout_cdclk(IntelDisplaySklCdclk& cdclk, const DisplayInfo& info, ArrayView<const SklOutputPlan> plans) {
  CdclkConfig now;
  if (cdclk.read_out(&now) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  uint32_t need = 0;
  uint8_t voltage = 0;
  for (const SklOutputPlan& plan : plans) {
    uint32_t n = 0;
    uint8_t v = 0;
    plan_cdclk_need(info, plan, &n, &v);
    need = n > need ? n : need;
    voltage = v > voltage ? v : voltage;
  }
  if (now.cdclk_khz >= need && now.voltage >= voltage) return OutputStatus::Ok;
  CdclkConfig want;
  if (!cdclk_want(info, now, need, voltage, uint32_t(plans.size()), &want)) [[unlikely]] return OutputStatus::CdClock;
  // No pipe runs: no synchronised divider change.
  if (cdclk.set(want, IntelDisplaySklCdclk::kNoPipe, uint8_t(plans.size())) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  return OutputStatus::Ok;
}

OutputStatus IntelDisplaySklOutput::raise_cdclk(uint8_t running_pipes) {
  CdclkConfig now;
  if (p_.cdclk.read_out(&now) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  uint32_t need = 0;
  uint8_t voltage = 0;
  plan_cdclk_need(p_.info, plan_, &need, &voltage);
  if (now.cdclk_khz >= need && now.voltage >= voltage) return OutputStatus::Ok;
  const uint32_t pipes = uint32_t(__builtin_popcount(running_pipes)) + 1u;
  CdclkConfig want;
  if (!cdclk_want(p_.info, now, need, voltage, pipes, &want)) [[unlikely]] return OutputStatus::CdClock;
  // A change the running pipes cannot ride through needs them off: this commit only lights its own pipe (12.8.5).
  if (running_pipes != 0 && !cdclk_change_without_modeset(p_.info, now, want)) [[unlikely]] return OutputStatus::CdClock;
  const uint8_t sync = running_pipes != 0 ? uint8_t(__builtin_ctz(running_pipes)) : IntelDisplaySklCdclk::kNoPipe;
  // `set` takes the pipe count (DG2's pcode word, 12.8.5), not the mask.
  if (p_.cdclk.set(want, sync, uint8_t(pipes)) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  cdclk_raised_ = true;
  return OutputStatus::Ok;
}

void IntelDisplaySklOutput::start(const SklOutputPlan& plan, const SklOutputLinks& links, uint8_t active_pipes, const SklPipeWidths& widths) {
  plan_ = plan;
  links_ = links;
  other_pipes_ = uint8_t(active_pipes & ~(1u << plan.pipe) & 0xFu);
  widths_ = widths;
  held_ = 0;
  cdclk_raised_ = false;
  tc_connected_ = false;
  pll_on_ = false;
  modeset_status_ = ModesetStatus::Ok;
  plane_status_ = PlaneStatus::Ok;
  hdmi_status_ = HdmiStatus::Ok;
  dp_status_ = DpPortStatus::Ok;
  training_ = DpTrainOutcome{};
  scdc_.reset();
  if (plan_.hdmi_scrambling && links_.ddc != nullptr) scdc_.emplace(*links_.ddc);
  if (!select_table(&table_)) table_ = BufTransView{};
  fill_port_configs();
}

PlaneStatus IntelDisplaySklOutput::show_plane() {
  PlaneState s;
  s.format = PixelFormat::Xrgb8888;
  s.modifier = Modifier::Linear;
  s.fb_width = plan_.fb_width, s.fb_height = plan_.fb_height, s.pitch = plan_.pitch;
  // The part of the framebuffer from (fb_x, fb_y) that the pipe shows (the device keeps the corner inside the framebuffer).
  const uint32_t room_w = plan_.fb_x < plan_.fb_width ? plan_.fb_width - plan_.fb_x : 0u;
  const uint32_t room_h = plan_.fb_y < plan_.fb_height ? plan_.fb_height - plan_.fb_y : 0u;
  s.src_x = plan_.fb_x, s.src_y = plan_.fb_y;
  s.src_w = plan_.modeset.mode.hdisplay < room_w ? plan_.modeset.mode.hdisplay : room_w;
  s.src_h = plan_.modeset.mode.vdisplay < room_h ? plan_.modeset.mode.vdisplay : room_h;
  s.pipe_width = plan_.modeset.mode.hdisplay;
  s.blend = BlendMode::None;
  s.surface = plan_.surface;
  return p_.planes.update(plan_.pipe, 0, s);
}

OutputStatus IntelDisplaySklOutput::adopt(const SklOutputPlan& plan, const SklOutputLinks& links, bool tc_held, uint8_t active_pipes,
                                          const SklPipeWidths& widths) {
  if (active_) [[unlikely]] disable();
  start(plan, links, active_pipes, widths);
  const auto ddi_io = +[](const DisplayInfo& info, uint8_t port, Domain* d) { return skl_ddi_io_domain(info, port, d); };
  if (!power_get(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, plan_.pipe, kHoldPipe) ||
      !power_get(+[](const DisplayInfo&, uint8_t t, Domain* d) { return skl_transcoder_domain(t, d); }, plan_.transcoder, kHoldTranscoder) ||
      !power_get(ddi_io, plan_.connector.port, kHoldIo)) [[unlikely]] {
    power_put(ddi_io, plan_.connector.port, kHoldIo);
    disable();
    return OutputStatus::PowerWell;
  }
  // 14+: the PHY layer learns the lanes the port's mode owns (12.6.5), as connect() would have told it.
  if (p_.info.version >= 14) {
    if (p_.lt != nullptr && p_.lt->is_lt(plan_.connector.port)) p_.lt->set_port_mode(plan_.connector.port, phy_.dp_alt, phy_.pin_assignment_d);
    else if (p_.cx0 != nullptr && p_.cx0->is_cx0(plan_.connector.port)) p_.cx0->set_port_mode(plan_.connector.port, phy_.dp_alt, phy_.pin_assignment_d);
  }
  if (!program_watermarks(plan_.pipe)) [[unlikely]] {
    power_put(ddi_io, plan_.connector.port, kHoldIo);
    disable();
    return OutputStatus::Watermarks;
  }
  plane_status_ = show_plane();
  if (plane_status_ != PlaneStatus::Ok) [[unlikely]] {
    power_put(ddi_io, plan_.connector.port, kHoldIo);
    disable();
    return OutputStatus::Plane;
  }
  tc_connected_ = tc_held;
  pll_on_ = true;
  active_ = true;
  return OutputStatus::Ok;
}

bool IntelDisplaySklOutput::retire(const SklOutputPlan& plan, bool tc_held) {
  if (active_) [[unlikely]] disable();
  start(plan, SklOutputLinks{}, 0, SklPipeWidths{});
  const auto ddi_io = +[](const DisplayInfo& info, uint8_t port, Domain* d) { return skl_ddi_io_domain(info, port, d); };
  if (!power_get(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, plan_.pipe, kHoldPipe) ||
      !power_get(+[](const DisplayInfo&, uint8_t t, Domain* d) { return skl_transcoder_domain(t, d); }, plan_.transcoder, kHoldTranscoder) ||
      !power_get(ddi_io, plan_.connector.port, kHoldIo)) [[unlikely]] {
    power_put(ddi_io, plan_.connector.port, kHoldIo);
    disable();
    return false;
  }
  tc_connected_ = tc_held;
  pll_on_ = true;
  active_ = true;
  disable();
  return true;
}

OutputStatus IntelDisplaySklOutput::enable(const SklOutputPlan& plan, const SklOutputLinks& links, uint8_t active_pipes, const SklPipeWidths& widths) {
  if (active_) [[unlikely]] disable();
  start(plan, links, active_pipes, widths);
  // The pipe's and the transcoder's wells first: the CD clock and the watermarks are written with the pipe powered.
  if (!power_get(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, plan_.pipe, kHoldPipe) ||
      !power_get(+[](const DisplayInfo&, uint8_t t, Domain* d) { return skl_transcoder_domain(t, d); }, plan_.transcoder, kHoldTranscoder))
      [[unlikely]] {
    disable();
    return OutputStatus::PowerWell;
  }
  // The other pipes of the set: for a layout of several pipes the caller raised the clock for all of them first (skl_layout_cdclk), so
  // this only changes it for a pipe lit beside pipes that already run, with them as the synchronised ones.
  if (const OutputStatus s = raise_cdclk(other_pipes_); s != OutputStatus::Ok) [[unlikely]] {
    disable();
    return s;
  }
  // 15.4: tell the punit what this commit needs before the planes change (14+).
  if (p_.pm_demand.supported()) {
    PmDemandState old_state = p_.pm_demand.hardware_state();
    PmDemandState want = old_state;
    const uint8_t pipes = uint8_t(__builtin_popcount(other_pipes_) + 1);
    if (want.active_pipes < pipes) want.active_pipes = pipes;
    const uint16_t ddi_mhz = uint16_t((plan_.port_clock + 999u) / 1000u);
    if (want.ddiclk_mhz < ddi_mhz) want.ddiclk_mhz = ddi_mhz;
    const uint8_t voltage = ddi_min_voltage_level(p_.info, plan_.port_clock);
    if (want.voltage_index < voltage) want.voltage_index = voltage;
    if (port_to_tc(p_.info, plan_.connector.port) == 0xFF && want.active_phys < 7) ++want.active_phys;
    if (p_.pm_demand.pre_update(old_state, want, true) != PmDemandStatus::Ok) [[unlikely]] {
      disable();
      return OutputStatus::CdClock;
    }
  }
  active_ = true;   // from here disable() runs the 12.1.3 teardown
  modeset_status_ = modeset_.enable(plan_.modeset);
  if (modeset_status_ != ModesetStatus::Ok) [[unlikely]] {
    active_ = false;
    disable();
    return OutputStatus::ModeSet;
  }
  // Step 7: the plane, its surface last (it arms the update with the watermarks and DBUF written before).
  plane_status_ = show_plane();
  if (plane_status_ != PlaneStatus::Ok) [[unlikely]] {
    disable();
    return OutputStatus::Plane;
  }
  if (p_.pm_demand.supported()) {
    PmDemandState now = p_.pm_demand.hardware_state();
    (void)p_.pm_demand.post_update(now, true);   // the state stays at least what pre_update asked: nothing to lower here
  }
  return OutputStatus::Ok;
}

void IntelDisplaySklOutput::disable() {
  if (active_) {
    modeset_.disable(plan_.modeset);
    active_ = false;
  }
  power_put(+[](const DisplayInfo&, uint8_t t, Domain* d) { return skl_transcoder_domain(t, d); }, plan_.transcoder, kHoldTranscoder);
  power_put(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, plan_.pipe, kHoldPipe);
  scdc_.reset();
}

PlaneStatus IntelDisplaySklOutput::flip(uint64_t surface) {
  if (!active_) [[unlikely]] return PlaneStatus::NoSuchPlane;
  plan_.surface = surface;
  return show_plane();
}

// --- IModesetSteps

bool IntelDisplaySklOutput::pipe_dmc_enable(uint8_t pipe) { return p_.dmc == nullptr || p_.dmc->enable_pipe(pipe); }

void IntelDisplaySklOutput::pipe_dmc_disable(uint8_t pipe) {
  if (p_.dmc != nullptr) (void)p_.dmc->disable_pipe(pipe);
}

bool IntelDisplaySklOutput::port_pre_pll() {
  // 12.7: a Type-C port's PHY is taken for the lanes the stream needs (Thunderbolt and legacy ports included: connect() knows its mode).
  tc_connected_ = false;
  const uint8_t tc = plan_.connector.tc;
  if (p_.typec == nullptr || tc == 0xFF) return true;
  if (p_.typec->connect(tc, is_dp() ? plan_.lanes : uint8_t(4)) != TcStatus::Ok) [[unlikely]] return false;
  tc_connected_ = true;
  fill_port_configs();   // the mode and pin assignment the connect found
  return true;
}

void IntelDisplaySklOutput::port_post_pll_disable() {
  if (tc_connected_) (void)p_.typec->disconnect(plan_.connector.tc);
  tc_connected_ = false;
}

bool IntelDisplaySklOutput::pll_enable() {
  pll_on_ = false;
  const uint8_t port = plan_.connector.port;
  if (p_.info.version >= 14) {
    // 12.6.5 / 12.6.6: the PLL is the PHY's; DDI_CLK_VALFREQ and the clock select are part of its sequence.
    if (p_.lt != nullptr && p_.lt->is_lt(port)) {
      pll_tables::LtState st;
      const bool ok = pll_output() == PllOutput::Hdmi ? (lt_state(PllOutput::Hdmi, plan_.port_clock, &st) || lt_hdmi_compute(plan_.port_clock, &st))
                                                      : lt_state(pll_output(), plan_.port_clock, &st);
      if (!ok || p_.lt->enable_pll(phy_, st) != Cx0Status::Ok) [[unlikely]] return false;
    } else if (p_.cx0 != nullptr && p_.cx0->is_cx0(port)) {
      if (dp_.link.thunderbolt) {
        if (p_.cx0->enable_tbt_clock(port, plan_.port_clock) != Cx0Status::Ok) [[unlikely]] return false;
      } else {
        Cx0PllState st;
        st.c20 = !p_.cx0->is_c10(port);
        const bool ok = st.c20 ? c20_state(p_.info, C20Variant{}, pll_output(), plan_.port_clock, &st.c20s)
                               : c10_state(pll_output(), plan_.port_clock, &st.c10);
        if (!ok || p_.cx0->enable_pll(phy_, st) != Cx0Status::Ok) [[unlikely]] return false;
      }
    } else {
      return false;   // a 14+ port without a message-bus PHY (DSI is not an output of this commit)
    }
    pll_on_ = true;
    return true;
  }
  PllRequest q;
  q.port = port;
  q.output = pll_output();
  q.port_clock = plan_.port_clock;
  q.tbt = dp_.link.thunderbolt;
  q.dp_alt = phy_.dp_alt;
  PllHwState state;
  uint32_t index = 0;
  if (p_.pll.compute(q, &state) != PllStatus::Ok || p_.pll.acquire(q, state, &index) != PllStatus::Ok) [[unlikely]] return false;
  pll_on_ = true;
  return true;
}

void IntelDisplaySklOutput::pll_disable() {
  if (!pll_on_) return;
  pll_on_ = false;
  const uint8_t port = plan_.connector.port;
  if (p_.info.version >= 14) {
    if (p_.lt != nullptr && p_.lt->is_lt(port)) (void)p_.lt->disable_pll(port);
    else if (dp_.link.thunderbolt && p_.cx0 != nullptr) (void)p_.cx0->disable_tbt_clock(port);
    else if (p_.cx0 != nullptr) (void)p_.cx0->disable_pll(port, pll_output());
    return;
  }
  (void)p_.pll.release(port);
}

bool IntelDisplaySklOutput::port_pre_enable() {
  if (!is_dp()) return true;   // HDMI's whole port sequence follows the timings (12.5.6): port_enable()
  if (links_.aux == nullptr || !table_.valid()) [[unlikely]] return false;
  SignalLevelRequest levels;
  levels.port = plan_.connector.port;
  levels.output = ddi_output(plan_.drive);
  levels.port_clock = plan_.port_clock;
  levels.lanes = plan_.lanes;
  levels.thunderbolt = dp_.link.thunderbolt;
  const auto children = p_.vbt.children();
  const VbtChild* child = plan_.connector.child < children.size() ? &children[plan_.connector.child] : nullptr;
  levels.vbt_iboost = child != nullptr && child->iboost;
  levels.vbt_iboost_value = child != nullptr ? child->dp_iboost : 0;
  IPhyLevels* phy = p_.info.version >= 14 ? (p_.lt != nullptr && p_.lt->is_lt(plan_.connector.port) ? static_cast<IPhyLevels*>(p_.lt)
                                                                                                      : static_cast<IPhyLevels*>(p_.cx0))
                                          : nullptr;
  IntelDisplaySklDpPort port(p_.ddi, p_.levels, *links_.aux, p_.time, p_.info);
  dp_status_ = port.enable_link(dp_, table_, levels, *this, phy, &training_);
  return dp_status_ == DpPortStatus::Ok;
}

void IntelDisplaySklOutput::port_post_disable() {
  if (!is_dp() || links_.aux == nullptr) return;
  IntelDisplaySklDpPort port(p_.ddi, p_.levels, *links_.aux, p_.time, p_.info);
  port.disable_link(dp_, *this);
}

bool IntelDisplaySklOutput::pipe_setup(uint8_t pipe) {
  // 12.9.1: WM_LINETIME, then the plane's watermarks and DBUF range (they latch with the plane's surface write in step 7).
  const uint32_t htotal = plan_.modeset.mode.htotal, rate = plan_.modeset.mode.clock_khz;
  p_.r.write32(reg::WmLinetime(pipe), wm_linetime_value(p_.wm, htotal, rate));
  return program_watermarks(pipe);
}

bool IntelDisplaySklOutput::program_watermarks(uint8_t pipe) {
  const ModeTiming& m = plan_.modeset.mode;
  WmPipeInput in;
  in.htotal = m.htotal;
  in.pixel_rate_khz = m.clock_khz;
  in.mode_clock_khz = m.clock_khz;
  const uint8_t active = uint8_t(other_pipes_ | (1u << pipe));
  in.active_pipes = uint8_t(__builtin_popcount(active));
  // 12.9.5: the weights of the final set (every pipe of it, so that each pipe's range is its share of the same split).
  uint16_t widths[4] = {};
  for (uint32_t i = 0; i < 4; ++i) widths[i] = ((other_pipes_ >> i) & 1u) ? widths_.w[i] : uint16_t(0);
  widths[pipe] = uint16_t(m.hdisplay);
  if (!dbuf_pipe_range(p_.info, active, false, widths, pipe, &in.range)) [[unlikely]] return false;
  // 12.9.5: the slices the set needs are powered before the plane update (S1 stays on; the others already on stay on: a pipe that
  // runs beside this one may use them until its own update); the pipe's DBOX credits for the set (11+).
  if (p_.info.version >= 11) {
    const uint8_t have = p_.dbuf.enabled_slices();
    const uint8_t need = dbuf_slices_needed(p_.info, active, false);
    if ((need & ~have) != 0 && p_.dbuf.set_slices(uint8_t(have | need)) != DbufStatus::Ok) [[unlikely]] return false;
    p_.r.write32(reg::PipeMbusDboxCtl(pipe), dbuf_dbox_value(p_.info, active, false, pipe));
  }
  in.planes = p_.info.planes_per_pipe[pipe];
  WmPlaneInput& plane = in.plane[0];
  plane.enabled = true;
  const uint32_t room_w = plan_.fb_x < plan_.fb_width ? plan_.fb_width - plan_.fb_x : 0u;
  const uint32_t room_h = plan_.fb_y < plan_.fb_height ? plan_.fb_height - plan_.fb_y : 0u;
  plane.desc.width = m.hdisplay < room_w ? m.hdisplay : room_w;
  plane.desc.pixel_rate_khz = m.clock_khz;
  plane.desc.cpp = 4;
  plane.desc.tiling = WmTiling::Linear;
  plane.data_rate = uint64_t(plane.desc.width) * (m.vdisplay < room_h ? m.vdisplay : room_h) * 4u;
  in.prefill.vblank_lines = m.vtotal - m.vdisplay;
  if (wm_compute_pipe(p_.wm, in, &wm_) != WmStatus::Ok) [[unlikely]] return false;
  for (uint8_t i = 0; i < p_.info.planes_per_pipe[pipe] && i < kWmMaxPlanes; ++i) wm_write_plane(p_.r, p_.wm, pipe, i, wm_, false);
  wm_write_cursor(p_.r, p_.wm, pipe, wm_, false);
  return true;
}

void IntelDisplaySklOutput::pipe_teardown(uint8_t pipe) {
  p_.r.write32(reg::WmLinetime(pipe), 0);
  // The pipe's planes give their DBUF back (PLANE_BUF_CFG 0 latches with the plane disable).
  wm_ = WmPipeResult{};
  for (uint8_t i = 0; i < p_.info.planes_per_pipe[pipe] && i < kWmMaxPlanes; ++i) wm_write_plane(p_.r, p_.wm, pipe, i, wm_, false);
}

bool IntelDisplaySklOutput::port_enable() {
  if (!is_dp()) {
    if (!table_.valid()) [[unlikely]] return false;
    IPhyLevels* phy = p_.info.version >= 14 ? (p_.lt != nullptr && p_.lt->is_lt(plan_.connector.port) ? static_cast<IPhyLevels*>(p_.lt)
                                                                                                        : static_cast<IPhyLevels*>(p_.cx0))
                                            : nullptr;
    hdmi_status_ = p_.hdmi.enable(hdmi_, table_, *this, scdc_.has_value() ? &*scdc_ : nullptr, phy);
    // A sink that never reports scrambling shows nothing, but everything is on: report it and keep the output (12.5.6).
    return hdmi_status_ == HdmiStatus::Ok || hdmi_status_ == HdmiStatus::ScramblingNotLive;
  }
  // The transcoder side of 12.5.2 (the link is trained).
  uint32_t ctl = 0, ctl2 = 0;
  if (trans_ddi_func_ctl(p_.info, dp_.func, &ctl, &ctl2) != FuncCtlStatus::Ok) [[unlikely]] {
    dp_status_ = DpPortStatus::FuncCtl;
    return false;
  }
  p_.ddi.write_msa_misc(plan_.transcoder, dp_.msa_misc);
  p_.ddi.write_func_ctl(plan_.transcoder, ctl | kTransDdiFuncEnable, ctl2);
  if (!transcoder_enable(ctl | kTransDdiFuncEnable)) [[unlikely]] {
    p_.ddi.write_func_ctl(plan_.transcoder, 0, 0);
    dp_status_ = DpPortStatus::Transcoder;
    return false;
  }
  if (!stream_extras(true)) [[unlikely]] {
    transcoder_disable();
    p_.ddi.write_func_ctl(plan_.transcoder, 0, 0);
    dp_status_ = DpPortStatus::StreamExtras;
    return false;
  }
  return true;
}

void IntelDisplaySklOutput::port_disable() {
  if (!is_dp()) {
    p_.hdmi.disable(hdmi_, *this, scdc_.has_value() ? &*scdc_ : nullptr);
    return;
  }
  (void)stream_extras(false);
  transcoder_disable();
  p_.ddi.write_func_ctl(plan_.transcoder, 0, 0);
}

void IntelDisplaySklOutput::planes_disable(uint8_t pipe) {
  for (uint8_t i = 0; i < p_.info.planes_per_pipe[pipe]; ++i) p_.planes.disable(pipe, i);
  p_.planes.cursor_disable(pipe);
}

// --- IDdiHooks

bool IntelDisplaySklOutput::panel_power(bool on) {
  if (plan_.drive != SklOutputKind::Edp || p_.pps == nullptr) return true;   // no sequencer: the panel's power is not switchable here
  if (on) return p_.pps->panel_on() == PpsStatus::Ok;
  (void)p_.pps->panel_off();
  return true;
}

bool IntelDisplaySklOutput::route_clock(bool on) {
  if (p_.info.version >= 14) return true;   // the PHY's PLL sequence selected the DDI clock (12.6.5 step 8)
  const PllStatus s = on ? p_.pll.route(plan_.connector.port) : p_.pll.unroute(plan_.connector.port);
  return !on || s == PllStatus::Ok;
}

bool IntelDisplaySklOutput::io_power(bool on) {
  const auto ddi_io = +[](const DisplayInfo& info, uint8_t port, Domain* d) { return skl_ddi_io_domain(info, port, d); };
  if (on) return power_get(ddi_io, plan_.connector.port, kHoldIo);
  power_put(ddi_io, plan_.connector.port, kHoldIo);
  return true;
}

bool IntelDisplaySklOutput::trans_clock(bool on) {
  if (plan_.transcoder > kTranscoderD) return true;   // transcoder EDP has no TRANS_CLK_SEL: it runs from port A's clock
  const PllStatus s = on ? p_.pll.select_transcoder_clock(plan_.transcoder, plan_.connector.port) : p_.pll.clear_transcoder_clock(plan_.transcoder);
  return !on || s == PllStatus::Ok;
}

bool IntelDisplaySklOutput::lane_power_up() {
  const uint8_t phy = port_to_phy(p_.info, plan_.connector.port);
  const uint32_t lanes = is_dp() ? plan_.lanes : 4u;
  return p_.combo.power_down_lanes(phy, lanes, plan_.connector.lane_reversal, false);
}

bool IntelDisplaySklOutput::sdp_lines() {
  // 12.16.6: without Adaptive-Sync the version 35 common line is the guard band - 1; the other versions take nothing then.
  const uint32_t guardband = plan_.modeset.mode.vtotal - plan_.modeset.mode.vdisplay;
  const DipStatus s = p_.dip.set_transmission_lines(plan_.transcoder, false, 0, guardband);
  return s == DipStatus::Ok || s == DipStatus::NotOnThisVersion;
}

bool IntelDisplaySklOutput::transcoder_enable(uint32_t func_ctl) {
  TranscoderEnable e;
  e.ddi_func_ctl = func_ctl;
  e.dp = is_dp();
  return p_.transcoder.enable(plan_.pipe, plan_.transcoder, e) == TranscoderStatus::Ok;
}

void IntelDisplaySklOutput::transcoder_disable() { (void)p_.transcoder.disable(plan_.pipe, plan_.transcoder); }

bool IntelDisplaySklOutput::stream_extras(bool on) {
  if (!on) {
    if (plan_.drive == SklOutputKind::Edp && p_.backlight != nullptr) {
      p_.backlight->disable();
      if (p_.pps != nullptr) p_.pps->backlight_off();
    }
    if (plan_.hdmi_infoframes) (void)p_.dip.disable_all(plan_.transcoder);
    return true;
  }
  if (plan_.hdmi_infoframes) {
    // CTA-861 AVI InfoFrame version 2: RGB, no active-format or bar data, picture aspect "no data", same-as-picture active format,
    // default quantisation, VIC 0 (the timing is not a CTA one: the EDID's own).
    const uint8_t payload[13] = {0x00, 0x08, 0x00, 0x00, 0x00};
    uint8_t packet[32] = {};
    uint32_t length = 0;
    if (!pack_hdmi_infoframe(0x82, 2, ConstByteView(payload, sizeof(payload)), ByteView(packet, sizeof(packet)), &length)) [[unlikely]] return false;
    if (p_.dip.write(plan_.transcoder, DipType::Avi, ConstByteView(packet, length)) != DipStatus::Ok) [[unlikely]] return false;
    // GCP: 24 bpp, default phase, not muted (written so that a sink that saw deep colour from the firmware returns to 8 bpc).
    const uint32_t gcp = IntelDisplaySklDip::gcp_value(24, false, false, false);
    const uint8_t gcp_bytes[4] = {uint8_t(gcp), uint8_t(gcp >> 8), uint8_t(gcp >> 16), uint8_t(gcp >> 24)};
    if (p_.dip.write(plan_.transcoder, DipType::Gcp, ConstByteView(gcp_bytes, 4)) != DipStatus::Ok) [[unlikely]] return false;
  }
  if (plan_.drive == SklOutputKind::Edp && p_.backlight != nullptr) {
    if (p_.pps != nullptr) p_.pps->backlight_on();
    p_.backlight->enable(plan_.pipe, 255, 255);
  }
  return true;
}

}  // namespace hardware::intel_display_skl
