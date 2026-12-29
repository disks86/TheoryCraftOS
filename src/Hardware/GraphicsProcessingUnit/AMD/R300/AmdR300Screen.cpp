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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Screen.hpp"
#include "Hardware/DeviceProperties.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdMonitor.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/Monitor/Edid.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_r300 {

namespace ar = hardware::amd_radeon;
namespace aa = hardware::amd_atom;

namespace {

constexpr uint8_t kNone = DetectConnector::kNone;
constexpr uint32_t kBytesPerPixel = 4;
constexpr uint32_t kSixtyHzLow = 59000, kSixtyHzHigh = 61000;   // "60 Hz" for an EDID table timing (millihertz)

// VESA DMT 1.13 timings at 60 Hz (pixel clock kHz; h display, sync start, sync end, total; v the same; sync polarity).
struct Dmt {
  uint32_t clock_khz;
  uint16_t h[4], v[4];
  bool hneg, vneg;
};
constexpr Dmt kDmt[] = {
    {25175, {640, 656, 752, 800}, {480, 490, 492, 525}, true, true},
    {40000, {800, 840, 968, 1056}, {600, 601, 605, 628}, false, false},
    {65000, {1024, 1048, 1184, 1344}, {768, 771, 777, 806}, true, true},
    {108000, {1280, 1328, 1440, 1688}, {1024, 1025, 1028, 1066}, false, false},
};
// Without an EDID: the DMT modes up to 1024x768.
constexpr uint32_t kNoEdidModes = 3;

LegacyDisplayMode from_dmt(const Dmt& m) {
  LegacyDisplayMode t;
  t.clock_khz = m.clock_khz;
  t.hdisplay = m.h[0], t.hsync_start = m.h[1], t.hsync_end = m.h[2], t.htotal = m.h[3];
  t.vdisplay = m.v[0], t.vsync_start = m.v[1], t.vsync_end = m.v[2], t.vtotal = m.v[3];
  t.hsync_negative = m.hneg, t.vsync_negative = m.vneg;
  return t;
}

AvivoDisplayMode avivo_mode(const LegacyDisplayMode& m) {
  AvivoDisplayMode a;
  a.clock_khz = m.clock_khz;
  a.hdisplay = m.hdisplay, a.hsync_start = m.hsync_start, a.hsync_end = m.hsync_end, a.htotal = m.htotal;
  a.vdisplay = m.vdisplay, a.vsync_start = m.vsync_start, a.vsync_end = m.vsync_end, a.vtotal = m.vtotal;
  a.hsync_negative = m.hsync_negative, a.vsync_negative = m.vsync_negative;
  a.interlace = m.interlace, a.double_scan = m.double_scan, a.composite_sync = m.composite_sync;
  return a;
}

LegacyDisplayMode from_atom(const aa::AtomMode& m) {
  LegacyDisplayMode t;
  t.clock_khz = m.clock_khz;
  t.hdisplay = m.hdisplay, t.hsync_start = m.hsync_start, t.hsync_end = m.hsync_end, t.htotal = m.htotal;
  t.vdisplay = m.vdisplay, t.vsync_start = m.vsync_start, t.vsync_end = m.vsync_end, t.vtotal = m.vtotal;
  t.hsync_negative = m.nhsync, t.vsync_negative = m.nvsync;
  t.composite_sync = m.csync, t.interlace = m.interlace, t.double_scan = m.doublescan;
  return t;
}

uint32_t aligned_pitch(uint32_t width) {
  return (width + AmdR300Screen::kPitchAlignPixels - 1) & ~(AmdR300Screen::kPitchAlignPixels - 1);
}

bool has_size(ArrayView<const ScreenMode> modes, uint32_t count, uint32_t width, uint32_t height) {
  for (uint32_t i = 0; i < count; ++i) {
    if (modes[i].timing.hdisplay == width && modes[i].timing.vdisplay == height) return true;
  }
  return false;
}

DetectStatus status_of_load(ar::LoadDetect load) {
  switch (load) {
    case ar::LoadDetect::Present: return DetectStatus::Connected;
    case ar::LoadDetect::Absent: return DetectStatus::Disconnected;
    case ar::LoadDetect::Skipped: return DetectStatus::Unknown;
  }
  return DetectStatus::Unknown;
}

// The rank of a connected connector for the screen (lower is lit first): the panel, a digital sink, an analogue monitor, a TV.
uint32_t rank(const ScreenConnector& c, bool digital) {
  if (c.detect.kind == DetectKind::Lvds) return 0;
  if (detect_kind_is_tv(c.detect.kind)) return 3;
  return digital ? 1 : 2;
}

}  // namespace

uint32_t mode_refresh_millihz(const LegacyDisplayMode& m) {
  const uint64_t pixels = uint64_t{m.htotal} * m.vtotal;
  if (pixels == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{m.clock_khz} * 1000000u + pixels / 2) / pixels);
}

bool dmt_mode(uint32_t width, uint32_t height, LegacyDisplayMode* out) {
  for (const Dmt& m : kDmt) {
    if (m.h[0] == width && m.v[0] == height) {
      *out = from_dmt(m);
      return true;
    }
  }
  return false;
}

uint32_t edid_screen_modes(ConstByteView edid, ArrayView<ScreenMode> out) {
  uint32_t n = 0;
  for (uint32_t slot = 0; slot < 4 && n < out.size(); ++slot) {
    CrtcMode m;
    if (!edid_detailed_timing(edid, slot, &m)) continue;
    // Interlaced timings are left out: a desktop frame buffer is shown progressive (the modes the screen offers are its choice).
    if (m.interlaced || has_size(ArrayView<const ScreenMode>(out.data(), out.size()), n, m.h_display, m.v_display)) continue;
    ScreenMode& s = out[n++];
    s = ScreenMode();
    s.timing.clock_khz = m.pixel_clock_khz;
    s.timing.hdisplay = m.h_display, s.timing.hsync_start = m.h_sync_start, s.timing.hsync_end = m.h_sync_end, s.timing.htotal = m.h_total;
    s.timing.vdisplay = m.v_display, s.timing.vsync_start = m.v_sync_start, s.timing.vsync_end = m.v_sync_end, s.timing.vtotal = m.v_total;
    s.timing.hsync_negative = m.h_sync_negative, s.timing.vsync_negative = m.v_sync_negative;
    s.timing.composite_sync = m.composite_sync, s.timing.double_scan = m.double_scan;
    s.refresh_millihz = mode_refresh_millihz(s.timing);
    s.preferred = slot == 0;
  }
  EdidInfo info;
  if (parse_edid(edid, &info)) {
    for (uint32_t i = 0; i < info.timing_count && i < EdidInfo::kMaxTimings && n < out.size(); ++i) {
      const EdidTiming& t = info.timings[i];
      if (t.pixel_clock_khz != 0 || t.interlaced || t.refresh_millihz < kSixtyHzLow || t.refresh_millihz > kSixtyHzHigh) continue;
      LegacyDisplayMode m;
      if (!dmt_mode(t.width, t.height, &m) || has_size(ArrayView<const ScreenMode>(out.data(), out.size()), n, t.width, t.height)) continue;
      ScreenMode& s = out[n++];
      s = ScreenMode();
      s.timing = m;
      s.refresh_millihz = mode_refresh_millihz(m);
    }
  }
  return n;
}

const char* screen_status_name(ScreenStatus status) {
  switch (status) {
    case ScreenStatus::Ok: return "ok";
    case ScreenStatus::NoServices: return "missing services";
    case ScreenStatus::NoConnectors: return "no connectors";
    case ScreenStatus::NoMonitor: return "no monitor connected";
    case ScreenStatus::NoModes: return "no usable mode";
    case ScreenStatus::NoMemory: return "no frame-buffer memory";
    case ScreenStatus::ModeSetFailed: return "mode set failed";
    case ScreenStatus::NotStarted: return "not started";
  }
  return "?";
}

LegacyOutputConfig screen_legacy_config(const AmdR300Chip& chip, const ar::AmdRadeonCombios* combios, ar::AmdRadeonCombiosScripts* scripts,
                                        bool has_panel, const ar::CombiosPanel& panel) {
  LegacyOutputConfig c;
  const ar::AmdRadeonChip& radeon = chip.radeon();
  if (combios != nullptr) {
    c.ps2_pdac_adj = combios->primary_dac_adjust();
    c.pdac_from_bios = true;
    ar::TvStandard standard = ar::TvStandard::Ntsc;
    uint32_t reference = 0;
    if (combios->tv_standard(&standard, &reference) == ar::CombiosStatus::Ok) c.tv_standard = standard;
    c.tv_dac = combios->tv_dac_adjust();
    c.tmds = combios->tmds_pll_table();
    c.ext_tmds = combios->external_tmds();
    c.scripts = scripts;
  } else {
    c.tv_dac = ar::AmdRadeonCombios::default_tv_dac_adjust(radeon);
    c.tmds = ar::AmdRadeonCombios::default_tmds_pll_table(radeon);
  }
  c.has_panel = has_panel;
  if (has_panel) c.panel = panel;
  // RadeonKmsCore 12.9: panels scale to their native size; DVI flat panels start with the scaler off (the driver's default property).
  c.rmx = has_panel ? ar::RmxMode::Full : ar::RmxMode::None;
  return c;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

DetectStatus AmdR300Screen::OwnLoadDetect::load_detect(const ScreenConnector& c) {
  AmdR300Screen& s = owner_;
  if (s.legacy_.has_value()) {
    if (!c.legacy_analog_valid) [[unlikely]] return DetectStatus::Unknown;
    ar::AmdRadeonLegacyEncoders& encoders = s.legacy_.value().encoders();
    const bool crtc2_free = !s.legacy_.value().active(1);
    switch (c.legacy_analog) {
      case LegacyOutput::PrimaryDac: return status_of_load(encoders.dac_detect());
      case LegacyOutput::TvDacCrt: return status_of_load(encoders.tv_dac_detect_crt(crtc2_free));
      case LegacyOutput::TvDacTv: return status_of_load(encoders.tv_dac_detect_tv(crtc2_free));
      default: return DetectStatus::Unknown;
    }
  }
  if (!s.atom_encoder_.has_value() || c.analog_encoder == 0) [[unlikely]] return DetectStatus::Unknown;
  ar::AtomEncoderState state;
  state.encoder_object_id = c.analog_encoder;
  state.connector_object_id = c.connector_object_id;
  state.connector = c.atom_connector;
  state.devices = c.analog_devices;
  state.active_device = c.analog_devices & (0u - c.analog_devices);
  switch (s.atom_encoder_.value().dac_detect(state, c.analog_devices)) {
    case ar::AtomDetect::Connected: return DetectStatus::Connected;
    case ar::AtomDetect::Disconnected: return DetectStatus::Disconnected;
    case ar::AtomDetect::Unknown: return DetectStatus::Unknown;
  }
  return DetectStatus::Unknown;
}

AmdR300Screen::AmdR300Screen(const AmdR300Chip& chip, const ScreenEnvironment& environment)
    : chip_(chip), env_(environment), own_load_(*this),
      scratch_(environment.access->radeon(), environment.atom),
      i2c_device_(environment.access->radeon(), nullptr, nullptr) {
  const char* prefix = "ATI ";
  const char* model = chip_.name();
  uint32_t n = 0;
  for (const char* p = prefix; *p && n + 1 < sizeof(name_); ++p) name_[n++] = *p;
  for (const char* p = model; p && *p && n + 1 < sizeof(name_); ++p) name_[n++] = *p;
  name_[n] = 0;
}

AmdR300Screen::~AmdR300Screen() { shutdown(); }

ScreenStatus AmdR300Screen::start() {
  if (env_.allocator == nullptr || env_.access == nullptr || env_.irq == nullptr || env_.memory == nullptr) [[unlikely]] {
    return status_ = ScreenStatus::NoServices;
  }
  if (chip_.avivo() && env_.runner == nullptr) [[unlikely]] return status_ = ScreenStatus::NoServices;   // every AVIVO step is a table
  if (env_.connectors.count == 0) [[unlikely]] return status_ = ScreenStatus::NoConnectors;
  if (lit()) return status_ = ScreenStatus::Ok;

  AmdR300Access& access = *env_.access;
  if (!legacy_.has_value() && !avivo_.has_value()) {
    if (chip_.avivo()) {
      avivo_.emplace(access, env_.runner, env_.clocks.pixel, env_.clocks.max_pixel_clock, env_.audio, env_.bandwidth);
      atom_encoder_.emplace(*env_.runner, access.radeon(), chip_.radeon(), scratch_, access.time());
      if (env_.atom_image != nullptr) {
        has_lcd_ = aa::read_legacy_lcd(*env_.atom_image, &lcd_) == aa::AtomError::None;
        aa::AtomTvInfo tv;
        if (aa::read_tv_info(*env_.atom_image, &tv) == aa::AtomError::None) tv_standard_ = tv.boot_default;
      }
    } else {
      LegacyBandwidthBase base;
      base.inputs = env_.bandwidth;
      legacy_.emplace(access, env_.clocks.pixel, env_.clocks.max_pixel_clock, env_.vram_start, env_.atom, base);
    }
  }
  if (env_.buses != nullptr) {
    buses_ = env_.buses;
  } else if (!own_buses_.has_value()) {
    own_buses_.emplace(i2c_device_, env_.connectors);
    buses_ = &own_buses_.value();
  }
  if (!hardware_.has_value()) {
    IAmdR300LoadDetect& load = env_.load != nullptr ? *env_.load : own_load_;
    hardware_.emplace(*env_.irq, access.radeon(), env_.atom, env_.connectors, *buses_, load, *env_.allocator, access.time());
  }
  if (!detection_) {
    detection_ = UniquePointer<AmdR300Detection>::make(*env_.allocator, *env_.allocator, chip_, env_.atom, env_.bios_edid,
                                                       hardware_.value());
    if (!detection_ || !detection_->valid()) [[unlikely]] {
      detection_ = UniquePointer<AmdR300Detection>();
      return status_ = ScreenStatus::NoMemory;
    }
    for (uint32_t i = 0; i < env_.connectors.count; ++i) {
      if (!detection_->add(env_.connectors.items[i].detect)) [[unlikely]] return status_ = ScreenStatus::NoConnectors;
    }
  }
  // 1: a forced probe of every connector (the start-up probe may load-detect).
  for (uint32_t i = 0; i < env_.connectors.count; ++i) (void)detection_->detect(i, true);
  return status_ = light_best();
}

ScreenStatus AmdR300Screen::light_best() {
  // 2: the connected connectors by rank; one that has no usable mode gives way to the next.
  bool tried[ScreenConnectors::kMax] = {};
  ScreenStatus last = ScreenStatus::NoMonitor;
  for (uint32_t round = 0; round < env_.connectors.count; ++round) {
    int32_t best = -1;
    uint32_t best_rank = ~0u;
    for (uint32_t i = 0; i < env_.connectors.count && i < ScreenConnectors::kMax; ++i) {
      if (tried[i] || detection_->status(i) != DetectStatus::Connected) continue;
      const uint32_t r = rank(env_.connectors.items[i], detection_->use_digital(i));
      if (r < best_rank) best = static_cast<int32_t>(i), best_rank = r;
    }
    if (best < 0) break;
    tried[best] = true;
    last = light(static_cast<uint32_t>(best));
    if (last == ScreenStatus::Ok) return last;
  }
  return last;
}

bool AmdR300Screen::legacy_digital(uint32_t connector) const {
  const ScreenConnector& c = env_.connectors.items[connector];
  if (c.detect.kind == DetectKind::Lvds) return true;
  if (detect_kind_is_tv(c.detect.kind) || !c.legacy_digital_valid) return false;
  if (!c.legacy_analog_valid) return true;
  return detection_->use_digital(connector);
}

bool AmdR300Screen::legacy_config(uint32_t connector, LegacyOutputConfig* config, LegacyOutput* output) const {
  const ScreenConnector& c = env_.connectors.items[connector];
  const bool digital = legacy_digital(connector);
  if (digital ? !c.legacy_digital_valid : !c.legacy_analog_valid) [[unlikely]] return false;
  *output = digital ? c.legacy_digital : c.legacy_analog;
  *config = env_.legacy;
  return true;
}

bool AmdR300Screen::avivo_config(uint32_t connector, const ScreenMode& mode, AvivoOutputConfig* o) const {
  const ScreenConnector& c = env_.connectors.items[connector];
  bool digital = c.detect.kind == DetectKind::Lvds || (!detect_kind_is_tv(c.detect.kind) && c.digital_encoder != 0 &&
                                                       (c.analog_encoder == 0 || detection_->use_digital(connector)));
  const uint8_t encoder = digital ? c.digital_encoder : c.analog_encoder;
  const uint32_t devices = digital ? c.digital_devices : c.analog_devices;
  if (encoder == 0 || devices == 0) [[unlikely]] return false;
  *o = AvivoOutputConfig();
  ar::AtomEncoderState& e = o->encoder;
  e.encoder_object_id = encoder;
  e.connector_object_id = c.connector_object_id;
  e.connector = c.atom_connector;
  e.devices = devices;
  e.active_device = devices & (0u - devices);
  e.hpd = c.detect.hpd == kNone ? ar::kAtomNoHpd : c.detect.hpd;
  e.coherent = true;
  e.tv_standard = static_cast<uint8_t>(tv_standard_);
  e.audio = true;   // audio is not switched off (Auto: HDMI when the sink is one)
  const uint32_t bpc = detection_->monitor_bpc(connector, mode.timing.clock_khz);
  e.bpc = bpc;
  if (c.detect.kind == DetectKind::Lvds && has_lcd_) e.lcd_misc = lcd_.misc;
  o->mode_input.connector = c.atom_connector;
  o->mode_input.encoder_object_id = encoder;
  o->mode_input.digital = digital;
  o->mode_input.audio = ar::AudioPolicy::Auto;
  const DetectSink sink = detection_->sink(connector);
  o->mode_input.hdmi_sink = digital && sink.hdmi;
  o->mode_input.sink_has_audio = digital && detection_->audio_sink(connector);
  o->sink_bpc = bpc;
  o->dither = false;   // the driver's dither option is off by default: 6- and 8-bit sinks get truncation
  if (c.detect.kind == DetectKind::Lvds) {
    o->rmx = ar::RmxType::Full;
    // 12.8 step 7 before DCE4: the LCD's spread spectrum is the PPLL_SS_Info entry of its SS id.
    if (has_lcd_ && env_.atom_image != nullptr && lcd_.ss_id != 0) {
      bool found = false;
      aa::AtomSpreadSpectrum ss;
      if (aa::find_ppll_ss(*env_.atom_image, lcd_.ss_id, &found, &ss) == aa::AtomError::None && found && ss.percentage != 0) {
        o->ss_enabled = true;
        o->ss.percentage = ss.percentage, o->ss.percentage_divider = ss.percentage_divider, o->ss.type = ss.type;
        o->ss.step = ss.step, o->ss.delay = ss.delay, o->ss.range = ss.range, o->ss.refdiv = ss.recommended_ref_div;
        o->ss.rate = ss.rate;
      }
    }
  }
  return true;
}

bool AmdR300Screen::program_legacy(uint32_t connector, const ScreenMode& mode, uint64_t address, uint32_t pitch, bool check_only) {
  LegacyOutputConfig config;
  LegacyOutput output;
  if (!legacy_config(connector, &config, &output)) [[unlikely]] return false;
  const ScreenConnector& c = env_.connectors.items[connector];
  if ((output == LegacyOutput::InternalTmds || output == LegacyOutput::ExternalTmds) && mode.timing.clock_khz > kMaxDigitalLegacyKhz) {
    return false;   // single-link TMDS only
  }
  if (output == LegacyOutput::InternalTmds || output == LegacyOutput::ExternalTmds) {
    config.native_width = c.detect.native_width, config.native_height = c.detect.native_height;
  }
  LegacyScanout scanout;
  scanout.address = address;
  scanout.pitch_pixels = pitch;
  scanout.format = ar::LegacyFormat::Xrgb8888;
  AmdR300LegacyModeSet& ms = legacy_.value();
  if (check_only) {
    ModeSetResult result;
    return ms.check(mode.crtc, output, mode.timing, scanout, config, &result) == ModeSetStatus::Ok;
  }
  return ms.set_mode(mode.crtc, output, mode.timing, scanout, config).status == ModeSetStatus::Ok;
}

bool AmdR300Screen::program_avivo(uint32_t connector, const ScreenMode& mode, uint64_t address, uint32_t pitch, bool check_only) {
  AvivoOutputConfig config;
  if (!avivo_config(connector, mode, &config)) [[unlikely]] return false;
  AvivoScanout scanout;
  scanout.address = address;
  scanout.format = ar::ScanoutFormat::Rgb8888;
  scanout.width = mode.timing.hdisplay, scanout.height = mode.timing.vdisplay, scanout.pitch_pixels = pitch;
  AmdR300AvivoModeSet& ms = avivo_.value();
  if (check_only) {
    AvivoModeSetResult result;
    return ms.check(mode.crtc, config, avivo_mode(mode.timing), scanout, &result) == AvivoModeSetStatus::Ok;
  }
  return ms.set_mode(mode.crtc, config, avivo_mode(mode.timing), scanout).status == AvivoModeSetStatus::Ok;
}

bool AmdR300Screen::accept(uint32_t connector, ScreenMode* mode) {
  // The mode set's own check, on a surface at the start of video memory (the check only looks at its address window and size).
  const uint32_t pitch = aligned_pitch(mode->timing.hdisplay);
  for (uint32_t crtc = 0; crtc < 2; ++crtc) {
    mode->crtc = crtc;
    const bool ok = legacy_.has_value() ? program_legacy(connector, *mode, env_.vram_start, pitch, true)
                                        : program_avivo(connector, *mode, env_.vram_start, pitch, true);
    if (ok) return true;
  }
  return false;
}

void AmdR300Screen::build_modes(uint32_t connector) {
  mode_count_ = 0;
  const ScreenConnector& c = env_.connectors.items[connector];
  ScreenMode candidates[kMaxModes];
  uint32_t n = 0;
  if (c.detect.kind == DetectKind::Lvds) {
    // The panel's native timing.
    if (legacy_.has_value() && env_.legacy.has_panel && env_.legacy.panel.has_mode) {
      const ar::PanelMode& p = env_.legacy.panel.mode;
      ScreenMode& m = candidates[n++];
      m.timing.clock_khz = p.clock * 10;   // LCD_INFO's clock is in 10 kHz
      m.timing.hdisplay = p.hdisplay, m.timing.hsync_start = p.hsync_start, m.timing.hsync_end = p.hsync_end, m.timing.htotal = p.htotal;
      m.timing.vdisplay = p.vdisplay, m.timing.vsync_start = p.vsync_start, m.timing.vsync_end = p.vsync_end, m.timing.vtotal = p.vtotal;
      m.preferred = true;
    } else if (avivo_.has_value() && has_lcd_) {
      ScreenMode& m = candidates[n++];
      m.timing = from_atom(lcd_.native);
      m.preferred = true;
    }
  } else if (detect_kind_is_tv(c.detect.kind)) {
    // 800x600: the legacy TV-out's mode; on AVIVO the BIOS's TV timing of the standard (else the DMT mode).
    ScreenMode& m = candidates[0];
    aa::AtomMode tv;
    if (avivo_.has_value() && env_.atom_image != nullptr && aa::tv_timing(*env_.atom_image, tv_standard_, &tv) == aa::AtomError::None) {
      m.timing = from_atom(tv);
      n = 1;
    } else if (dmt_mode(800, 600, &m.timing)) {
      n = 1;
    }
    m.preferred = true;
  } else {
    uint8_t edid[AmdR300Detection::kEdidBytes];
    const uint32_t bytes = detection_->sink(connector).present ? read_edid(connector, ByteView(edid, sizeof(edid))) : 0;
    if (bytes != 0) n = edid_screen_modes(ConstByteView(edid, bytes), ArrayView<ScreenMode>(candidates, kMaxModes));
    if (n == 0) {
      // RadeonKmsCore.Platform.md 5: a monitor without a readable EDID; the DMT modes up to 1024x768.
      for (uint32_t i = 0; i < kNoEdidModes && n < kMaxModes; ++i) {
        candidates[n] = ScreenMode();
        candidates[n++].timing = from_dmt(kDmt[i]);
      }
    }
  }
  for (uint32_t i = 0; i < n; ++i) {
    ScreenMode m = candidates[i];
    if (m.refresh_millihz == 0) m.refresh_millihz = mode_refresh_millihz(m.timing);
    if (accept(connector, &m)) modes_[mode_count_++] = m;
  }
}

bool AmdR300Screen::program(uint32_t connector, const ScreenMode& mode) {
  const uint32_t pitch = aligned_pitch(mode.timing.hdisplay);
  const uint64_t bytes = uint64_t{pitch} * kBytesPerPixel * mode.timing.vdisplay;
  IAmdR300ScanoutMemory::Block block;
  if (!env_.memory->allocate(bytes, &block)) [[unlikely]] {
    memory_failed_ = true;
    return false;
  }
  if (block.cpu.size() < bytes) [[unlikely]] {
    env_.memory->release(block);
    memory_failed_ = true;
    return false;
  }
  block.cpu.first(bytes).fill(0);   // a black picture before it is shown
  // The mode set's check on the real buffer first: a refused mode leaves the screen as it was.
  const bool checked = legacy_.has_value() ? program_legacy(connector, mode, block.gpu_address, pitch, true)
                                           : program_avivo(connector, mode, block.gpu_address, pitch, true);
  if (!checked || !buses_->select_clock_data(connector)) [[unlikely]] {
    env_.memory->release(block);
    return false;
  }
  // Another connector or CRTC was lit: turn it off first (the screen shows one output).
  if (lit() && (static_cast<uint32_t>(lit_connector_) != connector || lit_crtc_ != mode.crtc)) darken();
  const bool ok = legacy_.has_value() ? program_legacy(connector, mode, block.gpu_address, pitch, false)
                                      : program_avivo(connector, mode, block.gpu_address, pitch, false);
  if (!ok) [[unlikely]] {
    env_.memory->release(block);
    return false;
  }
  if (block_.cpu.size() != 0) env_.memory->release(block_);
  block_ = block;
  lit_connector_ = static_cast<int32_t>(connector);
  lit_crtc_ = mode.crtc;
  set_framebuffer(block_.cpu.first(bytes), mode.timing.hdisplay, mode.timing.vdisplay, pitch * kBytesPerPixel, true);
  return true;
}

ScreenStatus AmdR300Screen::light(uint32_t connector) {
  build_modes(connector);
  if (mode_count_ == 0) return ScreenStatus::NoModes;
  // The preferred mode, else the one with the most pixels, then the others in that order.
  uint32_t order[kMaxModes];
  bool used[kMaxModes] = {};
  for (uint32_t k = 0; k < mode_count_; ++k) {
    int32_t best = -1;
    for (uint32_t i = 0; i < mode_count_; ++i) {
      if (used[i]) continue;
      if (best < 0) {
        best = static_cast<int32_t>(i);
        continue;
      }
      const ScreenMode& a = modes_[i];
      const ScreenMode& b = modes_[best];
      const uint64_t pa = uint64_t{a.timing.hdisplay} * a.timing.vdisplay, pb = uint64_t{b.timing.hdisplay} * b.timing.vdisplay;
      if (a.preferred != b.preferred ? a.preferred : (pa != pb ? pa > pb : a.refresh_millihz > b.refresh_millihz)) best = static_cast<int32_t>(i);
    }
    used[best] = true;
    order[k] = static_cast<uint32_t>(best);
  }
  memory_failed_ = false;
  for (uint32_t k = 0; k < mode_count_; ++k) {
    if (program(connector, modes_[order[k]])) {
      current_mode_ = order[k];
      return ScreenStatus::Ok;
    }
  }
  return memory_failed_ ? ScreenStatus::NoMemory : ScreenStatus::ModeSetFailed;
}

void AmdR300Screen::darken() {
  if (!lit()) return;
  if (legacy_.has_value()) {
    legacy_.value().disable(lit_crtc_, env_.legacy);
  } else if (avivo_.has_value()) {
    (void)avivo_.value().disable(lit_crtc_);   // every step runs; a failed table leaves the output off as far as it went
  }
  lit_connector_ = -1;
}

void AmdR300Screen::shutdown() {
  darken();
  if (block_.cpu.size() != 0 && env_.memory != nullptr) env_.memory->release(block_);
  block_ = IAmdR300ScanoutMemory::Block();
  mode_count_ = 0;
  if (status_ == ScreenStatus::Ok) status_ = ScreenStatus::NotStarted;
}

bool AmdR300Screen::mode_info(uint32_t index, DisplayMode* out) const {
  if (index >= mode_count_ || out == nullptr) [[unlikely]] return false;
  out->width = modes_[index].timing.hdisplay;
  out->height = modes_[index].timing.vdisplay;
  return true;
}

bool AmdR300Screen::set_mode(uint32_t index) {
  if (index >= mode_count_ || !lit()) [[unlikely]] return false;
  if (!program(static_cast<uint32_t>(lit_connector_), modes_[index])) [[unlikely]] return false;
  current_mode_ = index;
  return true;
}

bool AmdR300Screen::connector_info(uint32_t connector, ConnectorInfo* out) const {
  if (connector >= env_.connectors.count || out == nullptr) [[unlikely]] return false;
  *out = ConnectorInfo();
  const ScreenConnector& c = env_.connectors.items[connector];
  out->connected = detection_ && detection_->status(connector) == DetectStatus::Connected;
  out->type = monitor_connector_type(c.detect.kind);
  // "<kind>-<n>", the n-th connector of the board counted from 1.
  const char* kind = detect_kind_name(c.detect.kind);
  uint32_t n = 0;
  for (const char* p = kind; *p && n + 4 < sizeof(out->name); ++p) out->name[n++] = *p;
  out->name[n++] = '-';
  const uint32_t number = connector + 1;
  if (number >= 10) out->name[n++] = static_cast<char>('0' + number / 10);
  out->name[n++] = static_cast<char>('0' + number % 10);
  out->name[n] = 0;
  if (c.detect.kind == DetectKind::Lvds) out->preferred_width = c.detect.native_width, out->preferred_height = c.detect.native_height;
  return true;
}

uint32_t AmdR300Screen::read_edid(uint32_t connector, ByteView out) {
  if (connector >= env_.connectors.count || !hardware_.has_value() || !detection_) [[unlikely]] return 0;
  if (detection_->status(connector) != DetectStatus::Connected || detection_->ddc_ignored(connector)) return 0;
  return hardware_.value().read_edid(connector, out);
}

bool AmdR300Screen::refresh_connectors() {
  if (!detection_) [[unlikely]] return false;
  // A re-probe the DVI rule scheduled is a forced one; a hot-plug or a plain refresh is not.
  const bool force = hardware_.value().take_reprobe();
  hotplug_pending_ = false;
  bool changed = false;
  for (uint32_t i = 0; i < env_.connectors.count; ++i) {
    const DetectStatus before = detection_->status(i);
    changed |= detection_->detect(i, force) != before;
  }
  if (!changed) return false;
  // The lit connector lost its monitor: move to another one that has one (or stay dark).
  if (lit() && detection_->status(static_cast<uint32_t>(lit_connector_)) != DetectStatus::Connected) {
    darken();
    status_ = light_best();
  } else if (!lit()) {
    status_ = light_best();
  }
  return true;
}

bool AmdR300Screen::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  if (!lit() || connector != static_cast<uint32_t>(lit_connector_)) return false;
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (modes_[i].timing.hdisplay == width && modes_[i].timing.vdisplay == height) return true;
  }
  return false;
}

uint32_t AmdR300Screen::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  if (!lit() || connector != static_cast<uint32_t>(lit_connector_) || out == nullptr) return 0;
  uint32_t n = 0;
  for (uint32_t i = 0; i < mode_count_ && n < capacity; ++i) {
    out[n].width = modes_[i].timing.hdisplay;
    out[n].height = modes_[i].timing.vdisplay;
    out[n].refresh_millihz = modes_[i].refresh_millihz;
    ++n;
  }
  return n;
}

bool AmdR300Screen::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  if (!lit() || connector != static_cast<uint32_t>(lit_connector_)) [[unlikely]] return false;
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (modes_[i].timing.hdisplay == width && modes_[i].timing.vdisplay == height) return set_mode(i);
  }
  return false;
}

void AmdR300Screen::describe(IPropertySink& sink) const {
  sink.add_text("Display", screen_status_name(status_));
  if (!lit()) return;
  ConnectorInfo info;
  if (connector_info(static_cast<uint32_t>(lit_connector_), &info)) sink.add_text("Output", info.name);
  sink.add_number("CRTC", lit_crtc_);
  if (current_mode_ < mode_count_) sink.add_number("Refresh", modes_[current_mode_].refresh_millihz / 1000, "Hz");
}

}  // namespace hardware::amd_r300
