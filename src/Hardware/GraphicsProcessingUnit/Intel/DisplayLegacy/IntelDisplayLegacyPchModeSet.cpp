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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPchModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kTransconfStateTimeoutUs = 100000;
constexpr uint64_t kTransconfStatePollUs = 100;
constexpr uint64_t kScanlineTimeoutUs = 100000;
constexpr uint64_t kScanlinePollUs = 10;
constexpr uint32_t kPchReferenceKhz = 120000;

[[nodiscard]] bool pch_mode_set_chip(const Chip& chip) {
  const Platform p = chip.platform;
  const bool platform = p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge;
  return platform && (chip.pch == Pch::IbexPeak || chip.pch == Pch::CougarPoint);
}

void note(DisplayStatus& first, DisplayStatus status) {
  if (first == DisplayStatus::Ok && status != DisplayStatus::Ok) [[unlikely]] first = status;
}

[[nodiscard]] uint32_t bpc_bits(uint32_t bpc) {
  switch (bpc) {
    case 6: return reg::kTransconfBpc6;
    case 10: return reg::kTransconfBpc10;
    case 12: return reg::kTransconfBpc12;
    default: return reg::kTransconfBpc8;
  }
}

[[nodiscard]] uint32_t gamma_field(GammaMode mode) {
  // TRANSCONF 25:24 on Ironlake and later: 0 the 8-bit palette, 1 the 10-bit precision palette, 3 split gamma (section 5.6).
  return reg::kTransconfGammaModeMaskIlk.place(mode == GammaMode::Legacy8 ? 0u : (mode == GammaMode::Precision10 ? 1u : 3u));
}

// The PCH transcoder a pipe feeds: the same index on Ibex Peak and Cougar Point (section 12.10).
[[nodiscard]] uint8_t transcoder_of(uint8_t pipe) { return pipe; }

}  // namespace

uint32_t pch_transconf(const PchPipeRequest& request, bool sdvo) {
  uint32_t value = bpc_bits(request.bpc);
  if (request.dither && request.bpc * 3 < 30) value |= reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp;
  value |= request.mode.interlace ? reg::kTransconfInterlaceIfIdIlk : reg::kTransconfInterlacePfPdIlk;
  if (request.limited_range && !sdvo) value |= reg::kTransconfColorRangeSelect;
  if (request.ycbcr_output) value |= reg::kTransconfOutputColorspaceYuv709;
  value |= gamma_field(request.gamma);
  value |= reg::kTransconfMsaTimingDelayMask.place(request.msa_timing_delay & 3u);
  return value;
}

Optional<PchPipePlan> plan_pch_pipe(const Chip& chip, const PchPipeRequest& request, const IModeSetEncoder& encoder, PipePlanCheck* why) {
  const auto fail = [why](PipePlanCheck check) -> Optional<PchPipePlan> {
    if (why) *why = check;
    return {};
  };
  if (!pch_mode_set_chip(chip)) [[unlikely]] return fail(PipePlanCheck::WrongPlatform);
  const Platform p = chip.platform;
  const RegisterMap map(chip);
  if (request.pipe >= map.pipes()) [[unlikely]] return fail(PipePlanCheck::NoSuchPipe);
  PchPipePlan plan;
  plan.request = request;
  const DisplayMode& mode = request.mode;
  const Optional<DpLinkConfig> link = encoder.dp_link();
  const Optional<uint8_t> dp_port = encoder.dp_port();
  plan.cpu_edp = link.has_value() && dp_port.has_value() && dp_port.value() == 0;
  plan.pch = !plan.cpu_edp;
  plan.mode_status = validate_mode(p, mode, plan.pch);
  if (plan.mode_status != ModeStatus::Ok) [[unlikely]] return fail(PipePlanCheck::ModeInvalid);
  if (!(request.bpc == 6 || request.bpc == 8 || request.bpc == 10 || request.bpc == 12)) [[unlikely]] return fail(PipePlanCheck::BadBpc);
  if (request.msa_timing_delay > 3) [[unlikely]] return fail(PipePlanCheck::BadBpc);
  if (request.gamma == GammaMode::Legacy10 || !gamma_mode_supported(chip, request.gamma)) [[unlikely]] {
    return fail(PipePlanCheck::GammaUnsupported);
  }
  if (request.pixel_multiplier == 0 || request.pixel_multiplier > 6) [[unlikely]] return fail(PipePlanCheck::NoPll);
  if (request.cdclk_khz != 0) {
    const PipeClock limit = pipe_clock_limit(p, request.pipe, request.cdclk_khz, mode.clock_khz);
    if (mode.clock_khz > limit.max_khz) [[unlikely]] return fail(PipePlanCheck::ClockTooHigh);
  }
  const uint32_t bpp = request.bpc * 3;
  const bool sdvo = encoder.sdvo_timing();
  const PllOutput output = encoder.pll_output();

  // DisplayPort: the link must carry the stream (8b/10b: one byte per symbol per lane).
  if (link.has_value()) {
    const DpLinkConfig& l = link.value();
    if (!(l.lanes == 1 || l.lanes == 2 || l.lanes == 4) || !(l.rate_khz == 162000 || l.rate_khz == 270000)) [[unlikely]] {
      return fail(PipePlanCheck::BadLink);
    }
    if (uint64_t{mode.clock_khz} * bpp > uint64_t{l.rate_khz} * l.lanes * 8) [[unlikely]] return fail(PipePlanCheck::BadLink);
    const Optional<LinkMN> mn = compute_link_mn(bpp, l.lanes, mode.clock_khz, l.rate_khz);
    if (!mn.has_value()) [[unlikely]] return fail(PipePlanCheck::BadLink);
    if (plan.cpu_edp) {
      // CPU eDP drives port A straight from the pipe (no FDI): its M/N goes in the CPU transcoder, its clock is the eDP PLL.
      if (!dp_port_layout(chip, 0).has_value()) [[unlikely]] return fail(PipePlanCheck::BadPort);
      plan.has_cpu_mn = true;
      plan.cpu_mn = mn.value();
    } else {
      if (dp_port.has_value() && (dp_port.value() < 1 || dp_port.value() > 3)) [[unlikely]] return fail(PipePlanCheck::BadPort);
      plan.has_pch_mn = true;
      plan.pch_mn = mn.value();
      if (chip.pch == Pch::CougarPoint) {
        const Optional<uint32_t> ctl =
            cpt_trans_dp_ctl(dp_port.value_or(1), request.bpc, encoder.dp_enhanced_framing(), mode.hsync_positive, mode.vsync_positive);
        if (!ctl.has_value()) [[unlikely]] return fail(PipePlanCheck::BadPort);
        plan.has_trans_dp_ctl = true;
        plan.trans_dp_ctl = ctl.value();
      }
    }
    plan.port_clock_khz = l.rate_khz;
  }

  // FDI (section 12.10): the lanes the stream needs, their fit beside the other pipes, and the FDI M/N in the CPU transcoder.
  if (plan.pch) {
    const uint32_t fdi_khz = request.fdi_link_khz != 0 ? request.fdi_link_khz : (p == Platform::Ironlake ? 0u : fdi_link_khz(p, 0));
    if (fdi_khz == 0) [[unlikely]] return fail(PipePlanCheck::FdiLanes);
    const Optional<uint32_t> lanes = fdi_lanes(mode.clock_khz, bpp, fdi_khz);
    if (!lanes.has_value()) [[unlikely]] return fail(PipePlanCheck::FdiLanes);
    // The PCH side of pipe C only exists on Cougar Point; Ibex Peak has two transcoders.
    if (chip.pch == Pch::IbexPeak && request.pipe > 1) [[unlikely]] return fail(PipePlanCheck::NoSuchPipe);
    if (!fdi_lanes_fit(p, request.pipe, lanes.value(), bpp, request.pipe == 1 ? lanes.value() : request.fdi_lanes_b,
                       request.pipe == 2 ? lanes.value() : request.fdi_lanes_c)) [[unlikely]] {
      return fail(PipePlanCheck::FdiLanes);
    }
    plan.fdi_lanes = lanes.value();
    const Optional<LinkMN> mn = compute_link_mn(bpp, lanes.value(), mode.clock_khz, fdi_khz);
    if (!mn.has_value()) [[unlikely]] return fail(PipePlanCheck::FdiLanes);
    plan.has_cpu_mn = true;
    plan.cpu_mn = mn.value();
    const uint32_t outputs = encoder.outputs();
    plan.pch_settings.hdmi = (outputs & (kOutputHdmiB | kOutputHdmiC | kOutputHdmiD)) != 0;
    plan.pch_settings.sdvo = sdvo;

    // The PCH PLL (section 12.5): the fixed DP dividers at the link rate, or a search for the dot clock.
    const bool ssc = request.reference == PllReference::LvdsSsc;
    const uint32_t reference = request.reference_khz != 0 ? request.reference_khz : kPchReferenceKhz;
    const bool ssc_100 = ssc && reference == 100000;
    Optional<PllDividers> dividers;
    if (link.has_value()) {
      dividers = dp_fixed_pll(p, link->rate_khz, reference);
    } else {
      const bool lvds = output == PllOutput::Lvds;
      const PllTable table = select_pll_table(p, output, request.lvds_dual_link, ssc_100);
      dividers = find_pll(p, table, mode.clock_khz * request.pixel_multiplier, reference, lvds, request.lvds_dual_link);
    }
    if (!dividers.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
    plan.dividers = dividers.value();
    if (!link.has_value()) plan.port_clock_khz = plan.dividers.dot;
    DpllConfig config;
    config.output = output;
    config.reference = request.reference;
    config.pixel_multiplier = request.pixel_multiplier;
    config.lvds_dual_link = request.lvds_dual_link;
    config.lvds_ssc_100mhz = ssc_100;
    config.ivb_vga_high_speed = p == Platform::IvyBridge && output == PllOutput::Analog;
    config.pipe = request.pipe;
    const Optional<DpllRegisters> dpll = encode_dpll(chip, plan.dividers, config);
    if (!dpll.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
    plan.dpll = dpll.value();
  }

  // Timings, PIPESRC, TRANSCONF.
  const uint16_t source_width = request.source_width != 0 ? request.source_width : mode.hdisplay;
  const uint16_t source_height = request.source_height != 0 ? request.source_height : mode.vdisplay;
  plan.timings = encode_timings(p, mode, sdvo, source_width, source_height);
  plan.transconf = pch_transconf(request, sdvo);

  // The pipe's panel fitter (PF_CTL of the same index) when the source differs from the mode.
  if (source_width != mode.hdisplay || source_height != mode.vdisplay) {
    plan.fit.pipe = request.pipe;
    plan.fit.source_width = source_width;
    plan.fit.source_height = source_height;
    plan.fit.panel_width = mode.hdisplay;
    plan.fit.panel_height = mode.vdisplay;
    plan.fit.mode = request.fit;
    plan.fit_check = compute_pch_fit(chip, plan.fit, &plan.fit_registers);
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

PipeReadout pch_expected_readout(const Chip& chip, const PchPipePlan& plan, uint32_t outputs, uint8_t pll) {
  (void)chip;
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
  if (plan.fitter) {
    r.fitter = {true, plan.request.pipe, plan.fit_registers.pf_ctl, plan.fit_registers.pf_win_pos, plan.fit_registers.pf_win_sz};
  }
  if (plan.cpu_edp) {
    r.clock.source = ClockSource::CpuEdpPll;
    r.clock.port_clock_khz = plan.port_clock_khz;
  } else {
    r.clock.source = ClockSource::PchDpll;
    r.clock.pll = pll;
    r.clock.has_dividers = true;
    r.clock.dividers = plan.dividers;
    r.clock.port_clock_khz = plan.port_clock_khz;
    r.clock.pixel_multiplier = plan.request.pixel_multiplier;
  }
  r.has_mn = plan.has_cpu_mn;
  r.mn = plan.cpu_mn;
  r.dp = plan.has_pch_mn || plan.cpu_edp;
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

IntelDisplayLegacyPchModeSet::IntelDisplayLegacyPchModeSet(const DisplayIo& io, const PchModeSetConfig& config) : io_(io), config_(config) {
  pipe_count_ = io.map().pipes() < kMaxPipes ? io.map().pipes() : kMaxPipes;
  for (uint32_t i = 0; i < 1024; ++i) {
    const uint16_t value = static_cast<uint16_t>((i * 0xFFFFu) / 1023u);
    ramp_[i] = Rgb16{value, value, value};
  }
}

uint32_t IntelDisplayLegacyPchModeSet::fdi_link_khz() const {
  return intel_display_legacy::fdi_link_khz(io_.platform(), io_.platform() == Platform::Ironlake ? io_.read(reg::kFdiPllBios0) : 0u);
}

uint32_t IntelDisplayLegacyPchModeSet::fdi_lanes_in_use(uint8_t pipe) const {
  if (!pipe_in_use(pipe) || !pipes_[pipe].plan.pch) return 0;
  return pipes_[pipe].plan.fdi_lanes;
}

EncoderContext IntelDisplayLegacyPchModeSet::context_of(const PchPipePlan& plan) const {
  EncoderContext context;
  context.pipe = plan.request.pipe;
  context.transcoder = plan.request.pipe;
  context.mode = plan.request.mode;
  context.bpc = plan.request.bpc;
  context.port_clock_khz = plan.port_clock_khz;
  return context;
}

void IntelDisplayLegacyPchModeSet::set_underruns(uint8_t pipe, bool pch, bool enabled) {
  // Section 12.3/16: CPU and PCH FIFO underruns are expected while the pipe and the FDI link change state.
  if (!config_.interrupts) return;
  (void)config_.interrupts->set_underrun_reporting(pipe, enabled);
  if (pch) (void)config_.interrupts->set_pch_underrun_reporting(transcoder_of(pipe), enabled);
}

void IntelDisplayLegacyPchModeSet::write_cpu_registers(const PchPipePlan& plan) {
  const uint8_t pipe = plan.request.pipe;
  if (plan.has_cpu_mn) {
    io_.write(reg::kPipeDataM1, data_m_register(plan.cpu_mn), pipe);
    io_.write(reg::kPipeDataN1, plan.cpu_mn.data_n, pipe);
    io_.write(reg::kPipeLinkM1, plan.cpu_mn.link_m, pipe);
    io_.write(reg::kPipeLinkN1, plan.cpu_mn.link_n, pipe);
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
}

DisplayStatus IntelDisplayLegacyPchModeSet::load_palette(const PchPipePlan& plan, ArrayView<const Rgb16> gamma) {
  const GammaMode mode = plan.request.gamma;
  if (gamma.size() != 0) return load_gamma(io_, plan.request.pipe, mode, gamma);
  const uint32_t points = gamma_points(mode);
  if (points == 0 || points > 1024) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (points == 1024) return load_gamma(io_, plan.request.pipe, mode, ArrayView<const Rgb16>(ramp_, 1024));
  // A shorter table: every (1023 / (points - 1))-th entry of the ramp spans the same 0 to 0xFFFF range.
  Rgb16 table[256];
  if (points > 256) [[unlikely]] return DisplayStatus::InvalidArgument;
  for (uint32_t i = 0; i < points; ++i) {
    const uint16_t value = static_cast<uint16_t>(points == 1 ? 0xFFFFu : (i * 0xFFFFu) / (points - 1));
    table[i] = Rgb16{value, value, value};
  }
  return load_gamma(io_, plan.request.pipe, mode, ArrayView<const Rgb16>(table, points));
}

DisplayStatus IntelDisplayLegacyPchModeSet::stop_transcoder(uint8_t pipe) {
  io_.write(reg::kTransconf, io_.read(reg::kTransconf, pipe) & ~reg::kTransconfEnable, pipe);
  io_.post(reg::kTransconf, pipe);
  return io_.wait(reg::kTransconf, reg::kTransconfStateEnable, 0, kTransconfStateTimeoutUs, kTransconfStatePollUs, pipe) ? DisplayStatus::Ok
                                                                                                                           : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyPchModeSet::update_watermarks() {
  Optional<IlkLatencies> latencies;
  if (config_.latencies) latencies = *config_.latencies;
  else latencies = read_ilk_latencies(io_);
  if (!latencies.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  WmPipe pipes[kMaxPipes];
  for (uint8_t i = 0; i < pipe_count_; ++i) {
    if (!pipes_[i].in_use) continue;
    pipes[i] = pipes_[i].plan.watermark;
    pipes[i].sprite = pipes_[i].sprite;
    pipes[i].cursor = pipes_[i].cursor;
  }
  const Optional<IlkWatermarks> watermarks = compute_ilk_watermarks(io_.chip(), latencies.value(), ArrayView<const WmPipe>(pipes, pipe_count_));
  if (!watermarks.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  return write_ilk_watermarks(io_, watermarks.value());
}

DisplayStatus IntelDisplayLegacyPchModeSet::set_plane_watermark_state(uint8_t pipe, const WmPlane& sprite, const WmPlane& cursor) {
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  pipes_[pipe].sprite = sprite;
  pipes_[pipe].cursor = cursor;
  return update_watermarks();
}

DisplayStatus IntelDisplayLegacyPchModeSet::enable_pch_side(uint8_t pipe) {
  // Step 6: FDI training, the PCH PLL (selected, then started unless a sharing transcoder already runs it), the PCH M/N of a DP port,
  // the timings into the PCH transcoder, FDI normal pixels, the Cougar Point TRANS_DP_CTL, the PCH transcoder.
  PipeState& state = pipes_[pipe];
  const PchPipePlan& plan = state.plan;
  const uint8_t transcoder = transcoder_of(pipe);
  state.fdi_link = true;
  DisplayStatus status = fdi_train(io_, pipe, plan.fdi_lanes);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  bool first_user = false;
  const Optional<uint8_t> pll = pool_.reserve(io_.chip().pch, transcoder, plan.dpll, &first_user);
  if (!pll.has_value()) [[unlikely]] return DisplayStatus::WrongState;
  state.pll_reserved = true;
  status = pch_pll_select(io_, transcoder, pll.value());
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  state.pll_selected = true;
  if (first_user) {
    status = pch_pll_enable(io_, pll.value(), plan.dpll);
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
  }
  if (plan.has_pch_mn) {
    status = pch_transcoder_set_mn(io_, transcoder, plan.pch_mn);
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
  }
  status = pch_transcoder_copy_timings(io_, pipe, transcoder);
  if (status == DisplayStatus::Ok) status = fdi_set_normal(io_, pipe);
  if (status == DisplayStatus::Ok && plan.has_trans_dp_ctl) {
    state.trans_dp = true;
    status = cpt_trans_dp_enable(io_, pipe, plan.trans_dp_ctl);
  }
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  state.pch_transcoder = true;
  return pch_transcoder_enable(io_, pipe, plan.pch_settings);
}

DisplayStatus IntelDisplayLegacyPchModeSet::enable_pipe(const PchPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma) {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  PipeState& state = pipes_[pipe];
  if (state.in_use) [[unlikely]] return DisplayStatus::WrongState;
  if ((io_.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  const Platform p = io_.platform();
  if (plan.pch) {
    // The FDI lanes against the pipes that run now (Ivy Bridge B/C sharing), and the bifurcation bit while B and C are off.
    const uint32_t lanes_b = pipe == 1 ? plan.fdi_lanes : fdi_lanes_in_use(1);
    const uint32_t lanes_c = pipe == 2 ? plan.fdi_lanes : fdi_lanes_in_use(2);
    if (!fdi_lanes_fit(p, pipe, plan.fdi_lanes, plan.request.bpc * 3, lanes_b, lanes_c)) [[unlikely]] return DisplayStatus::WrongState;
    if (p == Platform::IvyBridge && pipe != 0) {
      const DisplayStatus status = ivb_update_fdi_bifurcation(io_, lanes_b, lanes_c);
      if (status != DisplayStatus::Ok) [[unlikely]] return status;
    }
    // A PLL must be available before anything is touched.
    if (!pool_.pll_of(transcoder_of(pipe)).has_value()) {
      PchPllPool trial = pool_;
      if (!trial.reserve(io_.chip().pch, transcoder_of(pipe), plan.dpll).has_value()) [[unlikely]] return DisplayStatus::WrongState;
    }
  }
  state = PipeState{};
  state.plan = plan;
  state.encoder = &encoder;
  const EncoderContext context = context_of(plan);
  set_underruns(pipe, plan.pch, false);

  // Step 1: M/N, timings, PIPESRC, TRANSCONF.
  write_cpu_registers(plan);
  // Step 2: encoder pre-enable (CPU eDP: DP_A and the eDP PLL).
  DisplayStatus status = encoder.pre_enable(context);
  state.encoder_prepared = true;
  state.in_use = true;
  // Step 3: the FDI PLLs.
  if (status == DisplayStatus::Ok && plan.pch) {
    status = fdi_pll_enable(io_, pipe, plan.fdi_lanes);
    state.fdi_pll = status == DisplayStatus::Ok;
  }
  // Step 4: fitter, palette, watermarks.
  if (status == DisplayStatus::Ok && plan.fitter) {
    status = program_panel_fitter(io_, plan.fit);
    state.fitter = status == DisplayStatus::Ok;
  }
  if (status == DisplayStatus::Ok) status = load_palette(plan, gamma);
  if (status == DisplayStatus::Ok) status = update_watermarks();
  // Step 5: the CPU transcoder.
  if (status == DisplayStatus::Ok) {
    io_.write(reg::kTransconf, plan.transconf | reg::kTransconfEnable, pipe);
    io_.post(reg::kTransconf, pipe);
    state.transcoder = true;
  }
  // Step 6: the PCH side.
  if (status == DisplayStatus::Ok && plan.pch) status = enable_pch_side(pipe);
  // Step 7: vblank events, the plane, the encoder.
  if (status == DisplayStatus::Ok && config_.interrupts) {
    status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
    state.events = status == DisplayStatus::Ok;
  }
  if (status == DisplayStatus::Ok && plan.request.has_plane) {
    write_primary_plane(io_, pipe, plan.plane_registers);
    state.plane_on = true;
  }
  if (status == DisplayStatus::Ok) status = encoder.enable(context);
  // Step 8: Cougar Point waits for the scan line to move; with a PCH output two vblanks pass before underruns are reported again.
  if (status == DisplayStatus::Ok && io_.chip().pch == Pch::CougarPoint) {
    const uint32_t first = reg::kPipedslLineMask.take(io_.read(reg::kPipedsl, pipe));
    const uint64_t start = io_.time().now_us();
    while (reg::kPipedslLineMask.take(io_.read(reg::kPipedsl, pipe)) == first) {
      if (io_.time().now_us() - start >= kScanlineTimeoutUs) [[unlikely]] {
        status = DisplayStatus::Timeout;
        break;
      }
      io_.delay_us(kScanlinePollUs);
    }
  }
  if (status == DisplayStatus::Ok && plan.pch) status = wait_frames(io_, pipe, 2, true);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)teardown(pipe);
    return status;
  }
  set_underruns(pipe, plan.pch, true);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyPchModeSet::teardown(uint8_t pipe) {
  // The disable sequence of section 12.3 over what runs on the pipe.
  PipeState& state = pipes_[pipe];
  const PchPipePlan& plan = state.plan;
  const EncoderContext context = context_of(plan);
  const uint8_t transcoder = transcoder_of(pipe);
  DisplayStatus first = DisplayStatus::Ok;
  set_underruns(pipe, plan.pch, false);
  if (state.encoder_prepared && state.transcoder) note(first, state.encoder->disable(context));
  if (state.plane_on) disable_primary_plane(io_, pipe);
  if (state.events && config_.interrupts) note(first, config_.interrupts->disable_pipe_events(pipe, kPipeVblank));
  if (state.transcoder) note(first, stop_transcoder(pipe));
  if (state.fitter) note(first, disable_panel_fitter(io_, pipe));
  if (state.fdi_link) note(first, fdi_disable(io_, pipe));
  if (state.encoder_prepared) note(first, state.encoder->post_disable(context));
  if (state.pch_transcoder) note(first, pch_transcoder_disable(io_, pipe));
  if (state.trans_dp) note(first, cpt_trans_dp_disable(io_, pipe));
  if (state.pll_selected) note(first, pch_pll_deselect(io_, transcoder));
  if (state.fdi_pll) note(first, fdi_pll_disable(io_, pipe));
  if (state.pll_reserved) {
    const Optional<uint8_t> pll = pool_.pll_of(transcoder);
    // The PLL goes off only with its last user (Cougar Point sharing).
    if (pool_.release(transcoder) && pll.has_value()) note(first, pch_pll_disable(io_, pll.value()));
  }
  if (state.encoder_prepared) note(first, state.encoder->post_pll_disable(context));
  state = PipeState{};
  note(first, update_watermarks());
  return first;
}

DisplayStatus IntelDisplayLegacyPchModeSet::disable_pipe(uint8_t pipe) {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!pipes_[pipe].in_use || pipes_[pipe].encoder == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  return teardown(pipe);
}

DisplayStatus IntelDisplayLegacyPchModeSet::suspend_pipes() {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    note(first, teardown(pipe));
  }
  return first;
}

DisplayStatus IntelDisplayLegacyPchModeSet::forget_pipes() {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    const EncoderContext context = context_of(state.plan);
    if (state.encoder_prepared && state.transcoder) note(first, state.encoder->disable(context));
    if (state.encoder_prepared) note(first, state.encoder->post_disable(context));
    if (state.pll_reserved) (void)pool_.release(transcoder_of(pipe));   // the reset switched the PLL off: no write
    if (state.encoder_prepared) note(first, state.encoder->post_pll_disable(context));
    state = PipeState{};
  }
  return first;
}

DisplayStatus IntelDisplayLegacyPchModeSet::resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  return kept_.restore(gamma, [this](const PchPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> palette) {
    return enable_pipe(plan, encoder, palette);
  });
}

DisplayStatus IntelDisplayLegacyPchModeSet::switch_off_firmware(const PipeReadout& readout) {
  // In the order of the disable sequence: the plane, the ports (by their enable bits; the LVDS panel through the sequencer), the CPU
  // transcoder, the fitter, FDI, the PCH transcoder, the PLL selection, the FDI PLLs, the PLLs nobody else uses.
  const Chip& chip = io_.chip();
  const uint8_t pipe = readout.pipe;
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
  for (uint8_t port = 1; port <= 3; ++port) {
    if (outputs & ((kOutputHdmiB << (port - 1)) | (port == 1 ? kOutputSdvoB : 0u))) {
      if (const Optional<reg::Reg> r = hdmi_port_register(chip, port); r.has_value()) {
        (void)io_.modify(r.value(), reg::kSdvoEnable, 0);
        io_.post(r.value());
      }
    }
  }
  for (uint8_t port = 0; port <= 3; ++port) {
    if (!(outputs & (kOutputDpA << port))) continue;
    if (const Optional<reg::Reg> dp = dp_port_register(chip, port); dp.has_value()) {
      (void)io_.modify(dp.value(), reg::kDpPortEn, 0);
      io_.post(dp.value());
    }
  }
  if (readout.active) note(first, stop_transcoder(pipe));
  if (readout.fitter.enabled) {
    io_.write(reg::kPfCtl, 0, readout.fitter.instance);
    io_.write(reg::kPfWinPos, 0, readout.fitter.instance);
    io_.write(reg::kPfWinSz, 0, readout.fitter.instance);
  }
  const bool pch = (outputs & ~kOutputDpA) != 0;
  if (pch) {
    const uint8_t transcoder = transcoder_of(pipe);
    note(first, fdi_disable(io_, pipe));
    note(first, pch_transcoder_disable(io_, pipe));
    if (chip.pch == Pch::CougarPoint) note(first, cpt_trans_dp_disable(io_, pipe));
    note(first, pch_pll_deselect(io_, transcoder));
    note(first, fdi_pll_disable(io_, pipe));
    if (readout.clock.source == ClockSource::PchDpll && pool_.users(readout.clock.pll) == 0) {
      // Another firmware pipe may still run on this PLL (Cougar Point sharing): it stays on while PCH_DPLL_SEL names it.
      bool shared = false;
      if (chip.pch == Pch::CougarPoint) {
        const uint32_t sel = io_.read(reg::kPchDpllSel);
        for (uint8_t t = 0; t < 3; ++t) {
          if (t == transcoder) continue;
          shared |= (sel & (1u << (4 * t + 3))) != 0 && (((sel >> (4 * t)) & 1u) == readout.clock.pll);
        }
      }
      if (!shared) note(first, pch_pll_disable(io_, readout.clock.pll));
    }
  }
  if ((outputs & kOutputDpA) && edp_pll_enabled(io_)) note(first, edp_pll_disable(io_));
  return first;
}

DisplayStatus IntelDisplayLegacyPchModeSet::switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks) {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  PipeReadout firmware;
  const DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!(firmware.active || firmware.clock.source != ClockSource::None)) return DisplayStatus::Ok;
  return switch_off_firmware(firmware);
}

DisplayStatus IntelDisplayLegacyPchModeSet::take_over(const PchPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                                      TakeoverResult* result, ArrayView<const Rgb16> gamma) {
  if (!pch_mode_set_chip(io_.chip())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  TakeoverResult outcome;
  PipeReadout firmware;
  DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  outcome.firmware_active = firmware.active;
  const uint8_t pll = firmware.clock.source == ClockSource::PchDpll ? firmware.clock.pll : 0;
  const PipeReadout expected = pch_expected_readout(io_.chip(), plan, encoder.outputs(), pll);
  outcome.mismatch = compare_readout(io_.platform(), firmware, expected);
  if (outcome.mismatch == 0 && plan.pch && !pool_.adopt(io_.chip().pch, transcoder_of(pipe), pll, plan.dpll)) {
    outcome.mismatch = kMismatchClock;   // the PLL is held by another pipe of this object with other values
  }
  if (outcome.mismatch == 0) {
    // Adopt: everything the firmware set up is recorded as running, the palette and plane are the plan's.
    PipeState& state = pipes_[pipe];
    state = PipeState{};
    state.in_use = true;
    state.plan = plan;
    state.encoder = &encoder;
    state.encoder_prepared = true;
    state.transcoder = true;
    state.fitter = plan.fitter;
    state.fdi_pll = state.fdi_link = state.pll_reserved = state.pll_selected = state.pch_transcoder = plan.pch;
    state.trans_dp = plan.has_trans_dp_ctl;
    outcome.adopted = true;
    if (result) *result = outcome;
    status = load_palette(plan, gamma);
    if (status == DisplayStatus::Ok) status = update_watermarks();
    if (status == DisplayStatus::Ok && config_.interrupts) {
      status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
      state.events = status == DisplayStatus::Ok;
    }
    if (status == DisplayStatus::Ok && plan.request.has_plane) {
      write_primary_plane(io_, pipe, plan.plane_registers);
      state.plane_on = true;
    }
    if (status == DisplayStatus::Ok) set_underruns(pipe, plan.pch, true);
    return status;
  }
  if (firmware.active || firmware.outputs != 0) {
    set_underruns(pipe, true, false);
    status = switch_off_firmware(firmware);
    if (status != DisplayStatus::Ok) [[unlikely]] {
      if (result) *result = outcome;
      return status;
    }
  }
  if (result) *result = outcome;
  return enable_pipe(plan, encoder, gamma);
}

}  // namespace hardware::intel_display_legacy
