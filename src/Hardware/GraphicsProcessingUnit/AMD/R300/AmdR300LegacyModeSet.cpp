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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300LegacyModeSet.hpp"

namespace hardware::amd_r300 {

namespace ar = amd_radeon;

namespace {

constexpr uint32_t kTvWidth = 800, kTvHeight = 600;   // LegacyDisplay 9: TV-out runs 800x600 only

bool panel_output(LegacyOutput output) {
  return output == LegacyOutput::Lvds || output == LegacyOutput::InternalTmds || output == LegacyOutput::ExternalTmds;
}

}  // namespace

const char* legacy_output_name(LegacyOutput output) {
  switch (output) {
    case LegacyOutput::PrimaryDac: return "primary DAC";
    case LegacyOutput::TvDacCrt: return "TV DAC (CRT)";
    case LegacyOutput::TvDacTv: return "TV DAC (TV)";
    case LegacyOutput::InternalTmds: return "internal TMDS";
    case LegacyOutput::ExternalTmds: return "external TMDS";
    case LegacyOutput::Lvds: return "LVDS";
  }
  return "unknown";
}

bool legacy_output_for_device(uint32_t device, LegacyOutput* out) {
  switch (device) {
    case ar::device::kCrt1: *out = LegacyOutput::PrimaryDac; return true;
    case ar::device::kCrt2: *out = LegacyOutput::TvDacCrt; return true;
    case ar::device::kTv1: *out = LegacyOutput::TvDacTv; return true;
    case ar::device::kDfp1: *out = LegacyOutput::InternalTmds; return true;
    case ar::device::kDfp2: *out = LegacyOutput::ExternalTmds; return true;
    case ar::device::kLcd1: *out = LegacyOutput::Lvds; return true;
    default: return false;
  }
}

uint32_t legacy_output_device(LegacyOutput output) {
  switch (output) {
    case LegacyOutput::PrimaryDac: return ar::device::kCrt1;
    case LegacyOutput::TvDacCrt: return ar::device::kCrt2;
    case LegacyOutput::TvDacTv: return ar::device::kTv1;
    case LegacyOutput::InternalTmds: return ar::device::kDfp1;
    case LegacyOutput::ExternalTmds: return ar::device::kDfp2;
    case LegacyOutput::Lvds: return ar::device::kLcd1;
  }
  return 0;
}

ar::LegacyMode legacy_crtc_mode(const LegacyDisplayMode& mode) {
  ar::LegacyMode m;
  m.hdisplay = mode.hdisplay, m.hsync_start = mode.hsync_start, m.hsync_end = mode.hsync_end, m.htotal = mode.htotal;
  m.vdisplay = mode.vdisplay, m.vsync_start = mode.vsync_start, m.vsync_end = mode.vsync_end, m.vtotal = mode.vtotal;
  m.hblank_start = mode.hdisplay, m.hblank_end = mode.htotal;
  m.vblank_start = mode.vdisplay, m.vblank_end = mode.vtotal;
  m.hsync_negative = mode.hsync_negative, m.vsync_negative = mode.vsync_negative;
  m.interlace = mode.interlace, m.double_scan = mode.double_scan, m.composite_sync = mode.composite_sync;
  return m;
}

const char* mode_set_status_name(ModeSetStatus status) {
  switch (status) {
    case ModeSetStatus::Ok: return "ok";
    case ModeSetStatus::NotLegacy: return "not a legacy display";
    case ModeSetStatus::BadCrtc: return "bad CRTC";
    case ModeSetStatus::BadOutput: return "no such output";
    case ModeSetStatus::BadMode: return "bad mode";
    case ModeSetStatus::BadSurface: return "bad scan-out surface";
    case ModeSetStatus::NoPll: return "no PLL dividers";
    case ModeSetStatus::BadTvMode: return "bad TV mode";
    case ModeSetStatus::BadScaler: return "bad scaler mode";
    case ModeSetStatus::TransmitterFailed: return "transmitter set-up failed";
    case ModeSetStatus::Bandwidth: return "bandwidth inputs refused";
  }
  return "unknown";
}

AmdR300LegacyModeSet::AmdR300LegacyModeSet(AmdR300Access& access, const ar::PllLimits& pixel, uint32_t max_pixel_clock_10khz,
                                           uint64_t vram_start, bool atom, const LegacyBandwidthBase& bandwidth)
    : access_(access),
      p1_(pixel),
      p2_(pixel),
      max_pixel_clock_10khz_(max_pixel_clock_10khz),
      vram_start_(vram_start),
      scratch_(access.radeon(), atom),
      crtc_(access.radeon()),
      encoders_(access.radeon(), &scratch_),
      tv_(access.radeon()),
      bandwidth_(bandwidth) {
  // RadeonKmsCore 12.2: each CRTC's own PLL ranges; the legacy flag keeps the search to the post dividers the register can encode.
  ar::apply_divider_ranges(ar::PllKind::P1Legacy, &p1_);
  ar::apply_divider_ranges(ar::PllKind::P2Legacy, &p2_);
  p1_.flags |= ar::pll_flag::kLegacy;
  p2_.flags |= ar::pll_flag::kLegacy;
}

bool AmdR300LegacyModeSet::has_output(LegacyOutput output, const LegacyOutputConfig& config) const {
  switch (output) {
    case LegacyOutput::TvDacTv: return ar::AmdRadeonLegacyTv::has_tv_out(access_.chip().radeon());
    case LegacyOutput::Lvds: return config.has_panel;
    default: return true;
  }
}

ModeSetStatus AmdR300LegacyModeSet::check_surface(const LegacyScanout& s) const {
  const uint32_t bpp = ar::legacy_format_bits_per_pixel(s.format);
  // 24-bit packed is refused: the watermarks of R300.Bandwidth.md 1 step 12 are defined for 1, 2 and 4 bytes per pixel only.
  if (bpp == 0 || bpp == 24 || s.micro_tiled) [[unlikely]] return ModeSetStatus::BadSurface;
  if (s.address < vram_start_ || s.address - vram_start_ >= ar::AmdRadeonLegacyCrtc::kScanoutWindow) [[unlikely]] {
    return ModeSetStatus::BadSurface;
  }
  if (s.pitch_pixels == 0 || ar::AmdRadeonLegacyCrtc::pitch_register(s.pitch_pixels, bpp) == 0) [[unlikely]] {
    return ModeSetStatus::BadSurface;
  }
  return ModeSetStatus::Ok;
}

ar::LegacySurface AmdR300LegacyModeSet::surface_of(const LegacyScanout& s) const {
  ar::LegacySurface surface;
  surface.address = s.address;
  surface.vram_start = vram_start_;
  surface.pitch_pixels = s.pitch_pixels;
  surface.format = s.format;
  surface.x = s.x, surface.y = s.y;
  surface.macro_tiled = s.macro_tiled;
  surface.micro_tiled = s.micro_tiled;
  return surface;
}

void AmdR300LegacyModeSet::panel_size(LegacyOutput output, const LegacyOutputConfig& config, uint32_t* width, uint32_t* height) const {
  *width = *height = 0;
  if (output == LegacyOutput::Lvds && config.has_panel) {
    *width = config.panel.width, *height = config.panel.height;
  } else if (output == LegacyOutput::InternalTmds || output == LegacyOutput::ExternalTmds) {
    *width = config.native_width, *height = config.native_height;
  }
}

bool AmdR300LegacyModeSet::rmx_active(uint32_t crtc, LegacyOutput output, const LegacyOutputConfig& config) const {
  // LegacyDisplay 3: the scaler belongs to CRTC 1 and serves the flat-panel outputs.
  return crtc == 0 && panel_output(output) && config.rmx != ar::RmxMode::None;
}

ModeSetStatus AmdR300LegacyModeSet::check(uint32_t crtc, LegacyOutput output, const LegacyDisplayMode& mode, const LegacyScanout& scanout,
                                          const LegacyOutputConfig& config, ModeSetResult* result) const {
  kernel::ScopedMutex guard(lock_);
  return check_locked(crtc, output, mode, scanout, config, result);
}

ModeSetStatus AmdR300LegacyModeSet::check_locked(uint32_t crtc, LegacyOutput output, const LegacyDisplayMode& mode,
                                                 const LegacyScanout& scanout, const LegacyOutputConfig& config,
                                                 ModeSetResult* result) const {
  const AmdR300Chip& chip = access_.chip();
  if (!chip.legacy_display()) [[unlikely]] return ModeSetStatus::NotLegacy;
  if (crtc > 1) [[unlikely]] return ModeSetStatus::BadCrtc;
  if (!has_output(output, config)) [[unlikely]] return ModeSetStatus::BadOutput;

  const ar::LegacyMode crtc_mode = legacy_crtc_mode(mode);
  ar::LegacyTiming timing;
  if (mode.clock_khz == 0 || !ar::AmdRadeonLegacyCrtc::pack_timing(crtc_mode, &timing)) [[unlikely]] return ModeSetStatus::BadMode;
  if (max_pixel_clock_10khz_ != 0 && mode.clock_khz / 10 > max_pixel_clock_10khz_) [[unlikely]] return ModeSetStatus::BadMode;
  const ModeSetStatus surface = check_surface(scanout);
  if (surface != ModeSetStatus::Ok) [[unlikely]] return surface;

  ModeSetResult r;
  if (output == LegacyOutput::TvDacTv) {
    if (mode.hdisplay != kTvWidth || mode.vdisplay != kTvHeight) [[unlikely]] return ModeSetStatus::BadTvMode;
    ar::TvRegisters tv;
    if (!ar::AmdRadeonLegacyTv::compute(chip.radeon(), config.tv_standard, p1_.reference_freq, config.tv_position,
                                        crtc == 1 ? ar::TvSource::Crtc2 : ar::TvSource::Crtc1, config.tv_dac, &tv)) [[unlikely]] {
      return ModeSetStatus::BadTvMode;
    }
    const ar::LegacyPllSettings settings = ar::AmdRadeonLegacyTv::pll_settings(crtc, ar::AmdRadeonLegacyTv::timing_set(tv.set),
                                                                               p1_.reference_freq);
    r.pll.ref_div = settings.ref_div, r.pll.fb_div = settings.fb_div, r.pll.post_div = settings.post_div;
  } else if (output == LegacyOutput::Lvds && config.panel.use_bios_dividers) {
    // COMBIOS 5.3: the panel's own dividers (reference divider non-zero, feedback divider above 3).
    uint32_t code = 0;
    if (!ar::legacy_post_div_code(config.panel.post_divider, &code)) [[unlikely]] return ModeSetStatus::NoPll;
    r.pll.ref_div = config.panel.ref_divider, r.pll.fb_div = config.panel.fb_divider, r.pll.post_div = config.panel.post_divider;
    r.bios_dividers = true;
  } else {
    if (!ar::compute_pll_legacy(crtc == 0 ? p1_ : p2_, mode.clock_khz, &r.pll)) [[unlikely]] return ModeSetStatus::NoPll;
    uint32_t code = 0;
    if (!ar::legacy_post_div_code(r.pll.post_div, &code)) [[unlikely]] return ModeSetStatus::NoPll;
  }

  if (rmx_active(crtc, output, config) && config.rmx == ar::RmxMode::Center) {
    // The checks rmx_mode_set makes for centre mode, made before anything is written.
    uint32_t width = 0, height = 0;
    panel_size(output, config, &width, &height);
    if ((width != 0 && width < 8) || crtc_mode.hsync_start < crtc_mode.hblank_start || crtc_mode.vsync_start < crtc_mode.vblank_start)
        [[unlikely]] {
      return ModeSetStatus::BadScaler;
    }
  }
  if (result != nullptr) *result = r;
  return ModeSetStatus::Ok;
}

void AmdR300LegacyModeSet::encoder_off(LegacyOutput output, const LegacyOutputConfig& config) {
  switch (output) {
    case LegacyOutput::PrimaryDac: encoders_.dac_off(); break;
    case LegacyOutput::TvDacCrt: encoders_.tv_dac_off(ar::TvDacOutput::Crt); break;
    case LegacyOutput::TvDacTv: encoders_.tv_dac_off(ar::TvDacOutput::Tv); break;
    case LegacyOutput::InternalTmds: encoders_.tmds_off(); break;
    case LegacyOutput::ExternalTmds: encoders_.ext_tmds_off(); break;
    case LegacyOutput::Lvds:
      encoders_.lvds_off(ar::lvds_panel_of(config.has_panel ? &config.panel : nullptr, config.mac_laptop));
      break;
  }
}

void AmdR300LegacyModeSet::encoder_on(LegacyOutput output, const LegacyOutputConfig& config) {
  switch (output) {
    case LegacyOutput::PrimaryDac: encoders_.dac_on(); break;
    case LegacyOutput::TvDacCrt: encoders_.tv_dac_on(ar::TvDacOutput::Crt); break;
    case LegacyOutput::TvDacTv: encoders_.tv_dac_on(ar::TvDacOutput::Tv); break;
    case LegacyOutput::InternalTmds: encoders_.tmds_on(); break;
    case LegacyOutput::ExternalTmds: encoders_.ext_tmds_on(); break;
    case LegacyOutput::Lvds:
      encoders_.lvds_on(ar::lvds_panel_of(config.has_panel ? &config.panel : nullptr, config.mac_laptop));
      break;
  }
}

ModeSetResult AmdR300LegacyModeSet::set_mode(uint32_t crtc, LegacyOutput output, const LegacyDisplayMode& mode,
                                             const LegacyScanout& scanout, const LegacyOutputConfig& config) {
  kernel::ScopedMutex guard(lock_);
  ModeSetResult result;
  result.status = check_locked(crtc, output, mode, scanout, config, &result);
  if (result.status != ModeSetStatus::Ok) [[unlikely]] return result;

  const ar::LegacyMode crtc_mode = legacy_crtc_mode(mode);
  const bool rmx = rmx_active(crtc, output, config);
  const ar::LvdsPanel lvds = ar::lvds_panel_of(config.has_panel ? &config.panel : nullptr, config.mac_laptop);
  CrtcState& state = state_[crtc];

  // Step 2: the output lock, the encoder off (and the one this CRTC drove before, if it was another).
  encoders_.prepare();
  if (state.active && state.output != output) encoder_off(state.output, config);
  encoder_off(output, config);

  // Step 3: CRTC off, then timing, surface, PLL and scaler. Every argument was checked, so these calls cannot refuse.
  crtc_.crtc_off(crtc);
  state.on = false;
  if (!crtc_.mode_set(crtc, crtc_mode, scanout.format)) [[unlikely]] {
    result.status = ModeSetStatus::BadMode;
    encoders_.commit();
    state.active = false;
    return result;
  }
  if (crtc_.set_surface(crtc, surface_of(scanout)) != ar::LegacySurfaceStatus::Ok) [[unlikely]] {
    result.status = ModeSetStatus::BadSurface;
    encoders_.commit();
    state.active = false;
    return result;
  }

  ar::TvRegisters tv_regs;
  const bool tv = output == LegacyOutput::TvDacTv;
  ar::LegacyPllSettings pll;
  pll.reference_freq = p1_.reference_freq;
  if (tv) {
    const ar::TvSource source = crtc == 1 ? ar::TvSource::Crtc2 : ar::TvSource::Crtc1;
    (void)ar::AmdRadeonLegacyTv::compute(access_.chip().radeon(), config.tv_standard, p1_.reference_freq, config.tv_position, source,
                                         config.tv_dac, &tv_regs);
    const ar::TvTimingSet& set = ar::AmdRadeonLegacyTv::timing_set(tv_regs.set);
    (void)tv_.apply_crtc_timing(crtc, set);   // LegacyDisplay 9.7: the TV timing replaces the CRTC's
    pll = ar::AmdRadeonLegacyTv::pll_settings(crtc, set, p1_.reference_freq);
  } else {
    pll.reference_freq = (crtc == 0 ? p1_ : p2_).reference_freq;
    pll.ref_div = result.pll.ref_div, pll.fb_div = result.pll.fb_div, pll.post_div = result.pll.post_div;
    // RadeonKmsCore 12.3 step 9: htotal & 7, or 0 for a COMBIOS panel with its own dividers.
    pll.htotal_cntl = result.bios_dividers ? 0 : (mode.htotal & 7u);
  }
  result.pll_wait = crtc_.program_pll(crtc, pll);
  if (tv) tv_.apply_pixel_clock_source(crtc);

  if (crtc == 0) {
    uint32_t width = 0, height = 0;
    panel_size(output, config, &width, &height);
    if (!crtc_.rmx_mode_set(crtc_mode, rmx ? config.rmx : ar::RmxMode::None, width, height)) [[unlikely]] {
      result.status = ModeSetStatus::BadScaler;
      encoders_.commit();
      state.active = false;
      return result;
    }
  }

  // Step 4: the encoder's mode set.
  bool encoder_ok = true;
  switch (output) {
    case LegacyOutput::PrimaryDac: encoder_ok = encoders_.dac_mode_set(crtc, config.ps2_pdac_adj, config.pdac_from_bios); break;
    case LegacyOutput::TvDacCrt:
      encoder_ok = encoders_.tv_dac_mode_set(crtc, ar::TvDacOutput::Crt, config.tv_standard, config.tv_dac);
      break;
    case LegacyOutput::TvDacTv:
      encoder_ok = encoders_.tv_dac_mode_set(crtc, ar::TvDacOutput::Tv, config.tv_standard, config.tv_dac);
      break;
    case LegacyOutput::InternalTmds: encoder_ok = encoders_.tmds_mode_set(crtc, mode.clock_khz, config.tmds, rmx); break;
    case LegacyOutput::ExternalTmds: {
      result.transmitter = encoders_.ext_tmds_mode_set(crtc, rmx, config.scripts, config.ext_tmds);
      const bool absent_ok = result.transmitter == ar::ScriptStatus::Absent && !config.ext_tmds.present;
      encoder_ok = result.transmitter == ar::ScriptStatus::Ok || absent_ok;
      break;
    }
    case LegacyOutput::Lvds: encoder_ok = encoders_.lvds_mode_set(lvds, crtc, rmx); break;
  }
  if (!encoder_ok) [[unlikely]] {
    // The CRTC stays off and the encoder off: nothing is shown with a half-programmed output.
    result.status = output == LegacyOutput::ExternalTmds ? ModeSetStatus::TransmitterFailed : ModeSetStatus::BadCrtc;
    encoders_.commit();
    state.active = false;
    return result;
  }
  if (tv) result.tv_fifo_timeouts = tv_.program(tv_regs).fifo_timeouts;

  // Step 5: on.
  crtc_.crtc_on(crtc);
  encoder_on(output, config);
  encoders_.commit();
  const uint32_t device = legacy_output_device(output);
  scratch_.set_crtc(device, crtc);
  scratch_.set_dpms(device, true);
  state.active = true;
  state.on = true;
  state.output = output;
  state.mode = mode;
  state.scanout = scanout;

  // Step 6: R300.md 12.5 after every mode set.
  if (update_bandwidth(&result.bandwidth) != BandwidthStatus::Ok) [[unlikely]] result.status = ModeSetStatus::Bandwidth;
  return result;
}

bool AmdR300LegacyModeSet::dpms(uint32_t crtc, bool on, const LegacyOutputConfig& config) {
  kernel::ScopedMutex guard(lock_);
  if (crtc > 1 || !state_[crtc].active) [[unlikely]] return false;
  CrtcState& state = state_[crtc];
  if (state.on == on) return true;
  if (on) {
    crtc_.crtc_on(crtc);
    encoder_on(state.output, config);
  } else {
    encoder_off(state.output, config);
    crtc_.crtc_off(crtc);
  }
  scratch_.set_dpms(legacy_output_device(state.output), on);
  state.on = on;
  return true;
}

void AmdR300LegacyModeSet::disable(uint32_t crtc, const LegacyOutputConfig& config) {
  kernel::ScopedMutex guard(lock_);
  if (crtc > 1 || !state_[crtc].active) return;
  CrtcState& state = state_[crtc];
  encoder_off(state.output, config);
  crtc_.crtc_off(crtc);
  scratch_.set_dpms(legacy_output_device(state.output), false);
  state.active = false;
  state.on = false;
  BandwidthResult ignored;
  (void)update_bandwidth(&ignored);   // inputs of the remaining CRTC were accepted when it was set
}

bool AmdR300LegacyModeSet::load_lut(uint32_t crtc, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green,
                                    ArrayView<const uint16_t> blue) {
  kernel::ScopedMutex guard(lock_);
  if (crtc > 1 || !state_[crtc].active) [[unlikely]] return false;
  return crtc_.load_lut(crtc, red, green, blue);
}

ModeSetStatus AmdR300LegacyModeSet::set_scanout(uint32_t crtc, const LegacyScanout& scanout) {
  kernel::ScopedMutex guard(lock_);
  if (crtc > 1 || !state_[crtc].active) [[unlikely]] return ModeSetStatus::BadCrtc;
  const ModeSetStatus status = check_surface(scanout);
  if (status != ModeSetStatus::Ok) [[unlikely]] return status;
  // A different format changes the CRTC's control word and the watermarks: that is a mode set.
  if (scanout.format != state_[crtc].scanout.format) [[unlikely]] return ModeSetStatus::BadSurface;
  if (crtc_.set_surface(crtc, surface_of(scanout)) != ar::LegacySurfaceStatus::Ok) [[unlikely]] return ModeSetStatus::BadSurface;
  state_[crtc].scanout = scanout;
  return ModeSetStatus::Ok;
}

bool AmdR300LegacyModeSet::active(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < 2 && state_[crtc].active;
}

bool AmdR300LegacyModeSet::output_of(uint32_t crtc, LegacyOutput* out) const {
  kernel::ScopedMutex guard(lock_);
  if (crtc > 1 || !state_[crtc].active) return false;
  *out = state_[crtc].output;
  return true;
}

BandwidthStatus AmdR300LegacyModeSet::set_clocks(uint32_t sclk_10khz, uint32_t mclk_10khz, BandwidthResult* out) {
  kernel::ScopedMutex guard(lock_);
  bandwidth_.inputs.sclk_10khz = sclk_10khz;
  bandwidth_.inputs.mclk_10khz = mclk_10khz;
  return update_bandwidth(out);
}

BandwidthStatus AmdR300LegacyModeSet::update_bandwidth(BandwidthResult* out) {
  BandwidthInputs inputs = bandwidth_.inputs;
  for (uint32_t i = 0; i < 2; ++i) {
    CrtcTiming& t = inputs.crtc[i];
    const CrtcState& s = state_[i];
    t = CrtcTiming{};
    t.enabled = s.active;
    if (!s.active) continue;
    t.pixel_clock_khz = s.mode.clock_khz;
    t.hdisplay = s.mode.hdisplay;
    t.htotal = s.mode.htotal;
    t.bytes_per_pixel = ar::legacy_format_bits_per_pixel(s.scanout.format) / 8;   // 1, 2 or 4 (check_surface)
  }
  return update_display_bandwidth(access_, inputs, out);
}

}  // namespace hardware::amd_r300
