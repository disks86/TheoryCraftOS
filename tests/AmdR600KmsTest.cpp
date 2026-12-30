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
// refusals (DisplayPort, a bad surface, a failing table that leaves the CRTC off), disable, the KMS CRTC objects, the screen's mode
// list and drawing into the surface, and the lock under several threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600Bios.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "FakeDriverTime.hpp"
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
  std::vector<uint8_t> bios = r600_board_image();
  amd_atom::AmdAtomImage image;
  amd_atom::AtomDisplayPaths paths;
  AmdR600Outputs outputs;
  AmdR600KmsConfig config;
  bool crt_load = true;   // what DAC load detection finds on CRT1

  Rig() {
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

}  // namespace

int main() {
  test_config();
  test_detect_and_modes();
  test_set_mode_order();
  test_refusals();
  test_objects();
  test_screen();
  test_threads();
  if (g_failed) {
    printf("AmdR600KmsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR600KmsTest: all passed\n");
  return 0;
}
