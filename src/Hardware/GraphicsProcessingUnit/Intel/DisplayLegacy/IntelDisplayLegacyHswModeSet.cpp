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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHswModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVblank.hpp"

namespace hardware::intel_display_legacy {

namespace {

// The FDI link of Haswell/Broadwell (SPLL at 1350 MHz: 2.7 Gbit/s) and the lanes the Lynx Point receiver takes (section 12.10).
constexpr uint32_t kHswFdiLinkKhz = 270000;
constexpr uint32_t kHswFdiMaxLanes = 2;

void note(DisplayStatus& first, DisplayStatus status) {
  if (first == DisplayStatus::Ok && status != DisplayStatus::Ok) [[unlikely]] first = status;
}

[[nodiscard]] bool running(const DisplayIo& io, uint8_t transcoder) {
  return (io.read(reg::kTransconf, transcoder) & reg::kTransconfEnable) != 0;
}

[[nodiscard]] Optional<uint8_t> ddi_port_of(uint32_t outputs) {
  for (uint8_t port = 0; port < kDdiPorts; ++port) {
    if (outputs & (kOutputDdiA << port)) return port;
  }
  return {};
}

}  // namespace

uint32_t hsw_transconf(const HswPipeRequest& request) {
  uint32_t value = 0;
  if (request.mode.interlace) value |= reg::kTransconfInterlaceIfIdIlk;
  if (request.ycbcr_output) value |= reg::kTransconfOutputColorspaceYuvHsw;
  if (request.dither && request.bpc * 3 < 30) value |= reg::kTransconfDitherEn | reg::kTransconfDitherTypeSp;
  return value;
}

uint32_t bdw_pipe_misc(const HswPipeRequest& request) {
  uint32_t value = request.bpc == 6 ? reg::kPipeMiscBpc6 : (request.bpc == 10 ? reg::kPipeMiscBpc10 : reg::kPipeMiscBpc8);
  if (request.dither && request.bpc * 3 < 30) value |= reg::kPipeMiscDitherEnable | reg::kPipeMiscDitherTypeSp;
  if (request.ycbcr_output) value |= reg::kPipeMiscOutputColorspaceYuv;
  return value;
}

Optional<HswPipePlan> plan_hsw_pipe(const Chip& chip, const HswPipeRequest& request, const IModeSetEncoder& encoder, PipePlanCheck* why) {
  const auto fail = [why](PipePlanCheck check) -> Optional<HswPipePlan> {
    if (why) *why = check;
    return {};
  };
  const Platform p = chip.platform;
  if (!is_ddi(p)) [[unlikely]] return fail(PipePlanCheck::WrongPlatform);
  const RegisterMap map(chip);
  if (request.pipe >= map.pipes()) [[unlikely]] return fail(PipePlanCheck::NoSuchPipe);
  const bool edp = request.transcoder == kTranscoderEdp;
  if (!edp && request.transcoder != request.pipe) [[unlikely]] return fail(PipePlanCheck::NoSuchPipe);
  HswPipePlan plan;
  plan.request = request;
  const DisplayMode& mode = request.mode;
  const PllOutput output = encoder.pll_output();
  const Optional<DpLinkConfig> link = encoder.dp_link();
  const bool vga = output == PllOutput::Analog;
  // The eDP transcoder feeds DDI A only (DisplayPort); VGA goes through FDI into PCH transcoder A, so from CPU transcoder A.
  if (edp && !link.has_value()) [[unlikely]] return fail(PipePlanCheck::BadPort);
  if (vga && request.transcoder != kTranscoderA) [[unlikely]] return fail(PipePlanCheck::BadPort);
  if (!vga && output != PllOutput::Hdmi && output != PllOutput::DisplayPort) [[unlikely]] return fail(PipePlanCheck::BadPort);
  if (link.has_value() != (output == PllOutput::DisplayPort)) [[unlikely]] return fail(PipePlanCheck::BadPort);
  plan.mode_status = validate_mode(p, mode, vga);
  if (plan.mode_status != ModeStatus::Ok) [[unlikely]] return fail(PipePlanCheck::ModeInvalid);
  const bool bpc_ok = request.bpc == 6 || request.bpc == 8 || (!vga && (request.bpc == 10 || request.bpc == 12));
  if (!bpc_ok) [[unlikely]] return fail(PipePlanCheck::BadBpc);
  if (!gamma_mode_supported(chip, request.gamma)) [[unlikely]] return fail(PipePlanCheck::GammaUnsupported);
  if (request.pixel_multiplier == 0 || request.pixel_multiplier > 6 || (edp && request.pixel_multiplier != 1)) [[unlikely]] {
    return fail(PipePlanCheck::NoPll);
  }
  if (request.frame_start_delay < 1 || request.frame_start_delay > 4) [[unlikely]] return fail(PipePlanCheck::ModeInvalid);
  if (request.cdclk_khz != 0) {
    const PipeClock limit = pipe_clock_limit(p, request.pipe, request.cdclk_khz, mode.clock_khz);
    if (mode.clock_khz > limit.max_khz) [[unlikely]] return fail(PipePlanCheck::ClockTooHigh);
  }

  // The port PLL (section 12.9) and the M/N (12.7, 12.10).
  const uint32_t bpp = request.bpc * 3;
  if (link.has_value()) {
    const DpLinkConfig& l = link.value();
    if (!(l.lanes == 1 || l.lanes == 2 || l.lanes == 4) || !ddi_dp_port_clock(l.rate_khz).has_value()) [[unlikely]] {
      return fail(PipePlanCheck::BadLink);
    }
    if (static_cast<uint64_t>(mode.clock_khz) * bpp > static_cast<uint64_t>(l.rate_khz) * l.lanes * 8) [[unlikely]] {
      return fail(PipePlanCheck::BadLink);
    }
    Optional<LinkMN> mn = compute_link_mn(bpp, l.lanes, mode.clock_khz, l.rate_khz);
    if (!mn.has_value()) [[unlikely]] return fail(PipePlanCheck::BadLink);
    // MST (section 12.24): the stream's M/N with TU = its time slots (1 to 63; slot 0 carries the MTP header). Not on the eDP
    // transcoder (MST is not offered on eDP or port A).
    if (const Optional<uint32_t> slots = encoder.dp_mst_slots(mode, request.bpc); slots.has_value()) {
      if (slots.value() == 0 || slots.value() >= 64 || request.transcoder == kTranscoderEdp) [[unlikely]] return fail(PipePlanCheck::BadLink);
      mn.value().tu = slots.value();
    }
    plan.pll = HswPortPll::Lcpll;
    plan.port_clock_khz = l.rate_khz;
    plan.has_mn = true;
    plan.dp = true;
    plan.mn = mn.value();
  } else if (vga) {
    const Optional<uint32_t> lanes = fdi_lanes(mode.clock_khz, bpp, kHswFdiLinkKhz);
    if (!lanes.has_value() || lanes.value() > kHswFdiMaxLanes) [[unlikely]] return fail(PipePlanCheck::FdiLanes);
    const Optional<LinkMN> mn = compute_link_mn(bpp, lanes.value(), mode.clock_khz, kHswFdiLinkKhz);
    if (!mn.has_value()) [[unlikely]] return fail(PipePlanCheck::FdiLanes);
    plan.pll = HswPortPll::Spll;
    plan.port_clock_khz = kHswFdiLinkKhz;
    plan.fdi_lanes = lanes.value();
    plan.has_mn = true;
    plan.mn = mn.value();
  } else {
    // HDMI/DVI: the TMDS clock is the pixel clock times the multiplier, 1.5 times that at 12 bpc (deep colour).
    uint64_t tmds_hz = uint64_t{mode.clock_khz} * request.pixel_multiplier * 1000;
    if (request.bpc == 12) tmds_hz = tmds_hz * 3 / 2;
    const Optional<WrpllDividers> dividers = find_wrpll(tmds_hz);
    if (!dividers.has_value()) [[unlikely]] return fail(PipePlanCheck::NoPll);
    plan.pll = HswPortPll::Wrpll;
    plan.wrpll = dividers.value();
    plan.wrpll_value = encode_wrpll(plan.wrpll);
    plan.port_clock_khz = static_cast<uint32_t>(tmds_hz / 1000);
  }

  // Steps 3 and 4.
  const uint16_t source_width = request.source_width != 0 ? request.source_width : mode.hdisplay;
  const uint16_t source_height = request.source_height != 0 ? request.source_height : mode.vdisplay;
  plan.timings = encode_timings(p, mode, false, source_width, source_height);
  plan.transconf = hsw_transconf(request);
  plan.has_pipe_misc = p == Platform::Broadwell;
  if (plan.has_pipe_misc) plan.pipe_misc = bdw_pipe_misc(request);
  plan.trans_mult = request.pixel_multiplier - 1u;

  // Step 5: the fitter, WM_LINETIME.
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
  plan.linetime = linetime_value(mode.htotal, mode.clock_khz, request.cdclk_khz);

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

PipeReadout hsw_expected_readout(const Chip& chip, const HswPipePlan& plan, uint32_t outputs, uint8_t wrpll) {
  (void)chip;
  PipeReadout r;
  r.pipe = plan.request.pipe;
  r.transcoder = plan.request.transcoder;
  r.transconf = plan.transconf | reg::kTransconfEnable;
  r.active = true;
  r.interlace = plan.request.mode.interlace;
  r.bpc = static_cast<uint8_t>(plan.request.bpc);
  r.timings = plan.timings;
  r.mode = decode_timings(plan.timings, r.interlace);
  r.mode.clock_khz = plan.request.mode.clock_khz;
  r.source_width = static_cast<uint16_t>(((plan.timings.pipesrc >> 16) & 0xFFFF) + 1);
  r.source_height = static_cast<uint16_t>((plan.timings.pipesrc & 0xFFFF) + 1);
  if (plan.fitter) r.fitter = {true, plan.request.pipe, plan.fit_registers.pf_ctl, plan.fit_registers.pf_win_pos, plan.fit_registers.pf_win_sz};
  switch (plan.pll) {
    case HswPortPll::Lcpll: r.clock.source = ClockSource::Lcpll; break;
    case HswPortPll::Spll: r.clock.source = ClockSource::Spll; break;
    case HswPortPll::Wrpll:
      r.clock.source = ClockSource::Wrpll;
      r.clock.pll = wrpll;
      r.clock.wrpll = plan.wrpll;
      break;
  }
  r.clock.port_clock_khz = plan.pll == HswPortPll::Wrpll ? wrpll_clock_khz(plan.wrpll) : plan.port_clock_khz;
  r.clock.pixel_multiplier = plan.request.pixel_multiplier;
  r.has_mn = plan.has_mn;
  r.dp = plan.dp;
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

IntelDisplayLegacyHswModeSet::IntelDisplayLegacyHswModeSet(const DisplayIo& io, const HswModeSetConfig& config) : io_(io), config_(config) {
  pipe_count_ = io.map().pipes() < kMaxPipes ? io.map().pipes() : kMaxPipes;
  for (uint32_t i = 0; i < 1024; ++i) {
    const uint16_t value = static_cast<uint16_t>((i * 0xFFFFu) / 1023u);
    ramp_[i] = Rgb16{value, value, value};
  }
}

EncoderContext IntelDisplayLegacyHswModeSet::context_of(const HswPipePlan& plan, uint8_t wrpll) const {
  EncoderContext context;
  context.pipe = plan.request.pipe;
  context.transcoder = plan.request.transcoder;
  context.mode = plan.request.mode;
  context.bpc = plan.request.bpc;
  context.port_clock_khz = plan.port_clock_khz;
  context.port_pll = wrpll;
  context.fdi_lanes = plan.fdi_lanes;
  return context;
}

void IntelDisplayLegacyHswModeSet::set_underruns(const HswPipePlan& plan, bool enabled) {
  if (!config_.interrupts) return;
  (void)config_.interrupts->set_underrun_reporting(plan.request.pipe, enabled);
  if (plan.pll == HswPortPll::Spll) (void)config_.interrupts->set_pch_underrun_reporting(kTranscoderA, enabled);
}

bool IntelDisplayLegacyHswModeSet::transcoder_taken(uint8_t transcoder, uint8_t except_pipe) const {
  for (uint8_t i = 0; i < pipe_count_; ++i) {
    if (i != except_pipe && pipes_[i].in_use && pipes_[i].plan.request.transcoder == transcoder) return true;
  }
  return false;
}

Optional<uint8_t> IntelDisplayLegacyHswModeSet::pick_wrpll(const HswPipePlan& plan) const {
  // A WRPLL already running the same dividers is shared; otherwise the first free one.
  for (uint8_t i = 0; i < 2; ++i) {
    if (wrpll_[i].users != 0 && wrpll_[i].value == plan.wrpll_value) return i;
  }
  for (uint8_t i = 0; i < 2; ++i) {
    if (wrpll_[i].users == 0) return i;
  }
  return {};
}

DisplayStatus IntelDisplayLegacyHswModeSet::acquire_pll(const HswPipePlan& plan, uint8_t wrpll) {
  // Step 1: the port PLL (LCPLL taps are always on).
  if (plan.pll == HswPortPll::Wrpll) {
    if (wrpll_[wrpll].users == 0) {
      const DisplayStatus status = wrpll_enable(io_, wrpll, plan.wrpll);
      if (status != DisplayStatus::Ok) [[unlikely]] return status;
      wrpll_[wrpll].value = plan.wrpll_value;
    }
    ++wrpll_[wrpll].users;
  } else if (plan.pll == HswPortPll::Spll) {
    if (spll_users_ == 0) {
      const DisplayStatus status = spll_enable(io_);
      if (status != DisplayStatus::Ok) [[unlikely]] return status;
    }
    ++spll_users_;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyHswModeSet::release_pll(const HswPipePlan& plan, uint8_t wrpll) {
  if (plan.pll == HswPortPll::Wrpll && wrpll_[wrpll].users != 0) {
    if (--wrpll_[wrpll].users == 0) return wrpll_disable(io_, wrpll);
  } else if (plan.pll == HswPortPll::Spll && spll_users_ != 0) {
    if (--spll_users_ == 0) return spll_disable(io_);
  }
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyHswModeSet::write_transcoder(const HswPipePlan& plan) {
  const uint8_t pipe = plan.request.pipe;
  const uint8_t t = plan.request.transcoder;
  // Step 3: PIPESRC and Broadwell PIPE_MISC.
  io_.write(reg::kPipesrc, plan.timings.pipesrc, pipe);
  if (plan.has_pipe_misc) io_.write(reg::kPipeMisc, plan.pipe_misc, pipe);
  // Step 4: the transcoder's M/N, timings, TRANS_MULT, the frame start delay, TRANSCONF.
  if (plan.has_mn) {
    io_.write(reg::kPipeDataM1, data_m_register(plan.mn), t);
    io_.write(reg::kPipeDataN1, plan.mn.data_n, t);
    io_.write(reg::kPipeLinkM1, plan.mn.link_m, t);
    io_.write(reg::kPipeLinkN1, plan.mn.link_n, t);
  }
  const TimingRegisters& r = plan.timings;
  io_.write(reg::kTransHtotal, r.htotal, t);
  io_.write(reg::kTransHblank, r.hblank, t);
  io_.write(reg::kTransHsync, r.hsync, t);
  io_.write(reg::kTransVtotal, r.vtotal, t);
  io_.write(reg::kTransVblank, r.vblank, t);
  io_.write(reg::kTransVsync, r.vsync, t);
  if (r.has_vsyncshift) io_.write(reg::kTransVsyncshift, r.vsyncshift, t);
  if (t != kTranscoderEdp) io_.write(reg::kTransMult, plan.trans_mult, t);
  (void)io_.modify(reg::kChickenTrans, kHswFrameStartDelayField.mask(), kHswFrameStartDelayField.place(plan.request.frame_start_delay - 1u), t);
  io_.write(reg::kTransconf, plan.transconf, t);
  io_.post(reg::kTransconf, t);
}

DisplayStatus IntelDisplayLegacyHswModeSet::load_palette(const HswPipePlan& plan, ArrayView<const Rgb16> gamma) {
  const GammaMode mode = plan.request.gamma;
  const uint8_t pipe = plan.request.pipe;
  DisplayStatus status = DisplayStatus::Ok;
  if (gamma.size() != 0) {
    status = load_gamma(io_, pipe, mode, gamma);
  } else {
    const uint32_t points = gamma_points(mode);
    if (points == 1024) {
      status = load_gamma(io_, pipe, mode, ArrayView<const Rgb16>(ramp_, 1024));
    } else {
      if (points == 0 || points > 256) [[unlikely]] return DisplayStatus::InvalidArgument;
      Rgb16 table[256];
      for (uint32_t i = 0; i < points; ++i) {
        const uint16_t value = static_cast<uint16_t>(points == 1 ? 0xFFFFu : (i * 0xFFFFu) / (points - 1));
        table[i] = Rgb16{value, value, value};
      }
      status = load_gamma(io_, pipe, mode, ArrayView<const Rgb16>(table, points));
    }
  }
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  // GAMMA_MODE selects the palette on these parts (section 5.6).
  return set_gamma_mode(io_, pipe, mode);
}

DisplayStatus IntelDisplayLegacyHswModeSet::enable_pipe(const HswPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> gamma) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  const uint8_t t = plan.request.transcoder;
  if (pipe >= pipe_count_ || (t != kTranscoderEdp && t != pipe)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use || transcoder_taken(t, pipe) || running(io_, t)) [[unlikely]] return DisplayStatus::WrongState;
  if (plan.pll == HswPortPll::Spll && spll_users_ != 0) [[unlikely]] return DisplayStatus::WrongState;   // one VGA output
  uint8_t wrpll = 0;
  if (plan.pll == HswPortPll::Wrpll) {
    const Optional<uint8_t> picked = pick_wrpll(plan);
    if (!picked.has_value()) [[unlikely]] return DisplayStatus::WrongState;
    wrpll = picked.value();
  }
  const EncoderContext context = context_of(plan, wrpll);
  set_underruns(plan, false);

  // Step 1: the port PLL.
  DisplayStatus status = acquire_pll(plan, wrpll);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  // Step 2: the port bring-up (DP link training; VGA: FDI training).
  status = encoder.pre_enable(context);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)encoder.post_disable(context);
    (void)release_pll(plan, wrpll);
    return status;
  }
  // Steps 3 and 4.
  write_transcoder(plan);
  // Step 5: fitter, palette, WM_LINETIME, watermarks.
  bool fitter_on = false;
  if (plan.fitter) {
    status = program_panel_fitter(io_, plan.fit);
    fitter_on = status == DisplayStatus::Ok;
  }
  if (status == DisplayStatus::Ok) status = load_palette(plan, gamma);
  if (status == DisplayStatus::Ok) status = write_linetime(io_, pipe, plan.request.mode.htotal, plan.request.mode.clock_khz, plan.request.cdclk_khz);
  PipeState& state = pipes_[pipe];
  if (status == DisplayStatus::Ok) {
    state.in_use = true;
    state.plan = plan;
    state.encoder = &encoder;
    state.wrpll = wrpll;
    state.plane_on = false;
    state.events = false;
    state.adopted = false;
    state.sprite = state.cursor = WmPlane{};
    status = update_watermarks();
    if (status != DisplayStatus::Ok) [[unlikely]] state.in_use = false;
  }
  if (status != DisplayStatus::Ok) [[unlikely]] {
    if (fitter_on) (void)disable_panel_fitter(io_, pipe);
    (void)encoder.disable(context);
    (void)encoder.post_disable(context);
    (void)release_pll(plan, wrpll);
    state.encoder = nullptr;
    return status;
  }
  // Step 6: the encoder turns the DDI function and the transcoder on, then the port (VGA: the PCH transcoder and the DAC).
  status = encoder.enable(context);
  if (status == DisplayStatus::Ok && config_.interrupts) {
    status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
    state.events = status == DisplayStatus::Ok;
  }
  if (status == DisplayStatus::Ok && plan.request.has_plane) {
    write_primary_plane(io_, pipe, plan.plane_registers);
    state.plane_on = true;
  }
  // Step 7 (Haswell): pipe A's fitter on the eDP transcoder with another pipe running: two vblanks of that pipe.
  if (status == DisplayStatus::Ok && io_.platform() == Platform::Haswell && t == kTranscoderEdp && pipe == kPipeA && plan.fitter) {
    for (uint8_t other = 0; other < pipe_count_; ++other) {
      if (other == pipe || !pipes_[other].in_use) continue;
      status = wait_frames(io_, other, 2, running(io_, pipes_[other].plan.request.transcoder));
      break;
    }
  }
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)disable_pipe(pipe);
    return status;
  }
  set_underruns(plan, true);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyHswModeSet::disable_pipe(uint8_t pipe) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  PipeState& state = pipes_[pipe];
  if (!state.in_use || state.encoder == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  const HswPipePlan& plan = state.plan;
  const EncoderContext context = context_of(plan, state.wrpll);
  DisplayStatus first = DisplayStatus::Ok;
  set_underruns(plan, false);
  if (state.plane_on) {
    disable_primary_plane(io_, pipe);
    state.plane_on = false;
  }
  if (state.events && config_.interrupts) note(first, config_.interrupts->disable_pipe_events(pipe, kPipeVblank));
  state.events = false;
  if (state.adopted) {
    // The firmware's pipe: off by its registers; the PLL goes off in the switch-off when this was its last user.
    PipeReadout readout;
    const DisplayStatus read = read_pipe(io_, pipe, ReadoutClocks{}, &readout);
    if (plan.pll == HswPortPll::Wrpll && wrpll_[state.wrpll].users != 0) --wrpll_[state.wrpll].users;
    else if (plan.pll == HswPortPll::Spll && spll_users_ != 0) --spll_users_;
    if (read != DisplayStatus::Ok) [[unlikely]] {
      note(first, read);
    } else {
      readout.plane.enabled = false;   // already off
      note(first, switch_off_firmware(readout));
    }
  } else {
    // The encoder: backlight, port idle, TRANSCONF off, the DDI function off, the fitter off, the port off.
    note(first, state.encoder->disable(context));
    note(first, state.encoder->post_disable(context));
    note(first, release_pll(plan, state.wrpll));
  }
  state.adopted = false;
  state.in_use = false;
  state.encoder = nullptr;
  state.sprite = state.cursor = WmPlane{};
  note(first, update_watermarks());
  return first;
}

DisplayStatus IntelDisplayLegacyHswModeSet::suspend_pipes() {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    note(first, disable_pipe(pipe));
  }
  return first;
}

DisplayStatus IntelDisplayLegacyHswModeSet::forget_pipes() {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t pipe = pipe_count_; pipe-- > 0;) {
    PipeState& state = pipes_[pipe];
    if (!state.in_use || state.encoder == nullptr) continue;
    kept_.keep(pipe, state.plan, *state.encoder);
    if (!state.adopted) {
      const EncoderContext context = context_of(state.plan, state.wrpll);
      note(first, state.encoder->disable(context));
      note(first, state.encoder->post_disable(context));
    }
    state = PipeState{};
  }
  // The reset switched every port PLL off.
  wrpll_[0] = WrpllState{};
  wrpll_[1] = WrpllState{};
  spll_users_ = 0;
  return first;
}

DisplayStatus IntelDisplayLegacyHswModeSet::resume_pipes(ArrayView<const ArrayView<const Rgb16>> gamma) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  return kept_.restore(gamma, [this](const HswPipePlan& plan, IModeSetEncoder& encoder, ArrayView<const Rgb16> palette) {
    return enable_pipe(plan, encoder, palette);
  });
}

DisplayStatus IntelDisplayLegacyHswModeSet::switch_off_firmware(const PipeReadout& readout) {
  const uint8_t pipe = readout.pipe;
  const uint8_t t = readout.transcoder;
  DisplayStatus first = DisplayStatus::Ok;
  if (readout.plane.enabled) disable_primary_plane(io_, readout.plane.plane);
  const bool vga = (readout.outputs & (kOutputVga | kOutputDdiE)) != 0 && readout.clock.source == ClockSource::Spll;
  if (vga) {
    CrtSettings settings;
    settings.pipe = pipe;
    note(first, crt_set_dpms(io_, settings, CrtDpms::Off));
  }
  if (readout.active) note(first, ddi_transcoder_off(io_, t));
  (void)io_.modify(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask() | reg::kTransDdiDpVcPayloadAlloc, 0, t);
  if (readout.fitter.enabled) note(first, disable_panel_fitter(io_, readout.fitter.instance));
  if (vga) {
    note(first, lpt_transcoder_disable(io_));
    note(first, hsw_fdi_disable(io_));
    note(first, iclkip_disable(io_));
  } else if (const Optional<uint8_t> port = ddi_port_of(readout.outputs); port.has_value()) {
    if (t != kTranscoderEdp) io_.write(reg::kTransClkSel, reg::kTransClkSelDisabled, t);
    (void)io_.modify(reg::kDdiBufCtl, reg::kDdiBufCtlEnable, 0, port.value());
    (void)io_.modify(reg::kDpTpCtl, reg::kDpTpCtlEnable, 0, port.value());
    if (!io_.wait(reg::kDdiBufCtl, reg::kDdiBufIsIdle, reg::kDdiBufIsIdle, kDdiBufferIdleTimeoutUs, 100, port.value())) [[unlikely]] {
      note(first, DisplayStatus::Timeout);
    }
    io_.write(reg::kPortClkSel, reg::kPortClkSelNone, port.value());
  }
  // The PLL when none of this object's pipes runs from it.
  if (readout.clock.source == ClockSource::Wrpll && readout.clock.pll < 2 && wrpll_[readout.clock.pll].users == 0) {
    note(first, wrpll_disable(io_, readout.clock.pll));
  } else if (readout.clock.source == ClockSource::Spll && spll_users_ == 0) {
    note(first, spll_disable(io_));
  }
  return first;
}

DisplayStatus IntelDisplayLegacyHswModeSet::switch_off_firmware_pipe(uint8_t pipe, const ReadoutClocks& clocks) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use) [[unlikely]] return DisplayStatus::WrongState;
  PipeReadout firmware;
  const DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!(firmware.active || firmware.clock.source != ClockSource::None)) return DisplayStatus::Ok;
  return switch_off_firmware(firmware);
}

DisplayStatus IntelDisplayLegacyHswModeSet::take_over(const HswPipePlan& plan, IModeSetEncoder& encoder, const ReadoutClocks& clocks,
                                                      TakeoverResult* result, ArrayView<const Rgb16> gamma) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t pipe = plan.request.pipe;
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pipes_[pipe].in_use || transcoder_taken(plan.request.transcoder, pipe)) [[unlikely]] return DisplayStatus::WrongState;
  TakeoverResult outcome;
  PipeReadout firmware;
  DisplayStatus status = read_pipe(io_, pipe, clocks, &firmware);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  outcome.firmware_active = firmware.active;
  const uint8_t wrpll = firmware.clock.source == ClockSource::Wrpll && firmware.clock.pll < 2 ? firmware.clock.pll : 0;
  outcome.mismatch = compare_readout(io_.platform(), firmware, hsw_expected_readout(io_.chip(), plan, encoder.outputs(), wrpll));
  // A WRPLL another pipe of ours runs with other dividers cannot be adopted.
  if (outcome.mismatch == 0 && plan.pll == HswPortPll::Wrpll && wrpll_[wrpll].users != 0 && wrpll_[wrpll].value != plan.wrpll_value) {
    outcome.mismatch = kMismatchClock;
  }
  if (outcome.mismatch == 0) {
    PipeState& state = pipes_[pipe];
    state.in_use = true;
    state.plan = plan;
    state.encoder = &encoder;
    state.wrpll = wrpll;
    state.adopted = true;
    state.sprite = state.cursor = WmPlane{};
    if (plan.pll == HswPortPll::Wrpll) {
      wrpll_[wrpll].value = plan.wrpll_value;
      ++wrpll_[wrpll].users;
    } else if (plan.pll == HswPortPll::Spll) {
      ++spll_users_;
    }
    state.plane_on = plan.request.has_plane;
    if (plan.request.has_plane) write_primary_plane(io_, pipe, plan.plane_registers);
    if (config_.interrupts) {
      status = config_.interrupts->enable_pipe_events(pipe, kPipeVblank);
      state.events = status == DisplayStatus::Ok;
    }
    if (status == DisplayStatus::Ok) status = write_linetime(io_, pipe, plan.request.mode.htotal, plan.request.mode.clock_khz, plan.request.cdclk_khz);
    if (status == DisplayStatus::Ok) status = update_watermarks();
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

DisplayStatus IntelDisplayLegacyHswModeSet::update_watermarks() {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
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

DisplayStatus IntelDisplayLegacyHswModeSet::set_plane_watermark_state(uint8_t pipe, const WmPlane& sprite, const WmPlane& cursor) {
  if (pipe >= pipe_count_) [[unlikely]] return DisplayStatus::InvalidArgument;
  pipes_[pipe].sprite = sprite;
  pipes_[pipe].cursor = cursor;
  return update_watermarks();
}

}  // namespace hardware::intel_display_legacy
