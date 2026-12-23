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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kTransconfStateTimeoutUs = 100000;
constexpr uint64_t kTransconfStatePollUs = 100;

void note(DisplayStatus& first, DisplayStatus status) {
  if (first == DisplayStatus::Ok && status != DisplayStatus::Ok) [[unlikely]] first = status;
}

[[nodiscard]] uint32_t bpc_bits(uint32_t bpc) {
  return bpc == 6 ? reg::kTransconfBpc6 : (bpc == 10 ? reg::kTransconfBpc10 : reg::kTransconfBpc8);
}

[[nodiscard]] bool running(const DisplayIo& io, uint8_t pipe) { return (io.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0; }

}  // namespace

uint32_t vlv_transconf(const VlvPipeRequest& request) {
  uint32_t value = bpc_bits(request.bpc);
  // Dithering only below 30 bpp (10 bpc needs none).
  if (request.dither && request.bpc * 3 < 30) value |= reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp;
  if (request.mode.interlace) value |= reg::kTransconfInterlaceWSyncShift;
  if (request.gamma == GammaMode::Legacy10) value |= reg::kTransconfGammaModeMaskI9xx;
  if (request.limited_range) value |= reg::kTransconfColorRangeSelect;
  // Frame start delay 0 (bits 28:27 left clear).
  return value;
}

Optional<VlvPipePlan> plan_vlv_pipe(const Chip& chip, const VlvPipeRequest& request, const IModeSetEncoder& encoder, PipePlanCheck* why) {
  const auto fail = [why](PipePlanCheck check) -> Optional<VlvPipePlan> {
    if (why) *why = check;
    return {};
  };
  const Platform p = chip.platform;
  if (!is_vlv_or_chv(p)) [[unlikely]] return fail(PipePlanCheck::WrongPlatform);
  const RegisterMap map(chip);
  if (request.pipe >= map.pipes()) [[unlikely]] return fail(PipePlanCheck::NoSuchPipe);
  VlvPipePlan plan;
  plan.request = request;
  const DisplayMode& mode = request.mode;
  plan.mode_status = validate_mode(p, mode, false);
  if (plan.mode_status != ModeStatus::Ok) [[unlikely]] return fail(PipePlanCheck::ModeInvalid);
  if (!(request.bpc == 6 || request.bpc == 8 || request.bpc == 10)) [[unlikely]] return fail(PipePlanCheck::BadBpc);
  if (!gamma_mode_supported(chip, request.gamma) || request.gamma == GammaMode::Precision10 || request.gamma == GammaMode::Split) [[unlikely]] {
    return fail(PipePlanCheck::GammaUnsupported);
  }
  if (request.pixel_multiplier == 0 || request.pixel_multiplier > 6) [[unlikely]] return fail(PipePlanCheck::NoPll);
  if (request.cdclk_khz != 0) {
    const PipeClock limit = pipe_clock_limit(p, request.pipe, request.cdclk_khz, mode.clock_khz);
    if (mode.clock_khz > limit.max_khz) [[unlikely]] return fail(PipePlanCheck::ClockTooHigh);
  }

  // The PLL (section 12.5): the DPIO PLL of the pipe drives VGA, HDMI/DVI and DisplayPort. DSI pipes run from the DSI PLL (12.22);
  // LVDS, SDVO, DVO and the TV encoder do not exist on these parts.
  plan.output = encoder.pll_output();
  if (plan.output != PllOutput::Analog && plan.output != PllOutput::Hdmi && plan.output != PllOutput::DisplayPort &&
      plan.output != PllOutput::Dsi) [[unlikely]] {
    return fail(PipePlanCheck::BadPort);
  }
  if (plan.output == PllOutput::Dsi) {
    // The DSI PLL (section 12.22) clocks the pipe: the encoder runs it in its pre-enable; the DPLL of the pipe stays off. The mode's
    // clock is the pipe clock the DSI PLL gives (plan_dsi's pipe mode).
    if (request.pixel_multiplier != 1) [[unlikely]] return fail(PipePlanCheck::NoPll);
    plan.port_clock_khz = mode.clock_khz;
    plan.lanes = 0;
  } else {
    const uint32_t reference = pll_reference_khz(p);
    const Optional<DpLinkConfig> link = encoder.dp_link();
    Optional<PllDividers> dividers;
    if (link.has_value()) {
      const DpLinkConfig& l = link.value();
      if (!(l.lanes == 1 || l.lanes == 2 || l.lanes == 4) || !(l.rate_khz == 162000 || l.rate_khz == 270000)) [[unlikely]] {
        return fail(PipePlanCheck::BadLink);
      }
      if (static_cast<uint64_t>(mode.clock_khz) * request.bpc * 3 > static_cast<uint64_t>(l.rate_khz) * l.lanes * 8) [[unlikely]] {
        return fail(PipePlanCheck::BadLink);
      }
      const Optional<LinkMN> mn = compute_link_mn(request.bpc * 3, l.lanes, mode.clock_khz, l.rate_khz);
      if (!mn.has_value()) [[unlikely]] return fail(PipePlanCheck::BadLink);
      plan.has_mn = true;
      plan.mn = mn.value();
      plan.lanes = l.lanes;
      dividers = dp_fixed_pll(p, l.rate_khz, reference);
    } else {
      const uint32_t dot = mode.clock_khz * request.pixel_multiplier;
      dividers = find_pll(p, select_pll_table(p, plan.output, false, false), dot, reference, false, false);
    }
    if (!dividers.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
    plan.dividers = dividers.value();
    plan.port_clock_khz = link.has_value() ? link.value().rate_khz : plan.dividers.dot;
    DpllConfig config;
    config.output = plan.output;
    config.pixel_multiplier = request.pixel_multiplier;
    config.pipe = request.pipe;
    const Optional<DpllRegisters> dpll = encode_dpll(chip, plan.dividers, config);
    if (!dpll.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
    plan.dpll = dpll.value();
  }

  // Timings, PIPESRC and TRANSCONF.
  const uint16_t source_width = request.source_width != 0 ? request.source_width : mode.hdisplay;
  const uint16_t source_height = request.source_height != 0 ? request.source_height : mode.vdisplay;
  plan.timings = encode_timings(p, mode, false, source_width, source_height);
  plan.transconf = vlv_transconf(request);

  // The GMCH panel fitter when the source differs from the mode.
  if (source_width != mode.hdisplay || source_height != mode.vdisplay) {
    plan.fit.pipe = request.pipe;
    plan.fit.source_width = source_width;
    plan.fit.source_height = source_height;
    plan.fit.panel_width = mode.hdisplay;
    plan.fit.panel_height = mode.vdisplay;
    plan.fit.mode = request.fit;
    plan.fit_check = compute_gmch_fit(chip, plan.fit, &plan.fit_registers);
    if (plan.fit_check == FitCheck::Ok) plan.fitter = true;
    else if (plan.fit_check != FitCheck::NoScaling) [[unlikely]] return fail(PipePlanCheck::FitterRefused);
  }

  if (request.has_plane) {
    if (request.plane.pipe != request.pipe || request.plane.plane != request.pipe) [[unlikely]] {
      plan.plane_check = PlaneCheck::NoSuchPlane;
      return fail(PipePlanCheck::PlaneRefused);
    }
    const Optional<PrimaryPlaneRegisters> registers = compute_primary_plane(chip, request.plane, &plan.plane_check);
    if (!registers.has_value()) [[unlikely]] return fail(PipePlanCheck::PlaneRefused);
    plan.plane_registers = registers.value();
  }

  // The pipe as the Valleyview/Cherryview watermarks see it (section 12.19).
  plan.watermark.active = true;
  plan.watermark.pixel_rate_khz = mode.clock_khz;
  plan.watermark.htotal = mode.htotal;
  plan.watermark.primary.enabled = request.has_plane;
  plan.watermark.primary.width = request.has_plane ? request.plane.width : 0;
  plan.watermark.primary.cpp = request.has_plane ? static_cast<uint8_t>(bytes_per_pixel(request.plane.format)) : 4;
  if (why) *why = PipePlanCheck::Ok;
  return plan;
}

PipeReadout vlv_expected_readout(const Chip& chip, const VlvPipePlan& plan, uint32_t outputs) {
  PipeReadout r;
  r.pipe = plan.request.pipe;
  r.transcoder = plan.request.pipe;
  r.transconf = plan.transconf | reg::kTransconfEnable;
  r.active = true;
  r.interlace = plan.request.mode.interlace;
  r.bpc = static_cast<uint8_t>(plan.request.bpc);
  r.timings = plan.timings;
  r.mode = decode_timings(plan.timings, r.interlace);
  r.mode.clock_khz = plan.request.mode.clock_khz;
  r.source_width = static_cast<uint16_t>(((plan.timings.pipesrc >> 16) & 0xFFFF) + 1);
  r.source_height = static_cast<uint16_t>((plan.timings.pipesrc & 0xFFFF) + 1);
  if (plan.fitter && (plan.fit_registers.pfit_control & reg::kPfitEnable)) {
    r.fitter.enabled = true;
    r.fitter.control = plan.fit_registers.pfit_control;
    r.fitter.ratios = plan.fit_registers.ratios ? plan.fit_registers.pfit_pgm_ratios : 0;
  }
  r.clock.source = chip.platform == Platform::Cherryview ? ClockSource::ChvDpio : ClockSource::VlvDpio;
  r.clock.has_dividers = true;
  r.clock.dividers = plan.dividers;
  r.clock.port_clock_khz = plan.port_clock_khz;
  r.clock.pixel_multiplier = plan.request.pixel_multiplier;
  r.has_mn = plan.has_mn;
  r.dp = plan.has_mn;
  r.mn = plan.mn;
  r.outputs = outputs;
  if (plan.request.has_plane) {
    r.plane.enabled = true;
    r.plane.plane = plan.request.plane.plane;
    r.plane.control = plan.plane_registers.dspcntr;
    r.plane.stride = plan.plane_registers.dspstride;
  }
  return r;
}

// --- The sequences

IntelDisplayLegacyVlvModeSet::IntelDisplayLegacyVlvModeSet(const DisplayIo& io, const VlvModeSetConfig& config) : io_(io), config_(config) {
  pipe_count_ = io.map().pipes() < kMaxPipes ? io.map().pipes() : kMaxPipes;
}

EncoderContext IntelDisplayLegacyVlvModeSet::context_of(const VlvPipePlan& plan) const {
  EncoderContext context;
  context.pipe = plan.request.pipe;
  context.transcoder = plan.request.pipe;
  context.mode = plan.request.mode;
  context.bpc = plan.request.bpc;
  context.port_clock_khz = plan.port_clock_khz;
  context.chv_phy = config_.chv_phy;
  return context;
}

void IntelDisplayLegacyVlvModeSet::set_underruns(uint8_t pipe, bool enabled) {
  if (config_.interrupts) (void)config_.interrupts->set_underrun_reporting(pipe, enabled);
}

void IntelDisplayLegacyVlvModeSet::wait_vblank() {
  // The watermark transition waits after CxSR went off: one vblank of a running pipe is enough (they all share the memory path).
  vblank_status_ = DisplayStatus::Ok;
  for (uint8_t pipe = 0; pipe < pipe_count_; ++pipe) {
    if (!running(io_, pipe)) continue;
    vblank_status_ = wait_frames(io_, pipe, 1, true);
    return;
  }
}

void IntelDisplayLegacyVlvModeSet::write_pipe_registers(const VlvPipePlan& plan) {
  // Step 1. The M/N registers of Valleyview/Cherryview are the transcoder's PIPE_DATA_M1 set (as read back in section 7.8).
  const uint8_t pipe = plan.request.pipe;
  if (plan.has_mn) {
    io_.write(reg::kPipeDataM1, data_m_register(plan.mn), pipe);
    io_.write(reg::kPipeDataN1, plan.mn.data_n, pipe);
    io_.write(reg::kPipeLinkM1, plan.mn.link_m, pipe);
    io_.write(reg::kPipeLinkN1, plan.mn.link_n, pipe);
  }
  const TimingRegisters& t = plan.timings;
  io_.write(reg::kTransHtotal, t.htotal, pipe);
  io_.write(reg::kTransHblank, t.hblank, pipe);
  io_.write(reg::kTransHsync, t.hsync, pipe);
  io_.write(reg::kTransVtotal, t.vtotal, pipe);
  io_.write(reg::kTransVblank, t.vblank, pipe);
  io_.write(reg::kTransVsync, t.vsync, pipe);
  if (t.has_vsyncshift) io_.write(reg::kTransVsyncshift, t.vsyncshift, pipe);
  io_.write(reg::kPipesrc, t.pipesrc, pipe);
  io_.write(reg::kTransconf, plan.transconf, pipe);
  io_.post(reg::kTransconf, pipe);
  io_.write(reg::kVlvPipeMsaMisc, 0, pipe);
  if (io_.platform() == Platform::Cherryview && pipe == kPipeB) {
    io_.write(reg::kChvBlend, reg::kChvBlendLegacy, pipe);
    io_.write(reg::kChvCanvas, 0, pipe);
  }
}

DisplayStatus IntelDisplayLegacyVlvModeSet::pll_enable(const VlvPipePlan& plan) {
  const uint8_t pipe = plan.request.pipe;
  if (plan.output == PllOutput::Dsi) return DisplayStatus::Ok;   // the encoder's DSI PLL
  if (io_.platform() == Platform::Cherryview) return chv_pll_enable(io_, pipe, plan.dividers, plan.dpll.dpll_md, *config_.chv_dpll_md);
  return vlv_pll_enable(io_, pipe, plan.dividers, plan.output, plan.port_clock_khz, plan.dpll.dpll_md);
}

DisplayStatus IntelDisplayLegacyVlvModeSet::pll_disable(uint8_t pipe, PllOutput output) {
  if (output == PllOutput::Dsi) return DisplayStatus::Ok;   // the encoder's DSI PLL
  return io_.platform() == Platform::Cherryview ? chv_pll_disable(io_, pipe) : vlv_pll_disable(io_, pipe);
}

DisplayStatus IntelDisplayLegacyVlvModeSet::load_palette(const VlvPipePlan& plan, ArrayView<const Rgb16> gamma) {
  const GammaMode mode = plan.request.gamma;
  // A DSI pipe runs from the DSI PLL, not the DPLL that load_gamma otherwise checks.
  const bool dsi = plan.output == PllOutput::Dsi;
  if (gamma.size() != 0) return load_gamma(io_, plan.request.pipe, mode, gamma, dsi);
  const uint32_t points = gamma_points(mode);
  Rgb16 ramp[256];
  if (points == 0 || points > 256) [[unlikely]] return DisplayStatus::InvalidArgument;
  for (uint32_t i = 0; i < points; ++i) {
    const uint16_t value = static_cast<uint16_t>(points == 1 ? 0xFFFFu : (i * 0xFFFFu) / (points - 1));
    ramp[i] = Rgb16{value, value, value};
  }
  return load_gamma(io_, plan.request.pipe, mode, ArrayView<const Rgb16>(ramp, points), dsi);
}

DisplayStatus IntelDisplayLegacyVlvModeSet::stop_transcoder(uint8_t pipe) {
  (void)io_.modify(reg::kTransconf, reg::kTransconfEnable, 0, pipe);
  io_.post(reg::kTransconf, pipe);
  return io_.wait(reg::kTransconf, reg::kTransconfStateEnable, 0, kTransconfStateTimeoutUs, kTransconfStatePollUs, pipe) ? DisplayStatus::Ok
                                                                                                                         : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::write_watermarks() {
  VlvPipe pipes[kMaxPipes];
  for (uint8_t i = 0; i < pipe_count_; ++i) {
    const PipeState& state = pipes_[i];
    if (!state.in_use) continue;
    pipes[i] = state.plan.watermark;
    pipes[i].sprite0 = state.sprite0;
    pipes[i].sprite1 = state.sprite1;
    pipes[i].cursor = state.cursor;
  }
  const Optional<VlvWatermarks> wm = compute_vlv_watermarks(io_.platform(), ArrayView<const VlvPipe>(pipes, pipe_count_));
  if (!wm.has_value() || wm.value().overflow) [[unlikely]] return DisplayStatus::InvalidArgument;
  vblank_status_ = DisplayStatus::Ok;
  const DisplayStatus status = apply_vlv_watermarks(io_, wm.value(), this, &power_);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  return vblank_status_;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::enable_pipe(const VlvPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma) {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (io_.platform() == Platform::Cherryview && (config_.chv_phy == nullptr || config_.chv_dpll_md == nullptr)) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  if (pipes_[pipe].in_use || running(io_, pipe)) [[unlikely]] return DisplayStatus::WrongState;
  // The watermarks with the new pipe must fit before anything is written (a PM2 value that overflows its FIFO refuses the mode).
  {
    VlvPipe pipes[kMaxPipes];
    for (uint8_t i = 0; i < pipe_count_; ++i) {
      if (i == pipe) pipes[i] = plan.watermark;
      else if (pipes_[i].in_use) pipes[i] = pipes_[i].plan.watermark;
    }
    const Optional<VlvWatermarks> wm = compute_vlv_watermarks(io_.platform(), ArrayView<const VlvPipe>(pipes, pipe_count_));
    if (!wm.has_value() || wm.value().overflow) [[unlikely]] return DisplayStatus::InvalidArgument;
  }
  const EncoderContext context = context_of(plan);
  set_underruns(pipe, false);

  // Step 1: M/N, timings, PIPESRC, TRANSCONF without the enable bit, MSA misc, Cherryview pipe B blending.
  write_pipe_registers(plan);
  // Step 2: the port register without its enable bit, the PHY lanes in reset and their clock channel.
  DisplayStatus status = encoder.pre_pll_enable(context);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)encoder.post_disable(context);
    (void)encoder.post_pll_disable(context);
    return status;
  }
  // Step 3: the PLL.
  status = pll_enable(plan);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)encoder.post_disable(context);
    (void)encoder.post_pll_disable(context);
    return status;
  }
  // Step 4: the PHY lanes, signal levels and infoframes; HDMI turns its port on here and waits for the lanes.
  status = encoder.pre_enable(context);
  // Step 5: fitter and palette (the palette needs the PLL running).
  bool fitter_on = false;
  if (status == DisplayStatus::Ok && plan.fitter) {
    status = program_panel_fitter(io_, plan.fit);
    fitter_on = status == DisplayStatus::Ok;
  }
  if (status == DisplayStatus::Ok) status = load_palette(plan, gamma);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    if (fitter_on) (void)disable_panel_fitter(io_, pipe);
    (void)encoder.disable(context);
    (void)encoder.post_disable(context);
    (void)pll_disable(pipe, plan.output);
    (void)encoder.post_pll_disable(context);
    return status;
  }
  PipeState& state = pipes_[pipe];
  state.in_use = true;
  state.plan = plan;
  state.encoder = &encoder;
  state.plane_on = false;
  state.sprite0 = state.sprite1 = state.cursor = VlvPlane{};
  // The watermarks, then the transcoder, vblank events, the plane and the encoder's enable (DP link training, backlight).
  status = write_watermarks();
  if (status == DisplayStatus::Ok) {
    io_.write(reg::kTransconf, plan.transconf | reg::kTransconfEnable, pipe);
    io_.post(reg::kTransconf, pipe);
    if (config_.interrupts) status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
  }
  if (status == DisplayStatus::Ok && plan.request.has_plane) {
    write_primary_plane(io_, pipe, plan.plane_registers);
    state.plane_on = true;
  }
  if (status == DisplayStatus::Ok) status = encoder.enable(context);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)disable_pipe(pipe);
    return status;
  }
  set_underruns(pipe, true);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::disable_pipe(uint8_t pipe) {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  PipeState& state = pipes_[pipe];
  if (!state.in_use || state.encoder == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  const EncoderContext context = context_of(state.plan);
  DisplayStatus first = DisplayStatus::Ok;
  set_underruns(pipe, false);
  note(first, state.encoder->disable(context));
  if (state.plane_on) {
    disable_primary_plane(io_, pipe);
    state.plane_on = false;
  }
  if (config_.interrupts) note(first, config_.interrupts->disable_pipe_events(pipe, kPipeVblank));
  note(first, stop_transcoder(pipe));
  if (state.plan.fitter) note(first, disable_panel_fitter(io_, pipe));
  note(first, state.encoder->post_disable(context));
  note(first, pll_disable(pipe, state.plan.output));
  note(first, state.encoder->post_pll_disable(context));
  state.in_use = false;
  state.encoder = nullptr;
  state.sprite0 = state.sprite1 = state.cursor = VlvPlane{};
  note(first, write_watermarks());
  return first;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::suspend_pipes() {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    note(first, disable_pipe(pipe));
  }
  return first;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::forget_pipes() {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    const EncoderContext context = context_of(state.plan);
    note(first, state.encoder->disable(context));
    note(first, state.encoder->post_disable(context));
    note(first, state.encoder->post_pll_disable(context));
    state = PipeState{};
  }
  return first;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  VlvPowerState now;
  const DisplayStatus read = read_vlv_power_state(io_, &now);
  if (read == DisplayStatus::Ok) power_ = now;
  note(first, read);
  note(first, kept_.restore(gamma, [this](const VlvPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> palette) {
    return enable_pipe(plan, encoder, palette);
  }));
  return first;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::switch_off_firmware(const PipeReadout& readout) {
  // What the firmware lit, in the order of the disable sequence. The firmware's port objects are not known here: each port goes off
  // by its enable bit, then its PHY lanes go back to reset (section 12.21).
  const Chip& chip = io_.chip();
  const bool chv = chip.platform == Platform::Cherryview;
  const uint8_t pipe = readout.pipe;
  DisplayStatus first = DisplayStatus::Ok;
  if (readout.plane.enabled) disable_primary_plane(io_, readout.plane.plane);
  const uint32_t outputs = readout.outputs;
  if (outputs & kOutputVga) {
    CrtSettings settings;
    settings.pipe = pipe;
    note(first, crt_set_dpms(io_, settings, CrtDpms::Off));
  }
  // The PHY ports this pipe drove, for the steps after the PLL.
  uint8_t phy_ports[3] = {};
  uint8_t phy_count = 0;
  for (uint8_t port = kPortB; port <= kPortD; ++port) {
    const bool hdmi = (outputs & (kOutputHdmiB << (port - 1))) != 0;
    const bool dp = (outputs & (kOutputDpA << port)) != 0;
    if (!hdmi && !dp) continue;
    uint32_t lanes = 4;
    if (hdmi) {
      if (const Optional<reg::Reg> r = hdmi_port_register(chip, port); r.has_value()) {
        (void)io_.modify(r.value(), reg::kSdvoEnable | reg::kHdmiAudioEnable, 0);
        io_.post(r.value());
      }
    } else if (const Optional<reg::Reg> r = dp_port_register(chip, port); r.has_value()) {
      lanes = reg::kDpPortWidthMask.take(io_.read(r.value())) + 1;
      (void)io_.modify(r.value(), reg::kDpPortEn, 0);
      io_.post(r.value());
    }
    if (chv) note(first, chv_data_lane_soft_reset(io_, port, lanes == 1 || lanes == 2 || lanes == 4 ? lanes : 4, true));
    else note(first, vlv_phy_post_disable(io_, port));
    phy_ports[phy_count++] = port;
  }
  if (readout.active) note(first, stop_transcoder(pipe));
  if (readout.fitter.enabled) note(first, disable_panel_fitter(io_, pipe));
  if (readout.clock.source == ClockSource::VlvDpio || readout.clock.source == ClockSource::ChvDpio) note(first, pll_disable(pipe, PllOutput::Hdmi));
  if (chv && config_.chv_phy) {
    for (uint8_t i = 0; i < phy_count; ++i) {
      // The common lane 2 override is the one pipe B on channel 0 of PHY 0 needs (section 12.21): the firmware held it then.
      const Optional<DpioPort> where = dpio_port(chip.platform, phy_ports[i]);
      const bool cl2 = where.has_value() && where.value().phy == 0 && where.value().channel == 0 && pipe == kPipeB;
      note(first, chv_phy_post_pll_disable(io_, phy_ports[i], pipe, *config_.chv_phy, cl2));
    }
  }
  return first;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks) {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  PipeReadout firmware;
  const DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!(firmware.active || firmware.clock.source != ClockSource::None)) return DisplayStatus::Ok;
  return switch_off_firmware(firmware);
}

DisplayStatus IntelDisplayLegacyVlvModeSet::take_over(const VlvPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                                      TakeoverResult* result, ArrayView<const Rgb16> gamma) {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  TakeoverResult outcome;
  PipeReadout firmware;
  DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  outcome.firmware_active = firmware.active;
  outcome.mismatch = compare_readout(io_.platform(), firmware, vlv_expected_readout(io_.chip(), plan, encoder.outputs()));
  if (plan.output == PllOutput::Dsi) {
    // The readout of section 7.8 does not see DSI ports or the DSI PLL, so a DSI pipe is never adopted: what the firmware lit is
    // switched off (the DSI output through its own disable steps when a port of it is device-ready, the rest from the readout), then
    // the plan is set.
    outcome.mismatch |= kMismatchOutputs;
    const EncoderContext context = context_of(plan);
    bool lit = false;
    if (encoder.outputs() & kOutputDsiA) lit = lit || (io_.read(dsi::kMipiDeviceReady, 0) & dsi::kDeviceReady) != 0;
    if (encoder.outputs() & kOutputDsiC) lit = lit || (io_.read(dsi::kMipiDeviceReady, 1) & dsi::kDeviceReady) != 0;
    DisplayStatus first = DisplayStatus::Ok;
    if (lit) note(first, encoder.disable(context));
    if (firmware.active || firmware.clock.source != ClockSource::None) note(first, switch_off_firmware(firmware));
    if (lit) note(first, encoder.post_disable(context));
    if (result) *result = outcome;
    if (first != DisplayStatus::Ok) [[unlikely]] return first;
    return enable_pipe(plan, encoder, gamma);
  }
  if (outcome.mismatch == 0) {
    PipeState& state = pipes_[pipe];
    state.in_use = true;
    state.plan = plan;
    state.encoder = &encoder;
    state.plane_on = plan.request.has_plane;
    state.sprite0 = state.sprite1 = state.cursor = VlvPlane{};
    if (plan.request.has_plane) write_primary_plane(io_, pipe, plan.plane_registers);
    if (config_.interrupts) status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
    if (status == DisplayStatus::Ok) status = write_watermarks();
    outcome.adopted = status == DisplayStatus::Ok;
    if (result) *result = outcome;
    return status;
  }
  if (firmware.active || firmware.clock.source != ClockSource::None) {
    status = switch_off_firmware(firmware);
    if (status != DisplayStatus::Ok) [[unlikely]] {
      if (result) *result = outcome;
      return status;
    }
  }
  if (result) *result = outcome;
  return enable_pipe(plan, encoder, gamma);
}

DisplayStatus IntelDisplayLegacyVlvModeSet::set_plane_watermark_state(uint8_t pipe, const VlvPlane& sprite0, const VlvPlane& sprite1,
                                                                      const VlvPlane& cursor) {
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  PipeState& state = pipes_[pipe];
  const VlvPlane old0 = state.sprite0, old1 = state.sprite1, old_cursor = state.cursor;
  state.sprite0 = sprite0;
  state.sprite1 = sprite1;
  state.cursor = cursor;
  const DisplayStatus status = write_watermarks();
  if (status == DisplayStatus::InvalidArgument) [[unlikely]] {
    // The planes do not fit: the old state stays (nothing was written).
    state.sprite0 = old0;
    state.sprite1 = old1;
    state.cursor = old_cursor;
  }
  return status;
}

DisplayStatus IntelDisplayLegacyVlvModeSet::update_watermarks() {
  if (!is_vlv_or_chv(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  return write_watermarks();
}

}  // namespace hardware::intel_display_legacy
