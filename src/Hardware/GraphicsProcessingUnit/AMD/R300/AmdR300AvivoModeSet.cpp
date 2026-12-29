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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300AvivoModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Irq.hpp"

namespace hardware::amd_r300 {

namespace ar = amd_radeon;

namespace {

namespace d = ar::atom::def;

constexpr uint32_t kMaxTimingField = 0xffff;   // the 16-bit fields of SetCRTC_Timing and SetCRTC_UsingDTDTiming
constexpr uint32_t kMinClockKhz = 1000;        // the watermark arithmetic's lower bound (AmdR300Bandwidth CrtcTiming)

// A table result that lets the sequence go on: done, or a call these chips do not have.
bool call_ok(ar::AtomCall call) { return call == ar::AtomCall::Ok || call == ar::AtomCall::NotApplicable; }

bool one_bit(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }

// The encoders of the AVIVO display before DCE3 (R300.md 12, 12.4): the two DACs, TMDSA, LVTMA, the DVO port and, on RS690/RS740,
// DDIA. UNIPHY transmitters, DP bridges and external encoders came with DCE3.
bool avivo_encoder_id(const AmdR300Chip& chip, uint8_t id) {
  switch (id) {
    case d::kEncoderObjectIdInternalDac1:
    case d::kEncoderObjectIdInternalDac2:
    case d::kEncoderObjectIdInternalKldscpDac1:
    case d::kEncoderObjectIdInternalKldscpDac2:
    case d::kEncoderObjectIdInternalTmds1:
    case d::kEncoderObjectIdInternalKldscpTmds1:
    case d::kEncoderObjectIdInternalLvds:
    case d::kEncoderObjectIdInternalLvtm1:
    case d::kEncoderObjectIdInternalKldscpLvtma:
    case d::kEncoderObjectIdInternalDvo1:
    case d::kEncoderObjectIdInternalKldscpDvo1:
      return true;
    case d::kEncoderObjectIdInternalDdi:
      return chip.group() == Group::Rs690;
    default:
      return false;
  }
}

bool tv_or_cv(uint32_t device) { return (device & (d::kAtomDeviceTvSupport | d::kAtomDeviceCvSupport)) != 0; }
bool digital_device(uint32_t device) { return (device & (d::kAtomDeviceDfpSupport | d::kAtomDeviceLcdSupport)) != 0; }

// The picture the viewport scans: the source mode, or the timing's own size.
uint32_t source_width(const AvivoOutputConfig& o, const AvivoDisplayMode& m) { return o.source_width != 0 ? o.source_width : m.hdisplay; }
uint32_t source_height(const AvivoOutputConfig& o, const AvivoDisplayMode& m) { return o.source_height != 0 ? o.source_height : m.vdisplay; }

}  // namespace

ar::AtomCrtcTiming avivo_crtc_timing(const AvivoDisplayMode& m) {
  ar::AtomCrtcTiming t;
  t.hdisplay = m.hdisplay, t.hsync_start = m.hsync_start, t.hsync_end = m.hsync_end, t.htotal = m.htotal, t.hblank_end = m.htotal;
  t.vdisplay = m.vdisplay, t.vsync_start = m.vsync_start, t.vsync_end = m.vsync_end, t.vtotal = m.vtotal, t.vblank_end = m.vtotal;
  t.nhsync = m.hsync_negative, t.nvsync = m.vsync_negative, t.csync = m.composite_sync;
  t.interlace = m.interlace, t.double_scan = m.double_scan;
  return t;
}

const char* avivo_mode_set_status_name(AvivoModeSetStatus status) {
  switch (status) {
    case AvivoModeSetStatus::Ok: return "ok";
    case AvivoModeSetStatus::NotAvivo: return "not an AVIVO display";
    case AvivoModeSetStatus::NoBios: return "no AtomBIOS interpreter";
    case AvivoModeSetStatus::BadCrtc: return "bad CRTC";
    case AvivoModeSetStatus::BadOutput: return "no such output";
    case AvivoModeSetStatus::BadMode: return "bad mode";
    case AvivoModeSetStatus::BadScaler: return "bad scaler set-up";
    case AvivoModeSetStatus::BadSurface: return "bad scan-out surface";
    case AvivoModeSetStatus::NoPll: return "no PLL dividers";
    case AvivoModeSetStatus::TableFailed: return "command table failed";
    case AvivoModeSetStatus::Bandwidth: return "bandwidth inputs refused";
  }
  return "unknown";
}

bool AmdR300AvivoModeSet::avivo_encoder_of(uint8_t id, AvivoEncoder* out) {
  switch (id) {
    case d::kEncoderObjectIdInternalTmds1:
    case d::kEncoderObjectIdInternalKldscpTmds1: *out = AvivoEncoder::Tmdsa; return true;
    case d::kEncoderObjectIdInternalLvds:
    case d::kEncoderObjectIdInternalLvtm1:
    case d::kEncoderObjectIdInternalKldscpLvtma: *out = AvivoEncoder::Lvtma; return true;
    case d::kEncoderObjectIdInternalDvo1:
    case d::kEncoderObjectIdInternalKldscpDvo1: *out = AvivoEncoder::Dvoa; return true;
    case d::kEncoderObjectIdInternalDdi: *out = AvivoEncoder::Ddia; return true;
    default: return false;
  }
}

AmdR300AvivoModeSet::AmdR300AvivoModeSet(AmdR300Access& access, ar::IAmdRadeonAtomRunner* runner, const ar::PllLimits& pixel,
                                         uint32_t max_pixel_clock_10khz, AmdR300Audio* audio, const BandwidthInputs& bandwidth)
    : access_(access),
      runner_(runner),
      pixel_(pixel),
      max_pixel_clock_10khz_(max_pixel_clock_10khz),
      audio_(audio),
      bandwidth_(bandwidth),
      scratch_(access.radeon(), true) {
  // RadeonKmsCore 12.2: the AVIVO PLLs' divider ranges.
  ar::apply_divider_ranges(ar::PllKind::Avivo, &pixel_);
  // A linear ramp until the first load_lut (bits 15:6 used).
  for (Lut& lut : lut_) {
    for (uint32_t i = 0; i < kLutEntries; ++i) {
      const uint16_t v = static_cast<uint16_t>(i << 8 | i);
      lut.red[i] = v, lut.green[i] = v, lut.blue[i] = v;
    }
  }
}

// ---- checks

AvivoModeSetStatus AmdR300AvivoModeSet::check_output(const AvivoOutputConfig& o) const {
  const ar::AtomEncoderState& e = o.encoder;
  if (!avivo_encoder_id(access_.chip(), e.encoder_object_id)) [[unlikely]] return AvivoModeSetStatus::BadOutput;
  if (e.bridge_object_id != 0 || e.ext_encoder_enum != 0 || o.mode_input.dp_bridge || o.mode_input.mst) [[unlikely]]
    return AvivoModeSetStatus::BadOutput;
  if (!one_bit(e.active_device) || (e.active_device & e.devices) == 0) [[unlikely]] return AvivoModeSetStatus::BadOutput;
  if (o.mode_input.encoder_object_id != e.encoder_object_id) [[unlikely]] return AvivoModeSetStatus::BadOutput;
  if (ar::atom_mode_is_dp(ar::atom_encoder_mode(access_.chip().radeon(), o.mode_input))) [[unlikely]] return AvivoModeSetStatus::BadOutput;
  return AvivoModeSetStatus::Ok;
}

AvivoModeSetStatus AmdR300AvivoModeSet::check_mode(const AvivoDisplayMode& m) const {
  if (m.clock_khz < kMinClockKhz) [[unlikely]] return AvivoModeSetStatus::BadMode;
  if (max_pixel_clock_10khz_ != 0 && m.clock_khz / 10 > max_pixel_clock_10khz_) [[unlikely]] return AvivoModeSetStatus::BadMode;
  const bool h_order = m.hdisplay != 0 && m.hdisplay <= m.hsync_start && m.hsync_start <= m.hsync_end && m.hsync_end <= m.htotal;
  const bool v_order = m.vdisplay != 0 && m.vdisplay <= m.vsync_start && m.vsync_start <= m.vsync_end && m.vsync_end <= m.vtotal;
  if (!h_order || !v_order) [[unlikely]] return AvivoModeSetStatus::BadMode;
  if (m.htotal > kMaxTimingField || m.vtotal > kMaxTimingField) [[unlikely]] return AvivoModeSetStatus::BadMode;
  return AvivoModeSetStatus::Ok;
}

AvivoModeSetStatus AmdR300AvivoModeSet::check_surface(const AvivoScanout& s) const {
  // The viewport (the source picture at x, y) must lie inside the frame buffer.
  if (s.mode_width == 0 || s.mode_height == 0 || s.x > s.width || s.y > s.height || s.mode_width > s.width - s.x ||
      s.mode_height > s.height - s.y) [[unlikely]]
    return AvivoModeSetStatus::BadSurface;
  ar::AmdRadeonScanout scanout(access_.radeon(), scanout_shared_, 0);
  ar::ScanoutWords words;
  if (scanout.compute(s, facts_, &words) != ar::ScanoutStatus::Ok) [[unlikely]] return AvivoModeSetStatus::BadSurface;
  return AvivoModeSetStatus::Ok;
}

ar::AtomPllRequest AmdR300AvivoModeSet::pll_request(uint32_t crtc, const ar::AtomEncoderState& e, const AvivoOutputConfig& o,
                                                    const AvivoDisplayMode& m) const {
  ar::AtomPllRequest r;
  r.crtc = crtc;
  r.pll = crtc == 0 ? ar::RadeonPll::Ppll1 : ar::RadeonPll::Ppll2;   // 12.7: before DCE4 the PLL is the CRTC's
  r.mode_clock_khz = m.clock_khz;
  r.encoder_mode = e.encoder_mode;
  r.encoder_object_id = e.encoder_object_id;
  r.lcd = (e.active_device & d::kAtomDeviceLcdSupport) != 0;
  r.dfp = (e.active_device & d::kAtomDeviceDfpSupport) != 0;
  r.tv = (e.active_device & d::kAtomDeviceTvSupport) != 0;
  r.coherent = e.coherent;
  r.dual_link = e.dual_link;
  r.bpc = e.bpc;
  r.ss_enabled = o.ss_enabled;
  r.ss = o.ss;
  return r;
}

uint32_t AmdR300AvivoModeSet::others(uint32_t crtc, ar::PllUser* users) const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < kCrtcs; ++i) {
    if (i == crtc || !state_[i].active) continue;
    ar::PllUser& u = users[n++];
    u.crtc = i;
    u.enabled = state_[i].on;
    u.dp = false;
    u.clock_khz = state_[i].mode.clock_khz;
    u.pll = state_[i].pll;
  }
  return n;
}

AvivoModeSetStatus AmdR300AvivoModeSet::check(uint32_t crtc, const AvivoOutputConfig& output, const AvivoDisplayMode& mode,
                                               const AvivoScanout& scanout, AvivoModeSetResult* result) const {
  kernel::ScopedMutex guard(lock_);
  ar::AtomEncoderState encoder;
  AvivoScanout surface;
  return check_locked(crtc, output, mode, scanout, result, &encoder, &surface);
}

AvivoModeSetStatus AmdR300AvivoModeSet::check_locked(uint32_t crtc, const AvivoOutputConfig& output, const AvivoDisplayMode& mode,
                                                     const AvivoScanout& scanout, AvivoModeSetResult* result,
                                                     ar::AtomEncoderState* encoder, AvivoScanout* surface) const {
  const AmdR300Chip& chip = access_.chip();
  if (!chip.avivo()) [[unlikely]] return AvivoModeSetStatus::NotAvivo;
  if (runner_ == nullptr) [[unlikely]] return AvivoModeSetStatus::NoBios;
  if (crtc >= kCrtcs) [[unlikely]] return AvivoModeSetStatus::BadCrtc;
  AvivoModeSetStatus status = check_output(output);
  if (status != AvivoModeSetStatus::Ok) [[unlikely]] return status;
  status = check_mode(mode);
  if (status != AvivoModeSetStatus::Ok) [[unlikely]] return status;

  // The encoder as the tables see it.
  *encoder = output.encoder;
  encoder->encoder_mode = ar::atom_encoder_mode(chip.radeon(), output.mode_input);
  encoder->dual_link = ar::atom_dual_link(output.mode_input.connector, false, output.mode_input.hdmi_sink, mode.clock_khz);
  encoder->pixel_clock_khz = mode.clock_khz;
  encoder->crtc = crtc;
  encoder->pll_id = ar::atom_pll_id(crtc == 0 ? ar::RadeonPll::Ppll1 : ar::RadeonPll::Ppll2);
  encoder->dp_rate_khz = 0, encoder->dp_lanes = 0;
  result->encoder_mode = encoder->encoder_mode;

  // 12.9: the scaler and the borders.
  const uint32_t src_w = source_width(output, mode), src_h = source_height(output, mode);
  if (src_w > mode.hdisplay || src_h > mode.vdisplay) [[unlikely]] return AvivoModeSetStatus::BadScaler;
  const bool native = src_w == mode.hdisplay && src_h == mode.vdisplay;
  if (!native && output.rmx == ar::RmxType::Off) [[unlikely]] return AvivoModeSetStatus::BadScaler;
  ar::ScalingRequest scaling;
  scaling.rmx = output.rmx;
  scaling.native_mode = native;
  scaling.tv_output = tv_or_cv(encoder->active_device);
  scaling.underscan = output.underscan;
  scaling.hdmi_sink = encoder->encoder_mode == d::kAtomEncoderModeHdmi;
  scaling.user_hborder = output.user_hborder, scaling.user_vborder = output.user_vborder;
  scaling.hdisplay = mode.hdisplay, scaling.vdisplay = mode.vdisplay;
  if (!ar::compute_scaling(scaling, &result->scaling)) [[unlikely]] return AvivoModeSetStatus::BadScaler;
  if (!ar::atom_overscan(output.rmx, src_w, src_h, mode.hdisplay, mode.vdisplay, result->scaling.hborder, result->scaling.vborder,
                         &result->overscan)) [[unlikely]]
    return AvivoModeSetStatus::BadScaler;

  // 12.6: the surface, with the viewport of the source picture.
  *surface = scanout;
  surface->mode_width = src_w, surface->mode_height = src_h;
  surface->interlaced = mode.interlace;
  status = check_surface(*surface);
  if (status != AvivoModeSetStatus::Ok) [[unlikely]] return status;

  // 12.8 steps 1 to 4 without the hardware: before DCE3 no AdjustDisplayPll table is run, so the search is the one set_pll makes.
  const ar::AtomPllRequest request = pll_request(crtc, *encoder, output, mode);
  ar::PllLimits limits = pixel_;
  ar::atom_pll_flags(chip.radeon(), request, &limits);
  uint32_t adjusted = 0;
  if (!call_ok(ar::atom_adjust_pll(*runner_, chip.radeon(), request, &limits, &adjusted))) [[unlikely]] return AvivoModeSetStatus::NoPll;
  result->pll.adjusted_khz = adjusted;
  const bool found = request.tv ? ar::compute_pll_legacy(limits, adjusted, &result->pll.dividers)
                                : ar::compute_pll_avivo(limits, adjusted, &result->pll.dividers);
  if (!found) [[unlikely]] return AvivoModeSetStatus::NoPll;
  return AvivoModeSetStatus::Ok;
}

// ---- the sequences

AvivoModeSetResult AmdR300AvivoModeSet::set_mode(uint32_t crtc, const AvivoOutputConfig& output, const AvivoDisplayMode& mode,
                                                 const AvivoScanout& scanout) {
  kernel::ScopedMutex guard(lock_);
  AvivoModeSetResult result;
  ar::AtomEncoderState encoder;
  AvivoScanout surface;
  result.status = check_locked(crtc, output, mode, scanout, &result, &encoder, &surface);
  if (result.status != AvivoModeSetStatus::Ok) [[unlikely]] return result;

  const ar::AmdRadeonChip& chip = access_.chip().radeon();
  CrtcState& st = state_[crtc];
  // A CRTC that drove another output gives it up first (its HDMI block, its DIG).
  if (st.active) (void)off_locked(crtc);

  ar::AmdRadeonAtomCrtc atom_crtc(*runner_, access_.radeon(), chip);
  ar::AmdRadeonAtomEncoder atom_encoder(*runner_, access_.radeon(), chip, scratch_, access_.time());
  ar::AmdRadeonScanout scan(access_.radeon(), scanout_shared_, crtc);
  st.output = output;
  st.output.encoder = encoder;
  st.mode = mode;
  Hooks hooks(*this, st.output, st.mode, crtc);
  const bool tv = tv_or_cv(encoder.active_device);

  auto failed = [&](const char* step, ar::AtomCall call) {
    result.status = AvivoModeSetStatus::TableFailed;
    result.step = step;
    result.call = call;
  };
  bool lock_held = true;
  ar::AtomCall call = atom_encoder.prepare(st.output.encoder, digs_, hooks);   // 2
  if (!call_ok(call)) [[unlikely]] failed("encoder prepare", call);
  if (result.status == AvivoModeSetStatus::Ok) {
    call = atom_crtc.prepare(crtc, true);   // 3 (the firmware may have left it on: blank it)
    if (!call_ok(call)) [[unlikely]] failed("CRTC prepare", call);
  }
  if (result.status == AvivoModeSetStatus::Ok) {   // 4
    ar::PllUser users[kCrtcs];
    const uint32_t n = others(crtc, users);
    const ar::AtomPllRequest request = pll_request(crtc, st.output.encoder, st.output, mode);
    call = ar::atom_set_pll(*runner_, access_.radeon(), chip, request, pixel_, ArrayView<const ar::PllUser>(users, n), &result.pll);
    if (!call_ok(call)) [[unlikely]] failed("pixel PLL", call);
    st.pll = request.pll;
  }
  if (result.status == AvivoModeSetStatus::Ok) {   // 5
    call = atom_crtc.set_mode_timing(crtc, avivo_crtc_timing(mode), result.scaling.hborder, result.scaling.vborder, tv);
    if (!call_ok(call)) [[unlikely]] failed("CRTC timing", call);
  }
  if (result.status == AvivoModeSetStatus::Ok) {
    if (scan.set_surface(surface, facts_) != ar::ScanoutStatus::Ok) [[unlikely]] failed("surface", ar::AtomCall::BadArgument);
  }
  if (result.status == AvivoModeSetStatus::Ok) {
    call = atom_crtc.set_scaling(crtc, result.overscan, result.scaling.scaler, encoder.tv_standard);
    if (!call_ok(call)) [[unlikely]] failed("scaler", call);
  }
  if (result.status == AvivoModeSetStatus::Ok) {   // 6
    call = atom_encoder.mode_set(st.output.encoder, mode.interlace, hooks);
    if (!call_ok(call)) [[unlikely]] failed("encoder mode set", call);
  }
  if (result.status == AvivoModeSetStatus::Ok) {   // 7
    call = atom_crtc.commit(crtc);
    if (!call_ok(call)) [[unlikely]] failed("CRTC commit", call);
  }
  if (result.status == AvivoModeSetStatus::Ok) {
    st.active = true, st.on = true;
    st.scanout = surface;
    st.scaling = result.scaling;
    if (!reload_lut_locked(crtc)) [[unlikely]] failed("LUT", ar::AtomCall::BadArgument);
  }
  if (result.status == AvivoModeSetStatus::Ok) {
    call = atom_encoder.commit(st.output.encoder, hooks);
    lock_held = false;   // commit releases the output lock whatever its tables did
    if (!call_ok(call)) [[unlikely]] failed("encoder commit", call);
  }
  result.audio = hooks.audio;
  result.audio_programmed = hooks.programmed;

  if (result.status != AvivoModeSetStatus::Ok) [[unlikely]] {
    // The output and the CRTC off again, the PLL and the DIG given back, the scratch lock released.
    (void)atom_encoder.dpms(st.output.encoder, false, hooks);
    (void)atom_crtc.dpms(crtc, false, true);
    ar::PllUser users[kCrtcs];
    const uint32_t n = others(crtc, users);
    if (st.pll != ar::RadeonPll::None) (void)ar::atom_pll_off(*runner_, chip, crtc, st.pll, ArrayView<const ar::PllUser>(users, n));
    if (st.output.encoder.dig != ar::kAtomNoDig) digs_.release(st.output.encoder.dig);
    if (lock_held) scratch_.output_lock(false);
    st = CrtcState{};
    (void)update_bandwidth(&result.bandwidth);
    return result;
  }

  // 8: the watermarks of both CRTCs.
  if (update_bandwidth(&result.bandwidth) != BandwidthStatus::Ok) [[unlikely]] result.status = AvivoModeSetStatus::Bandwidth;
  return result;
}

bool AmdR300AvivoModeSet::dpms(uint32_t crtc, bool on) {
  kernel::ScopedMutex guard(lock_);
  if (crtc >= kCrtcs || !state_[crtc].active) [[unlikely]] return false;
  CrtcState& st = state_[crtc];
  const ar::AmdRadeonChip& chip = access_.chip().radeon();
  ar::AmdRadeonAtomCrtc atom_crtc(*runner_, access_.radeon(), chip);
  ar::AmdRadeonAtomEncoder atom_encoder(*runner_, access_.radeon(), chip, scratch_, access_.time());
  Hooks hooks(*this, st.output, st.mode, crtc);
  bool ok = true;
  if (on) {
    ok &= call_ok(atom_crtc.dpms(crtc, true, st.on));
    ok &= reload_lut_locked(crtc);
    ok &= call_ok(atom_encoder.dpms(st.output.encoder, true, hooks));
  } else {
    ok &= call_ok(atom_encoder.dpms(st.output.encoder, false, hooks));
    ok &= call_ok(atom_crtc.dpms(crtc, false, st.on));
  }
  st.on = on;
  return ok;
}

bool AmdR300AvivoModeSet::off_locked(uint32_t crtc) {
  CrtcState& st = state_[crtc];
  const ar::AmdRadeonChip& chip = access_.chip().radeon();
  ar::AmdRadeonAtomCrtc atom_crtc(*runner_, access_.radeon(), chip);
  ar::AmdRadeonAtomEncoder atom_encoder(*runner_, access_.radeon(), chip, scratch_, access_.time());
  Hooks hooks(*this, st.output, st.mode, crtc);
  // Before DCE3 the encoder's table stays on while the other CRTC drives the same encoder.
  const uint32_t other = crtc ^ 1u;
  const bool shared = state_[other].active && state_[other].output.encoder.encoder_object_id == st.output.encoder.encoder_object_id;
  bool ok = call_ok(atom_encoder.disable(st.output.encoder, digs_, hooks, shared));
  ok &= call_ok(atom_crtc.dpms(crtc, false, st.on));
  ar::PllUser users[kCrtcs];
  const uint32_t n = others(crtc, users);
  if (st.pll != ar::RadeonPll::None) ok &= call_ok(ar::atom_pll_off(*runner_, chip, crtc, st.pll, ArrayView<const ar::PllUser>(users, n)));
  st = CrtcState{};
  return ok;
}

bool AmdR300AvivoModeSet::disable(uint32_t crtc) {
  kernel::ScopedMutex guard(lock_);
  if (crtc >= kCrtcs || !state_[crtc].active) [[unlikely]] return false;
  bool ok = off_locked(crtc);
  BandwidthResult bandwidth;
  ok &= update_bandwidth(&bandwidth) == BandwidthStatus::Ok;
  return ok;
}

bool AmdR300AvivoModeSet::reload_lut_locked(uint32_t crtc) {
  ar::AmdRadeonScanout scan(access_.radeon(), scanout_shared_, crtc);
  const Lut& lut = lut_[crtc];
  return scan.load_lut(ArrayView<const uint16_t>(lut.red), ArrayView<const uint16_t>(lut.green), ArrayView<const uint16_t>(lut.blue));
}

bool AmdR300AvivoModeSet::load_lut(uint32_t crtc, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green,
                                   ArrayView<const uint16_t> blue) {
  kernel::ScopedMutex guard(lock_);
  if (crtc >= kCrtcs || red.size() != kLutEntries || green.size() != kLutEntries || blue.size() != kLutEntries) [[unlikely]]
    return false;
  Lut& lut = lut_[crtc];
  for (uint32_t i = 0; i < kLutEntries; ++i) lut.red[i] = red[i], lut.green[i] = green[i], lut.blue[i] = blue[i];
  if (!state_[crtc].active || !state_[crtc].on) return true;   // loaded at the next DPMS on
  return reload_lut_locked(crtc);
}

AvivoModeSetStatus AmdR300AvivoModeSet::set_scanout(uint32_t crtc, const AvivoScanout& scanout) {
  kernel::ScopedMutex guard(lock_);
  if (crtc >= kCrtcs || !state_[crtc].active) [[unlikely]] return AvivoModeSetStatus::BadCrtc;
  CrtcState& st = state_[crtc];
  // A different format or picture size changes the watermarks: that is a mode set.
  if (scanout.format != st.scanout.format) [[unlikely]] return AvivoModeSetStatus::BadSurface;
  AvivoScanout surface = scanout;
  surface.mode_width = st.scanout.mode_width, surface.mode_height = st.scanout.mode_height;
  surface.interlaced = st.scanout.interlaced;
  const AvivoModeSetStatus status = check_surface(surface);
  if (status != AvivoModeSetStatus::Ok) [[unlikely]] return status;
  ar::AmdRadeonScanout scan(access_.radeon(), scanout_shared_, crtc);
  if (scan.set_surface(surface, facts_) != ar::ScanoutStatus::Ok) [[unlikely]] return AvivoModeSetStatus::BadSurface;
  st.scanout = surface;
  return AvivoModeSetStatus::Ok;
}

bool AmdR300AvivoModeSet::init_encoders(ArrayView<const ar::AtomEncoderState> encoders) {
  kernel::ScopedMutex guard(lock_);
  if (runner_ == nullptr || !access_.chip().avivo()) [[unlikely]] return false;
  ar::AmdRadeonAtomEncoder atom_encoder(*runner_, access_.radeon(), access_.chip().radeon(), scratch_, access_.time());
  bool ok = true;
  for (const ar::AtomEncoderState& e : encoders) ok &= call_ok(atom_encoder.init(e));
  return ok;
}

bool AmdR300AvivoModeSet::active(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcs && state_[crtc].active;
}

bool AmdR300AvivoModeSet::on(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcs && state_[crtc].active && state_[crtc].on;
}

bool AmdR300AvivoModeSet::output_of(uint32_t crtc, AvivoOutputConfig* out) const {
  kernel::ScopedMutex guard(lock_);
  if (crtc >= kCrtcs || !state_[crtc].active) return false;
  *out = state_[crtc].output;
  return true;
}

BandwidthStatus AmdR300AvivoModeSet::set_clocks(uint32_t sclk_10khz, uint32_t mclk_10khz, BandwidthResult* out) {
  kernel::ScopedMutex guard(lock_);
  bandwidth_.sclk_10khz = sclk_10khz;
  bandwidth_.mclk_10khz = mclk_10khz;
  return update_bandwidth(out);
}

BandwidthStatus AmdR300AvivoModeSet::update_bandwidth(BandwidthResult* out) {
  BandwidthInputs inputs = bandwidth_;
  for (uint32_t i = 0; i < kCrtcs; ++i) {
    CrtcTiming& t = inputs.crtc[i];
    const CrtcState& s = state_[i];
    t = CrtcTiming{};
    t.enabled = s.active;
    if (!s.active) continue;
    t.pixel_clock_khz = s.mode.clock_khz;
    t.hdisplay = s.mode.hdisplay;
    t.htotal = s.mode.htotal;
    t.bytes_per_pixel = ar::scanout_bytes_per_pixel(s.scanout.format);
    // The scaler ratios: the source picture over what it is scaled to (the timing less the underscan borders).
    t.scaler = s.scaling.scaler != ar::ScalerMode::Disable;
    if (t.scaler) {
      const uint32_t dst_w = s.mode.hdisplay - 2 * s.scaling.hborder, dst_h = s.mode.vdisplay - 2 * s.scaling.vborder;   // > 0 (12.9 check)
      t.hsc = ar::scale_ratio(s.scanout.mode_width, dst_w);
      t.vsc = ar::scale_ratio(s.scanout.mode_height, dst_h);
    }
  }
  return update_display_bandwidth(access_, inputs, out);
}

// ---- hooks

bool AmdR300AvivoModeSet::Hooks::hpd_sense(uint8_t hpd) {
  // 12.3: the AVIVO parts have two hot-plug pins.
  if (hpd > 1) [[unlikely]] return false;
  const uint32_t reg = hpd == 0 ? irq_reg::kDcHpd1IntStatus : irq_reg::kDcHpd2IntStatus;
  return (owner_.access_.read(reg) & irq_reg::kHpdSense) != 0;
}

void AmdR300AvivoModeSet::Hooks::program_fmt(const ar::AtomEncoderState& state) {
  // 12.4: the bit-depth control of the digital encoder; the DACs have none.
  AvivoEncoder encoder;
  if (!digital_device(state.active_device) || !avivo_encoder_of(state.encoder_object_id, &encoder)) return;
  // set_output_dither refuses only chips without the AVIVO display, which check_locked already refused.
  (void)set_output_dither(owner_.access_, encoder, output_.sink_bpc, output_.dither);
}

bool AmdR300AvivoModeSet::Hooks::hdmi() const {
  AvivoEncoder encoder;
  return owner_.audio_ != nullptr && owner_.audio_->present() && output_.encoder.encoder_mode == d::kAtomEncoderModeHdmi &&
         avivo_encoder_of(output_.encoder.encoder_object_id, &encoder);
}

void AmdR300AvivoModeSet::Hooks::audio_mode_set() {
  if (!hdmi()) return;
  HdmiOutput out;
  (void)avivo_encoder_of(output_.encoder.encoder_object_id, &out.encoder);   // true (hdmi())
  out.crtc = crtc_;
  out.mode.clock_khz = mode_.clock_khz;
  out.mode.hdisplay = mode_.hdisplay, out.mode.vdisplay = mode_.vdisplay;
  out.mode.htotal = mode_.htotal, out.mode.vtotal = mode_.vtotal;
  out.mode.interlaced = mode_.interlace;
  out.audio = output_.encoder.audio && output_.mode_input.sink_has_audio;
  audio = owner_.audio_->mode_set(out);
  programmed = audio == AudioStatus::Ok;
  owner_.audio_crtc_ = programmed ? static_cast<int32_t>(crtc_) : -1;
}

void AmdR300AvivoModeSet::Hooks::audio_dpms(bool on) {
  if (!hdmi()) return;
  if (on) {
    audio_mode_set();
    return;
  }
  hdmi_disable();
}

void AmdR300AvivoModeSet::Hooks::hdmi_disable() {
  // The block is one for the device: only the output it is routed to turns it off.
  if (!hdmi() || owner_.audio_crtc_ != static_cast<int32_t>(crtc_)) return;
  audio = owner_.audio_->disable();
  owner_.audio_crtc_ = -1;
}

}  // namespace hardware::amd_r300
