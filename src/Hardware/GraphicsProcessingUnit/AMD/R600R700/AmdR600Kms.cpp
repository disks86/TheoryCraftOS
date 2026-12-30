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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Kms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Display.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_r600 {
namespace {

using amd_radeon::AtomCall;
using amd_radeon::AtomConnector;
namespace def = amd_radeon::atom::def;

bool atom_ok(AtomCall c) { return c == AtomCall::Ok || c == AtomCall::NotApplicable; }

// Connectors that carry dual-link TMDS (RadeonKmsCore 12.10): DVI-I, DVI-D and HDMI type B.
bool dual_link_connector(AtomConnector c) { return c == AtomConnector::DviI || c == AtomConnector::DviD || c == AtomConnector::HdmiB; }

AmdR600Mode mode_of(const amd_atom::AtomMode& m) {
  AmdR600Mode r;
  r.clock_khz = m.clock_khz;
  r.hdisplay = m.hdisplay, r.hsync_start = m.hsync_start, r.hsync_end = m.hsync_end, r.htotal = m.htotal;
  r.vdisplay = m.vdisplay, r.vsync_start = m.vsync_start, r.vsync_end = m.vsync_end, r.vtotal = m.vtotal;
  r.nhsync = m.nhsync, r.nvsync = m.nvsync, r.csync = m.csync;
  r.preferred = true;
  return r;
}

amd_radeon::RadeonSpreadSpectrum spread_of(const amd_atom::AtomSpreadSpectrum& s) {
  amd_radeon::RadeonSpreadSpectrum r;
  r.percentage = s.percentage;
  r.percentage_divider = s.percentage_divider;
  r.type = s.type;
  r.step = s.step, r.delay = s.delay, r.range = s.range;
  r.refdiv = s.recommended_ref_div;
  r.rate = s.rate_in_khz ? s.rate * 100 : s.rate;   // RadeonSpreadSpectrum keeps 10 Hz units
  return r;
}

}  // namespace

const char* kms_status_name(AmdR600KmsStatus status) {
  switch (status) {
    case AmdR600KmsStatus::Ok: return "ok";
    case AmdR600KmsStatus::BadOutput: return "no such output";
    case AmdR600KmsStatus::BadCrtc: return "no such CRTC";
    case AmdR600KmsStatus::BadMode: return "mode not possible";
    case AmdR600KmsStatus::Unsupported: return "output not driven";
    case AmdR600KmsStatus::NoEncoder: return "no encoder for the sink";
    case AmdR600KmsStatus::NoPll: return "no pixel PLL free";
    case AmdR600KmsStatus::AtomFailed: return "command table failed";
    case AmdR600KmsStatus::BadSurface: return "frame buffer not possible";
  }
  return "unknown";
}

bool read_kms_config(const amd_atom::AmdAtomImage& image, AmdR600KmsConfig* out) {
  AmdR600KmsConfig c;
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image, &info) != amd_atom::AtomError::None) [[unlikely]] return false;
  amd_atom::AtomLegacyClocks clocks;
  if (amd_atom::legacy_clocks(info, &clocks) != amd_atom::AtomError::None) [[unlikely]] return false;
  if (clocks.pixel.reference == 0) [[unlikely]] return false;   // no divider search is possible without the reference
  amd_radeon::PllLimits& p = c.pixel_pll;
  p.reference_freq = clocks.pixel.reference;
  p.pll_in_min = clocks.pixel.min_input, p.pll_in_max = clocks.pixel.max_input;
  p.pll_out_min = clocks.pixel.min_output, p.pll_out_max = clocks.pixel.max_output;
  p.lcd_pll_out_min = clocks.pixel.lcd_min_output, p.lcd_pll_out_max = clocks.pixel.lcd_max_output;
  amd_radeon::apply_divider_ranges(amd_radeon::PllKind::Avivo, &p);
  c.max_pixel_clock_khz = clocks.max_pixel_clock * 10;
  c.gpu_backlight = (info.capability & def::kAtomBiosInfoBlControlledByGpu) != 0;
  // The LVDS panel (AtomBios.md 12.12) and its spread spectrum (15.3: PPLL_SS_Info by the panel's ucSS_Id).
  amd_atom::AtomLegacyLcd lcd;
  if (amd_atom::read_legacy_lcd(image, &lcd) == amd_atom::AtomError::None) {
    const AmdR600Mode native = mode_of(lcd.native);
    if (native.sane()) {
      c.has_panel = true;
      c.panel_mode = native;
      c.lcd_misc = lcd.misc;
      bool found = false;
      amd_atom::AtomSpreadSpectrum ss;
      if (lcd.ss_id != 0 && amd_atom::find_ppll_ss(image, lcd.ss_id, &found, &ss) == amd_atom::AtomError::None && found) {
        c.panel_ss = ss.percentage != 0;
        c.panel_spread = spread_of(ss);
      }
    }
  }
  *out = c;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

bool AmdR600Kms::Hooks::hpd_sense(uint8_t hpd) { return amd_r600::hpd_sense(mmio_, hpd); }

void AmdR600Kms::Hooks::program_fmt(const amd_radeon::AtomEncoderState& state) {
  // 12.2: truncation to the sink's depth (the reference driver's default is no dithering); panels are the ATOM tables'. DCE2 has no
  // FMT block and a depth of 10 bits or more needs no reduction: both answers leave the block as it is.
  const uint32_t bpc = state.bpc == 0 ? 8 : state.bpc;
  (void)program_output_depth(mmio_, state.crtc, bpc, false, panel_ ? AmdR600OutputKind::Panel : AmdR600OutputKind::External);
}

AmdR600Kms::AmdR600Kms(AmdR600Mmio& mmio, amd_radeon::IAmdRadeonAtomRunner& runner, allocators::IAllocator& allocator,
                       const AmdR600Outputs& outputs, const AmdR600KmsConfig& config)
    : mmio_(mmio), runner_(runner), allocator_(allocator), outputs_(outputs), config_(config), scratch_(mmio.radeon(), true),
      atom_crtc_(runner, mmio.radeon(), mmio.chip().radeon()),
      encoder_(runner, mmio.radeon(), mmio.chip().radeon(), scratch_, mmio.time()), i2c_(mmio.radeon(), &scratch_, nullptr),
      scanout0_(mmio.radeon(), scanout_shared_, 0), scanout1_(mmio.radeon(), scanout_shared_, 1) {}

void AmdR600Kms::initialize() {
  kernel::ScopedMutex guard(lock_);
  scratch_.initialize();
  // RadeonKmsCore 12.10 "Encoder init": the transmitter INIT of every DIG encoder (the others have no INIT action).
  for (uint32_t i = 0; i < outputs_.count; ++i) {
    const AmdR600Output& o = outputs_.outputs[i];
    if (o.digital_encoder == 0 || !amd_radeon::atom_is_dig_encoder(o.digital_encoder)) continue;
    amd_radeon::AtomEncoderState s;
    s.encoder_object_id = o.digital_encoder;
    s.connector_object_id = o.connector_object_id;
    s.connector = o.connector;
    s.devices = o.digital_device;
    s.active_device = o.digital_device;
    s.link_b = o.link_b;
    s.hpd = o.hpd;
    const AtomCall call = encoder_.init(s);
    if (!atom_ok(call)) [[unlikely]] last_atom_ = call;
  }
}

bool AmdR600Kms::detect(uint32_t index) {
  if (index >= outputs_.count) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  const AmdR600Output& o = outputs_.outputs[index];
  Sink& sink = sinks_[index];
  sink = Sink();
  if (o.connector == AtomConnector::Lvds) {
    sink.connected = config_.has_panel;
    sink.digital = true;
  } else {
    if (o.has_ddc) {
      amd_radeon::AmdRadeonBitBangI2c bus(i2c_, o.ddc);
      ByteBuffer edid(allocator_);
      if (i2c_edid::read(bus, &edid) && edid.size() >= i2c_edid::kBlockBytes) {
        const uint64_t keep = edid.size() < kEdidBytes ? edid.size() : kEdidBytes;
        (void)ByteView(sink.edid, kEdidBytes).copy_from(edid.view().first(keep));
        sink.edid_bytes = static_cast<uint32_t>(keep);
        AmdR600EdidSink facts;
        if (edid_sink(ConstByteView(sink.edid, keep), &facts)) {
          sink.connected = true;
          sink.digital = facts.digital;
          sink.hdmi = facts.hdmi;
        } else {
          sink.edid_bytes = 0;   // a zero or broken EDID (the floating-bus symptom) is no sink
        }
      }
    }
    if (!sink.connected && o.analog_encoder != 0) {
      amd_radeon::AtomEncoderState s;
      s.encoder_object_id = o.analog_encoder;
      s.connector = o.connector;
      s.devices = o.analog_device;
      s.active_device = o.analog_device;
      if (encoder_.dac_detect(s, o.analog_device) == amd_radeon::AtomDetect::Connected) sink.connected = true;
    }
    if (!sink.connected && o.digital_encoder != 0 && o.hpd != amd_radeon::kAtomNoHpd && amd_r600::hpd_sense(mmio_, o.hpd)) {
      sink.connected = true;
      sink.digital = true;
    }
    // An analog-only connector drives its sink through the DAC whatever the EDID's input bit says.
    if (o.digital_encoder == 0) sink.digital = false;
    if (o.analog_encoder == 0) sink.digital = sink.connected;
  }
  scratch_.set_connected(o.devices, sink.connected);
  return sink.connected;
}

bool AmdR600Kms::connected(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < outputs_.count && sinks_[index].connected;
}

bool AmdR600Kms::digital_sink(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < outputs_.count && sinks_[index].digital;
}

uint32_t AmdR600Kms::copy_edid(uint32_t index, ByteView out) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= outputs_.count) [[unlikely]] return 0;
  const Sink& s = sinks_[index];
  const uint64_t n = out.size() < s.edid_bytes ? out.size() : s.edid_bytes;
  (void)out.copy_from(ConstByteView(s.edid, n));
  return s.edid_bytes;
}

AmdR600ModeCheck AmdR600Kms::check_mode(uint32_t index, const AmdR600Mode& mode) const {
  kernel::ScopedMutex guard(lock_);
  return check_locked(index, mode);
}

AmdR600ModeCheck AmdR600Kms::check_locked(uint32_t index, const AmdR600Mode& mode) const {
  if (index >= outputs_.count || !mode.sane()) [[unlikely]] return AmdR600ModeCheck::Invalid;
  const AmdR600Output& o = outputs_.outputs[index];
  const uint32_t limit = mmio_.chip().radeon().max_framebuffer_dimension();
  if (mode.hdisplay > limit || mode.vdisplay > limit) return AmdR600ModeCheck::TooLarge;
  if (mode.clock_khz > config_.max_pixel_clock_khz) return AmdR600ModeCheck::ClockHigh;
  if (o.connector == AtomConnector::Lvds) {
    AmdR600Mode a = mode, b = config_.panel_mode;
    a.preferred = b.preferred = false;
    return config_.has_panel && a == b ? AmdR600ModeCheck::Ok : AmdR600ModeCheck::NotPanelMode;
  }
  const bool digital = sinks_[index].digital && o.digital_encoder != 0;
  if (digital && mode.clock_khz > kSingleLinkKhz && !dual_link_connector(o.connector)) return AmdR600ModeCheck::ClockHigh;
  if (digital && mode.clock_khz > 2 * kSingleLinkKhz) return AmdR600ModeCheck::ClockHigh;
  return AmdR600ModeCheck::Ok;
}

uint32_t AmdR600Kms::modes(uint32_t index, ArrayView<AmdR600Mode> out) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= outputs_.count) [[unlikely]] return 0;
  const AmdR600Output& o = outputs_.outputs[index];
  const Sink& s = sinks_[index];
  AmdR600Mode found[32];
  uint32_t n = 0;
  if (o.connector == AtomConnector::Lvds) {
    if (config_.has_panel) found[n++] = config_.panel_mode;
  } else if (s.edid_bytes != 0) {
    n = edid_modes(ConstByteView(s.edid, s.edid_bytes), ArrayView<AmdR600Mode>(found, 32));
  }
  if (n == 0 && o.connector != AtomConnector::Lvds && s.connected) {
    for (const AmdR600Mode& m : fallback_modes()) found[n++] = m;
  }
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n && kept < out.size(); ++i)
    if (check_locked(index, found[i]) == AmdR600ModeCheck::Ok) out[kept++] = found[i];
  return kept;
}

uint32_t AmdR600Kms::others(uint32_t crtc, amd_radeon::PllUser* out) const {
  uint32_t n = 0;
  for (uint32_t c = 0; c < kCrtcCount; ++c) {
    if (c == crtc) continue;
    amd_radeon::PllUser& u = out[n++];
    u.crtc = c;
    u.enabled = crtcs_[c].enabled;
    u.dp = false;
    u.clock_khz = crtcs_[c].mode.clock_khz;
    u.pll = crtcs_[c].pll;
  }
  return n;
}

bool AmdR600Kms::build_encoder(uint32_t index, uint32_t crtc, const AmdR600Mode& mode, amd_radeon::RadeonPll pll,
                               amd_radeon::AtomEncoderState* out) const {
  const AmdR600Output& o = outputs_.outputs[index];
  const Sink& sink = sinks_[index];
  const bool digital = o.digital_encoder != 0 && (o.analog_encoder == 0 || sink.digital);
  const uint8_t encoder = digital ? o.digital_encoder : o.analog_encoder;
  if (encoder == 0) [[unlikely]] return false;
  amd_radeon::AtomEncoderState s;
  s.encoder_object_id = encoder;
  s.connector_object_id = o.connector_object_id;
  s.connector = o.connector;
  s.devices = digital ? o.digital_device : o.analog_device;
  s.active_device = s.devices;
  amd_radeon::AtomEncoderModeInput in;
  in.connector = o.connector;
  in.encoder_object_id = encoder;
  in.digital = digital;
  in.audio = amd_radeon::AudioPolicy::Off;
  in.hdmi_sink = sink.hdmi;
  s.encoder_mode = amd_radeon::atom_encoder_mode(mmio_.chip().radeon(), in);
  s.link_b = digital && o.link_b;
  s.coherent = true;
  s.dual_link = digital && amd_radeon::atom_dual_link(o.connector, false, sink.hdmi, mode.clock_khz);
  s.pixel_clock_khz = mode.clock_khz;
  s.bpc = 8;
  s.hpd = o.hpd;
  s.crtc = crtc;
  s.pll_id = amd_radeon::atom_pll_id(pll);
  s.lcd_misc = o.connector == AtomConnector::Lvds ? config_.lcd_misc : 0;
  s.audio = false;
  *out = s;
  return true;
}

AmdR600KmsStatus AmdR600Kms::atom_fail(AtomCall call) {
  last_atom_ = call;
  return AmdR600KmsStatus::AtomFailed;
}

void AmdR600Kms::load_identity_lut(uint32_t crtc) {
  uint16_t ramp[amd_radeon::AmdRadeonScanout::kLutEntries];
  for (uint32_t i = 0; i < amd_radeon::AmdRadeonScanout::kLutEntries; ++i) ramp[i] = static_cast<uint16_t>(i << 8 | i);
  const ArrayView<const uint16_t> view(ramp, amd_radeon::AmdRadeonScanout::kLutEntries);
  amd_radeon::AmdRadeonScanout& scanout = crtc == 0 ? scanout0_ : scanout1_;
  (void)scanout.load_lut(view, view, view);   // only a bad CRTC or view fails, and neither can happen here
}

AmdR600KmsStatus AmdR600Kms::set_mode(uint32_t index, uint32_t crtc, const AmdR600Mode& mode, const AmdR600Framebuffer& fb) {
  if (index >= outputs_.count) [[unlikely]] return AmdR600KmsStatus::BadOutput;
  if (crtc >= kCrtcCount || crtc >= atom_crtc_.crtc_count()) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  const AmdR600Output& o = outputs_.outputs[index];
  if (o.displayport() || o.router || o.external_encoder) [[unlikely]] return AmdR600KmsStatus::Unsupported;
  if (check_locked(index, mode) != AmdR600ModeCheck::Ok) [[unlikely]] return AmdR600KmsStatus::BadMode;
  if (fb.width < mode.hdisplay || fb.height < mode.vdisplay || fb.pitch_pixels < fb.width ||
      fb.pitch_pixels % kScanoutPitchAlign != 0) [[unlikely]] {
    return AmdR600KmsStatus::BadSurface;
  }
  // The output leaves the CRTC it drives now, and whatever this CRTC drove is switched off.
  for (uint32_t c = 0; c < kCrtcCount; ++c) {
    if (crtcs_[c].enabled && (c == crtc || crtcs_[c].output == index)) {
      if (const AmdR600KmsStatus s = disable_locked(c); s != AmdR600KmsStatus::Ok) [[unlikely]] return s;
    }
  }
  amd_radeon::PllUser other[kCrtcCount];
  const uint32_t other_count = others(crtc, other);
  const ArrayView<const amd_radeon::PllUser> other_view(other, other_count);
  // 12.7.
  amd_radeon::PllRequest pick;
  pick.crtc = crtc;
  pick.clock_khz = mode.clock_khz;
  amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
  if (!amd_radeon::choose_pll(mmio_.chip().radeon(), pick, other_view, &pll) || pll == amd_radeon::RadeonPll::None) [[unlikely]] {
    return AmdR600KmsStatus::NoPll;
  }
  amd_radeon::AtomEncoderState state;
  if (!build_encoder(index, crtc, mode, pll, &state)) [[unlikely]] return AmdR600KmsStatus::NoEncoder;
  Hooks hooks(mmio_, o.panel());
  const amd_radeon::AtomCrtcTiming timing = mode.timing();

  AtomCall call = encoder_.prepare(state, digs_, hooks);
  if (atom_ok(call)) call = atom_crtc_.prepare(crtc, false);
  amd_radeon::AtomPllOutcome pll_out;
  if (atom_ok(call)) {
    amd_radeon::AtomPllRequest r;
    r.crtc = crtc;
    r.pll = pll;
    r.mode_clock_khz = mode.clock_khz;
    r.encoder_mode = state.encoder_mode;
    r.encoder_object_id = state.encoder_object_id;
    r.lcd = (state.active_device & def::kAtomDeviceLcdSupport) != 0;
    r.dfp = (state.active_device & def::kAtomDeviceDfpSupport) != 0;
    r.coherent = state.coherent;
    r.dual_link = state.dual_link;
    r.bpc = state.bpc;
    r.ss_enabled = r.lcd && config_.panel_ss;
    r.ss = config_.panel_spread;
    call = amd_radeon::atom_set_pll(runner_, mmio_.radeon(), mmio_.chip().radeon(), r, config_.pixel_pll, other_view, &pll_out);
  }
  if (atom_ok(call)) call = atom_crtc_.set_mode_timing(crtc, timing, 0, 0, false);
  if (!atom_ok(call)) [[unlikely]] {
    (void)atom_crtc_.dpms(crtc, false, false);
    scratch_.output_lock(false);
    digs_.release(state.dig);
    return atom_fail(call);
  }
  amd_radeon::ScanoutSurface surface;
  surface.address = fb.address;
  surface.format = amd_radeon::ScanoutFormat::Rgb8888;
  surface.width = fb.width, surface.height = fb.height, surface.pitch_pixels = fb.pitch_pixels;
  surface.mode_width = mode.hdisplay, surface.mode_height = mode.vdisplay;
  amd_radeon::AmdRadeonScanout& scanout = crtc == 0 ? scanout0_ : scanout1_;
  if (scanout.set_surface(surface, amd_radeon::AmdRadeonInfoFacts()) != amd_radeon::ScanoutStatus::Ok) [[unlikely]] {
    (void)atom_crtc_.dpms(crtc, false, false);
    (void)amd_radeon::atom_pll_off(runner_, mmio_.chip().radeon(), crtc, pll, other_view);
    scratch_.output_lock(false);
    digs_.release(state.dig);
    return AmdR600KmsStatus::BadSurface;
  }
  amd_radeon::AtomOverscan overscan;
  (void)amd_radeon::atom_overscan(amd_radeon::RmxType::Off, mode.hdisplay, mode.vdisplay, mode.hdisplay, mode.vdisplay, 0, 0, &overscan);
  call = atom_crtc_.set_scaling(crtc, overscan, amd_radeon::ScalerMode::Disable, 0);
  if (atom_ok(call)) call = encoder_.mode_set(state, false, hooks);
  if (atom_ok(call)) call = atom_crtc_.commit(crtc);
  if (atom_ok(call)) call = encoder_.commit(state, hooks, scratch_.backlight_level(), config_.gpu_backlight);
  Crtc& c = crtcs_[crtc];
  c.enabled = true;   // from here on the CRTC is the output's (a failure below is undone through disable_locked)
  c.output = index;
  c.pll = pll;
  c.mode = mode;
  c.fb = fb;
  c.encoder = state;
  if (!atom_ok(call)) [[unlikely]] {
    (void)disable_locked(crtc);
    scratch_.output_lock(false);
    return atom_fail(call);
  }
  load_identity_lut(crtc);
  last_atom_ = AtomCall::Ok;
  return AmdR600KmsStatus::Ok;
}

AmdR600KmsStatus AmdR600Kms::disable(uint32_t crtc) {
  if (crtc >= kCrtcCount) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  return disable_locked(crtc);
}

AmdR600KmsStatus AmdR600Kms::disable_locked(uint32_t crtc) {
  Crtc& c = crtcs_[crtc];
  if (!c.enabled) return AmdR600KmsStatus::Ok;
  Hooks hooks(mmio_, outputs_.outputs[c.output].panel());
  AtomCall first = encoder_.disable(c.encoder, digs_, hooks, false);
  const AtomCall off = atom_crtc_.dpms(crtc, false, true);
  if (atom_ok(first)) first = off;
  c.enabled = false;   // the PLL rule looks at the other CRTCs only
  amd_radeon::PllUser other[kCrtcCount];
  const uint32_t n = others(crtc, other);
  const AtomCall pll = amd_radeon::atom_pll_off(runner_, mmio_.chip().radeon(), crtc, c.pll, ArrayView<const amd_radeon::PllUser>(other, n));
  if (atom_ok(first)) first = pll;
  c.output = kMaxOutputs;
  c.pll = amd_radeon::RadeonPll::None;
  if (!atom_ok(first)) [[unlikely]] return atom_fail(first);
  return AmdR600KmsStatus::Ok;
}

AmdR600KmsStatus AmdR600Kms::flip(uint32_t crtc, uint64_t address) {
  if (crtc >= kCrtcCount) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  Crtc& c = crtcs_[crtc];
  if (!c.enabled) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  amd_radeon::AmdRadeonScanout& scanout = crtc == 0 ? scanout0_ : scanout1_;
  if (!scanout.flip(address, c.fb.pitch_pixels * 4, 4, false)) [[unlikely]] return AmdR600KmsStatus::BadSurface;
  c.fb.address = address;
  return AmdR600KmsStatus::Ok;
}

bool AmdR600Kms::crtc_enabled(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount && crtcs_[crtc].enabled;
}

uint32_t AmdR600Kms::crtc_output(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount ? crtcs_[crtc].output : kMaxOutputs;
}

bool AmdR600Kms::crtc_from_object(uint32_t object_id, uint32_t* index) {
  // Both CRTCs exist as objects from the start (whether they run or not); object ids are kCrtcObjectBase + the CRTC index.
  const uint32_t crtc = object_id - kCrtcObjectBase;
  if (object_id < kCrtcObjectBase || crtc >= kCrtcCount) return false;
  *index = crtc;
  return true;
}

}  // namespace hardware::amd_r600
