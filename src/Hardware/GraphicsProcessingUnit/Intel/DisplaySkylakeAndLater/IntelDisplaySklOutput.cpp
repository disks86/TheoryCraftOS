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
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSnpsPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {

namespace {

using power::Domain;

// The power domains an output holds (bits of held_).
constexpr uint32_t kHoldPipe = 1u << 0, kHoldTranscoder = 1u << 1, kHoldIo = 1u << 2, kHoldAux = 1u << 3;
// The secondary pipes of a joined set: pipe + 1 at bit 4, pipe + 2 at bit 5, pipe + 3 at bit 6.
constexpr uint32_t kHoldJoined = 1u << 4;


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
    case SklOutputKind::Dsi: break;   // never a DDI commit's (IntelDisplaySklDsiPanel)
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

bool skl_psr_vsc_header(PsrMode mode, uint8_t out[4]) {
  // HB0 0 (the SDP id), HB1 7 (VSC), HB2 the revision, HB3 the number of valid data bytes.
  uint8_t revision = 0, length = 0;
  switch (mode) {
    case PsrMode::None: return false;
    case PsrMode::Psr1: revision = 0x02, length = 0x08; break;
    case PsrMode::Psr2: revision = 0x04, length = 0x0E; break;
    case PsrMode::PanelReplay: revision = 0x06, length = 0x10; break;
  }
  out[0] = 0x00, out[1] = 0x07, out[2] = revision, out[3] = length;
  return true;
}

// ------------------------------------------------------------------ the commit

PllOutput IntelDisplaySklOutput::pll_output() const {
  switch (plan_.drive) {
    case SklOutputKind::Edp: return PllOutput::Edp;
    case SklOutputKind::Dp: return PllOutput::Dp;
    case SklOutputKind::Hdmi:
    case SklOutputKind::Dvi: return PllOutput::Hdmi;
    case SklOutputKind::Dsi: return PllOutput::Dsi;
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
  dp_.link.enhanced_framing = plan_.sink.enhanced_framing && !plan_.uhbr;   // SST 8b/10b only
  dp_.link.uhbr = plan_.uhbr;
  dp_.link.thunderbolt = tbt;
  dp_.link.buf_ctl = buf_ctl;
  dp_.link.lanes = plan_.lanes;
  dp_.link.lane_reversal = c.lane_reversal;
  dp_.func.transcoder = plan_.transcoder;
  dp_.func.port = c.port;
  dp_.func.mode = plan_.uhbr ? DdiMode::Dp128b132b : DdiMode::DpSst;
  dp_.func.mst_master = plan_.transcoder;   // 128b/132b SST: the transcoder is its own master (12.5.1)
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
  dp_.fec = plan_.fec;
  dp_.dsc = plan_.dsc;
  dp_.edp_mso = plan_.drive == SklOutputKind::Edp && plan_.modeset.mso_links > 1;
  dp_.uhbr_slots = plan_.uhbr_slots;
  (void)msa_misc_value(plan_.bpc, MsaColor::RgbFull, false, &dp_.msa_misc);   // 8 bpc RGB is always encodable
  dp_.training.port_clock = plan_.port_clock;
  dp_.training.lanes = plan_.lanes;
  for (uint32_t i = 0; i < plan_.sink.edp_rate_count; ++i) {
    if (plan_.drive == SklOutputKind::Edp && plan_.sink.edp_rates[i] == plan_.port_clock) dp_.training.rate_index = uint8_t(i);
  }
  dp_.training.enhanced_framing = plan_.sink.enhanced_framing && !plan_.uhbr;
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

OutputStatus skl_layout_cdclk(IntelDisplaySklCdclk& cdclk, const DisplayInfo& info, ArrayView<const SklOutputPlan> plans, bool mbus_joined) {
  CdclkConfig now;
  if (cdclk.read_out(&now) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  uint32_t need = 0;
  uint8_t voltage = 0;
  for (const SklOutputPlan& plan : plans) {
    uint32_t n = 0;
    uint8_t v = 0;
    skl_plan_cdclk_need(info, plan, &n, &v);
    need = n > need ? n : need;
    voltage = v > voltage ? v : voltage;
  }
  if (now.cdclk_khz >= need && now.voltage >= voltage) return OutputStatus::Ok;
  CdclkConfig want;
  if (!cdclk_want(info, now, need, voltage, uint32_t(plans.size()), &want)) [[unlikely]] return OutputStatus::CdClock;
  // No pipe runs: no synchronised divider change.
  if (cdclk.set(want, IntelDisplaySklCdclk::kNoPipe, uint8_t(plans.size()), mbus_joined) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  return OutputStatus::Ok;
}

OutputStatus IntelDisplaySklOutput::raise_cdclk(uint8_t running_pipes) {
  CdclkConfig now;
  if (p_.cdclk.read_out(&now) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  uint32_t need = 0;
  uint8_t voltage = 0;
  skl_plan_cdclk_need(p_.info, plan_, &need, &voltage);
  if (now.cdclk_khz >= need && now.voltage >= voltage) return OutputStatus::Ok;
  const uint32_t pipes = uint32_t(__builtin_popcount(running_pipes)) + plan_.pipes();
  CdclkConfig want;
  if (!cdclk_want(p_.info, now, need, voltage, pipes, &want)) [[unlikely]] return OutputStatus::CdClock;
  // A change the running pipes cannot ride through needs them off: this commit only lights its own pipe (12.8.5).
  if (running_pipes != 0 && !cdclk_change_without_modeset(p_.info, now, want)) [[unlikely]] return OutputStatus::CdClock;
  const uint8_t sync = running_pipes != 0 ? uint8_t(__builtin_ctz(running_pipes)) : IntelDisplaySklCdclk::kNoPipe;
  // `set` takes the pipe count (DG2's pcode word, 12.8.5), not the mask.
  if (p_.cdclk.set(want, sync, uint8_t(pipes), widths_.mbus_joined) != CdclkStatus::Ok) [[unlikely]] return OutputStatus::CdClock;
  cdclk_raised_ = true;
  return OutputStatus::Ok;
}

void IntelDisplaySklOutput::start(const SklOutputPlan& plan, const SklOutputLinks& links, uint8_t active_pipes, const SklPipeWidths& widths) {
  plan_ = plan;
  links_ = links;
  other_pipes_ = uint8_t(active_pipes & ~plan.pipe_mask() & 0xFu);
  widths_ = widths;
  held_ = 0;
  cdclk_raised_ = false;
  dsc_power_ = false;
  sink_dsc_ = false;
  dsc_pipes_ = 0;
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

IntelDisplaySklOutput::Slice IntelDisplaySklOutput::slice(uint8_t index) const {
  // A joined set: pipe `index` of it shows the index-th vertical slice of the picture (12.1.4); the part of the framebuffer from
  // (fb_x, fb_y) inside the framebuffer (the device keeps the corner inside it).
  Slice sl;
  sl.pipe_width = plan_.modeset.src_width != 0 ? plan_.modeset.src_width : plan_.modeset.mode.hdisplay;
  const uint64_t x = uint64_t(plan_.fb_x) + uint64_t(sl.pipe_width) * index;
  sl.x = x < plan_.fb_width ? uint32_t(x) : plan_.fb_width;
  sl.y = plan_.fb_y < plan_.fb_height ? plan_.fb_y : plan_.fb_height;
  const uint32_t room_w = plan_.fb_width - sl.x, room_h = plan_.fb_height - sl.y;
  sl.width = sl.pipe_width < room_w ? sl.pipe_width : room_w;
  sl.height = plan_.modeset.mode.vdisplay < room_h ? plan_.modeset.mode.vdisplay : room_h;
  return sl;
}

PlaneStatus IntelDisplaySklOutput::show_plane() {
  // The secondary pipes first: the primary's surface write is the last arming write of the set.
  for (uint32_t i = plan_.pipes(); i-- > 0;) {
    const Slice sl = slice(uint8_t(i));
    PlaneState s;
    s.format = PixelFormat::Xrgb8888;
    s.modifier = Modifier::Linear;
    s.fb_width = plan_.fb_width, s.fb_height = plan_.fb_height, s.pitch = plan_.pitch;
    s.src_x = sl.x, s.src_y = sl.y;
    s.src_w = sl.width, s.src_h = sl.height;
    s.pipe_width = sl.pipe_width;
    s.blend = BlendMode::None;
    s.surface = plan_.surface;
    const PlaneStatus st = p_.planes.update(uint8_t(plan_.pipe + i), 0, s);
    if (st != PlaneStatus::Ok) [[unlikely]] return st;
  }
  return PlaneStatus::Ok;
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

bool IntelDisplaySklOutput::retire(const SklOutputPlan& plan, bool tc_held, const SklOutputLinks& links, const SklFirmwareStream& firmware) {
  if (active_) [[unlikely]] disable();
  start(plan, links, 0, SklPipeWidths{});
  const auto ddi_io = +[](const DisplayInfo& info, uint8_t port, Domain* d) { return skl_ddi_io_domain(info, port, d); };
  const auto pipe_domain = +[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); };
  bool ok = power_get(pipe_domain, plan_.pipe, kHoldPipe) &&
            power_get(+[](const DisplayInfo&, uint8_t t, Domain* d) { return skl_transcoder_domain(t, d); }, plan_.transcoder, kHoldTranscoder) &&
            power_get(ddi_io, plan_.connector.port, kHoldIo);
  for (uint32_t i = 1; ok && i < plan_.pipes(); ++i) ok = power_get(pipe_domain, uint8_t(plan_.pipe + i), kHoldJoined << (i - 1));
  if (!ok) [[unlikely]] {
    power_put(ddi_io, plan_.connector.port, kHoldIo);
    disable();
    return false;
  }
  retiring_ = firmware;
  if (firmware.mst) {
    // 12.5.5: the stream's payload and ACT go through the master's DP_TP_CTL, and the port's link runs in MST mode.
    dp_.link.mst = true;
    dp_.link.transcoder = firmware.master;
  }
  // A compressed joined set: every engine of its pipes (DSS_CTL2 and the PPS registers; an engine already off stays off).
  if (plan_.dsc) dsc_pipes_ = uint8_t((1u << plan_.pipes()) - 1u);
  // The port's PLL and Type-C PHY belong to the last stream on it.
  tc_connected_ = tc_held && !firmware.keep_port;
  pll_on_ = !firmware.keep_port;
  active_ = true;
  disable();
  power_put(ddi_io, plan_.connector.port, kHoldIo);   // a kept port's link (and so io_power(false)) was left alone
  retiring_ = SklFirmwareStream{};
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
  for (uint32_t i = 1; i < plan_.pipes(); ++i) {
    if (!power_get(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, uint8_t(plan_.pipe + i),
                   kHoldJoined << (i - 1))) [[unlikely]] {
      disable();
      return OutputStatus::PowerWell;
    }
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
    const uint8_t pipes = uint8_t(__builtin_popcount(other_pipes_) + plan_.pipes());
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
  stop_psr();   // 12.11.3: self refresh off before the pipe's planes and the link go
  if (active_) {
    modeset_.disable(plan_.modeset);
    active_ = false;
  }
  power_put(+[](const DisplayInfo&, uint8_t t, Domain* d) { return skl_transcoder_domain(t, d); }, plan_.transcoder, kHoldTranscoder);
  for (uint32_t i = 3; i >= 1; --i) {
    power_put(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, uint8_t(plan_.pipe + i),
              kHoldJoined << (i - 1));
  }
  power_put(+[](const DisplayInfo&, uint8_t pipe, Domain* d) { return skl_pipe_domain(pipe, d); }, plan_.pipe, kHoldPipe);
  scdc_.reset();
}

PlaneStatus IntelDisplaySklOutput::flip(uint64_t surface) {
  if (!active_) [[unlikely]] return PlaneStatus::NoSuchPlane;
  // 12.11.3: before a pipe update the PSR state leaves deep sleep (a time-out only delays the update's latch).
  if (psr_.has_value()) (void)psr_->wait_for_update();
  plan_.surface = surface;
  // A new surface changes every line: with selective fetch the update is a full one (12.11.4), armed by the plane's surface write.
  if (sf_on_) (void)sf_commit(nullptr, false);   // a full update never fails to compute
  const PlaneStatus st = show_plane();
  if (st == PlaneStatus::Ok) frame_change();
  return st;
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
  if (dp_status_ != DpPortStatus::Ok && sink_dsc_) [[unlikely]] {
    (void)dsc_sink_enable(*links_.aux, false);
    sink_dsc_ = false;
  }
  if (dp_status_ != DpPortStatus::Ok && dp_.edp_mso) [[unlikely]] mso_clear();
  return dp_status_ == DpPortStatus::Ok;
}

void IntelDisplaySklOutput::port_post_disable() {
  if (retiring_.keep_port) return;   // another firmware stream still runs on the port
  alpm_port_off();
  if (!is_dp()) return;
  // Without an AUX channel (a retired firmware port no connector names) the sink is not told; the source side still goes down.
  IDpcdAux& aux = links_.aux != nullptr ? *links_.aux : static_cast<IDpcdAux&>(no_aux_);
  // MST (12.5.5): the last stream clears the sink's whole payload table (VC id 0, slot 0, 63 slots: the DisplayPort standard's
  // "clear the table") before the link goes down with MST mode off.
  if (retiring_.mst) (void)dpcd_write_payload(aux, p_.time, 0, 0, 0x3F);
  IntelDisplaySklDpPort port(p_.ddi, p_.levels, aux, p_.time, p_.info);
  port.disable_link(dp_, *this);
  if (dp_.edp_mso) mso_clear();
  // 12.10.4: the sink's decompression off after the link is.
  if (sink_dsc_) (void)dsc_sink_enable(aux, false);
  sink_dsc_ = false;
}

bool IntelDisplaySklOutput::dsc_domain(Domain* out) const {
  // 12.10.1: the version 11 transcoder-level engines and the pipe A engine of version 12 (not Rocket Lake) are in the VDSC PW2 domain;
  // the other per-pipe engines are in their pipe's well (held already).
  const bool transcoder_engines = p_.dsc != nullptr && p_.dsc->transcoder_engines(plan_.transcoder);
  const bool pipe_a_v12 = p_.info.version == 12 && p_.info.platform != Platform::RocketLake && plan_.pipe == kPipeA;
  if (!transcoder_engines && !pipe_a_v12) return false;
  *out = Domain::TranscoderVdscPw2;
  return true;
}

bool IntelDisplaySklOutput::dsc_enable() {
  if (!plan_.dsc) return true;
  if (p_.dsc == nullptr) [[unlikely]] return false;
  Domain d;
  if (dsc_domain(&d)) {
    if (p_.wells.get(d) != PowerWellStatus::Ok) [[unlikely]] return false;
    dsc_power_ = true;
  }
  // 12.10.4: every pipe of the set, the PPS and RC registers, then DSS_CTL2 and the small joiner bit (the big/ultra joiner bits follow
  // in IntelDisplaySklTranscoder::write_joiner).
  for (uint32_t i = 0; i < plan_.pipes(); ++i) {
    if (p_.dsc->enable(uint8_t(plan_.pipe + i), plan_.transcoder, plan_.dsc_config) != DscStatus::Ok) [[unlikely]] {
      dsc_disable();
      return false;
    }
    dsc_pipes_ = uint8_t(dsc_pipes_ | (1u << i));
  }
  return true;
}

void IntelDisplaySklOutput::dsc_disable() {
  if (p_.dsc != nullptr) {
    for (uint32_t i = 0; i < 4; ++i) {
      if (dsc_pipes_ & (1u << i)) p_.dsc->disable(uint8_t(plan_.pipe + i), plan_.transcoder);
    }
  }
  dsc_pipes_ = 0;
  Domain d;
  if (dsc_power_ && dsc_domain(&d)) (void)p_.wells.put(d);
  dsc_power_ = false;
}

bool IntelDisplaySklOutput::sink_setup() {
  // 12.10.4: the sink decompresses from before link training (after D0 and FEC_READY of 12.5.2 step 4).
  if (!plan_.dsc || !is_dp()) return true;
  if (links_.aux == nullptr || !dsc_sink_enable(*links_.aux, true)) [[unlikely]] return false;
  sink_dsc_ = true;
  return true;
}

bool IntelDisplaySklOutput::dsc_pps() {
  // 12.10.4 / 12.16.6: the VESA PPS to the sink as a PPS SDP.
  if (!plan_.dsc) return true;
  uint8_t sdp[kDscPpsSdpBytes] = {};
  if (!dsc_pps_sdp(plan_.dsc_config, ArrayView<uint8_t>(sdp, sizeof(sdp)))) [[unlikely]] return false;
  return p_.dip.write(plan_.transcoder, DipType::Pps, ConstByteView(sdp, sizeof(sdp))) == DipStatus::Ok;
}

bool IntelDisplaySklOutput::uhbr_payload(bool on) {
  // 12.5.2, 128b/132b SST: the sink's payload table (VC 1 from slot 0) is written by the port's pre-enable; here the source side:
  // clear ACT sent, VC_PAYLOAD_ALLOC, wait for ACT sent, then the sink's ACT handled. Off: the sink's table cleared, then the source.
  if (on) {
    return links_.aux != nullptr && p_.ddi.vc_payload(plan_.transcoder, dp_.link, true) == DdiStatus::Ok && dpcd_wait_act_handled(*links_.aux, p_.time);
  }
  if (links_.aux != nullptr) (void)dpcd_write_payload(*links_.aux, p_.time, 1, 0, 0);
  (void)p_.ddi.vc_payload(plan_.transcoder, dp_.link, false);
  return true;
}

bool IntelDisplaySklOutput::pipe_setup(uint8_t pipe) {
  // 12.9.1: WM_LINETIME, then the plane's watermarks and DBUF range (they latch with the plane's surface write in step 7).
  const uint32_t htotal = plan_.modeset.mode.htotal, rate = plan_.modeset.mode.clock_khz;
  p_.r.write32(reg::WmLinetime(pipe), wm_linetime_value(p_.wm, htotal, rate));
  return program_watermarks(pipe);
}

bool IntelDisplaySklOutput::program_watermarks(uint8_t pipe) {
  const ModeTiming& m = plan_.modeset.mode;
  if (pipe < plan_.pipe || pipe >= plan_.pipe + plan_.pipes()) [[unlikely]] return false;
  const Slice sl = slice(uint8_t(pipe - plan_.pipe));
  // A pipe of a joined set handles its slice of every line in the line time: its share of the pixel rate (12.10.4).
  const uint32_t pipes = plan_.pipes();
  const uint32_t rate = (m.clock_khz + pipes - 1u) / pipes;
  WmPipeInput in;
  in.htotal = (m.htotal + pipes - 1u) / pipes;
  in.pixel_rate_khz = rate;
  in.mode_clock_khz = rate;
  const uint8_t active = uint8_t(other_pipes_ | plan_.pipe_mask());
  in.active_pipes = uint8_t(__builtin_popcount(active));
  // 12.9.5: the weights of the final set (every pipe of it, so that each pipe's range is its share of the same split).
  uint16_t widths[4] = {};
  for (uint32_t i = 0; i < 4; ++i) widths[i] = ((other_pipes_ >> i) & 1u) ? widths_.w[i] : uint16_t(0);
  for (uint32_t i = 0; i < pipes && plan_.pipe + i < 4; ++i) widths[plan_.pipe + i] = uint16_t(sl.pipe_width);
  const bool joined = widths_.mbus_joined;
  if (!dbuf_pipe_range(p_.info, active, joined, widths, pipe, &in.range)) [[unlikely]] return false;
  // 12.9.5: the slices the set needs are powered before the plane update (S1 stays on; the others already on stay on: a pipe that
  // runs beside this one may use them until its own update); the pipe's DBOX credits for the set (11+).
  if (p_.info.version >= 11) {
    const uint8_t have = p_.dbuf.enabled_slices();
    const uint8_t need = dbuf_slices_needed(p_.info, active, joined);
    if ((need & ~have) != 0 && p_.dbuf.set_slices(uint8_t(have | need)) != DbufStatus::Ok) [[unlikely]] return false;
    p_.r.write32(reg::PipeMbusDboxCtl(pipe), dbuf_dbox_value(p_.info, active, joined, pipe));
  }
  in.planes = p_.info.planes_per_pipe[pipe];
  WmPlaneInput& plane = in.plane[0];
  plane.enabled = true;
  plane.desc.width = sl.width;
  plane.desc.pixel_rate_khz = rate;
  plane.desc.cpp = 4;
  plane.desc.tiling = WmTiling::Linear;
  plane.data_rate = uint64_t(sl.width) * sl.height * 4u;
  in.prefill.vblank_lines = m.vtotal - m.vdisplay;
  in.prefill.dsc = plan_.dsc;   // 12.9.3: DSC adds 1.5 lines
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
  // 12.5.2 transcoder side: 128b/132b VFREQ, TRANS_DDI_FUNC_CTL, VRR, the 128b/132b payload and ACT, TRANSCONF, the FEC status, then
  // the stream extras.
  if (plan_.uhbr) p_.ddi.write_dp2(plan_.transcoder, true, dp_.pixel_clock_hz);
  p_.ddi.write_msa_misc(plan_.transcoder, dp_.msa_misc);
  p_.ddi.write_func_ctl(plan_.transcoder, ctl | kTransDdiFuncEnable, ctl2);
  const auto fail = [&](DpPortStatus status, bool payload, bool transcoder) {
    if (transcoder) transcoder_disable();
    if (payload) (void)uhbr_payload(false);
    (void)vrr(false);
    p_.ddi.write_func_ctl(plan_.transcoder, 0, 0);
    dp_status_ = status;
    return false;
  };
  if (!vrr(true)) [[unlikely]] return fail(DpPortStatus::Vrr, false, false);
  if (plan_.uhbr && !uhbr_payload(true)) [[unlikely]] return fail(DpPortStatus::Act, true, false);
  if (!transcoder_enable(ctl | kTransDdiFuncEnable)) [[unlikely]] return fail(DpPortStatus::Transcoder, plan_.uhbr, false);
  if (plan_.fec && p_.info.version < 30 && p_.ddi.wait_fec(dp_.link, true) != DdiStatus::Ok) [[unlikely]] {
    return fail(DpPortStatus::Fec, plan_.uhbr, true);
  }
  if (!stream_extras(true)) [[unlikely]] return fail(DpPortStatus::StreamExtras, plan_.uhbr, true);
  return true;
}

void IntelDisplaySklOutput::port_disable() {
  if (!is_dp()) {
    p_.hdmi.disable(hdmi_, *this, scdc_.has_value() ? &*scdc_ : nullptr);
    return;
  }
  (void)stream_extras(false);
  transcoder_disable();
  if (retiring_.mst) (void)p_.ddi.vc_payload(plan_.transcoder, dp_.link, false);   // 12.5.5: VC_PAYLOAD_ALLOC off, ACT
  else if (plan_.uhbr) (void)uhbr_payload(false);
  (void)vrr(false);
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

// eDP MSO (12.5.2, 12.10.4): ICL_PIPE_DSS_CTL1 of the pipe, bit 31 splitter enable, [26:25] 2 or 4 segments, [19:16] the overlap
// pixels. The other fields (the joiners) are left as they are: MSO is never joined.
namespace {
constexpr uint32_t kMsoFields = reg::kSplitterEnable.mask() | reg::kSplitterConfigurationMask.mask() | reg::kOverlapPixelsMask.mask();
}

bool IntelDisplaySklOutput::mso_configure() {
  const uint32_t at = reg::IclPipeDssCtl1(plan_.pipe);
  const uint32_t old = p_.r.read32(at);
  if (old == 0xFFFFFFFFu) [[unlikely]] return false;
  const uint8_t links = plan_.modeset.mso_links;
  if ((links != 2 && links != 4) || plan_.modeset.mso_overlap > 15) [[unlikely]] return false;
  const uint32_t value = reg::kSplitterEnable.mask() |
                         (links == 4 ? reg::kSplitterConfiguration4Segment : reg::kSplitterConfiguration2Segment) |
                         reg::kOverlapPixelsMask.place(plan_.modeset.mso_overlap);
  p_.r.write32(at, (old & ~kMsoFields) | value);
  return true;
}

void IntelDisplaySklOutput::mso_clear() {
  const uint32_t at = reg::IclPipeDssCtl1(plan_.pipe);
  const uint32_t old = p_.r.read32(at);
  if (old == 0xFFFFFFFFu || (old & kMsoFields) == 0) return;
  p_.r.write32(at, old & ~kMsoFields);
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
  e.dsc = plan_.dsc;
  return p_.transcoder.enable(plan_.pipe, plan_.transcoder, e) == TranscoderStatus::Ok;
}

void IntelDisplaySklOutput::transcoder_disable() { (void)p_.transcoder.disable(plan_.pipe, plan_.transcoder); }

bool IntelDisplaySklOutput::stream_extras(bool on) {
  if (!on) {
    if (plan_.drive == SklOutputKind::Edp && p_.backlight != nullptr) {
      p_.backlight->disable();
      if (p_.pps != nullptr) p_.pps->backlight_off();
    }
    if (plan_.hdmi_infoframes && !plan_.connector.lspcon) (void)p_.dip.disable_all(plan_.transcoder);
    return true;
  }
  if (plan_.hdmi_infoframes) {
    // CTA-861 AVI InfoFrame version 2: RGB, no active-format or bar data, picture aspect "no data", same-as-picture active format,
    // default quantisation, VIC 0 (the timing is not a CTA one: the EDID's own).
    const uint8_t payload[13] = {0x00, 0x08, 0x00, 0x00, 0x00};
    uint8_t packet[32] = {};
    uint32_t length = 0;
    if (!pack_hdmi_infoframe(0x82, 2, ConstByteView(payload, sizeof(payload)), ByteView(packet, sizeof(packet)), &length)) [[unlikely]] return false;
    if (plan_.connector.lspcon) {
      // 12.5.7: the chip builds the HDMI packets from the AVI frame written through its vendor window (the DIP AVI slot is not used;
      // the chip makes its own GCP). RGB from an RGB pipe, so the payload is the HDMI port's.
      if (links_.lspcon == nullptr) [[unlikely]] return false;
      lspcon_status_ = links_.lspcon->write_avi(ConstByteView(packet, length));
      return lspcon_status_ == LspconStatus::Ok;
    }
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

// ------------------------------------------------------------------ self refresh (12.11)

void IntelDisplaySklOutput::psr_lane_power(uint8_t port, bool may_power_down) {
  (void)snps_set_psr_lane_power(p_.r, p_.info, port, may_power_down);   // a port without a Synopsys PHY has no such state
}

PsrRequest IntelDisplaySklOutput::psr_request(bool wm_known) const {
  const ModeTiming& m = plan_.modeset.mode;
  PsrRequest q;
  q.pipe = plan_.pipe;
  q.transcoder = plan_.transcoder;
  q.port = plan_.connector.port;
  q.edp = plan_.drive == SklOutputKind::Edp;
  q.sink = plan_.psr.sink;
  q.vbt = plan_.psr.vbt;
  q.clock_khz = m.clock_khz;
  q.htotal = m.htotal;
  q.hdisplay = m.hdisplay;
  q.vdisplay = m.vdisplay;
  q.vtotal = m.vtotal;
  q.vblank_start = m.vblank_start != 0 ? m.vblank_start : m.vdisplay;
  q.pipe_bpp = uint32_t(plan_.bpc) * 3u;
  q.port_clock = plan_.port_clock;
  q.uhbr = plan_.uhbr;
  q.sink_tps3 = plan_.sink.tps3;
  q.dsc = plan_.dsc;
  q.dsc_slice_height = plan_.dsc ? plan_.dsc_config.slice_height : 0u;
  // What else this commit runs on the pipe: no VRR (fixed refresh), no pipe CRC (IntelDisplaySklUserApi is not part of the device), no
  // HDCP, no DC3CO (the device never selects it, 15.2).
  q.vrr = false, q.pipe_crc = false, q.hdcp = false, q.dc3co_allowed = false;
  // A level is disabled when the allocation could not reach the highest usable one (12.9.3), or the vblank check dropped one.
  q.wm_level_disabled = wm_known && (wm_.level_limited_by_vblank || uint32_t(wm_.level) + 1u < p_.wm.latency.levels);
  // The CPU draws into the scanned-out buffer and present() reports the dirty rectangle: selective fetch where the version has it
  // (12.11.4; present_damage), with SU early transport where both sides have it (20+: compute_psr decides). The plane is the only
  // one and there is no cursor, so nothing needs the SDP-prior-scanline indication.
  q.selective_fetch = psr_selective_fetch(p_.info);
  q.early_transport = true;
  q.sdp_prior_scanline = false;
  q.dp_tunnel_pr = false;      // no DP tunnel bandwidth allocation is driven
  q.sync_length_quirk = false;
  q.allow_panel_replay = true, q.allow_psr2 = true;
  // Without VRR the guard band is the vertical blank (12.12; the same line the SDP transmission of sdp_lines() uses).
  q.guardband_lines = m.vtotal > m.vdisplay ? m.vtotal - m.vdisplay : 0u;
  q.set_context_latency = effective_set_context_latency(p_.info, plan_.modeset.options);
  q.as_sdp_skip_frames = 0;    // no periodic Adaptive-Sync SDP without VRR
  return q;
}

bool IntelDisplaySklOutput::alpm_configure() {
  // 12.5.2 (14+ prepare link retrain): the AUX-less ALPM port registers before the link trains. Only eDP Panel Replay on 20+ wakes
  // AUX-less here; the final choice is made by start_psr() once the planes run, which rewrites (or clears) the values.
  alpm_port_ = false;
  if (!plan_.psr.wanted || plan_.drive != SklOutputKind::Edp || p_.info.version < 20 || plan_.pipes() > 1) return true;
  PsrConfig c;
  if (compute_psr(p_.info, psr_request(false), &c) != PsrStatus::Ok || !c.alpm_programmed || !c.alpm.aux_less) return true;
  p_.r.write32(reg::PortAlpmCtl(plan_.connector.port), c.port_alpm_ctl);
  p_.r.write32(reg::PortAlpmLfpsCtl(plan_.connector.port), c.port_alpm_lfps_ctl);
  alpm_port_ = true;
  return true;
}

void IntelDisplaySklOutput::alpm_port_off() {
  if (!alpm_port_) return;
  p_.r.write32(reg::PortAlpmCtl(plan_.connector.port), 0);
  p_.r.write32(reg::PortAlpmLfpsCtl(plan_.connector.port), 0);
  alpm_port_ = false;
}

PsrStatus IntelDisplaySklOutput::start_psr() {
  stop_psr();
  psr_reason_ = PsrReason::None;
  psr_status_ = PsrStatus::Ok;
  psr_config_ = PsrConfig{};
  if (!active_ || !plan_.psr.wanted || !is_dp() || links_.aux == nullptr) return PsrStatus::Ok;
  // A joined set is not refreshed by itself: the force update and the PSR state belong to one pipe (12.11.3), the secondary pipes'
  // planes would not follow.
  if (plan_.pipes() > 1) {
    psr_status_ = PsrStatus::NotPossible;
    return psr_status_;
  }
  PsrConfig c;
  PsrReason why = PsrReason::None;
  psr_status_ = compute_psr(p_.info, psr_request(true), &c, &why);
  if (psr_status_ != PsrStatus::Ok) [[unlikely]] return psr_status_;
  psr_reason_ = c.mode == PsrMode::None ? why : c.psr2_reason;
  psr_config_ = c;
  // The AUX-less values of the link-training step are rewritten by the enable (program_alpm) or no longer wanted.
  if (!c.alpm_programmed || !c.alpm.aux_less) alpm_port_off();
  else alpm_port_ = true;
  if (c.mode == PsrMode::None) return PsrStatus::Ok;
  // 12.16.6: the VSC SDP with the header of the mode; the hardware fills its data (header select 2). Versions 13-14 PSR1: written but
  // not enabled, PSR sends it (Wa_14013475917).
  uint8_t vsc[36] = {};
  if (!skl_psr_vsc_header(c.mode, vsc)) [[unlikely]] return psr_status_ = PsrStatus::NotPossible;
  if (p_.dip.write(plan_.transcoder, DipType::Vsc, ConstByteView(vsc, sizeof(vsc)), c.mode == PsrMode::Psr1) != DipStatus::Ok) [[unlikely]] {
    alpm_port_off();
    return psr_status_ = PsrStatus::DeviceNotAnswering;
  }
  psr_vsc_ = true;
  psr_.emplace(p_.r, p_.time, p_.info, *links_.aux, static_cast<IPsrPhyHooks*>(this));
  // 12.11.3: with selective fetch PSR2_MAN_TRK_CTL and the plane's SEL_FETCH registers hold a (full) update before the enable.
  if (c.selective_fetch) {
    sf_on_ = true;
    if (!sf_commit(nullptr, false)) [[unlikely]] {
      sf_off();
      psr_.reset();
      (void)p_.dip.disable(plan_.transcoder, DipType::Vsc);
      psr_vsc_ = false;
      alpm_port_off();
      return psr_status_ = PsrStatus::NotPossible;
    }
  }
  psr_status_ = psr_->enable(c);
  if (psr_status_ != PsrStatus::Ok) [[unlikely]] {
    sf_off();
    psr_.reset();
    (void)p_.dip.disable(plan_.transcoder, DipType::Vsc);
    psr_vsc_ = false;
    alpm_port_off();
    return psr_status_;
  }
  return PsrStatus::Ok;
}

void IntelDisplaySklOutput::stop_psr() {
  if (psr_.has_value()) {
    (void)psr_->disable();   // a time-out still undid everything (the sink and the source)
    psr_.reset();
  }
  sf_off();
  if (psr_vsc_) (void)p_.dip.disable(plan_.transcoder, DipType::Vsc);
  psr_vsc_ = false;
}

void IntelDisplaySklOutput::psr_flush() {
  if (psr_.has_value()) (void)psr_->flush();   // NotEnabled / KeptOff: nothing to refresh
}

// ------------------------------------------------------------------ selective fetch (12.11.4)

SfContext IntelDisplaySklOutput::sf_context() const {
  const ModeTiming& m = plan_.modeset.mode;
  SfContext ctx;
  ctx.pipe = plan_.pipe;
  ctx.transcoder = plan_.transcoder;
  ctx.width = m.hdisplay;
  ctx.height = m.vdisplay;
  ctx.y_granularity = psr_config_.su_y_granularity;
  ctx.dsc_slice_height = plan_.dsc ? plan_.dsc_config.slice_height : 0u;
  ctx.dsc_engines = plan_.dsc ? plan_.dsc_config.engines_per_pipe : uint8_t(1);
  ctx.early_transport = psr_config_.early_transport;
  // The pipe scaler runs when the pipe source differs from the active size (the panel fitter): every update is a full one.
  const uint32_t src_w = plan_.modeset.src_width, src_h = plan_.modeset.src_height;
  ctx.pipe_scaler = (src_w != 0 && src_w != m.hdisplay) | (src_h != 0 && src_h != m.vdisplay);
  ctx.async_flip = false;
  // Start at line 0: Wa_14014971492 with the eDP MSO splitter and no Panel Replay (16.2, 12.11.4). The device never uses the scan-line
  // indication (Wa_16029024088).
  ctx.start_at_line0 = plan_.modeset.mso_links > 1 && psr_config_.mode != PsrMode::PanelReplay &&
                       workaround_applies(p_.info, PchType::None, Workaround::Wa14014971492);   // the condition names no PCH
  ctx.pr_external_v30 = p_.info.version == 30 && psr_config_.mode == PsrMode::PanelReplay && !psr_config_.edp;
  ctx.uhbr = plan_.uhbr;
  ctx.ycbcr420 = false;   // the device sends RGB
  return ctx;
}

SfPlane IntelDisplaySklOutput::sf_plane(const SfRect& damage) const {
  const Slice sl = slice(0);
  SfPlane p;
  p.plane = 0;
  p.visible = p.was_visible = sl.width != 0 && sl.height != 0;
  p.dst = SfRect{0, 0, int32_t(sl.width), int32_t(sl.height)};   // plane 1 at the pipe's top-left corner, 1:1
  p.old_dst = p.dst;
  p.changed = false;
  p.damage = damage;
  p.scaled = false, p.rotated = false;
  p.surface_x = sl.x, p.surface_y = sl.y;
  p.src_width = sl.width;
  return p;
}

bool IntelDisplaySklOutput::sf_commit(const SfRect* damage, bool arm) {
  const SfContext ctx = sf_context();
  const SfPlane plane = sf_plane(damage != nullptr ? *damage : SfRect{});
  const SfCursor cursor;   // the device shows no cursor plane
  SuArea area;
  if (damage == nullptr) {
    area.full_update = true;
    area.y1 = 0, area.y2 = ctx.height;
  } else if (compute_su_area(p_.info, ctx, ArrayView<const SfPlane>(&plane, 1), cursor, &area) != SfStatus::Ok) [[unlikely]] {
    return false;
  }
  if (area.empty()) return true;   // nothing of this pipe changed
  // 12.11.3: the update waits for the PSR state to leave deep sleep (a time-out only delays the latch).
  if (arm && psr_.has_value()) (void)psr_->wait_for_update();
  IntelDisplaySklSelFetch sf(p_.r, p_.info);
  const bool cff = psr_.has_value() && psr_->continuous_full_frame();
  if (sf.program(ctx, ArrayView<const SfPlane>(&plane, 1), cursor, area, cff) != SfStatus::Ok) [[unlikely]] return false;
  su_area_ = area;
  if (arm) {
    // PLANE_SURF last arms the plane's double-buffered registers with its SEL_FETCH values (the surface stays).
    const uint32_t surf = reg::PlaneSurf(plan_.pipe, 0);
    p_.r.write32(surf, p_.r.read32(surf));
    frame_change();
  }
  return true;
}

void IntelDisplaySklOutput::frame_change() {
  // 12.11.3: version 20+ commits signal the frame change to PSR / Panel Replay with the TRANS_PUSH send (the PSR enable set the
  // "PSR/PR frame change" bit).
  if (p_.info.version >= 20 && psr_.has_value() && psr_->enabled())
    p_.r.set_bits32(reg::TransPush(plan_.transcoder), reg::kTransPushSend.mask());
}

void IntelDisplaySklOutput::sf_off() {
  if (!sf_on_) return;
  sf_on_ = false;
  su_area_ = SuArea{};
  IntelDisplaySklSelFetch sf(p_.r, p_.info);
  (void)sf.disable(plan_.pipe);   // the pipe exists: the plan was made for it
}

void IntelDisplaySklOutput::present_damage(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  if (!active_ || !psr_.has_value()) return;
  if (!sf_on_) {
    psr_flush();
    return;
  }
  if (!psr_->enabled()) return;   // kept off after an error: the panel shows the stream
  // The rectangle in pipe coordinates: the pipe shows the framebuffer from its slice's corner.
  const Slice sl = slice(0);
  auto clamp = [](int64_t v) -> int32_t { return v < INT32_MIN ? INT32_MIN : (v > INT32_MAX ? INT32_MAX : int32_t(v)); };
  const SfRect d{clamp(int64_t(x) - sl.x), clamp(int64_t(y) - sl.y), clamp(int64_t(x) + w - sl.x), clamp(int64_t(y) + h - sl.y)};
  if (d.empty()) return;
  if (!sf_commit(&d, true)) [[unlikely]] psr_flush();   // the area could not be computed: one full frame instead
}

void IntelDisplaySklOutput::psr_pause() {
  if (psr_.has_value()) (void)psr_->pause();
}

void IntelDisplaySklOutput::psr_resume() {
  if (psr_.has_value()) (void)psr_->resume();
}

bool IntelDisplaySklOutput::psr_interrupt(uint32_t iir) {
  if (!psr_.has_value()) return false;
  PsrEvent event;
  if (psr_->handle_interrupt(iir, &event) != PsrStatus::KeptOff) return false;
  psr_kept_off();
  return true;
}

bool IntelDisplaySklOutput::psr_short_pulse() {
  if (!psr_.has_value()) return false;
  bool disabled = false;
  if (psr_->handle_short_pulse(&disabled) != PsrStatus::Ok) return false;   // not enabled, or the sink did not answer: look again later
  if (disabled) psr_kept_off();
  return disabled;
}

void IntelDisplaySklOutput::psr_kept_off() {
  // 12.11.1 / 12.11.3: an error ends this session for good (the next mode set may start a new one); its VSC SDP goes with it.
  stop_psr();
  alpm_port_off();
  psr_status_ = PsrStatus::KeptOff;
}

}  // namespace hardware::intel_display_skl
