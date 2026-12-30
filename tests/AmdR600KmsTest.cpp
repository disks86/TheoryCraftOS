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

// Section 12 of docs/Hardware/AMD/R600R700.md through RadeonKmsCore section 12: the mode setter and the screen of an RV770 with a
// made-up BIOS (FakeAmdR600Bios.hpp) and a recording ATOM runner. Covers the BIOS display facts (FirmwareInfo pixel PLL limits,
// backlight bit), detection by DAC load detection when there is no EDID, the DMT fallback modes, the mode checks (clock, size,
// single-link TMDS, the panel's one mode), the mode-set order of RadeonKmsCore 12.6 (source select and encoder prepare before the
// CRTC is blanked, the pixel PLL before the timing, the timing before the encoder mode set and the CRTC commit, the output last),
// refusals (DisplayPort without an AUX transport, a bad surface, a failing table that leaves the CRTC off), disable, the KMS CRTC
// objects, the screen's mode list and drawing into the surface, and the lock under several threads. DisplayPort (12.12) through a
// made-up sink behind the AUX transport (FakeAmdR600Aux.hpp): detection by HPD, the DPCD caps and the EDID over I2C-over-AUX, the link
// configuration and the mode checks, link training in the mode set, a failed training, AUX timeouts, and retraining from a hot-plug
// event; a Nutmeg DP-to-VGA bridge with the ExternalEncoderControl runs; HDMI with audio (12.3) through the real AmdR600Audio, its
// block and its place in the mode-set order; the DDC router's expander writes (12.11); the hot-plug interrupt references.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600Aux.hpp"
#include "FakeAmdR600Bios.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "FakeAmdRadeonI2c.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Kms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Screen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amdr600test;
namespace cmd = hardware::amd_radeon::atom::cmd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch0 = 0x1724;

struct Rig {
  AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  RegisterModel bar{"bar2", 0x10000};
  FakeDriverTime time;
  AmdR600Mmio mmio{bar, chip, time};
  FakeAmdRadeonAtom atom;
  amd_r600_test::FakeAmdR600Alloc alloc;
  std::vector<uint8_t> bios;
  amd_atom::AmdAtomImage image;
  amd_atom::AtomDisplayPaths paths;
  AmdR600Outputs outputs;
  AmdR600KmsConfig config;
  bool crt_load = true;   // what DAC load detection finds on CRT1

  explicit Rig(const BoardOptions& o = BoardOptions()) : bios(r600_board_image(o)) {
    for (uint32_t t : {cmd::kSetPixelClock, cmd::kSetCRTCUsingDTDTiming})
      atom.table(t, 1, 3);
    for (uint32_t t : {cmd::kEnableCRTC, cmd::kBlankCRTC, cmd::kEnableCRTCMemReq, cmd::kEnableScaler, cmd::kSetCRTCOverScan,
                       cmd::kDAC1EncoderControl, cmd::kDAC2EncoderControl, cmd::kDAC1OutputControl, cmd::kDAC2OutputControl,
                       cmd::kTMDSAEncoderControl, cmd::kTMDSAOutputControl, cmd::kAdjustDisplayPll, cmd::kUpdateCRTCDoubleBufferRegisters,
                       cmd::kEnableSpreadSpectrumOnPPLL, cmd::kEnableYUV})
      atom.table(t, 1, 1);
    atom.table(cmd::kSelectCRTCSource, 1, 2);
    atom.table(cmd::kDACLoadDetection, 1, 2);
    atom.table(cmd::kDIG1EncoderControl, 1, 2);
    atom.table(cmd::kUNIPHYTransmitterControl, 1, 2);
    atom.answer = [this](uint32_t index, amd_radeon::AtomArgs&, std::vector<uint8_t>&) {
      if (index == cmd::kDACLoadDetection) bar.poke(kScratch0, crt_load ? amd_radeon::atom::def::kAtomS0Crt1Color : 0);
    };
    if (image.open(ConstByteView(bios.data(), bios.size())) != amd_atom::AtomError::None) ++g_failed;
    if (read_outputs(image, chip, AmdR600BoardIds{0x9440, 0, 0}, paths, &outputs) != AmdR600OutputsStatus::Ok) ++g_failed;
    if (!read_kms_config(image, &config)) ++g_failed;
  }
};

int first_run(const FakeAmdRadeonAtom& atom, uint32_t index, size_t from = 0) {
  for (size_t i = from; i < atom.runs.size(); ++i)
    if (atom.runs[i].index == index) return static_cast<int>(i);
  return -1;
}

void test_config() {
  Rig r;
  CHECK(r.config.pixel_pll.reference_freq == 2700);
  CHECK(r.config.pixel_pll.pll_out_min == 60000 && r.config.pixel_pll.pll_out_max == 120000);
  CHECK(r.config.pixel_pll.pll_in_min == 1000 && r.config.pixel_pll.pll_in_max == 1350);
  CHECK(r.config.max_pixel_clock_khz == 400000);
  CHECK(r.config.gpu_backlight);
  CHECK(!r.config.has_panel);
  // No FirmwareInfo: no mode setting.
  BoardOptions o;
  o.firmware_info = false;
  std::vector<uint8_t> b = r600_board_image(o);
  amd_atom::AmdAtomImage image;
  CHECK(image.open(ConstByteView(b.data(), b.size())) == amd_atom::AtomError::None);
  AmdR600KmsConfig c;
  CHECK(!read_kms_config(image, &c));
}

void test_detect_and_modes() {
  Rig r;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  kms.initialize();
  CHECK(kms.output_count() == 4);
  CHECK(kms.detect(0));            // the DVI-I's DAC sees a load
  CHECK(kms.connected(0) && !kms.digital_sink(0));
  CHECK(first_run(r.atom, cmd::kDACLoadDetection) >= 0);
  AmdR600Mode modes[8];
  const uint32_t n = kms.modes(0, ArrayView<AmdR600Mode>(modes, 8));
  CHECK(n == 3 && modes[2].hdisplay == 1024 && modes[2].preferred);
  uint8_t edid[16];
  CHECK(kms.copy_edid(0, ByteView(edid, sizeof edid)) == 0);
  // The VGA has no load: nothing there, no modes.
  r.crt_load = false;
  CHECK(!kms.detect(1));
  CHECK(kms.modes(1, ArrayView<AmdR600Mode>(modes, 8)) == 0);
  CHECK(!kms.detect(99) && !kms.connected(99));
  // Mode checks.
  AmdR600Mode m = fallback_modes()[2];
  CHECK(kms.check_mode(0, m) == AmdR600ModeCheck::Ok);
  m.clock_khz = 500000;
  CHECK(kms.check_mode(0, m) == AmdR600ModeCheck::ClockHigh);
  m = fallback_modes()[2];
  m.hdisplay = 9000, m.hsync_start = 9001, m.hsync_end = 9002, m.htotal = 9003;
  CHECK(kms.check_mode(0, m) == AmdR600ModeCheck::TooLarge);
  CHECK(kms.check_mode(0, AmdR600Mode()) == AmdR600ModeCheck::Invalid);
  CHECK(kms.check_mode(7, fallback_modes()[0]) == AmdR600ModeCheck::Invalid);
}

void test_set_mode_order() {
  Rig r;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  kms.initialize();
  CHECK(kms.detect(0));
  r.atom.runs.clear();
  const AmdR600Mode mode = fallback_modes()[2];
  AmdR600Framebuffer fb{0x100000, 1024, 768, 1024};
  CHECK(kms.set_mode(0, 0, mode, fb) == AmdR600KmsStatus::Ok);
  CHECK(kms.crtc_enabled(0) && kms.crtc_output(0) == 0 && !kms.crtc_enabled(1));
  const int select = first_run(r.atom, cmd::kSelectCRTCSource);
  const int blank = first_run(r.atom, cmd::kBlankCRTC);
  const int pll = first_run(r.atom, cmd::kSetPixelClock);
  const int timing = first_run(r.atom, cmd::kSetCRTCUsingDTDTiming);
  const int encoder = first_run(r.atom, cmd::kDAC1EncoderControl);
  const int enable = first_run(r.atom, cmd::kEnableCRTC, timing < 0 ? 0 : static_cast<size_t>(timing));
  const int output = first_run(r.atom, cmd::kDAC1OutputControl, enable < 0 ? 0 : static_cast<size_t>(enable));
  CHECK(select >= 0 && blank >= 0 && pll >= 0 && timing >= 0 && encoder >= 0 && enable >= 0 && output >= 0);
  CHECK(pll < timing && timing < encoder && encoder < enable && enable < output);
  if (select < 0 || blank < 0 || pll < 0 || timing < 0 || encoder < 0 || enable < 0 || output < 0) {
    printf("  last atom %d\n", static_cast<int>(kms.last_atom_error()));

    for (const FakeAmdRadeonAtom::Run& run : r.atom.runs) printf("  run %u %s\n", run.index, FakeAmdRadeonAtom::text(run.args).c_str());
    return;
  }
  // The DTD table carries the mode: 1024 active, 320 blank, 768 lines.
  const FakeAmdRadeonAtom::Run& dtd = r.atom.runs[static_cast<size_t>(timing)];
  CHECK(FakeAmdRadeonAtom::u16(dtd, 0) == 1024 && FakeAmdRadeonAtom::u16(dtd, 2) == 320 && FakeAmdRadeonAtom::u16(dtd, 4) == 768);
  // The pixel clock (10 kHz units) in the PLL run.
  CHECK(FakeAmdRadeonAtom::u16(r.atom.runs[static_cast<size_t>(pll)], 0) == 6500);
  // A page flip of the running CRTC.
  CHECK(kms.flip(0, 0x200000) == AmdR600KmsStatus::Ok);
  CHECK(kms.flip(1, 0x200000) == AmdR600KmsStatus::BadCrtc);
  // Disable: the CRTC off and its PLL too (no other CRTC uses it).
  r.atom.runs.clear();
  CHECK(kms.disable(0) == AmdR600KmsStatus::Ok);
  CHECK(!kms.crtc_enabled(0) && kms.crtc_output(0) == kMaxOutputs);
  CHECK(first_run(r.atom, cmd::kSetPixelClock) >= 0);
  CHECK(kms.disable(0) == AmdR600KmsStatus::Ok);   // already off
  CHECK(kms.disable(5) == AmdR600KmsStatus::BadCrtc);
}

void test_refusals() {
  Rig r;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  kms.initialize();
  CHECK(kms.detect(0));
  const AmdR600Mode mode = fallback_modes()[2];
  AmdR600Framebuffer fb{0x100000, 1024, 768, 1024};
  CHECK(kms.set_mode(3, 0, mode, fb) == AmdR600KmsStatus::Unsupported);   // DisplayPort
  CHECK(kms.set_mode(9, 0, mode, fb) == AmdR600KmsStatus::BadOutput);
  CHECK(kms.set_mode(0, 2, mode, fb) == AmdR600KmsStatus::BadCrtc);
  AmdR600Framebuffer small{0x100000, 800, 600, 832};
  CHECK(kms.set_mode(0, 0, mode, small) == AmdR600KmsStatus::BadSurface);
  AmdR600Framebuffer odd{0x100000, 1024, 768, 1030};
  CHECK(kms.set_mode(0, 0, mode, odd) == AmdR600KmsStatus::BadSurface);
  AmdR600Mode fast = mode;
  fast.clock_khz = 450000;
  CHECK(kms.set_mode(0, 0, fast, fb) == AmdR600KmsStatus::BadMode);
  // A table failing half-way leaves the CRTC off.
  for (int fail = 0; fail < 12; ++fail) {
    r.atom.runs.clear();
    r.atom.fail_run = fail;
    const AmdR600KmsStatus s = kms.set_mode(0, 0, mode, fb);
    if (s == AmdR600KmsStatus::Ok) {
      CHECK(kms.crtc_enabled(0));
      continue;
    }
    CHECK(s == AmdR600KmsStatus::AtomFailed);
    CHECK(!kms.crtc_enabled(0));
    CHECK(kms.last_atom_error() != amd_radeon::AtomCall::Ok);
  }
  r.atom.fail_run = -1;
  CHECK(strcmp(kms_status_name(AmdR600KmsStatus::NoPll), "no pixel PLL free") == 0);
}

void test_objects() {
  Rig r;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  uint32_t index = 9;
  CHECK(kms.crtc_from_object(1, &index) && index == 0);
  CHECK(kms.crtc_from_object(2, &index) && index == 1);
  CHECK(!kms.crtc_from_object(0, &index) && !kms.crtc_from_object(3, &index) && !kms.crtc_from_object(0xFFFFFFFFu, &index));
}

void test_screen() {
  Rig r;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  std::vector<uint8_t> vram(16u << 20, 0xEE);
  AmdR600ScreenMemory memory;
  memory.cpu = ByteView(vram.data(), vram.size());
  memory.mc_address = 0x40000000;
  memory.bus_address = 0xD0000000;
  memory.vram_bytes = 512u << 20;
  AmdR600Screen screen(kms, memory, "AMD Radeon HD 4870");
  CHECK(screen.initialize());
  CHECK(strcmp(screen.name(), "AMD Radeon HD 4870") == 0);
  CHECK(screen.primary_output() == 0);
  CHECK(screen.mode_count() == 3);
  DisplayMode dm;
  CHECK(screen.mode_info(0, &dm) && dm.width == 1024 && dm.height == 768);   // the preferred mode first
  CHECK(screen.mode_info(1, &dm) && dm.width == 800);
  CHECK(!screen.mode_info(3, &dm));
  CHECK(screen.width() == 1024 && screen.height() == 768);
  CHECK(vram[0] == 0 && vram[1024 * 4 * 768 - 1] == 0 && vram[1024 * 4 * 768] == 0xEE);   // cleared before scan-out
  screen.fill_rect(0, 0, 2, 1, 0x00112233);
  CHECK(vram[0] == 0x33 && vram[1] == 0x22 && vram[2] == 0x11);   // B, G, R, x
  uint64_t base = 0, bytes = 0;
  CHECK(screen.framebuffer_range(&base, &bytes) && base == 0xD0000000 && bytes == 1024u * 4 * 768);
  uint64_t total = 0, used = 0;
  CHECK(screen.video_memory(&total, &used) && total == (512u << 20));
  // Connectors.
  CHECK(screen.connector_count() == 4);
  ConnectorInfo info;
  CHECK(screen.connector_info(0, &info) && info.connected && info.type == ConnectorType::Dvi && strcmp(info.name, "DVI-1") == 0);
  CHECK(info.preferred_width == 1024 && info.preferred_height == 768);
  CHECK(screen.connector_info(2, &info) && !info.connected && strcmp(info.name, "HDMI-1") == 0);
  CHECK(!screen.connector_info(4, &info));
  MonitorMode mm[8];
  CHECK(screen.device_modes(0, mm, 8) == 3 && mm[0].width == 1024 && mm[0].preferred && mm[0].refresh_millihz > 59000);
  CHECK(screen.device_modes(0, mm, 1) == 1);
  CHECK(screen.mode_available(0, 800, 600) && !screen.mode_available(0, 1920, 1080) && !screen.mode_available(2, 800, 600));
  uint8_t edid[8];
  CHECK(screen.read_edid(0, ByteView(edid, 8)) == 0);
  // Mode switches.
  CHECK(screen.set_mode(1) && screen.current_mode() == 1 && screen.width() == 800);
  CHECK(screen.framebuffer_range(&base, &bytes) && bytes == 832u * 4 * 600);
  CHECK(!screen.set_mode(5));
  CHECK(screen.set_display_mode(0, 640, 480) && screen.width() == 640 && screen.current_mode() == 2);
  CHECK(!screen.set_display_mode(0, 1600, 1200));
  CHECK(!screen.set_display_mode(3, 640, 480));
  screen.shutdown();
  CHECK(!kms.crtc_enabled(0) && screen.width() == 0);
  // A surface area too small for any mode: nothing offered.
  AmdR600ScreenMemory tiny = memory;
  tiny.cpu = ByteView(vram.data(), 4096);
  AmdR600Screen small(kms, tiny, "small");
  CHECK(!small.initialize() && small.mode_count() == 0);
  // No monitor anywhere.
  r.crt_load = false;
  AmdR600Screen none(kms, memory, "none");
  CHECK(!none.initialize());
}

void test_threads() {
  Rig r;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  kms.initialize();
  CHECK(kms.detect(0));
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> bad{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t) {
    readers.emplace_back([&] {
      AmdR600Mode modes[8];
      while (!stop.load()) {
        if (!kms.connected(0)) bad.fetch_add(1);
        if (kms.modes(0, ArrayView<AmdR600Mode>(modes, 8)) != 3) bad.fetch_add(1);
        (void)kms.crtc_enabled(0);
      }
    });
  }
  AmdR600Framebuffer fb{0x100000, 1024, 768, 1024};
  for (int i = 0; i < 50; ++i) {
    if (kms.set_mode(0, static_cast<uint32_t>(i & 1), fallback_modes()[static_cast<size_t>(i % 3)], fb) != AmdR600KmsStatus::Ok) bad.fetch_add(1);
  }
  stop.store(true);
  for (std::thread& t : readers) t.join();
  CHECK(bad.load() == 0);
  // One output on one CRTC: the last set moved it to CRTC 1 and switched CRTC 0 off.
  CHECK(kms.crtc_enabled(1) && !kms.crtc_enabled(0) && kms.crtc_output(1) == 0);
}


void sense(Rig& r, uint32_t pin, bool on) {
  AmdR600HpdPin regs;
  if (!hpd_pin(r.chip, pin, &regs)) {
    ++g_failed;
    return;
  }
  r.bar.poke(regs.int_status, on ? kHpdSense : 0);
}

std::vector<uint8_t> edid_1080p(bool hdmi_audio = false) {
  EdidBuilder e;
  e.base_dtd(0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);
  if (hdmi_audio) {
    e.add_cta(true);
    e.cta[3] = 0x40;   // basic audio
    // An audio data block (tag 1, 3 bytes): LPCM, 2 channels, 32/44.1/48 kHz, 16/20/24 bits.
    const uint8_t adb[] = {0x23, 0x09, 0x07, 0x07};
    for (uint8_t v : adb) e.cta[e.cta_next++] = v;
    e.cta[2] = static_cast<uint8_t>(e.cta_next);
  }
  return e.build();
}

void test_displayport() {
  Rig r;
  FakeAmdR600DpSink sink;
  sink.edid = edid_1080p();
  AmdR600KmsServices services;
  services.aux = &sink;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config, services);
  kms.initialize();
  const uint32_t dp = 3;
  const AmdR600Output& o = r.outputs.outputs[dp];
  CHECK(o.displayport() && o.dp_link() && o.hpd != amd_radeon::kAtomNoHpd);
  // No HPD sense: nothing there, and the AUX channel is not touched.
  sense(r, o.hpd, false);
  CHECK(!kms.detect(dp) && sink.count() == 0);
  sense(r, o.hpd, true);
  CHECK(kms.detect(dp) && kms.connected(dp) && kms.digital_sink(dp));
  const Dpcd::Capabilities caps = kms.dp_capabilities(dp);
  CHECK(caps.valid && caps.revision == 0x11 && caps.max_lanes == 4 && caps.max_link_rate_code == 0x0A && caps.enhanced_framing);
  CHECK(!sink.requests.empty() && sink.requests.front().channel == kLine3 && sink.requests.front().hpd == 0);
  // The EDID came over I2C-over-AUX at 0x50.
  bool i2c = false;
  for (const FakeAmdR600DpSink::Request& q : sink.requests) i2c |= (q.request & 0x8) == 0 && q.address == 0x50;
  CHECK(i2c);
  uint8_t edid[256] = {};
  CHECK(kms.copy_edid(dp, ByteView(edid, sizeof edid)) == 128 && edid[0] == 0x00 && edid[1] == 0xFF && edid[0x36] == sink.edid[0x36]);
  AmdR600Mode modes[8];
  const uint32_t n = kms.modes(dp, ArrayView<AmdR600Mode>(modes, 8));
  CHECK(n >= 1 && modes[0].hdisplay == 1920 && modes[0].vdisplay == 1080);
  if (n == 0) return;
  // The link limits the modes: 390 MHz is above the 340 MHz of DP 1.1.
  AmdR600Mode fast = modes[0];
  fast.clock_khz = 390000;
  CHECK(kms.check_mode(dp, fast) == AmdR600ModeCheck::ClockHigh);
  // One lane only: 148.5 MHz at 24 bits needs more than the 2.16 Gbit/s of one HBR lane.
  sink.dpcd[0x002] = 0x81;
  CHECK(kms.detect(dp));
  CHECK(kms.check_mode(dp, modes[0]) == AmdR600ModeCheck::ClockHigh);
  sink.dpcd[0x002] = 0x84;
  CHECK(kms.detect(dp));
  CHECK(kms.check_mode(dp, modes[0]) == AmdR600ModeCheck::Ok);

  // The mode set trains the link: 4 lanes at 1.62 GHz carry 148.5 MHz (the lowest rate first, then the fewest lanes).
  r.atom.runs.clear();
  const AmdR600Framebuffer fb{0x100000, 1920, 1080, 1920};
  CHECK(kms.set_mode(dp, 0, modes[0], fb) == AmdR600KmsStatus::Ok);
  const amd_radeon::RadeonDpLink link = kms.dp_link(0);
  CHECK(link.lanes == 4 && link.rate == 162000);
  CHECK(sink.dpcd[0x100] == 0x06 && (sink.dpcd[0x101] & 0x1F) == 4);   // LINK_BW_SET, LANE_COUNT_SET
  CHECK(sink.writes_to(0x102) >= 2 && sink.dpcd[0x102] == 0);           // a training pattern, then off
  CHECK(!kms.hdmi_mode(0) && kms.audio_block(0) == kNoAudioBlock);
  CHECK(first_run(r.atom, cmd::kDIG1EncoderControl) >= 0 && first_run(r.atom, cmd::kUNIPHYTransmitterControl) >= 0);
  // The link holds: no retraining.
  const uint32_t trained = sink.writes_to(0x102);
  CHECK(kms.check_link(0) == AmdR600KmsStatus::Ok && sink.writes_to(0x102) == trained);
  // The link is lost and cannot be trained again: the check says so and the CRTC stays as it is.
  sink.trainable = false;
  sink.link_ok(false);
  CHECK(kms.check_link(0) == AmdR600KmsStatus::LinkFailed && sink.writes_to(0x102) > trained);
  CHECK(kms.crtc_enabled(0));
  // A hot-plug event on the pin: the sink is still there (no change) and the link is trained again.
  sink.trainable = true;
  const uint32_t before = sink.writes_to(0x102);
  CHECK(kms.hotplug(1u << o.hpd) == 0);
  CHECK(sink.writes_to(0x102) > before && kms.dp_link(0).lanes == 4);
  CHECK(kms.check_link(0) == AmdR600KmsStatus::Ok);
  // The sink unplugged: the output changed.
  sense(r, o.hpd, false);
  CHECK(kms.hotplug(1u << o.hpd) == (1u << dp) && !kms.connected(dp));
  CHECK(kms.hotplug(1u << 5) == 0);   // a pin no output uses
  sense(r, o.hpd, true);
  CHECK(kms.detect(dp));
  CHECK(kms.disable(0) == AmdR600KmsStatus::Ok && !kms.crtc_enabled(0) && kms.dp_link(0).lanes == 0);

  // Training fails at the mode set: the CRTC is left off.
  sink.trainable = false;
  CHECK(kms.set_mode(dp, 0, modes[0], fb) == AmdR600KmsStatus::LinkFailed);
  CHECK(!kms.crtc_enabled(0));
  sink.trainable = true;
  CHECK(kms.set_mode(dp, 1, modes[0], fb) == AmdR600KmsStatus::Ok && kms.crtc_enabled(1));
  CHECK(kms.disable(1) == AmdR600KmsStatus::Ok);

  // The sink stops answering (AUX timeouts), or the table does not run: no sink, and no mode set.
  sink.present = false;
  CHECK(!kms.detect(dp) && !kms.dp_capabilities(dp).valid);
  CHECK(kms.set_mode(dp, 0, modes[0], fb) == AmdR600KmsStatus::NoLink && !kms.crtc_enabled(0));
  sink.present = true;
  sink.transport_fails = true;
  CHECK(!kms.detect(dp));
  sink.transport_fails = false;
  sink.status_override = amd_r600::aux::kStatusError;
  CHECK(!kms.detect(dp));
  sink.status_override = 0;
  // A DPCD that reads back zero (no receiver caps) is no sink either.
  sink.dpcd[0x000] = 0;
  sink.dpcd[0x001] = 0;
  sink.dpcd[0x002] = 0;
  CHECK(!kms.detect(dp));
  CHECK(strcmp(kms_status_name(AmdR600KmsStatus::LinkFailed), "DisplayPort link training failed") == 0);
  CHECK(strcmp(kms_status_name(AmdR600KmsStatus::NoLink), "no DisplayPort link for the sink") == 0);
}

void test_dp_bridge() {
  BoardOptions bo;
  bo.nutmeg_vga = true;
  Rig r(bo);
  r.atom.table(cmd::kExternalEncoderControl, 2, 1);
  r.atom.table(cmd::kDIG2EncoderControl, 1, 2);
  r.atom.table(cmd::kLVTMATransmitterControl, 1, 2);
  const uint32_t vga = 1;
  const AmdR600Output& o = r.outputs.outputs[vga];
  CHECK(o.connector == amd_radeon::AtomConnector::Vga && o.ext_encoder == amd_radeon::atom::def::kEncoderObjectIdNutmeg);
  CHECK(o.ext_encoder_enum == 1 && o.dp_bridge() && o.dp_link() && !o.displayport() && o.analog_encoder == 0);
  FakeAmdR600DpSink sink;
  AmdR600KmsServices services;
  services.aux = &sink;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config, services);
  r.atom.runs.clear();
  kms.initialize();
  // The bridge answers the DPCD, but no monitor answers behind it: nothing connected. Its DDC was set up (12.10) before the probe.
  CHECK(!kms.detect(vga) && sink.count() > 0 && sink.requests.front().channel == kLine2);
  const std::vector<FakeAmdRadeonAtom::Run> setup = r.atom.of(cmd::kExternalEncoderControl);
  CHECK(!setup.empty() && FakeAmdRadeonAtom::u8(setup.back(), amd_radeon::atom::ps::DigEncoderControlParameters::kUcAction) ==
                              amd_radeon::atom::def::kExternalEncoderActionV3DdcSetup);
  sink.edid = edid_1080p();
  CHECK(kms.detect(vga) && kms.dp_capabilities(vga).valid);
  AmdR600Mode modes[8];
  CHECK(kms.modes(vga, ArrayView<AmdR600Mode>(modes, 8)) >= 1 && modes[0].hdisplay == 1920);
  r.atom.runs.clear();
  const AmdR600Framebuffer fb{0x100000, 1920, 1080, 1920};
  const AmdR600KmsStatus bridged = kms.set_mode(vga, 0, modes[0], fb);
  CHECK(bridged == AmdR600KmsStatus::Ok);
  if (bridged != AmdR600KmsStatus::Ok) printf("  bridge: %s, atom %d\n", kms_status_name(bridged), static_cast<int>(kms.last_atom_error()));
  // Nutmeg runs its link at 2.7 GHz only (12.12): 2 lanes carry 148.5 MHz there.
  const amd_radeon::RadeonDpLink link = kms.dp_link(0);
  CHECK(link.rate == 270000 && link.lanes == 2 && sink.dpcd[0x100] == 0x0A);
  // The bridge is switched on with the output.
  bool enabled = false;
  for (const FakeAmdRadeonAtom::Run& run : r.atom.of(cmd::kExternalEncoderControl))
    enabled |= FakeAmdRadeonAtom::u8(run, amd_radeon::atom::ps::DigEncoderControlParameters::kUcAction) == amd_radeon::atom::def::kAtomEnable;
  CHECK(enabled);
  // A missing ExternalEncoderControl table: the bridge cannot be driven and the mode set fails with the CRTC off.
  r.atom.tables.erase(cmd::kExternalEncoderControl);
  CHECK(kms.set_mode(vga, 0, modes[0], fb) == AmdR600KmsStatus::AtomFailed && !kms.crtc_enabled(0));
}

void test_hdmi_audio() {
  Rig r;
  const uint32_t hdmi = 2;
  const AmdR600Output& o = r.outputs.outputs[hdmi];
  FakeI2cGpioSlave monitor(r.bar, r.time, o.ddc, 0x50);
  const std::vector<uint8_t> edid = edid_1080p(true);
  for (size_t i = 0; i < edid.size() && i < 256; ++i) monitor.memory[i] = edid[i];
  AmdR600Audio audio(r.mmio);
  CHECK(audio.start() == AmdR600AudioStatus::Ok);
  AmdR600KmsServices services;
  services.audio = &audio;
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config, services);
  kms.initialize();
  CHECK(kms.detect(hdmi) && kms.digital_sink(hdmi));
  AmdR600Mode modes[8];
  CHECK(kms.modes(hdmi, ArrayView<AmdR600Mode>(modes, 8)) >= 1 && modes[0].hdisplay == 1920);
  // Where each table ran in the register write log.
  std::vector<std::pair<uint32_t, size_t>> marks;
  const auto old = r.atom.answer;
  r.atom.answer = [&](uint32_t index, amd_radeon::AtomArgs& a, std::vector<uint8_t>& sc) {
    old(index, a, sc);
    marks.emplace_back(index, r.bar.writes().size());
  };
  r.bar.clear_log();
  const AmdR600Framebuffer fb{0x100000, 1920, 1080, 1920};
  CHECK(kms.set_mode(hdmi, 0, modes[0], fb) == AmdR600KmsStatus::Ok);
  CHECK(kms.hdmi_mode(0) && kms.last_audio_status() == AmdR600AudioStatus::Ok);
  const uint32_t block = kms.audio_block(0);
  CHECK(block < AmdR600Audio::kBlocks && audio.block_enabled(block));
  // 12.3 in the mode set: the HDMI block is programmed after the CRTC timing and before the CRTC is enabled again.
  const uint32_t base = audio.block_base(block);
  const std::vector<RegisterModel::Write> writes = r.bar.writes();
  size_t first_hdmi = writes.size();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset >= base && writes[i].offset < base + 0x100) {
      first_hdmi = i;
      break;
    }
  }
  size_t timing = 0, enable = writes.size();
  bool seen_timing = false;
  for (const auto& m : marks) {
    if (m.first == cmd::kSetCRTCUsingDTDTiming && !seen_timing) timing = m.second, seen_timing = true;
    if (seen_timing && m.first == cmd::kEnableCRTC && enable == writes.size()) enable = m.second;
  }
  CHECK(seen_timing && first_hdmi < writes.size() && timing <= first_hdmi && first_hdmi < enable);
  // Disable: the block off, the codec told the sink is gone.
  CHECK(kms.disable(0) == AmdR600KmsStatus::Ok && !audio.block_enabled(block) && kms.audio_block(0) == kNoAudioBlock);
  r.atom.answer = old;
  // Without the HDMI blocks the HDMI monitor is driven in DVI mode.
  AmdR600Kms plain(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  plain.initialize();
  CHECK(plain.detect(hdmi));
  CHECK(plain.set_mode(hdmi, 0, modes[0], fb) == AmdR600KmsStatus::Ok && !plain.hdmi_mode(0) && plain.audio_block(0) == kNoAudioBlock);
  CHECK(plain.disable(0) == AmdR600KmsStatus::Ok);
  // The audio engine stopped (suspend): the mode set still lights the output and keeps the reason.
  audio.stop();
  CHECK(kms.set_mode(hdmi, 0, modes[0], fb) == AmdR600KmsStatus::Ok && kms.last_audio_status() == AmdR600AudioStatus::NotStarted);
  CHECK(kms.disable(0) == AmdR600KmsStatus::Ok);
}

void test_router() {
  BoardOptions bo;
  bo.router = true;
  Rig r(bo);
  const uint32_t hdmi = 2;
  const AmdR600Output& o = r.outputs.outputs[hdmi];
  CHECK(o.ddc_router.valid && o.ddc_router.address == kRouterAddress && o.ddc_router.ddc_valid && o.ddc_router.cd_valid);
  CHECK(o.ddc_router.ddc_mux_pins == kRouterDdcPins && o.ddc_router.ddc_mux_state == kRouterDdcState);
  CHECK(o.ddc_router.cd_mux_pins == kRouterCdPins && o.ddc_router.cd_mux_state == kRouterCdState);
  CHECK(o.router_bus.valid && o.router_bus.id == kLine4);
  FakeI2cGpioSlave expander(r.bar, r.time, o.router_bus, kRouterAddress);
  expander.memory[1] = 0xF0;   // output port
  expander.memory[3] = 0xFF;   // configuration: all inputs
  FakeI2cGpioSlave monitor(r.bar, r.time, o.ddc, 0x50);
  const std::vector<uint8_t> edid = edid_1080p();
  for (size_t i = 0; i < edid.size(); ++i) monitor.memory[i] = edid[i];
  AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config);
  kms.initialize();
  // Detection selects the DDC path first: the mux pins become outputs and take the connector's state.
  CHECK(kms.detect(hdmi));
  CHECK(expander.memory[3] == (0xFF & ~kRouterDdcPins) && expander.memory[1] == ((0xF0 & ~kRouterDdcPins) | kRouterDdcState));
  // The mode set selects the clock-data path (12.11, in the encoder prepare).
  AmdR600Mode modes[8];
  CHECK(kms.modes(hdmi, ArrayView<AmdR600Mode>(modes, 8)) >= 1);
  const AmdR600Framebuffer fb{0x100000, 1920, 1080, 1920};
  CHECK(kms.set_mode(hdmi, 0, modes[0], fb) == AmdR600KmsStatus::Ok);
  CHECK((expander.memory[3] & kRouterCdPins) == 0 && (expander.memory[1] & kRouterCdPins) == kRouterCdState);
  CHECK(kms.disable(0) == AmdR600KmsStatus::Ok);
  // An expander that does not answer: no EDID read, nothing there, and the mode set fails with the output off.
  expander.present = false;
  CHECK(!kms.detect(hdmi));
  CHECK(kms.set_mode(hdmi, 0, modes[0], fb) != AmdR600KmsStatus::Ok && !kms.crtc_enabled(0));
}

struct IrqHardware final : amd_radeon::IAmdRadeonIrqHardware {
  uint64_t enables = 0;
  void set_enables(uint64_t e) override { enables = e; }
  void clear_all() override { enables = 0; }
};
struct IrqEvents final : amd_radeon::IAmdRadeonIrqEvents {
  void hotplug(uint32_t) override {}
  void dp_short_pulse(uint32_t) override {}
  void audio_format(uint32_t) override {}
  void thermal() override {}
};

void test_hotplug_interrupts() {
  Rig r;
  FakeAmdR600DpSink sink;
  AmdR600KmsServices services;
  services.aux = &sink;
  IrqHardware hw;
  IrqEvents events;
  amd_radeon::AmdRadeonIrq irq(hw, events);
  {
    AmdR600Kms kms(r.mmio, r.atom, r.alloc, r.outputs, r.config, services);
    kms.enable_hotplug(irq);
    // DVI-I (pin 0), HDMI (pin 1) and DP (pin 2) have pins; the VGA has none.
    uint32_t want = 0;
    for (uint32_t i = 0; i < r.outputs.count; ++i)
      if (r.outputs.outputs[i].hpd != amd_radeon::kAtomNoHpd) want |= 1u << r.outputs.outputs[i].hpd;
    CHECK(want != 0 && kms.hotplug_pins() == want);
    for (uint32_t p = 0; p < amd_radeon::irq::kMaxHpdPins; ++p) {
      CHECK(irq.count(amd_radeon::irq_hpd(p)) == ((want >> p) & 1));
      AmdR600HpdPin regs;
      if ((want >> p) & 1) CHECK(hpd_pin(r.chip, p, &regs) && r.bar.peek(regs.control) != 0);
    }
    kms.enable_hotplug(irq);   // twice: no second reference
    CHECK(irq.count(amd_radeon::irq_hpd(r.outputs.outputs[3].hpd)) == 1);
    kms.disable_hotplug();
    CHECK(kms.hotplug_pins() == 0 && irq.count(amd_radeon::irq_hpd(r.outputs.outputs[3].hpd)) == 0);
    kms.enable_hotplug(irq);
  }
  // The destructor gives the references back.
  for (uint32_t p = 0; p < amd_radeon::irq::kMaxHpdPins; ++p) CHECK(irq.count(amd_radeon::irq_hpd(p)) == 0);
}

}  // namespace

int main() {
  test_config();
  test_detect_and_modes();
  test_set_mode_order();
  test_refusals();
  test_objects();
  test_screen();
  test_threads();
  test_displayport();
  test_dp_bridge();
  test_hdmi_audio();
  test_router();
  test_hotplug_interrupts();
  if (g_failed) {
    printf("AmdR600KmsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR600KmsTest: all passed\n");
  return 0;
}
