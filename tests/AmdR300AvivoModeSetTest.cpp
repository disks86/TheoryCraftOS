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

// AVIVO mode setting of the R500 group, RS600 and RS690/RS740 (AMD/R300/AmdR300AvivoModeSet) against docs/Hardware/AMD/R300.md 12,
// 12.4, 12.5 and 13 and RadeonKmsCore.md 12.5 to 12.10, on a register model with a recording AtomBIOS runner: an HDMI sink on the
// RS690 TMDSA (table order of the display helper, the SetPixelClock clock, the DTD timing, the surface base and pitch, the LUT, the
// 12.4 bit-depth control, the HDMI block programmed with audio, the watermark registers), a CRT and a TV with the multi-tap scaler on
// an RV515 (SetCRTC_Timing for TV, no HDMI block), automatic underscan on an HDTV timing, every refusal running no table and writing
// nothing, a table failing in the middle (the output and CRTC off again, the scratch lock released), DPMS with the LUT reload,
// disable (PLL off with a zero clock, the HDMI block off only for its own output), a pan, and two threads driving both CRTCs.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeAmdR300Atom.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300AvivoModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAudio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;
namespace cmd = hardware::amd_radeon::atom::cmd;
namespace d = hardware::amd_radeon::atom::def;
namespace a = hardware::amd_r300::audio_reg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id) {
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, BusFacts{}, &chip)) CHECK(false);
  return chip;
}
constexpr uint16_t kRs690 = 0x791E, kRs600 = 0x7941, kRv515 = 0x7140, kR300 = 0x4144;

// AVIVO registers (R300.md 12.1, 12.5; RadeonKmsCore.md 12.6).
constexpr uint32_t kD1GrphPrimary = 0x6110, kD1GrphPitch = 0x6120, kD2GrphPrimary = 0x6910;
constexpr uint32_t kDcLut30Color = 0x6494, kD1PriorityA = 0x6548, kD2PriorityA = 0x6D48, kLbSplit = 0x6520;
constexpr uint64_t kFb = 0x10000000ull;

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

class NoEvents final : public ar::IAmdRadeonIrqEvents {
 public:
  void hotplug(uint32_t) override {}
  void dp_short_pulse(uint32_t) override {}
  void audio_format(uint32_t) override {}
  void thermal() override {}
};

ar::PllLimits limits(const AmdR300Chip& chip) {
  ar::PllLimits l;
  ar::apply_fallback_limits(chip.radeon(), 12, &l);
  return l;
}

BandwidthInputs bandwidth() {
  BandwidthInputs b;
  b.priority = DisplayPriority::Normal;
  b.sclk_10khz = 40000, b.mclk_10khz = 40000;
  return b;
}

// Every display table the sequences use, with revisions these chips' BIOSes carry.
void add_tables(FakeAmdR300Atom& atom) {
  for (uint32_t t : {cmd::kEnableCRTC, cmd::kBlankCRTC, cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kSetCRTCUsingDTDTiming,
                     cmd::kSetCRTCTiming, cmd::kSetCRTCOverScan, cmd::kEnableScaler, cmd::kSelectCRTCSource, cmd::kEnableYUV,
                     cmd::kDAC1EncoderControl, cmd::kDAC2EncoderControl, cmd::kTVEncoderControl, cmd::kTMDSAEncoderControl,
                     cmd::kLVTMAEncoderControl, cmd::kLVDSEncoderControl, cmd::kTMDSAOutputControl, cmd::kLVTMAOutputControl,
                     cmd::kDAC1OutputControl, cmd::kDAC2OutputControl, cmd::kTV1OutputControl, cmd::kCV1OutputControl,
                     cmd::kLCD1OutputControl, cmd::kEnableSpreadSpectrumOnPPLL})
    atom.add_table(t, 1, 1);
  atom.add_table(cmd::kSetPixelClock, 1, 2);   // v1.2: a zero clock turns the PLL off
  atom.add_table(cmd::kDVOEncoderControl, 1, 2);
}

struct Rig {
  explicit Rig(uint16_t id, bool with_runner = true)
      : chip(make(id)), model("mmio", 0x10000), spaces(model, fake_mc(chip), 0xFFFFFFFFu), access(model, chip, time), irq(access),
        common(irq, events), audio(access, irq),
        modeset(access, with_runner ? &atom : nullptr, limits(chip), 0, &audio, bandwidth()) {
    model.poke(a::kAudioRateBpsChannel, (1u << 4) | 1u);   // 2 channels, 16 bits, 48 kHz
    model.poke(a::kAudioStatusBits, 0x8204);
    irq.capture_controls();
    audio.connect(&common);
    if (audio.present()) CHECK(audio.init() == AudioStatus::Ok);
    add_tables(atom);
  }
  std::vector<uint32_t> order() const {
    std::vector<uint32_t> out;
    for (const auto& c : atom.calls()) out.push_back(c.index);
    return out;
  }
  // Whether `wanted` appears in the call order as a subsequence.
  bool in_order(std::initializer_list<uint32_t> wanted) const {
    const std::vector<uint32_t> calls = order();
    auto it = calls.begin();
    for (uint32_t w : wanted) {
      while (it != calls.end() && *it != w) ++it;
      if (it == calls.end()) return false;
      ++it;
    }
    return true;
  }
  std::vector<FakeAmdR300Atom::Call> calls_of(uint32_t index) const {
    std::vector<FakeAmdR300Atom::Call> out;
    for (const auto& c : atom.calls()) if (c.index == index) out.push_back(c);
    return out;
  }
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Irq irq;
  NoEvents events;
  ar::AmdRadeonIrq common;
  AmdR300Audio audio;
  FakeAmdR300Atom atom;
  AmdR300AvivoModeSet modeset;
};

uint32_t u16(const FakeAmdR300Atom::Call& c, uint32_t at) { return at + 1 < c.args.size() ? c.args[at] | c.args[at + 1] << 8 : 0xFFFFFFFFu; }

AvivoDisplayMode mode_720p() {
  AvivoDisplayMode m;
  m.clock_khz = 74250;
  m.hdisplay = 1280, m.hsync_start = 1390, m.hsync_end = 1430, m.htotal = 1650;
  m.vdisplay = 720, m.vsync_start = 725, m.vsync_end = 730, m.vtotal = 750;
  return m;
}
AvivoDisplayMode mode_1024() {
  AvivoDisplayMode m;
  m.clock_khz = 65000;
  m.hdisplay = 1024, m.hsync_start = 1048, m.hsync_end = 1184, m.htotal = 1344;
  m.vdisplay = 768, m.vsync_start = 771, m.vsync_end = 777, m.vtotal = 806;
  m.hsync_negative = true, m.vsync_negative = true;
  return m;
}
AvivoDisplayMode mode_tv() {
  AvivoDisplayMode m;
  m.clock_khz = 40000;
  m.hdisplay = 800, m.hsync_start = 840, m.hsync_end = 968, m.htotal = 1056;
  m.vdisplay = 600, m.vsync_start = 601, m.vsync_end = 605, m.vtotal = 628;
  return m;
}

AvivoScanout surface(uint32_t w, uint32_t h, uint64_t address = kFb) {
  AvivoScanout s;
  s.address = address;
  s.format = ar::ScanoutFormat::Rgb8888;
  s.width = w, s.height = h, s.pitch_pixels = w;
  return s;
}

AvivoOutputConfig hdmi_tmds(bool sink_audio = true) {
  AvivoOutputConfig o;
  o.encoder.encoder_object_id = d::kEncoderObjectIdInternalKldscpTmds1;
  o.encoder.connector = ar::AtomConnector::HdmiA;
  o.encoder.devices = ar::device::kDfp1;
  o.encoder.active_device = ar::device::kDfp1;
  o.encoder.hpd = 0;
  o.encoder.audio = true;
  o.mode_input.connector = ar::AtomConnector::HdmiA;
  o.mode_input.encoder_object_id = d::kEncoderObjectIdInternalKldscpTmds1;
  o.mode_input.hdmi_sink = true;
  o.mode_input.sink_has_audio = sink_audio;
  return o;
}
AvivoOutputConfig crt_dac1() {
  AvivoOutputConfig o;
  o.encoder.encoder_object_id = d::kEncoderObjectIdInternalKldscpDac1;
  o.encoder.connector = ar::AtomConnector::Vga;
  o.encoder.devices = ar::device::kCrt1;
  o.encoder.active_device = ar::device::kCrt1;
  o.mode_input.connector = ar::AtomConnector::Vga;
  o.mode_input.encoder_object_id = d::kEncoderObjectIdInternalKldscpDac1;
  return o;
}
AvivoOutputConfig tv_dac2() {
  AvivoOutputConfig o;
  o.encoder.encoder_object_id = d::kEncoderObjectIdInternalKldscpDac2;
  o.encoder.connector = ar::AtomConnector::SVideo;
  o.encoder.devices = ar::device::kCrt2 | ar::device::kTv1;
  o.encoder.active_device = ar::device::kTv1;
  o.encoder.tv_standard = 1;   // NTSC
  o.mode_input.connector = ar::AtomConnector::SVideo;
  o.mode_input.encoder_object_id = d::kEncoderObjectIdInternalKldscpDac2;
  return o;
}

void test_hdmi_rs690() {
  Rig rig(kRs690);
  const AvivoModeSetResult r = rig.modeset.set_mode(0, hdmi_tmds(), mode_720p(), surface(1280, 720));
  CHECK(r.status == AvivoModeSetStatus::Ok);
  CHECK(r.encoder_mode == d::kAtomEncoderModeHdmi);
  // The display helper's order: encoder prepare (SelectCRTC_Source), CRTC prepare (lock, blank, off), PLL, timing, scaler, the
  // encoder's table, CRTC commit (on, unblank, unlock), encoder commit (output control on).
  CHECK(rig.in_order({cmd::kSelectCRTCSource, cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kBlankCRTC, cmd::kEnableCRTC, cmd::kSetPixelClock,
                      cmd::kSetCRTCUsingDTDTiming, cmd::kSetCRTCOverScan, cmd::kEnableScaler, cmd::kTMDSAEncoderControl, cmd::kEnableCRTC,
                      cmd::kBlankCRTC, cmd::kUpdateCRTCDoubleBufferRegisters}));
  CHECK(rig.calls_of(cmd::kSetCRTCTiming).empty());
  // SetPixelClock v1.2: the clock in 10 kHz, the reference and feedback dividers of the search; the dividers give close to 74.25 MHz.
  const auto pll = rig.calls_of(cmd::kSetPixelClock);
  CHECK(!pll.empty() && u16(pll[0], 0) == 7425 && u16(pll[0], 2) == r.pll.dividers.ref_div && u16(pll[0], 4) == r.pll.dividers.fb_div);
  CHECK(r.pll.dividers.dot_clock >= 7415 && r.pll.dividers.dot_clock <= 7435);
  // DTD timing: active 1280, blanking 370, sync offset 110, width 40.
  const auto dtd = rig.calls_of(cmd::kSetCRTCUsingDTDTiming);
  CHECK(!dtd.empty() && u16(dtd[0], 0) == 1280 && u16(dtd[0], 2) == 370 && u16(dtd[0], 4) == 720 && u16(dtd[0], 6) == 30);
  // The surface, the LUT (256 colours), the bit-depth control of TMDSA, the watermarks.
  CHECK(rig.model.peek(kD1GrphPrimary) == kFb && rig.model.peek(kD1GrphPitch) == 1280);
  CHECK(rig.model.writes_to(kDcLut30Color).size() == 256);
  CHECK(rig.model.peek(bit_depth_control_register(AvivoEncoder::Tmdsa)) == bit_depth_control_value(8, false));
  CHECK(!rig.model.writes_to(kD1PriorityA).empty() && !rig.model.writes_to(kLbSplit).empty());
  CHECK(r.bandwidth.avivo[0].enabled && !r.bandwidth.avivo[1].enabled);
  // HDMI with audio (R300.md 13).
  CHECK(r.audio_programmed && r.audio == AudioStatus::Ok);
  CHECK(rig.audio.active() && rig.audio.carrying_audio());
  CHECK(rig.modeset.active(0) && rig.modeset.on(0) && !rig.modeset.active(1));
  AvivoOutputConfig back;
  CHECK(rig.modeset.output_of(0, &back) && back.encoder.encoder_mode == d::kAtomEncoderModeHdmi && back.encoder.crtc == 0);
  CHECK(!rig.modeset.output_of(1, &back));

  // A sink without audio: the block carries video infoframes only.
  Rig quiet(kRs690);
  const AvivoModeSetResult q = quiet.modeset.set_mode(1, hdmi_tmds(false), mode_720p(), surface(1280, 720));
  CHECK(q.status == AvivoModeSetStatus::Ok && q.audio_programmed && quiet.audio.active() && !quiet.audio.carrying_audio());
  CHECK(quiet.model.peek(kD2GrphPrimary) == kFb);
}

void test_crt_and_tv_rv515() {
  Rig rig(kRv515);
  CHECK(!rig.audio.present());
  const AvivoModeSetResult crt = rig.modeset.set_mode(0, crt_dac1(), mode_1024(), surface(1024, 768));
  CHECK(crt.status == AvivoModeSetStatus::Ok && crt.encoder_mode == d::kAtomEncoderModeCrt && !crt.audio_programmed);
  CHECK(rig.in_order({cmd::kSelectCRTCSource, cmd::kSetPixelClock, cmd::kSetCRTCUsingDTDTiming, cmd::kDAC1EncoderControl, cmd::kEnableCRTC}));
  // 12.4: DACs have no bit-depth control.
  for (AvivoEncoder e : {AvivoEncoder::Tmdsa, AvivoEncoder::Lvtma, AvivoEncoder::Dvoa})
    CHECK(rig.model.writes_to(bit_depth_control_register(e)).empty());

  rig.atom.clear();
  const AvivoModeSetResult tv = rig.modeset.set_mode(1, tv_dac2(), mode_tv(), surface(800, 600, kFb + 0x400000));
  CHECK(tv.status == AvivoModeSetStatus::Ok && tv.encoder_mode == d::kAtomEncoderModeTv);
  // 12.6 step 3: SetCRTC_Timing for TV; 12.9: the multi-tap scaler with the TV standard.
  CHECK(!rig.calls_of(cmd::kSetCRTCTiming).empty() && rig.calls_of(cmd::kSetCRTCUsingDTDTiming).empty());
  CHECK(tv.scaling.scaler == ar::ScalerMode::MultiTap);
  CHECK(rig.in_order({cmd::kEnableYUV, cmd::kDAC2EncoderControl, cmd::kTVEncoderControl}));
  CHECK(tv.bandwidth.avivo[0].enabled && tv.bandwidth.avivo[1].enabled);
  CHECK(!rig.model.writes_to(kD2PriorityA).empty());
}

void test_underscan() {
  Rig rig(kRs690);
  AvivoOutputConfig o = hdmi_tmds();
  o.underscan = ar::UnderscanType::Auto;
  const AvivoModeSetResult r = rig.modeset.set_mode(0, o, mode_720p(), surface(1280, 720));
  CHECK(r.status == AvivoModeSetStatus::Ok);
  // 12.9: (1280 >> 5) + 16 and (720 >> 5) + 16, on each side, with the expansion scaler.
  CHECK(r.scaling.underscan_active && r.scaling.hborder == 56 && r.scaling.vborder == 38);
  CHECK(r.scaling.scaler == ar::ScalerMode::Expansion);
  CHECK(r.overscan.left == 56 && r.overscan.right == 56 && r.overscan.top == 38 && r.overscan.bottom == 38);
  const auto dtd = rig.calls_of(cmd::kSetCRTCUsingDTDTiming);
  CHECK(!dtd.empty() && u16(dtd[0], 0) == 1280 - 112 && u16(dtd[0], 4) == 720 - 76);
  // The watermarks see the scaler and its ratios (source over the bordered picture).
  CHECK(r.bandwidth.avivo[0].enabled);

  // A panel with a smaller source picture and full-screen scaling.
  Rig panel(kRs690);
  AvivoOutputConfig p = hdmi_tmds(false);
  p.source_width = 1024, p.source_height = 576;
  p.rmx = ar::RmxType::Full;
  const AvivoModeSetResult s = panel.modeset.set_mode(0, p, mode_720p(), surface(1024, 576));
  CHECK(s.status == AvivoModeSetStatus::Ok && s.scaling.scaler == ar::ScalerMode::Expansion);
}

void test_refusals() {
  struct Case {
    uint16_t chip;
    bool runner;
    uint32_t crtc;
    AvivoOutputConfig output;
    AvivoDisplayMode mode;
    AvivoScanout scanout;
    AvivoModeSetStatus want;
  };
  std::vector<Case> cases;
  cases.push_back({kR300, true, 0, crt_dac1(), mode_1024(), surface(1024, 768), AvivoModeSetStatus::NotAvivo});
  cases.push_back({kRs690, false, 0, crt_dac1(), mode_1024(), surface(1024, 768), AvivoModeSetStatus::NoBios});
  cases.push_back({kRs690, true, 2, crt_dac1(), mode_1024(), surface(1024, 768), AvivoModeSetStatus::BadCrtc});
  {
    AvivoOutputConfig o = hdmi_tmds();
    o.encoder.encoder_object_id = o.mode_input.encoder_object_id = d::kEncoderObjectIdInternalUniphy;
    cases.push_back({kRs690, true, 0, o, mode_720p(), surface(1280, 720), AvivoModeSetStatus::BadOutput});
  }
  {
    AvivoOutputConfig o = hdmi_tmds();
    o.encoder.encoder_object_id = o.mode_input.encoder_object_id = d::kEncoderObjectIdInternalDdi;
    cases.push_back({kRs600, true, 0, o, mode_720p(), surface(1280, 720), AvivoModeSetStatus::BadOutput});   // DDIA: RS690/RS740 only
  }
  {
    AvivoOutputConfig o = tv_dac2();
    o.encoder.active_device = ar::device::kTv1 | ar::device::kCrt2;   // two devices at once
    cases.push_back({kRv515, true, 0, o, mode_tv(), surface(800, 600), AvivoModeSetStatus::BadOutput});
  }
  {
    AvivoOutputConfig o = crt_dac1();
    o.encoder.active_device = ar::device::kCrt2;   // not one the encoder drives
    cases.push_back({kRv515, true, 0, o, mode_1024(), surface(1024, 768), AvivoModeSetStatus::BadOutput});
  }
  {
    AvivoOutputConfig o = hdmi_tmds();
    o.mode_input.connector = ar::AtomConnector::DisplayPort;
    o.mode_input.dp_sink_type = d::kConnectorObjectIdDisplayport;   // a DisplayPort encoder mode
    cases.push_back({kRs690, true, 0, o, mode_720p(), surface(1280, 720), AvivoModeSetStatus::BadOutput});
  }
  {
    AvivoOutputConfig o = hdmi_tmds();
    o.encoder.bridge_object_id = d::kEncoderObjectIdTravis;
    cases.push_back({kRs690, true, 0, o, mode_720p(), surface(1280, 720), AvivoModeSetStatus::BadOutput});
  }
  {
    AvivoDisplayMode m = mode_1024();
    m.clock_khz = 0;
    cases.push_back({kRv515, true, 0, crt_dac1(), m, surface(1024, 768), AvivoModeSetStatus::BadMode});
    m = mode_1024();
    m.hsync_end = m.hsync_start - 1;
    cases.push_back({kRv515, true, 0, crt_dac1(), m, surface(1024, 768), AvivoModeSetStatus::BadMode});
    m = mode_1024();
    m.vtotal = 0x10000;
    cases.push_back({kRv515, true, 0, crt_dac1(), m, surface(1024, 768), AvivoModeSetStatus::BadMode});
  }
  {
    AvivoOutputConfig o = crt_dac1();
    o.source_width = 1280;   // larger than the timing
    cases.push_back({kRv515, true, 0, o, mode_1024(), surface(1280, 768), AvivoModeSetStatus::BadScaler});
    o = crt_dac1();
    o.source_width = 800, o.source_height = 600;   // smaller, without a scaler mode
    cases.push_back({kRv515, true, 0, o, mode_1024(), surface(800, 600), AvivoModeSetStatus::BadScaler});
    o = hdmi_tmds();
    o.underscan = ar::UnderscanType::On;
    o.user_hborder = 700;   // no picture left
    cases.push_back({kRs690, true, 0, o, mode_720p(), surface(1280, 720), AvivoModeSetStatus::BadScaler});
  }
  {
    AvivoScanout s = surface(1024, 768);
    s.x = 8;   // the viewport leaves the frame buffer
    cases.push_back({kRv515, true, 0, crt_dac1(), mode_1024(), s, AvivoModeSetStatus::BadSurface});
    s = surface(1024, 768);
    s.width = 800;
    cases.push_back({kRv515, true, 0, crt_dac1(), mode_1024(), s, AvivoModeSetStatus::BadSurface});
  }
  for (const Case& c : cases) {
    Rig rig(c.chip, c.runner);
    const size_t writes = rig.model.writes().size();
    AvivoModeSetResult checked;
    CHECK(rig.modeset.check(c.crtc, c.output, c.mode, c.scanout, &checked) == c.want);
    const AvivoModeSetResult r = rig.modeset.set_mode(c.crtc, c.output, c.mode, c.scanout);
    CHECK(r.status == c.want);
    CHECK(rig.atom.calls().empty());
    CHECK(rig.model.writes().size() == writes);
    CHECK(!rig.modeset.active(0) && !rig.modeset.active(1));
  }

  // No divider set: empty PLL output range.
  {
    const AmdR300Chip chip = make(kRv515);
    RegisterModel model("mmio", 0x10000);
    FakeAmdR300Spaces spaces(model, fake_mc(chip), 0xFFFFFFFFu);
    FakeDriverTime time;
    AmdR300Access access(model, chip, time);
    FakeAmdR300Atom atom;
    add_tables(atom);
    ar::PllLimits none = limits(chip);
    none.pll_out_min = 0, none.pll_out_max = 0;
    AmdR300AvivoModeSet modeset(access, &atom, none, 0, nullptr, bandwidth());
    CHECK(modeset.set_mode(0, crt_dac1(), mode_1024(), surface(1024, 768)).status == AvivoModeSetStatus::NoPll);
    CHECK(atom.calls().empty() && model.writes().empty());
    // The BIOS maximum clock.
    AmdR300AvivoModeSet capped(access, &atom, limits(chip), 4000, nullptr, bandwidth());
    CHECK(capped.set_mode(0, crt_dac1(), mode_1024(), surface(1024, 768)).status == AvivoModeSetStatus::BadMode);
    CHECK(atom.calls().empty());
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(AvivoModeSetStatus::Bandwidth); ++s)
    CHECK(avivo_mode_set_status_name(static_cast<AvivoModeSetStatus>(s))[0] != 'u');
}

void test_table_failure() {
  Rig rig(kRs690);
  const uint32_t s6 = ar::AmdRadeonBios::scratch_register(rig.chip.radeon(), 6);
  rig.atom.add_table(cmd::kSetCRTCUsingDTDTiming, 1, 1, ar::AtomCall::Failed);
  const AvivoModeSetResult r = rig.modeset.set_mode(0, hdmi_tmds(), mode_720p(), surface(1280, 720));
  CHECK(r.status == AvivoModeSetStatus::TableFailed && r.call == ar::AtomCall::Failed);
  CHECK(std::string(r.step) == "CRTC timing");
  // Nothing after the timing ran; the CRTC was turned off again and its PLL released.
  CHECK(rig.calls_of(cmd::kEnableScaler).empty() && rig.calls_of(cmd::kTMDSAEncoderControl).empty());
  const std::vector<uint32_t> calls = rig.order();
  CHECK(!calls.empty() && calls.back() == cmd::kSetPixelClock);   // the PLL off with a zero clock
  const auto pll = rig.calls_of(cmd::kSetPixelClock);
  CHECK(pll.size() == 2 && u16(pll[1], 0) == 0);
  CHECK((rig.model.peek(s6) & ar::atom_scratch::kS6CriticalState) == 0);   // the output lock released
  CHECK((rig.model.peek(s6) & ar::atom_scratch::kS6AccMode) != 0);
  CHECK(!rig.modeset.active(0) && !rig.audio.active());
  // The next mode set works once the table does.
  rig.atom.add_table(cmd::kSetCRTCUsingDTDTiming, 1, 1);
  CHECK(rig.modeset.set_mode(0, hdmi_tmds(), mode_720p(), surface(1280, 720)).status == AvivoModeSetStatus::Ok);
}

void test_dpms_disable() {
  Rig rig(kRs690);
  CHECK(!rig.modeset.dpms(0, false));   // not set
  CHECK(rig.modeset.set_mode(1, hdmi_tmds(), mode_720p(), surface(1280, 720)).status == AvivoModeSetStatus::Ok);
  CHECK(rig.modeset.set_mode(0, crt_dac1(), mode_1024(), surface(1024, 768, kFb + 0x800000)).status == AvivoModeSetStatus::Ok);
  CHECK(rig.audio.active());

  rig.atom.clear();
  const size_t lut_writes = rig.model.writes_to(kDcLut30Color).size();
  CHECK(rig.modeset.dpms(0, false) && !rig.modeset.on(0) && rig.modeset.active(0));
  CHECK(rig.in_order({cmd::kDAC1OutputControl, cmd::kBlankCRTC, cmd::kEnableCRTC}));
  CHECK(rig.audio.active());   // the CRT's DPMS leaves the HDMI block alone
  rig.atom.clear();
  CHECK(rig.modeset.dpms(0, true) && rig.modeset.on(0));
  CHECK(rig.in_order({cmd::kEnableCRTC, cmd::kBlankCRTC, cmd::kDAC1OutputControl}));
  CHECK(rig.model.writes_to(kDcLut30Color).size() == lut_writes + 256);   // the LUT reloaded

  // A new LUT on an active CRTC goes out at once; bad views are refused.
  uint16_t ramp[256], shortv[10] = {};
  for (uint32_t i = 0; i < 256; ++i) ramp[i] = static_cast<uint16_t>(0xffff - i * 256);
  CHECK(rig.modeset.load_lut(0, ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp)));
  CHECK(rig.model.peek(kDcLut30Color) == ((uint32_t{ramp[255]} >> 6) << 20 | (uint32_t{ramp[255]} >> 6) << 10 | (ramp[255] >> 6)));
  CHECK(!rig.modeset.load_lut(0, ArrayView<const uint16_t>(shortv), ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp)));
  CHECK(!rig.modeset.load_lut(2, ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp), ArrayView<const uint16_t>(ramp)));

  // Disable the CRT: the HDMI block on CRTC 1 stays, the PLL goes off, the watermarks cover CRTC 1 alone.
  rig.atom.clear();
  CHECK(rig.modeset.disable(0) && !rig.modeset.active(0) && rig.modeset.active(1));
  CHECK(rig.audio.active());
  const auto off = rig.calls_of(cmd::kSetPixelClock);
  CHECK(off.size() == 1 && u16(off[0], 0) == 0);
  CHECK(!rig.modeset.disable(0));
  // Disable the HDMI output: its block goes off too.
  CHECK(rig.modeset.disable(1) && !rig.audio.active());
}

void test_scanout_and_clocks() {
  Rig rig(kRv515);
  CHECK(rig.modeset.set_scanout(0, surface(1024, 768)) == AvivoModeSetStatus::BadCrtc);
  CHECK(rig.modeset.set_mode(0, crt_dac1(), mode_1024(), surface(2048, 768)).status == AvivoModeSetStatus::Ok);
  AvivoScanout pan = surface(2048, 768, kFb + 0x100000);
  pan.x = 1024;
  CHECK(rig.modeset.set_scanout(0, pan) == AvivoModeSetStatus::Ok && rig.model.peek(kD1GrphPrimary) == kFb + 0x100000);
  pan.x = 1028;   // past the end
  CHECK(rig.modeset.set_scanout(0, pan) == AvivoModeSetStatus::BadSurface);
  AvivoScanout other = surface(2048, 768);
  other.format = ar::ScanoutFormat::Rgb565;
  CHECK(rig.modeset.set_scanout(0, other) == AvivoModeSetStatus::BadSurface);
  BandwidthResult b;
  CHECK(rig.modeset.set_clocks(30000, 30000, &b) == BandwidthStatus::Ok && b.avivo[0].enabled);
  CHECK(rig.modeset.set_clocks(0, 30000, &b) == BandwidthStatus::BadInputs);
}

void test_encoder_names() {
  AvivoEncoder e;
  CHECK(AmdR300AvivoModeSet::avivo_encoder_of(d::kEncoderObjectIdInternalKldscpTmds1, &e) && e == AvivoEncoder::Tmdsa);
  CHECK(AmdR300AvivoModeSet::avivo_encoder_of(d::kEncoderObjectIdInternalKldscpLvtma, &e) && e == AvivoEncoder::Lvtma);
  CHECK(AmdR300AvivoModeSet::avivo_encoder_of(d::kEncoderObjectIdInternalKldscpDvo1, &e) && e == AvivoEncoder::Dvoa);
  CHECK(AmdR300AvivoModeSet::avivo_encoder_of(d::kEncoderObjectIdInternalDdi, &e) && e == AvivoEncoder::Ddia);
  CHECK(!AmdR300AvivoModeSet::avivo_encoder_of(d::kEncoderObjectIdInternalKldscpDac1, &e));
  const ar::AtomCrtcTiming t = avivo_crtc_timing(mode_1024());
  CHECK(t.hblank_end == 1344 && t.vblank_end == 806 && t.nhsync && t.nvsync);
  Rig rig(kRs690);
  ar::AtomEncoderState states[2];
  states[0].encoder_object_id = d::kEncoderObjectIdInternalKldscpDac1;
  states[1].encoder_object_id = d::kEncoderObjectIdInternalKldscpTmds1;
  CHECK(rig.modeset.init_encoders(ArrayView<const ar::AtomEncoderState>(states)));   // no DIG on these chips: no INIT runs
  CHECK(rig.atom.calls().empty());
}

void test_threads() {
  Rig rig(kRs690);
  std::thread t0([&] {
    for (int i = 0; i < 40; ++i) {
      CHECK(rig.modeset.set_mode(0, crt_dac1(), mode_1024(), surface(1024, 768, kFb + 0x800000)).status == AvivoModeSetStatus::Ok);
      CHECK(rig.modeset.dpms(0, i % 2 == 0));
      CHECK(rig.modeset.disable(0));
    }
  });
  std::thread t1([&] {
    for (int i = 0; i < 40; ++i) {
      CHECK(rig.modeset.set_mode(1, hdmi_tmds(), mode_720p(), surface(1280, 720)).status == AvivoModeSetStatus::Ok);
      BandwidthResult b;
      CHECK(rig.modeset.set_clocks(40000, 40000, &b) == BandwidthStatus::Ok);
    }
  });
  t0.join();
  t1.join();
  CHECK(!rig.modeset.active(0) && rig.modeset.active(1) && rig.audio.active());
}

}  // namespace

int main() {
  test_hdmi_rs690();
  test_crt_and_tv_rv515();
  test_underscan();
  test_refusals();
  test_table_failure();
  test_dpms_disable();
  test_scanout_and_clocks();
  test_encoder_names();
  test_threads();
  if (g_failed != 0) {
    printf("AmdR300AvivoModeSetTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300AvivoModeSetTest: passed\n");
  return 0;
}
