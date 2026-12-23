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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPllProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

namespace {

// Scan-line waits of section 12.1 (steps 7 and 10, disable step 3) and of the vblank wait on parts without the G4x frame counter.
constexpr uint64_t kScanlineTimeoutUs = 100000;
constexpr uint64_t kScanlinePollUs = 10;
constexpr uint64_t kScanlineStopSampleUs = 5000;   // disable step 3 on Gen2/Gen3: two samples 5 ms apart
constexpr uint64_t kTransconfStateTimeoutUs = 100000;
constexpr uint64_t kTransconfStatePollUs = 100;

[[nodiscard]] bool gmch_mode_set_platform(Platform p) { return is_gmch(p) && !is_vlv_or_chv(p); }

[[nodiscard]] uint32_t scanline(const DisplayIo& io, uint8_t pipe) { return reg::kPipedslLineMask.take(io.read(reg::kPipedsl, pipe)); }

// The line the vertical blank starts on as PIPEDSL counts it (field lines when interlaced, section 6.1).
[[nodiscard]] uint32_t vblank_start_line(const DisplayMode& mode) {
  const uint32_t start = mode.vblank_start != 0 ? mode.vblank_start : mode.vdisplay;
  return mode.interlace ? (start + 1) / 2 : start;
}

// Polls PIPEDSL until `done(line)`, bounded by kScanlineTimeoutUs.
template <typename Done>
[[nodiscard]] bool wait_line(const DisplayIo& io, uint8_t pipe, Done done) {
  const uint64_t start = io.time().now_us();
  while (!done(scanline(io, pipe))) {
    if (io.time().now_us() - start >= kScanlineTimeoutUs) [[unlikely]] return false;
    io.delay_us(kScanlinePollUs);
  }
  return true;
}

void note(DisplayStatus& first, DisplayStatus status) {
  if (first == DisplayStatus::Ok && status != DisplayStatus::Ok) [[unlikely]] first = status;
}

[[nodiscard]] uint32_t bpc_bits(uint32_t bpc) {
  return bpc == 6 ? reg::kTransconfBpc6 : (bpc == 10 ? reg::kTransconfBpc10 : reg::kTransconfBpc8);
}

}  // namespace

const char* pipe_plan_check_name(PipePlanCheck check) {
  switch (check) {
    case PipePlanCheck::Ok: return "ok";
    case PipePlanCheck::WrongPlatform: return "wrong platform";
    case PipePlanCheck::NoSuchPipe: return "no such pipe";
    case PipePlanCheck::ModeInvalid: return "mode invalid";
    case PipePlanCheck::ClockTooHigh: return "clock too high";
    case PipePlanCheck::BadBpc: return "bad bpc";
    case PipePlanCheck::GammaUnsupported: return "gamma mode unsupported";
    case PipePlanCheck::NoPll: return "no pll dividers";
    case PipePlanCheck::BadLink: return "bad link";
    case PipePlanCheck::FitterRefused: return "panel fitter refused";
    case PipePlanCheck::PlaneRefused: return "plane refused";
    case PipePlanCheck::FdiLanes: return "not enough fdi lanes";
    case PipePlanCheck::BadPort: return "bad port";
  }
  return "unknown";
}

DisplayMode gmch_dummy_mode() {
  // The VESA 640x480 at 60 Hz mode (25.175 MHz, negative syncs).
  DisplayMode mode;
  mode.clock_khz = 25175;
  mode.hdisplay = 640;
  mode.hsync_start = 656;
  mode.hsync_end = 752;
  mode.htotal = 800;
  mode.vdisplay = 480;
  mode.vsync_start = 490;
  mode.vsync_end = 492;
  mode.vtotal = 525;
  return mode;
}

uint32_t gmch_transconf(Platform platform, const GmchPipeRequest& request, bool double_wide, bool sdvo) {
  uint32_t value = 0;
  if (double_wide) value |= reg::kTransconfDoubleWide;
  if (is_g4x(platform)) {
    value |= bpc_bits(request.bpc);
    // Dithering only makes sense below 30 bpp (10 bpc needs none).
    if (request.dither && request.bpc * 3 < 30) value |= reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp;
  }
  if (request.mode.interlace) {
    value |= (display_generation(platform) < 4 || sdvo) ? reg::kTransconfInterlaceWFieldIndication : reg::kTransconfInterlaceWSyncShift;
  }
  if (request.gamma == GammaMode::Legacy10) value |= reg::kTransconfGammaModeMaskI9xx;
  // Frame start delay 0 (bits 28:27 left clear).
  return value;
}

Optional<GmchPipePlan> plan_gmch_pipe(const Chip& chip, const GmchPipeRequest& request, const IModeSetEncoder& encoder, PipePlanCheck* why) {
  const auto fail = [why](PipePlanCheck check) -> Optional<GmchPipePlan> {
    if (why) *why = check;
    return {};
  };
  const Platform p = chip.platform;
  if (!gmch_mode_set_platform(p)) [[unlikely]] return fail(PipePlanCheck::WrongPlatform);
  const RegisterMap map(chip);
  if (request.pipe >= map.pipes()) [[unlikely]] return fail(PipePlanCheck::NoSuchPipe);
  GmchPipePlan plan;
  plan.request = request;
  const DisplayMode& mode = request.mode;
  plan.mode_status = validate_mode(p, mode, false);
  if (plan.mode_status != ModeStatus::Ok) [[unlikely]] return fail(PipePlanCheck::ModeInvalid);
  const bool bpc_field = is_g4x(p);
  if (!(request.bpc == 6 || request.bpc == 8 || (bpc_field && request.bpc == 10))) [[unlikely]] return fail(PipePlanCheck::BadBpc);
  if (!gamma_mode_supported(chip, request.gamma) || request.gamma == GammaMode::Precision10 || request.gamma == GammaMode::Split) [[unlikely]] {
    return fail(PipePlanCheck::GammaUnsupported);
  }
  if (request.pixel_multiplier == 0 || request.pixel_multiplier > 6) [[unlikely]] return fail(PipePlanCheck::NoPll);
  if (request.cdclk_khz != 0) {
    const PipeClock limit = pipe_clock_limit(p, request.pipe, request.cdclk_khz, mode.clock_khz);
    if (mode.clock_khz > limit.max_khz) [[unlikely]] return fail(PipePlanCheck::ClockTooHigh);
    plan.double_wide = limit.double_wide && display_generation(p) < 4;
  }

  // The PLL (section 12.5): the fixed DisplayPort dividers at the link rate, the SDVO TV clock input, or a search for the dot clock.
  const uint32_t reference = request.reference_khz != 0 ? request.reference_khz : pll_reference_khz(p);
  const PllOutput output = encoder.pll_output();
  const Optional<DpLinkConfig> link = encoder.dp_link();
  Optional<PllDividers> dividers;
  if (link.has_value()) {
    const DpLinkConfig& l = link.value();
    // Only the G4x ports B to D are DisplayPort on these parts (section 12.6), at 1.62 or 2.7 Gbit/s on 1, 2 or 4 lanes.
    if (!is_g4x(p) || !(l.lanes == 1 || l.lanes == 2 || l.lanes == 4) || !(l.rate_khz == 162000 || l.rate_khz == 270000)) [[unlikely]] {
      return fail(PipePlanCheck::BadLink);
    }
    // The stream must fit the link: pixel clock * bpp against rate * lanes * 8 (8b/10b: one byte per symbol per lane).
    if (static_cast<uint64_t>(mode.clock_khz) * request.bpc * 3 > static_cast<uint64_t>(l.rate_khz) * l.lanes * 8) [[unlikely]] {
      return fail(PipePlanCheck::BadLink);
    }
    const Optional<LinkMN> mn = compute_link_mn(request.bpc * 3, l.lanes, mode.clock_khz, l.rate_khz);
    if (!mn.has_value()) [[unlikely]] return fail(PipePlanCheck::BadLink);
    plan.has_mn = true;
    plan.mn = mn.value();
    dividers = dp_fixed_pll(p, l.rate_khz, reference);
    plan.port_clock_khz = l.rate_khz;
  } else {
    const uint32_t dot = request.port_clock_khz != 0 ? request.port_clock_khz : mode.clock_khz * request.pixel_multiplier;
    if (request.reference == PllReference::SdvoTvClock) {
      dividers = sdvo_tv_pll(dot);
    } else {
      const bool lvds = output == PllOutput::Lvds;
      const PllTable table = select_pll_table(p, output, request.lvds_dual_link, false);
      dividers = find_pll(p, table, dot, reference, lvds, request.lvds_dual_link);
    }
  }
  if (!dividers.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
  plan.dividers = dividers.value();
  if (!link.has_value()) plan.port_clock_khz = plan.dividers.dot;
  DpllConfig config;
  config.output = output;
  config.reference = request.reference;
  config.pixel_multiplier = request.pixel_multiplier;
  config.lvds_dual_link = request.lvds_dual_link;
  config.pipe = request.pipe;
  const Optional<DpllRegisters> dpll = encode_dpll(chip, plan.dividers, config);
  if (!dpll.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
  plan.dpll = dpll.value();

  // Timings, PIPESRC and TRANSCONF (step 2).
  const bool sdvo = encoder.sdvo_timing();
  const uint16_t source_width = request.source_width != 0 ? request.source_width : mode.hdisplay;
  const uint16_t source_height = request.source_height != 0 ? request.source_height : mode.vdisplay;
  plan.timings = encode_timings(p, mode, sdvo, source_width, source_height);
  plan.transconf = gmch_transconf(p, request, plan.double_wide, sdvo);

  // The panel fitter (step 5) when the source differs from the mode.
  if (source_width != mode.hdisplay || source_height != mode.vdisplay) {
    plan.fit.pipe = request.pipe;
    plan.fit.source_width = source_width;
    plan.fit.source_height = source_height;
    plan.fit.panel_width = mode.hdisplay;
    plan.fit.panel_height = mode.vdisplay;
    plan.fit.mode = request.fit;
    plan.fit.dither_18bit = request.fit_dither_18bit;
    plan.fit_check = compute_gmch_fit(chip, plan.fit, &plan.fit_registers);
    if (plan.fit_check == FitCheck::Ok) plan.fitter = true;
    else if (plan.fit_check != FitCheck::NoScaling) [[unlikely]] return fail(PipePlanCheck::FitterRefused);
  }

  // The primary plane (step 8).
  if (request.has_plane) {
    if (request.plane.pipe != request.pipe) [[unlikely]] {
      plan.plane_check = PlaneCheck::NoSuchPlane;
      return fail(PipePlanCheck::PlaneRefused);
    }
    const Optional<PrimaryPlaneRegisters> registers = compute_primary_plane(chip, request.plane, &plan.plane_check);
    if (!registers.has_value()) [[unlikely]] return fail(PipePlanCheck::PlaneRefused);
    plan.plane_registers = registers.value();
  }

  // The pipe as the watermarks see it (section 12.19).
  plan.watermark.active = true;
  plan.watermark.pixel_rate_khz = mode.clock_khz;
  plan.watermark.htotal = mode.htotal;
  plan.watermark.primary.enabled = request.has_plane;
  plan.watermark.primary.width = request.has_plane ? request.plane.width : 0;
  plan.watermark.primary.cpp = request.has_plane ? bytes_per_pixel(request.plane.format) : 4;
  plan.watermark.primary_tiled = !request.has_plane || request.plane.tiling == Tiling::X;
  if (why) *why = PipePlanCheck::Ok;
  return plan;
}

PipeReadout gmch_expected_readout(const Chip& chip, const GmchPipePlan& plan, uint32_t outputs) {
  const Platform p = chip.platform;
  PipeReadout r;
  r.pipe = plan.request.pipe;
  r.transcoder = plan.request.pipe;
  r.transconf = plan.transconf | reg::kTransconfEnable;
  r.active = true;
  r.interlace = plan.request.mode.interlace;
  r.double_wide = display_generation(p) < 4 && plan.double_wide;
  r.bpc = is_g4x(p) ? static_cast<uint8_t>(plan.request.bpc) : 8;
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
  r.clock.source = ClockSource::GmchDpll;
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

IntelDisplayLegacyGmchModeSet::IntelDisplayLegacyGmchModeSet(const DisplayIo& io, const GmchModeSetConfig& config)
    : io_(io), config_(config) {
  pipe_count_ = io.map().pipes() < kMaxPipes ? io.map().pipes() : kMaxPipes;
}

EncoderContext IntelDisplayLegacyGmchModeSet::context_of(const GmchPipePlan& plan) const {
  EncoderContext context;
  context.pipe = plan.request.pipe;
  context.transcoder = plan.request.pipe;
  context.mode = plan.request.mode;
  context.bpc = plan.request.bpc;
  context.port_clock_khz = plan.port_clock_khz;
  return context;
}

void IntelDisplayLegacyGmchModeSet::set_underruns(uint8_t pipe, bool enabled) {
  // Section 16: underruns are expected while a pipe changes state; reporting is off for the duration.
  if (config_.interrupts) (void)config_.interrupts->set_underrun_reporting(pipe, enabled);
}

void IntelDisplayLegacyGmchModeSet::write_pipe_registers(const GmchPipePlan& plan, bool keep_running) {
  const uint8_t pipe = plan.request.pipe;
  if (plan.has_mn) {
    io_.write(reg::kPipeDataMG4x, data_m_register(plan.mn), pipe);
    io_.write(reg::kPipeDataNG4x, plan.mn.data_n, pipe);
    io_.write(reg::kPipeLinkMG4x, plan.mn.link_m, pipe);
    io_.write(reg::kPipeLinkNG4x, plan.mn.link_n, pipe);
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
  // i830: the pipe never stops, so the enable bit stays set in every write.
  io_.write(reg::kTransconf, plan.transconf | (keep_running ? reg::kTransconfEnable : 0u), pipe);
  io_.post(reg::kTransconf, pipe);
}

DisplayStatus IntelDisplayLegacyGmchModeSet::load_palette(const GmchPipePlan& plan, ArrayView<const Rgb16> gamma) {
  const GammaMode mode = plan.request.gamma;
  const uint32_t points = gamma_points(mode);
  if (gamma.size() != 0) return load_gamma(io_, plan.request.pipe, mode, gamma);
  // No table given: a linear ramp over the points of the mode (at most 256 on these parts).
  Rgb16 ramp[256];
  if (points == 0 || points > 256) [[unlikely]] return DisplayStatus::InvalidArgument;
  for (uint32_t i = 0; i < points; ++i) {
    const uint16_t value = static_cast<uint16_t>(points == 1 ? 0xFFFFu : (i * 0xFFFFu) / (points - 1));
    ramp[i] = Rgb16{value, value, value};
  }
  return load_gamma(io_, plan.request.pipe, mode, ArrayView<const Rgb16>(ramp, points));
}

DisplayStatus IntelDisplayLegacyGmchModeSet::wait_scanline_moves(uint8_t pipe) {
  const uint32_t first = scanline(io_, pipe);
  return wait_line(io_, pipe, [first](uint32_t line) { return line != first; }) ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::wait_scanline_stops(uint8_t pipe) {
  // Two samples 5 ms apart that agree: the pipe has stopped (up to 100 ms).
  const uint64_t start = io_.time().now_us();
  uint32_t last = scanline(io_, pipe);
  for (;;) {
    io_.delay_us(kScanlineStopSampleUs);
    const uint32_t now = scanline(io_, pipe);
    if (now == last) return DisplayStatus::Ok;
    last = now;
    if (io_.time().now_us() - start >= kScanlineTimeoutUs) [[unlikely]] return DisplayStatus::Timeout;
  }
}

DisplayStatus IntelDisplayLegacyGmchModeSet::wait_vblank(uint8_t pipe, const DisplayMode& mode) {
  if (has_g4x_frame_counter(io_.platform())) return wait_frames(io_, pipe, 1, true);
  // No usable frame counter: the next start of vertical blank found from the scan line (leave the blank, then reach it again).
  const uint32_t start = vblank_start_line(mode);
  const bool seen = wait_line(io_, pipe, [start](uint32_t line) { return line < start; }) &&
                    wait_line(io_, pipe, [start](uint32_t line) { return line >= start; });
  return seen ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::stop_transcoder(uint8_t pipe) {
  // Disable step 3: TRANSCONF_ENABLE (and TRANSCONF_DOUBLE_WIDE) cleared; Gen4: the state bit (bit 30) clears within 100 ms; Gen2/Gen3:
  // the scan line stops.
  // (Bit 30 is TRANSCONF_DOUBLE_WIDE before Gen4 and the read-only state bit from Gen4 on.)
  const bool gen4 = display_generation(io_.platform()) >= 4;
  const uint32_t value = io_.read(reg::kTransconf, pipe) & ~(reg::kTransconfEnable | (gen4 ? 0u : reg::kTransconfDoubleWide));
  io_.write(reg::kTransconf, value, pipe);
  io_.post(reg::kTransconf, pipe);
  if (gen4) {
    return io_.wait(reg::kTransconf, reg::kTransconfStateEnable, 0, kTransconfStateTimeoutUs, kTransconfStatePollUs, pipe) ? DisplayStatus::Ok
                                                                                                                             : DisplayStatus::Timeout;
  }
  return wait_scanline_stops(pipe);
}

DisplayStatus IntelDisplayLegacyGmchModeSet::run_dummy(uint8_t pipe) {
  // i830 (section 12.1 step 8): the pipe and its PLL keep running a 640x480 mode from the DAC PLL limits.
  const Platform p = io_.platform();
  const DisplayMode mode = gmch_dummy_mode();
  const uint32_t reference = pll_reference_khz(p);
  const Optional<PllDividers> dividers = find_pll(p, select_pll_table(p, PllOutput::Analog, false, false), mode.clock_khz, reference, false, false);
  if (!dividers.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  DpllConfig config;
  config.pipe = pipe;
  const Optional<DpllRegisters> dpll = encode_dpll(io_.chip(), dividers.value(), config);
  if (!dpll.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  GmchPipePlan plan;
  plan.request.pipe = pipe;
  plan.request.mode = mode;
  plan.timings = encode_timings(p, mode, false);
  DisplayStatus status = gmch_pll_enable(io_, pipe, dpll.value());
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  write_pipe_registers(plan, true);
  status = wait_scanline_moves(pipe);
  pipes_[pipe].dummy = true;
  return status;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::enable_pipe(const GmchPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma) {
  const Platform p = io_.platform();
  if (!gmch_mode_set_platform(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  const bool always_on = capabilities(io_.chip()).pipes_always_on;
  if (!always_on && (io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  const EncoderContext context = context_of(plan);
  set_underruns(pipe, false);

  // Step 2: M/N, timings, PIPESRC, TRANSCONF without the enable bit.
  write_pipe_registers(plan, always_on);
  // Step 3: encoder pre-enable.
  DisplayStatus status = encoder.pre_enable(context);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)encoder.post_disable(context);
    if (always_on) (void)run_dummy(pipe);
    return status;
  }
  // Step 4: the PLL.
  status = gmch_pll_enable(io_, pipe, plan.dpll);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)encoder.post_disable(context);
    if (always_on) (void)run_dummy(pipe);
    return status;
  }
  pipes_[pipe].dummy = false;
  // Step 5: the panel fitter and the palette (writable now that the PLL runs).
  if (plan.fitter) {
    if (always_on) {
      // The i830 pipe never stops, so the fitter is written with the pipe running (the only time it can be).
      if (plan.fit_registers.ratios) io_.write(reg::kPfitPgmRatios, plan.fit_registers.pfit_pgm_ratios);
      io_.write(reg::kPfitControl, plan.fit_registers.pfit_control);
    } else {
      status = program_panel_fitter(io_, plan.fit);
    }
  }
  if (status == DisplayStatus::Ok) status = load_palette(plan, gamma);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    if (plan.fitter) {
      if (always_on) io_.write(reg::kPfitControl, 0);
      else (void)disable_panel_fitter(io_, pipe);
    }
    (void)encoder.post_disable(context);
    if (always_on) (void)run_dummy(pipe);
    else (void)gmch_pll_disable(io_, pipe);
    return status;
  }
  // Step 6: the watermarks of the new configuration (CxSR off while a pipe is added, section 15.3).
  PipeState& state = pipes_[pipe];
  state.in_use = true;
  state.plan = plan;
  state.encoder = &encoder;
  state.plane = plan.request.has_plane ? plan.request.plane.plane : pipe;
  state.plane_on = false;
  status = write_watermarks();
  // Step 7: the transcoder; Gen2 (no frame counter) waits until the scan line moves.
  if (status == DisplayStatus::Ok) {
    io_.write(reg::kTransconf, plan.transconf | reg::kTransconfEnable, pipe);
    io_.post(reg::kTransconf, pipe);
    if (is_gen2(p)) status = wait_scanline_moves(pipe);
  }
  // Step 8: vblank interrupts, then the plane.
  if (status == DisplayStatus::Ok) {
    if (config_.interrupts) status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
    if (status == DisplayStatus::Ok && plan.request.has_plane) {
      write_primary_plane(io_, state.plane, plan.plane_registers);
      state.plane_on = true;
    }
  }
  // Step 9: the encoder.
  if (status == DisplayStatus::Ok) status = encoder.enable(context);
  // Step 10: Gen2 waits one vblank.
  if (status == DisplayStatus::Ok && is_gen2(p)) status = wait_vblank(pipe, plan.request.mode);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)disable_pipe(pipe);
    return status;
  }
  set_underruns(pipe, true);
  // CxSR again if the new configuration allows it.
  return enable_cxsr_if_allowed();
}

DisplayStatus IntelDisplayLegacyGmchModeSet::disable_pipe(uint8_t pipe) {
  const Platform p = io_.platform();
  if (!gmch_mode_set_platform(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  PipeState& state = pipes_[pipe];
  if (!state.in_use || state.encoder == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  const bool always_on = capabilities(io_.chip()).pipes_always_on;
  const EncoderContext context = context_of(state.plan);
  DisplayStatus first = DisplayStatus::Ok;
  set_underruns(pipe, false);
  // Step 1: Gen2 waits one vblank; the encoder's disable.
  if (is_gen2(p)) note(first, wait_vblank(pipe, state.plan.request.mode));
  note(first, state.encoder->disable(context));
  // Step 2: the plane and the vblank interrupts.
  if (state.plane_on) {
    disable_primary_plane(io_, state.plane);
    state.plane_on = false;
  }
  if (config_.interrupts) note(first, config_.interrupts->disable_pipe_events(pipe, kPipeVblank));
  // Step 3: the transcoder (never on i830).
  if (!always_on) note(first, stop_transcoder(pipe));
  // Step 4: the panel fitter.
  if (state.plan.fitter) {
    if (always_on) io_.write(reg::kPfitControl, 0);
    else note(first, disable_panel_fitter(io_, pipe));
  }
  // Step 5: the encoder's post-disable.
  note(first, state.encoder->post_disable(context));
  // Step 6: the PLL (i830: the dummy mode instead, step 8).
  if (always_on) note(first, run_dummy(pipe));
  else note(first, gmch_pll_disable(io_, pipe));
  note(first, state.encoder->post_pll_disable(context));
  // Step 7: the watermarks without the pipe.
  state.in_use = false;
  state.encoder = nullptr;
  note(first, write_watermarks());
  note(first, enable_cxsr_if_allowed());
  return first;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::switch_off_firmware(const PipeReadout& readout) {
  // Whatever the firmware lit on the pipe, in the order of the disable sequence: the plane, the ports, the transcoder, the fitter, the
  // PLL. The firmware's port objects are not known here, so each port is switched off by its enable bit (the LVDS panel through the
  // sequencer first).
  const Chip& chip = io_.chip();
  const Platform p = chip.platform;
  const uint8_t pipe = readout.pipe;
  const bool always_on = capabilities(chip).pipes_always_on;
  DisplayStatus first = DisplayStatus::Ok;
  if (readout.plane.enabled) disable_primary_plane(io_, readout.plane.plane);
  const uint32_t outputs = readout.outputs;
  if (outputs & kOutputVga) {
    CrtSettings settings;
    settings.pipe = pipe;
    note(first, crt_set_dpms(io_, settings, CrtDpms::Off));
  }
  if (outputs & kOutputLvds) {
    IntelDisplayLegacyPps pps(io_, 0);
    pps.backlight_disable();
    note(first, pps.power_off());
    if (const Optional<reg::Reg> lvds = lvds_register(chip); lvds.has_value()) {
      (void)io_.modify(lvds.value(), reg::kLvdsPortEn, 0);
      io_.post(lvds.value());
    }
  }
  for (uint8_t port = 1; port <= 2; ++port) {
    const uint32_t bits = (kOutputHdmiB | kOutputSdvoB) << (port - 1);
    if (!(outputs & bits)) continue;
    // SDVO B and C (and the G4x HDMI ports in the same registers): written twice (section 16).
    const reg::Reg& r = port == 1 ? reg::kGen3Sdvob : reg::kGen3Sdvoc;
    const uint32_t value = io_.read(r) & ~reg::kSdvoEnable;
    io_.write(r, value);
    io_.write(r, value);
    io_.post(r);
  }
  for (uint8_t port = 1; port <= 3; ++port) {
    if (!(outputs & (kOutputDpA << port))) continue;
    if (const Optional<reg::Reg> dp = dp_port_register(chip, port); dp.has_value()) {
      (void)io_.modify(dp.value(), reg::kDpPortEn, 0);
      io_.post(dp.value());
    }
  }
  for (uint8_t i = 0; i < 3; ++i) {
    if (!(outputs & (kOutputDvoA << i))) continue;
    (void)io_.modify(reg::kDvo, reg::kDvoEnable, 0, i);
    io_.post(reg::kDvo, i);
  }
  if (outputs & kOutputTv) {
    (void)io_.modify(reg::kTvCtl, reg::kTvEncEnable, 0);
    io_.post(reg::kTvCtl);
  }
  if (always_on) {
    if (readout.fitter.enabled) io_.write(reg::kPfitControl, 0);
    note(first, run_dummy(pipe));
    return first;
  }
  if (readout.active) note(first, stop_transcoder(pipe));
  if (readout.fitter.enabled) note(first, disable_panel_fitter(io_, pipe));
  if (readout.clock.source == ClockSource::GmchDpll && gmch_mode_set_platform(p)) note(first, gmch_pll_disable(io_, pipe));
  return first;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks) {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  if (pipes_[pipe].dummy) return DisplayStatus::Ok;   // i830: our own dummy mode runs there
  PipeReadout firmware;
  const DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!(firmware.active)) return DisplayStatus::Ok;
  return switch_off_firmware(firmware);
}

DisplayStatus IntelDisplayLegacyGmchModeSet::take_over(const GmchPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                                       TakeoverResult* result, ArrayView<const Rgb16> gamma) {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  TakeoverResult outcome;
  PipeReadout firmware;
  DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  outcome.firmware_active = firmware.active;
  const PipeReadout expected = gmch_expected_readout(io_.chip(), plan, encoder.outputs());
  outcome.mismatch = compare_readout(io_.platform(), firmware, expected);
  if (outcome.mismatch == 0) {
    // Keep the firmware's pipe: it runs exactly this plan. Only the parts the mode set owns afterwards are brought in line.
    PipeState& state = pipes_[pipe];
    state.in_use = true;
    state.dummy = false;
    state.plan = plan;
    state.encoder = &encoder;
    state.plane = plan.request.has_plane ? plan.request.plane.plane : pipe;
    state.plane_on = plan.request.has_plane;
    if (plan.request.has_plane) write_primary_plane(io_, state.plane, plan.plane_registers);
    if (config_.interrupts) status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
    if (status == DisplayStatus::Ok) status = write_watermarks();
    if (status == DisplayStatus::Ok) status = enable_cxsr_if_allowed();
    outcome.adopted = status == DisplayStatus::Ok;
    if (result) *result = outcome;
    return status;
  }
  if (firmware.active) {
    status = switch_off_firmware(firmware);
    if (status != DisplayStatus::Ok) [[unlikely]] {
      if (result) *result = outcome;
      return status;
    }
  }
  if (result) *result = outcome;
  return enable_pipe(plan, encoder, gamma);
}

DisplayStatus IntelDisplayLegacyGmchModeSet::detect_crt_load(IntelDisplayLegacyCrtDetect& detect, IVgaPorts& ports, IModeSetEncoder& crt,
                                                             bool* connected) {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  for (uint8_t pipe = 0; pipe < pipe_count_; ++pipe) {
    if (pipes_[pipe].in_use && pipes_[pipe].encoder == &crt) return detect.detect_load(ports, pipe, connected);
  }
  // No pipe drives the CRT: a free pipe runs the 640x480 mode through it for the detection (section 12.11).
  uint8_t free = pipe_count_;
  for (uint8_t pipe = 0; pipe < pipe_count_ && free == pipe_count_; ++pipe) {
    if (!pipes_[pipe].in_use) free = pipe;
  }
  if (free == pipe_count_) [[unlikely]] return DisplayStatus::WrongState;
  GmchPipeRequest request;
  request.pipe = free;
  request.mode = gmch_dummy_mode();
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(io_.chip(), request, crt);
  if (!plan.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  DisplayStatus status = enable_pipe(plan.value(), crt);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  status = detect.detect_load(ports, free, connected);
  const DisplayStatus off = disable_pipe(free);
  return status != DisplayStatus::Ok ? status : off;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::keep_pipes_running() {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!capabilities(io_.chip()).pipes_always_on) return DisplayStatus::Ok;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = 0; pipe < pipe_count_; ++pipe) {
    if (pipes_[pipe].in_use) continue;
    const bool running = (io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0 && (io_.read(reg::kDpll, pipe) & reg::kDpllVcoEnable) != 0;
    if (!running) note(first, run_dummy(pipe));
  }
  return first;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::suspend_pipes() {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    note(first, disable_pipe(pipe));
  }
  return first;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::forget_pipes() {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    state.dummy = false;   // the loss stopped the i830 dummy pipes too
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    const EncoderContext context = context_of(state.plan);
    note(first, state.encoder->disable(context));
    note(first, state.encoder->post_disable(context));
    note(first, state.encoder->post_pll_disable(context));
    state.in_use = false;
    state.encoder = nullptr;
    state.plane_on = false;
  }
  cxsr_ = false;
  cxsr_allowed_ = false;
  return first;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) {
  if (!gmch_mode_set_platform(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  for (uint8_t pipe = 0; pipe < pipe_count_; ++pipe) {
    if (!pipes_[pipe].in_use) pipes_[pipe].dummy = false;   // whatever ran before the loss is gone
  }
  DisplayStatus first = kept_.restore(gamma, [this](const GmchPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> palette) {
    return enable_pipe(plan, encoder, palette);
  });
  note(first, keep_pipes_running());
  return first;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::set_plane_watermark_state(uint8_t pipe, const WmPlane& sprite, const WmPlane& cursor) {
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  pipes_[pipe].sprite = sprite;
  pipes_[pipe].cursor = cursor;
  return update_watermarks();
}

DisplayStatus IntelDisplayLegacyGmchModeSet::update_watermarks() {
  const DisplayStatus status = write_watermarks();
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  return enable_cxsr_if_allowed();
}

bool IntelDisplayLegacyGmchModeSet::compute_plan(WmPlan* out) const {
  const Platform p = io_.platform();
  WmPipe wm[2];
  const uint8_t count = pipe_count_ < 2 ? pipe_count_ : 2;
  for (uint8_t i = 0; i < count; ++i) {
    const PipeState& state = pipes_[i];
    if (state.in_use) {
      wm[i] = state.plan.watermark;
      wm[i].sprite = state.sprite;
      wm[i].cursor = state.cursor;
    } else if (state.dummy) {
      // The i830 dummy pipe fetches nothing but runs.
      wm[i].active = true;
      wm[i].pixel_rate_khz = gmch_dummy_mode().clock_khz;
      wm[i].htotal = gmch_dummy_mode().htotal;
    }
  }
  const ArrayView<const WmPipe> view(wm, count);
  Optional<WmPlan> plan;
  if (is_g4x(p)) plan = compute_g4x_watermarks(view);
  else plan = compute_gmch_watermarks(p, view, io_.read(reg::kDsparb), config_.pineview_latency);
  if (!plan.has_value()) [[unlikely]] return false;
  *out = plan.value();
  return true;
}

DisplayStatus IntelDisplayLegacyGmchModeSet::write_watermarks() {
  WmPlan plan;
  if (!compute_plan(&plan)) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Section 15.3: CxSR off, and a vblank waited for if it was on, before the FIFO values change.
  if (has_cxsr(io_.platform())) {
    bool was = false;
    const DisplayStatus off = set_cxsr(io_, false, &was);
    if (off != DisplayStatus::Ok) [[unlikely]] return off;
    cxsr_ = false;
    if (was) {
      for (uint8_t pipe = 0; pipe < pipe_count_; ++pipe) {
        const bool runs = (io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0;
        if (!runs) continue;
        const DisplayMode mode = pipes_[pipe].in_use ? pipes_[pipe].plan.request.mode : gmch_dummy_mode();
        const DisplayStatus waited = wait_vblank(pipe, mode);
        if (waited != DisplayStatus::Ok) [[unlikely]] return waited;
        break;
      }
    }
  }
  cxsr_allowed_ = plan.cxsr;
  return write_watermark_plan(io_, plan);
}

DisplayStatus IntelDisplayLegacyGmchModeSet::enable_cxsr_if_allowed() {
  if (!has_cxsr(io_.platform()) || !cxsr_allowed_ || cxsr_) return DisplayStatus::Ok;
  const DisplayStatus status = set_cxsr(io_, true);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  cxsr_ = true;
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
