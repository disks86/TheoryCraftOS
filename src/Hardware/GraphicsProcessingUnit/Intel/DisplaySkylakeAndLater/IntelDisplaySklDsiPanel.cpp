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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsiPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {

using power::Domain;

// The pipe bpp of a DSI pixel format: RGB888 runs the pipe at 24 bpp, every other format at 18 with dithering (the reference driver's
// choice; 12.15 gives the link formats only, status file).
uint32_t pipe_bpp_of(DsiPixelFormat format) { return format == DsiPixelFormat::Rgb888 ? 24u : 18u; }

}  // namespace

uint8_t skl_dsi_ports(const DisplayInfo& info, uint8_t port, uint8_t dual_link) {
  const bool bxt = bxt_dsi_platform(info);
  const uint8_t second = bxt ? uint8_t(kPortC) : uint8_t(kPortB);
  if (port != kPortA && port != second) return 0;
  if (dual_link != 0) return 3;
  return port == kPortA ? uint8_t(1) : uint8_t(2);
}

IntelDisplaySklDsiPanel::IntelDisplaySklDsiPanel(const Parts& parts, const SklConnector& connector, const SklDsiPanelVbt& vbt)
    : p_(parts),
      connector_(connector),
      vbt_(vbt),
      bxt_(bxt_dsi_platform(parts.info)),
      ports_(skl_dsi_ports(parts.info, connector.port, vbt.mipi.dual_link)),
      host_(parts.r, parts.time),
      bxt_host_(parts.r, parts.time),
      sequences_(host_, parts.time, vbt_.sequences, *this),
      bxt_sequences_(bxt_host_, parts.time, vbt_.sequences, *this),
      dsi_(parts.r, parts.time, parts.info, host_, sequences_, *this),
      bxt_dsi_(parts.r, parts.time, parts.info, bxt_host_, bxt_sequences_, *this) {
  if (vbt_.dcs_backlight) {
    // 8.6.7: the DCS ports of a dual-link panel (0 the first port, 1 the second, 2 both); a single link uses its own port.
    const auto mask_of = [&](uint8_t code) -> uint8_t {
      if (vbt_.mipi.dual_link == 0) return ports_;
      return code == 0 ? uint8_t(1) : code == 1 ? uint8_t(2) : uint8_t(3);
    };
    dcs_backlight_.emplace(dcs(), p_.info.version, vbt_.backlight_precision_bits, mask_of(vbt_.mipi.dl_dcs_backlight_ports),
                           mask_of(vbt_.mipi.dl_dcs_cabc_ports));
  }
}

uint8_t IntelDisplaySklDsiPanel::port_of(uint8_t dsi) const {
  if (dsi == 0) return kPortA;
  return bxt_ ? uint8_t(kPortC) : uint8_t(kPortB);
}

// ------------------------------------------------------------------ the plan

OutputStatus IntelDisplaySklDsiPanel::plan(uint8_t pipe, const ModeTiming& mode, bool hsync_high, bool vsync_high, SklOutputPlan* out) const {
  const DisplayInfo& info = p_.info;
  const VbtMipiConfig& c = vbt_.mipi;
  if (mode.clock_khz == 0 || mode.hdisplay == 0 || mode.vdisplay == 0 || mode.htotal == 0 || mode.vtotal == 0 || mode.interlace) [[unlikely]]
    return OutputStatus::BadMode;
  if (!info.has_pipe(pipe) || (bxt_ && pipe > kPipeC) || ports_ == 0) [[unlikely]] return OutputStatus::NoTranscoder;
  const uint8_t transcoder = (ports_ & 1u) ? uint8_t(kTranscoderDsi0) : uint8_t(kTranscoderDsi1);
  if (!info.has_transcoder(transcoder) || ((ports_ & 2u) && !info.has_transcoder(kTranscoderDsi1))) [[unlikely]] return OutputStatus::NoTranscoder;
  const uint32_t bpp = c.bits_per_pixel();
  if (bpp == 0 || c.lane_count == 0 || c.lane_count > 4) [[unlikely]] return OutputStatus::BadMode;
  SklOutputPlan p;
  p.connector = connector_;
  p.drive = SklOutputKind::Dsi;
  p.pipe = pipe, p.transcoder = transcoder;
  p.lanes = c.lane_count;
  const uint32_t pipe_bpp = pipe_bpp_of(c.pixel_format);
  p.bpc = uint8_t(pipe_bpp / 3);
  p.hsync_high = hsync_high, p.vsync_high = vsync_high;
  p.link_bpp_x16 = bpp * 16u;
  ModesetConfig& m = p.modeset;
  m.pipe = pipe, m.transcoder = transcoder;
  m.mode = mode;
  m.src_width = mode.hdisplay, m.src_height = mode.vdisplay;
  PipeMiscRequest misc;
  misc.pipe_bpp = pipe_bpp;
  misc.dither = pipe_bpp == 18;
  if (!pipe_misc(info, misc, &m.pipe_misc)) [[unlikely]] return OutputStatus::BadMode;
  // 12.10.3 for a DSI panel: everything from VBT block 56; the compressed rate is the entry's cap below the pipe bpp.
  if (vbt_.dsc) {
    if (bxt_ || p_.dsc == nullptr || !dsc_supported(info)) [[unlikely]] return OutputStatus::BadMode;
    const VbtDscParams& d = vbt_.dsc_params;
    DscInput in;
    in.width = mode.hdisplay, in.height = mode.vdisplay;
    const uint32_t bpc = d.max_bpc != 0 && d.max_bpc < pipe_bpp / 3 ? d.max_bpc : pipe_bpp / 3;
    in.bpc = uint8_t(bpc < 8 ? 8 : bpc);
    in.bpp_x16 = d.compressed_bpp(pipe_bpp) * 16u;
    in.slices = d.slices_per_line;
    in.engines_per_pipe = dsc_engines_per_pipe(info, d.slices_per_line, 1);
    in.joined_pipes = 1;
    in.sink_minor = d.version_minor;
    in.line_buf_depth = d.line_buffer_depth;
    in.block_prediction = d.block_prediction;
    in.dsi = true;
    in.vbt_slice_height = d.slice_height;
    if (in.slices == 0 || in.engines_per_pipe == 0 || dsc_compute(info, in, &p.dsc_config) != DscStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
    p.dsc = true;
    p.link_bpp_x16 = in.bpp_x16;
    p.dsc_min_cdclk_khz = dsc_min_cdclk_khz(info, p.dsc_config, mode.clock_khz, mode.htotal, mode.clock_khz);
  }
  p.modeset = m;
  if (!bxt_) {
    // 12.15.1: the DSI pixel clock (8.6.7), the link clocks and every register value the enable writes, and a DPLL state for AFE / 5.
    if (info.version < 11 || info.version > 13) [[unlikely]] return OutputStatus::NoTranscoder;
    uint32_t pclk = 0;
    if (!vbt_dsi_pixel_clock(c, mode.clock_khz, mode.vtotal, &pclk)) [[unlikely]] return OutputStatus::BadMode;
    DsiClocks clk;
    if (dsi_clocks(info, c, pclk, p.link_bpp_x16, &clk) != DsiStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
    ModeTiming dm = mode;
    dm.clock_khz = pclk;
    DsiTimingRegs t;
    DsiDualLink dual;
    if (dsi_timings(info, c, dm, bpp, p.dsc ? p.link_bpp_x16 : 0u, &t) != DsiStatus::Ok ||
        dsi_dual_link(info, c, pipe, mode.hdisplay, &dual) != DsiStatus::Ok) [[unlikely]]
      return OutputStatus::BadMode;
    PllRequest q;
    q.port = port_of((ports_ & 1u) ? 0 : 1);
    q.output = PllOutput::Dsi;
    q.port_clock = clk.port_clock_khz;
    PllHwState state;
    if (p_.pll.compute(q, &state) != PllStatus::Ok) [[unlikely]] return OutputStatus::LinkTooSlow;
    p.port_clock = clk.port_clock_khz;
  } else {
    // 12.15.2: the rates, the DSI PLL ratio inside the platform's limits, every port value.
    BxtDsiOutput o;
    o.config = c, o.ports = ports_, o.pipe = pipe, o.mode = mode;
    BxtDsiRates rates;
    if (bxt_dsi_rates(c, mode, &rates) != DsiStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
    BxtDsiPll pll;
    if (bxt_dsi_pll(info, c, rates.pixel_clock_khz, ports_, &pll) != DsiStatus::Ok) [[unlikely]] return OutputStatus::LinkTooSlow;
    BxtDsiPortValues values;
    if (bxt_dsi_port_values(info, o, &values) != DsiStatus::Ok) [[unlikely]] return OutputStatus::BadMode;
    p.port_clock = 0;   // the DSI PLL is not a DDI clock: no DDI voltage level (12.8.1)
  }
  *out = p;
  return OutputStatus::Ok;
}

DsiOutput IntelDisplaySklDsiPanel::dsi_output(const SklOutputPlan& plan) const {
  DsiOutput o;
  o.config = vbt_.mipi;
  o.ports = ports_;
  o.pipe = plan.pipe;
  o.mode = plan.modeset.mode;
  uint32_t pclk = 0;
  if (vbt_dsi_pixel_clock(vbt_.mipi, plan.modeset.mode.clock_khz, plan.modeset.mode.vtotal, &pclk)) o.mode.clock_khz = pclk;
  o.bpp = vbt_.mipi.bits_per_pixel();
  o.dsc_bpp_x16 = plan.dsc ? plan.link_bpp_x16 : 0u;
  return o;
}

BxtDsiOutput IntelDisplaySklDsiPanel::bxt_output(const SklOutputPlan& plan) const {
  BxtDsiOutput o;
  o.config = vbt_.mipi;
  o.ports = ports_;
  o.pipe = plan.pipe;
  o.mode = plan.modeset.mode;
  return o;
}

// ------------------------------------------------------------------ enable / adopt / disable

OutputStatus IntelDisplaySklDsiPanel::enable(const SklOutputPlan& plan, uint8_t active_pipes, const SklPipeWidths& widths) {
  if (active_ || engine_on_ || pipe_power_) [[unlikely]] disable();
  if (plan.drive != SklOutputKind::Dsi || plan.pipes() != 1) [[unlikely]] return fail(DsiPanelStep::Power, OutputStatus::BadMode);
  plan_ = plan;
  other_pipes_ = uint8_t(active_pipes & ~plan.pipe_mask() & 0xFu);
  widths_ = widths;
  failed_ = DsiPanelStep::None;
  dsi_status_ = DsiStatus::Ok;
  plane_status_ = PlaneStatus::Ok;
  // The pipe's well and the DSI lanes' domain (PORT_DSI, which also keeps DC states off where the companion puts it).
  Domain d;
  if (skl_pipe_domain(plan_.pipe, &d)) {
    if (p_.wells.get(d) != PowerWellStatus::Ok) [[unlikely]] {
      disable();
      return fail(DsiPanelStep::Power, OutputStatus::PowerWell);
    }
    pipe_power_ = true;
  }
  if (p_.wells.get(Domain::PortDsi) != PowerWellStatus::Ok) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Power, OutputStatus::PowerWell);
  }
  dsi_power_ = true;
  // 12.8: the device raised the CD clock for the whole set before the first pipe; a clock that does not suffice is refused.
  CdclkConfig now;
  uint32_t need = 0;
  uint8_t voltage = 0;
  skl_plan_cdclk_need(p_.info, plan_, &need, &voltage);
  if (p_.cdclk.read_out(&now) != CdclkStatus::Ok || now.cdclk_khz < need || now.voltage < voltage) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::CdClock, OutputStatus::CdClock);
  }
  // 12.1.3 step 1: the pipe DMC.
  if (p_.dmc != nullptr) {
    if (!p_.dmc->enable_pipe(plan_.pipe)) [[unlikely]] {
      disable();
      return fail(DsiPanelStep::PipeDmc, OutputStatus::ModeSet);
    }
    dmc_on_ = true;
  }
  // 12.10.4: the engines before the transcoder; the PPS goes to the panel in step 19 of the DSI enable (write_dsc_pps).
  if (plan_.dsc && !dsc_on()) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Dsc, OutputStatus::ModeSet);
  }
  // 12.1.3 steps 3 and 5: PIPESRC and PIPE_MISC, WM_LINETIME, the plane's watermarks and DBUF range.
  if (p_.transcoder.write_pipe(plan_.pipe, plan_.modeset.src_width, plan_.modeset.src_height, plan_.modeset.pipe_misc) != TranscoderStatus::Ok)
      [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Pipe, OutputStatus::BadMode);
  }
  pipe_written_ = true;
  p_.r.write32(reg::WmLinetime(plan_.pipe), wm_linetime_value(p_.wm, plan_.modeset.mode.htotal, plan_.modeset.mode.clock_khz));
  if (!program_watermarks()) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Watermarks, OutputStatus::Watermarks);
  }
  // 12.15.1 steps 1-23 / 12.15.2 steps 1-10 (the engine undoes its own steps on a failure).
  dsi_status_ = bxt_ ? bxt_dsi_.enable(bxt_output(plan_)) : dsi_.enable(dsi_output(plan_));
  if (dsi_status_ != DsiStatus::Ok) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Engine, OutputStatus::ModeSet);
  }
  engine_on_ = true;
  if (!bxt_ && vbt_.mipi.command_mode) {
    for (uint8_t dsi = 0; dsi < 2; ++dsi)
      if ((ports_ >> dsi) & 1u) host_.set_periodic_update(dsi, true);
  }
  active_ = true;
  // Step 7: the plane, its surface last.
  plane_status_ = show_plane();
  if (plane_status_ != PlaneStatus::Ok) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Plane, OutputStatus::Plane);
  }
  return OutputStatus::Ok;
}

OutputStatus IntelDisplaySklDsiPanel::adopt(const SklOutputPlan& plan, uint8_t active_pipes, const SklPipeWidths& widths) {
  if (active_ || engine_on_ || pipe_power_) [[unlikely]] disable();
  plan_ = plan;
  other_pipes_ = uint8_t(active_pipes & ~plan.pipe_mask() & 0xFu);
  widths_ = widths;
  failed_ = DsiPanelStep::None;
  Domain d;
  if (skl_pipe_domain(plan_.pipe, &d)) {
    if (p_.wells.get(d) != PowerWellStatus::Ok) [[unlikely]] {
      disable();
      return fail(DsiPanelStep::Power, OutputStatus::PowerWell);
    }
    pipe_power_ = true;
  }
  if (p_.wells.get(Domain::PortDsi) != PowerWellStatus::Ok) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Power, OutputStatus::PowerWell);
  }
  dsi_power_ = true;
  if (!bxt_) {
    // The DDI IO of the running ports is counted; their DPLL is the PLL manager's from the take-over (keep()) when it found it.
    for (uint8_t dsi = 0; dsi < 2; ++dsi) {
      if (!((ports_ >> dsi) & 1u)) continue;
      if (!io_power(dsi, true)) [[unlikely]] {
        disable();
        return fail(DsiPanelStep::Power, OutputStatus::PowerWell);
      }
      if (p_.pll.port_clock(port_of(dsi)) != 0) pll_held_ = uint8_t(pll_held_ | (1u << dsi));
    }
    dsi_.adopt(dsi_output(plan_));
  } else {
    bxt_dsi_.adopt(bxt_output(plan_));
  }
  engine_on_ = true;
  pipe_written_ = true;
  if (!program_watermarks()) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Watermarks, OutputStatus::Watermarks);
  }
  active_ = true;
  plane_status_ = show_plane();
  if (plane_status_ != PlaneStatus::Ok) [[unlikely]] {
    disable();
    return fail(DsiPanelStep::Plane, OutputStatus::Plane);
  }
  return OutputStatus::Ok;
}

void IntelDisplaySklDsiPanel::pipe_off() {
  for (uint8_t i = 0; i < p_.info.planes_per_pipe[plan_.pipe]; ++i) p_.planes.disable(plan_.pipe, i);
  p_.planes.cursor_disable(plan_.pipe);
}

void IntelDisplaySklDsiPanel::disable() {
  // Planes first (12.1.3; 12.15.2 wants the pipe and planes stopped before its disable).
  if (pipe_written_) pipe_off();
  if (engine_on_) {
    const DsiStatus s = bxt_ ? bxt_dsi_.disable(bxt_output(plan_)) : dsi_.disable(dsi_output(plan_));
    if (s != DsiStatus::Ok) [[unlikely]] dsi_status_ = s;   // every step ran: the output is off whatever failed
    engine_on_ = false;
  }
  // Dual link on 11+: the splitter fields of 12.15.1 step 16 (DSC's disable clears both registers whole).
  if (!bxt_ && vbt_.mipi.dual_link != 0 && pipe_written_) {
    DsiDualLink dual;
    if (dsi_dual_link(p_.info, vbt_.mipi, plan_.pipe, plan_.modeset.mode.hdisplay, &dual) == DsiStatus::Ok && dual.dss_ctl1_reg != 0) {
      p_.r.update32(dual.dss_ctl1_reg, dsireg::kDssSplitterEnable | dsireg::kDssInterleave | 0xFu << dsireg::kDssOverlapShift | dsireg::kDssDepthMask, 0);
      p_.r.update32(dual.dss_ctl2_reg, dsireg::kDssDepthMask, 0);
    }
  }
  if (pipe_written_) {
    // The pipe's planes give their DBUF back (PLANE_BUF_CFG 0 latches with the plane disable).
    p_.r.write32(reg::WmLinetime(plan_.pipe), 0);
    wm_ = WmPipeResult{};
    for (uint8_t i = 0; i < p_.info.planes_per_pipe[plan_.pipe] && i < kWmMaxPlanes; ++i) wm_write_plane(p_.r, p_.wm, plan_.pipe, i, wm_, false);
    pipe_written_ = false;
  }
  dsc_off();
  release_plls();
  for (uint8_t dsi = 0; dsi < 2; ++dsi)
    if ((io_held_ >> dsi) & 1u) (void)io_power(dsi, false);
  if (dmc_on_ && p_.dmc != nullptr) (void)p_.dmc->disable_pipe(plan_.pipe);
  dmc_on_ = false;
  if (dsi_power_) (void)p_.wells.put(Domain::PortDsi);
  dsi_power_ = false;
  Domain d;
  if (pipe_power_ && skl_pipe_domain(plan_.pipe, &d)) (void)p_.wells.put(d);
  pipe_power_ = false;
  active_ = false;
}

PlaneStatus IntelDisplaySklDsiPanel::flip(uint64_t surface) {
  if (!active_) [[unlikely]] return PlaneStatus::NoSuchPlane;
  plan_.surface = surface;
  return show_plane();
}

bool IntelDisplaySklDsiPanel::program_watermarks() {
  const ModeTiming& m = plan_.modeset.mode;
  const uint8_t pipe = plan_.pipe;
  const uint32_t x = plan_.fb_x < plan_.fb_width ? plan_.fb_x : plan_.fb_width;
  const uint32_t y = plan_.fb_y < plan_.fb_height ? plan_.fb_y : plan_.fb_height;
  const uint32_t w = m.hdisplay < plan_.fb_width - x ? m.hdisplay : plan_.fb_width - x;
  const uint32_t h = m.vdisplay < plan_.fb_height - y ? m.vdisplay : plan_.fb_height - y;
  WmPipeInput in;
  in.htotal = m.htotal;
  in.pixel_rate_khz = m.clock_khz;
  in.mode_clock_khz = m.clock_khz;
  const uint8_t active = uint8_t(other_pipes_ | plan_.pipe_mask());
  in.active_pipes = uint8_t(__builtin_popcount(active));
  // 12.9.5: this pipe's share of the final set's split.
  uint16_t widths[4] = {};
  for (uint32_t i = 0; i < 4; ++i) widths[i] = ((other_pipes_ >> i) & 1u) ? widths_.w[i] : uint16_t(0);
  widths[pipe] = uint16_t(m.hdisplay > 0xFFFFu ? 0xFFFFu : m.hdisplay);
  if (!dbuf_pipe_range(p_.info, active, widths_.mbus_joined, widths, pipe, &in.range)) [[unlikely]] return false;
  if (p_.info.version >= 11) {
    const uint8_t have = p_.dbuf.enabled_slices();
    const uint8_t need = dbuf_slices_needed(p_.info, active, widths_.mbus_joined);
    if ((need & ~have) != 0 && p_.dbuf.set_slices(uint8_t(have | need)) != DbufStatus::Ok) [[unlikely]] return false;
    p_.r.write32(reg::PipeMbusDboxCtl(pipe), dbuf_dbox_value(p_.info, active, widths_.mbus_joined, pipe));
  }
  in.planes = p_.info.planes_per_pipe[pipe];
  WmPlaneInput& plane = in.plane[0];
  plane.enabled = true;
  plane.desc.width = w;
  plane.desc.pixel_rate_khz = m.clock_khz;
  plane.desc.cpp = 4;
  plane.desc.tiling = WmTiling::Linear;
  plane.data_rate = uint64_t(w) * h * 4u;
  in.prefill.vblank_lines = m.vtotal - m.vdisplay;
  in.prefill.dsc = plan_.dsc;
  if (wm_compute_pipe(p_.wm, in, &wm_) != WmStatus::Ok) [[unlikely]] return false;
  for (uint8_t i = 0; i < p_.info.planes_per_pipe[pipe] && i < kWmMaxPlanes; ++i) wm_write_plane(p_.r, p_.wm, pipe, i, wm_, false);
  wm_write_cursor(p_.r, p_.wm, pipe, wm_, false);
  return true;
}

PlaneStatus IntelDisplaySklDsiPanel::show_plane() {
  const ModeTiming& m = plan_.modeset.mode;
  PlaneState s;
  s.format = PixelFormat::Xrgb8888;
  s.modifier = Modifier::Linear;
  s.fb_width = plan_.fb_width, s.fb_height = plan_.fb_height, s.pitch = plan_.pitch;
  s.src_x = plan_.fb_x < plan_.fb_width ? plan_.fb_x : plan_.fb_width;
  s.src_y = plan_.fb_y < plan_.fb_height ? plan_.fb_y : plan_.fb_height;
  s.src_w = m.hdisplay < plan_.fb_width - s.src_x ? m.hdisplay : plan_.fb_width - s.src_x;
  s.src_h = m.vdisplay < plan_.fb_height - s.src_y ? m.vdisplay : plan_.fb_height - s.src_y;
  s.pipe_width = m.hdisplay;
  s.blend = BlendMode::None;
  s.surface = plan_.surface;
  return p_.planes.update(plan_.pipe, 0, s);
}

// ------------------------------------------------------------------ DSC (12.10)

bool IntelDisplaySklDsiPanel::dsc_domain(Domain* out) const {
  // 12.10.1: the version 11 transcoder-level engines (DSC A / C of the DSI transcoders) and version 12's pipe A engine (not Rocket
  // Lake) are in the VDSC PW2 domain; the other per-pipe engines are in their pipe's well.
  const bool transcoder_engines = p_.dsc != nullptr && p_.dsc->transcoder_engines(plan_.transcoder);
  const bool pipe_a_v12 = p_.info.version == 12 && p_.info.platform != Platform::RocketLake && plan_.pipe == kPipeA;
  if (!transcoder_engines && !pipe_a_v12) return false;
  *out = Domain::TranscoderVdscPw2;
  return true;
}

bool IntelDisplaySklDsiPanel::dsc_on() {
  if (p_.dsc == nullptr) [[unlikely]] return false;
  Domain d;
  if (dsc_domain(&d)) {
    if (p_.wells.get(d) != PowerWellStatus::Ok) [[unlikely]] return false;
    dsc_power_ = true;
  }
  // Each DSI transcoder of a dual-link panel has its engine (DSC A for DSI 0, DSC C for DSI 1 on version 11; the pipe's on 12+).
  for (uint8_t dsi = 0; dsi < 2; ++dsi) {
    if (!((ports_ >> dsi) & 1u)) continue;
    if (p_.dsc->enable(plan_.pipe, uint8_t(kTranscoderDsi0 + dsi), plan_.dsc_config) != DscStatus::Ok) [[unlikely]] {
      dsc_on_ = true;
      dsc_off();
      return false;
    }
    if (p_.info.version >= 12) break;   // one set of per-pipe engines
  }
  dsc_on_ = true;
  return true;
}

void IntelDisplaySklDsiPanel::dsc_off() {
  if (dsc_on_ && p_.dsc != nullptr) {
    for (uint8_t dsi = 0; dsi < 2; ++dsi) {
      if (!((ports_ >> dsi) & 1u)) continue;
      p_.dsc->disable(plan_.pipe, uint8_t(kTranscoderDsi0 + dsi));
      if (p_.info.version >= 12) break;
    }
  }
  dsc_on_ = false;
  Domain d;
  if (dsc_power_ && dsc_domain(&d)) (void)p_.wells.put(d);
  dsc_power_ = false;
}

bool IntelDisplaySklDsiPanel::write_dsc_pps() {
  // 12.10.4: the VESA PPS as a PPS long packet, then compression mode on, to each port of the panel.
  uint8_t pps[kDscPpsBytes] = {};
  if (!dsc_pps_payload(plan_.dsc_config, ArrayView<uint8_t>(pps, sizeof(pps)))) [[unlikely]] return false;
  const uint8_t on[1] = {1};
  for (uint8_t dsi = 0; dsi < 2; ++dsi) {
    if (!((ports_ >> dsi) & 1u)) continue;
    DsiPacket packet;
    packet.data_type = dsidt::kPpsLongWrite;
    packet.payload = ConstByteView(pps, sizeof(pps));
    if (host_.send(dsi, packet) != DsiStatus::Ok) [[unlikely]] return false;
    DsiPacket mode;
    mode.data_type = dsidt::kCompressionMode;
    mode.payload = ConstByteView(on, sizeof(on));
    if (host_.send(dsi, mode) != DsiStatus::Ok) [[unlikely]] return false;
  }
  return true;
}

void IntelDisplaySklDsiPanel::disable_dsc_and_scaler() { dsc_off(); }   // no pipe scaler is used by this commit

// ------------------------------------------------------------------ the engine's hooks (11+)

bool IntelDisplaySklDsiPanel::io_power(uint8_t dsi, bool on) {
  if (dsi > 1) [[unlikely]] return false;
  Domain d;
  const bool has = skl_ddi_io_domain(p_.info, port_of(dsi), &d);
  if (on) {
    if ((io_held_ >> dsi) & 1u) return true;
    if (has && p_.wells.get(d) != PowerWellStatus::Ok) [[unlikely]] return false;
    io_held_ = uint8_t(io_held_ | (1u << dsi));
    return true;
  }
  if (((io_held_ >> dsi) & 1u) && has) (void)p_.wells.put(d);
  io_held_ = uint8_t(io_held_ & ~(1u << dsi));
  return true;
}

bool IntelDisplaySklDsiPanel::pll_enable(uint8_t ports, uint32_t port_clock_khz) {
  // 12.4.3: one combo DPLL in the HDMI/DSI divider search for AFE / 5, shared by both ports of a dual-link panel, each port mapped in
  // DPCLKA with its clock on.
  for (uint8_t dsi = 0; dsi < 2; ++dsi) {
    if (!((ports >> dsi) & 1u)) continue;
    PllRequest q;
    q.port = port_of(dsi);
    q.output = PllOutput::Dsi;
    q.port_clock = port_clock_khz;
    PllHwState state;
    uint32_t index = 0;
    if (((pll_held_ >> dsi) & 1u) == 0) {
      if (p_.pll.compute(q, &state) != PllStatus::Ok || p_.pll.acquire(q, state, &index) != PllStatus::Ok) [[unlikely]] return false;
      pll_held_ = uint8_t(pll_held_ | (1u << dsi));
    }
    if (p_.pll.route(q.port) != PllStatus::Ok) [[unlikely]] return false;
  }
  return true;
}

void IntelDisplaySklDsiPanel::release_plls() {
  for (uint8_t dsi = 0; dsi < 2; ++dsi) {
    if (!((pll_held_ >> dsi) & 1u)) continue;
    (void)p_.pll.unroute(port_of(dsi));
    (void)p_.pll.release(port_of(dsi));
  }
  pll_held_ = 0;
}

void IntelDisplaySklDsiPanel::ddi_clock_gate(uint8_t dsi, bool gated) {
  if (dsi > 1 || ((pll_held_ >> dsi) & 1u) == 0) [[unlikely]] return;
  (void)(gated ? p_.pll.unroute(port_of(dsi)) : p_.pll.route(port_of(dsi)));
}

bool IntelDisplaySklDsiPanel::lanes_power_up(uint8_t dsi, uint32_t lanes) {
  if (dsi > 1) [[unlikely]] return false;
  return p_.combo.power_down_lanes(port_to_phy(p_.info, port_of(dsi)), lanes, false, true);
}

bool IntelDisplaySklDsiPanel::backlight(bool on) {
  // 12.16.5: DCS when the VBT asks for it, else the PWM controller; none of either: the panel's Backlight On/Off sequences switch it.
  if (dcs_backlight_.has_value()) {
    if (on) return dcs_backlight_->enable(dcs_backlight_->max_level()) == AuxBacklightStatus::Ok;
    return dcs_backlight_->disable() == AuxBacklightStatus::Ok;
  }
  if (p_.backlight == nullptr) return true;
  if (on) p_.backlight->enable(plan_.pipe, 255, 255);
  else p_.backlight->disable();
  return true;
}

// ------------------------------------------------------------------ the panel side of the VBT sequences (8.6.7)

bool IntelDisplaySklDsiPanel::gpio(const MipiElement& e) {
  using namespace dsigpio;
  if (bxt_ || e.gpio_number >= kNativeCount) {
    // A SoC GPIO: the platform's GPIO controller (Broxton/Gemini Lake, or a number the display does not drive).
    return p_.bus != nullptr && p_.bus->gpio(e.gpio_index, e.gpio_number, e.gpio_level);
  }
  const uint8_t panel = e.gpio_number >= kSecond ? 1 : 0;
  switch (uint8_t(e.gpio_number % kSecond)) {
    case kPanelReset: {
      // The HPD pin of DDI A / B as an output: detection off, the output-data bit the level. The status bits are written as 0 (they
      // are write-1-to-clear, and a pending pulse of another pin must not be lost).
      uint32_t v = p_.r.read32(kShotplugCtlDdi) & ~kHpdStatusAll;
      v &= ~hpd_enable(panel);
      v = e.gpio_level ? (v | hpd_output(panel)) : (v & ~hpd_output(panel));
      p_.r.write32(kShotplugCtlDdi, v);
      return true;
    }
    case kPanelPower:
      p_.r.update32(panel == 0 ? kPpControl0 : kPpControl1, kPpPowerOn, e.gpio_level ? kPpPowerOn : 0u);
      return true;
    case kBacklightEnable:
      p_.r.update32(panel == 0 ? kPpControl0 : kPpControl1, kPpBacklightEnable, e.gpio_level ? kPpBacklightEnable : 0u);
      return true;
    case kAvee:
      // The masked GPIO register: only the clock pin's fields are written (the data pin's mask bits are 0).
      p_.r.write32(panel == 0 ? kGpio1 : kGpio2, kClockOut | (e.gpio_level ? kClockValue : 0u));
      return true;
    case kVio:
      p_.r.write32(panel == 0 ? kGpio1 : kGpio2, kDataOut | (e.gpio_level ? kDataValue : 0u));
      return true;
    default: return false;
  }
}

bool IntelDisplaySklDsiPanel::i2c(const MipiElement& e) {
  return p_.bus != nullptr && p_.bus->i2c_write(e.i2c_bus, e.i2c_address, e.i2c_register, e.payload);
}

// 8.6.7: an SPI element is not executed (the reference driver skips it; its target is not described). Skipping it is the documented
// behaviour of the sequence, not a request that failed.
bool IntelDisplaySklDsiPanel::spi(const MipiElement& e) {
  (void)e;
  return true;
}

bool IntelDisplaySklDsiPanel::pmic(const MipiElement& e) {
  return p_.bus != nullptr && p_.bus->pmic_update(e.pmic_address, e.pmic_register, e.pmic_value, e.pmic_mask);
}

}  // namespace hardware::intel_display_skl
