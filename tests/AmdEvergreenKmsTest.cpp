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

// Section 12 of docs/Hardware/AMD/EvergreenNorthernIslands.md through RadeonKmsCore section 12 (H5, L3): AmdEvergreenKms and
// AmdEvergreenScreen of a Cypress with a made-up BIOS (FakeAmdEvergreenBios.hpp), a recording ATOM runner, the register model and
// model sinks on the DDC lines and the AUX channel. Covers the BIOS display facts, the bits-per-colour rule, the start-up (transmitter
// INIT of every DIG, the hot-plug pins), detection (hot-plug pin and EDID, the cached answer of an unforced probe, the pin that says
// nothing is there, DAC load detection on a forced probe, the DisplayPort DPCD), the mode checks, the mode-set order of RadeonKmsCore
// 12.6, the refusals (unsupported output, nothing connected, a bad surface or CRTC, a failing table that leaves the CRTC off, a
// DisplayPort link that does not train), disable, suspend and resume, the watermark view the power management reads, the screen (mode
// list, drawing into the surface, connector info), and the lock under several threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenBios.hpp"
#include "FakeAmdEvergreenGpu.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenKms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using namespace drivertest;
using namespace amdevgtest;
namespace cmd = hardware::amd_radeon::atom::cmd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kDvi = 0, kHdmi = 1, kDp = 2, kVga = 3;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

struct Links final : IAmdEvergreenDisplayLinks {
  FakeEdidSink ddc_sink[kMaxOutputs];
  FakeDpcdSink dpcd;
  FakeEdidSink aux_edid;
  II2cBus* ddc(uint32_t output) override { return output < kMaxOutputs ? &ddc_sink[output] : nullptr; }
  IDpcdAux* aux(uint32_t output) override { return output == kDp ? &dpcd : nullptr; }
  II2cBus* aux_i2c(uint32_t output) override { return output == kDp ? &aux_edid : nullptr; }
};

struct Clocks final : IAmdEvergreenDisplayClocks {
  void display_clocks(WatermarkClocks* high, WatermarkClocks* low) override {
    high->sclk_khz = low->sclk_khz = 725000;
    high->mclk_khz = low->mclk_khz = 1000000;
  }
};

std::vector<uint8_t> hdmi_edid() {
  EdidBuilder e;
  e.base_dtd(0, 148500, 1920, 88, 44, 280, 1080, 4, 5, 45, true, true);
  e.base_dtd(1, 74250, 1280, 110, 40, 370, 720, 5, 5, 30, true, true);
  e.add_cta(true, true);
  return e.build();
}

struct Rig {
  FakeAmdEvergreenGpu gpu{chip(0x6898)};
  FakeAmdRadeonAtom atom;
  DmaArena arena{8u << 20};
  Links links;
  std::vector<uint8_t> bios = evergreen_board_image();
  amd_atom::AmdAtomImage image;
  amd_atom::AtomDisplayPaths paths;
  AmdEvergreenOutputs outputs;
  AmdEvergreenKmsConfig config;

  Rig() {
    for (uint32_t t : {cmd::kEnableCRTC, cmd::kBlankCRTC, cmd::kEnableCRTCMemReq, cmd::kEnableScaler, cmd::kSetCRTCOverScan,
                       cmd::kDAC1EncoderControl, cmd::kDAC2EncoderControl, cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kEnableYUV,
                       cmd::kEnableSpreadSpectrumOnPPLL})
      atom.table(t, 1, 1);
    atom.table(cmd::kSetPixelClock, 1, 5);
    atom.table(cmd::kAdjustDisplayPll, 1, 3);
    atom.table(cmd::kSetCRTCUsingDTDTiming, 1, 3);
    atom.table(cmd::kSelectCRTCSource, 1, 2);
    atom.table(cmd::kDACLoadDetection, 1, 2);
    atom.table(cmd::kDIGxEncoderControl, 1, 3);
    atom.table(cmd::kUNIPHYTransmitterControl, 1, 3);
    atom.table(cmd::kDPEncoderService, 1, 1);
    // AdjustDisplayPll 1.3 answers with the clock it was given (ulDispPllFreq over usPixelClock, no reference or post divider).
    atom.answer = [](uint32_t index, amd_radeon::AtomArgs& args, std::vector<uint8_t>&) {
      if (index == cmd::kAdjustDisplayPll) {
        const uint32_t clock = args.get16(0);
        args.put32(0, clock);
        args.put8(4, 0);
        args.put8(5, 0);
      }
    };
    links.ddc_sink[kHdmi].edid = hdmi_edid();
    for (FakeEdidSink& s : links.ddc_sink) s.present = !s.edid.empty();
    links.aux_edid.edid = hdmi_edid();
    if (image.open(ConstByteView(bios.data(), bios.size())) != amd_atom::AtomError::None) ++g_failed;
    if (read_outputs(image, gpu.chip, BoardIds{0x6898, 0, 0}, paths, &outputs) != OutputsStatus::Ok) ++g_failed;
    if (!read_kms_config(image, gpu.chip, &config)) ++g_failed;
  }
  void plug(uint32_t pin, bool on) { gpu.mmio.poke(0x601C + 0xC * pin, on ? 2 : 0); }
};

int first_run(const FakeAmdRadeonAtom& atom, uint32_t index, size_t from = 0) {
  for (size_t i = from; i < atom.runs.size(); ++i)
    if (atom.runs[i].index == index) return static_cast<int>(i);
  return -1;
}
int last_run(const FakeAmdRadeonAtom& atom, uint32_t index) {
  for (size_t i = atom.runs.size(); i > 0; --i)
    if (atom.runs[i - 1].index == index) return static_cast<int>(i - 1);
  return -1;
}
size_t count_runs(const FakeAmdRadeonAtom& atom, uint32_t index) {
  size_t n = 0;
  for (const auto& r : atom.runs) n += r.index == index;
  return n;
}

DisplayTiming mode_1080p() {
  DisplayTiming list[8];
  const std::vector<uint8_t> e = hdmi_edid();
  (void)edid_timings(ConstByteView(e.data(), e.size()), ArrayView<DisplayTiming>(list, 8));
  return list[0];
}

ScanoutBuffer surface(uint32_t w, uint32_t h) {
  ScanoutBuffer fb;
  fb.address = 0x0;
  fb.width = w, fb.height = h;
  fb.pitch_pixels = (w + 63) & ~63u;
  return fb;
}

void test_config_and_depth() {
  Rig r;
  CHECK(r.config.pixel_pll.reference_freq == 2700 && r.config.pixel_pll.pll_out_min == 60000 && r.config.pixel_pll.pll_out_max == 120000);
  CHECK(r.config.max_pixel_clock_khz == 400000 && !r.config.has_panel && !r.config.gpu_backlight && !r.config.deep_colour);
  BoardOptions o;
  o.firmware_info = false;
  std::vector<uint8_t> b = evergreen_board_image(o);
  amd_atom::AmdAtomImage image;
  CHECK(image.open(ConstByteView(b.data(), b.size())) == amd_atom::AtomError::None);
  AmdEvergreenKmsConfig c;
  CHECK(!read_kms_config(image, r.gpu.chip, &c));
  // Platform 5, bits per colour.
  SinkDepth d;
  d.connector = amd_radeon::AtomConnector::HdmiA;
  d.hdmi = true, d.edid_bpc = 12, d.max_tmds_khz = 340000, d.deep_colour_30 = true;
  CHECK(sink_bpc(r.gpu.chip, d, 148500, true) == 12);
  CHECK(sink_bpc(r.gpu.chip, d, 148500, false) == 8);        // deep colour off by default
  CHECK(sink_bpc(r.gpu.chip, d, 297000, true) == 8);         // 12 bits need 445 MHz, 10 bits 371 MHz
  CHECK(sink_bpc(r.gpu.chip, d, 240000, true) == 10);
  d.max_tmds_khz = 0;
  CHECK(sink_bpc(r.gpu.chip, d, 74250, true) == 8);          // no TMDS limit: no deep colour
  d = SinkDepth();
  d.connector = amd_radeon::AtomConnector::Lvds;
  CHECK(sink_bpc(chip(0x6738), d, 70000, false) == 6);       // a DCE5 panel without the 888 bit
  d.lcd_misc = amd_radeon::atom::def::kAtomPanelMisc888rgb;
  CHECK(sink_bpc(chip(0x6738), d, 70000, false) == 8);
  CHECK(strcmp(kms_status_name(KmsStatus::NoLink), "DisplayPort link not possible") == 0);
}

void test_init_and_detect() {
  Rig r;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  kms.initialize();
  CHECK(kms.output_count() == 4 && kms.crtc_count() == 6);
  CHECK(count_runs(r.atom, cmd::kUNIPHYTransmitterControl) == 3);   // the INIT of the DVI, HDMI and DP transmitters
  for (uint32_t pin = 0; pin < 3; ++pin) CHECK(r.gpu.mmio.peek(0x6024 + 0xC * pin) != 0);   // the three connector pins enabled
  // HDMI: the pin, then the EDID.
  r.plug(1, true);
  CHECK(kms.detect(kHdmi, false) && kms.connected(kHdmi) && kms.digital_sink(kHdmi));
  uint8_t edid[512];
  CHECK(kms.copy_edid(kHdmi, ByteView(edid, sizeof edid)) == 256 && edid[128] == 0x02);
  DisplayTiming modes[16];
  uint32_t n = kms.modes(kHdmi, ArrayView<DisplayTiming>(modes, 16));
  CHECK(n == 2 && modes[0].hdisplay == 1920 && modes[0].preferred && modes[1].hdisplay == 1280);
  // An unforced probe whose pin agrees with the cached state answers without DDC traffic; a forced one reads again.
  const uint32_t transfers = r.links.ddc_sink[kHdmi].transfers;
  CHECK(kms.detect(kHdmi, false) && r.links.ddc_sink[kHdmi].transfers == transfers);
  CHECK(kms.detect(kHdmi, true) && r.links.ddc_sink[kHdmi].transfers > transfers);
  // The pin drops: nothing there, no DDC traffic.
  r.plug(1, false);
  const uint32_t before = r.links.ddc_sink[kHdmi].transfers;
  CHECK(!kms.detect(kHdmi, false) && !kms.connected(kHdmi) && r.links.ddc_sink[kHdmi].transfers == before);
  CHECK(kms.modes(kHdmi, ArrayView<DisplayTiming>(modes, 16)) == 0);
  // The VGA has no EDID: an unforced probe does not load-detect; a forced one runs DAC_LoadDetection (no load in the model).
  CHECK(!kms.detect(kVga, false) && first_run(r.atom, cmd::kDACLoadDetection) < 0);
  CHECK(!kms.detect(kVga, true) && first_run(r.atom, cmd::kDACLoadDetection) >= 0);
  // A pin that is asserted with no EDID on a DVI-I: a digital sink with the fallback modes.
  r.plug(0, true);
  CHECK(kms.detect(kDvi, true) && kms.digital_sink(kDvi));
  n = kms.modes(kDvi, ArrayView<DisplayTiming>(modes, 16));
  CHECK(n == 3 && modes[2].hdisplay == 1024);
  // DisplayPort: the pin, the DPCD, the EDID over AUX.
  r.plug(2, true);
  CHECK(kms.detect(kDp, true) && kms.digital_sink(kDp));
  CHECK(kms.copy_edid(kDp, ByteView(edid, sizeof edid)) == 256);
  // A DP sink whose AUX does not answer and no DDC EDID: nothing there.
  r.links.dpcd.present = false;
  CHECK(!kms.detect(kDp, true));
  // Bad indices.
  CHECK(!kms.detect(99, true) && !kms.connected(99) && kms.copy_edid(99, ByteView(edid, 4)) == 0);
  CHECK(kms.check_mode(99, mode_1080p()) == ModeCheck::Invalid);
}

void test_mode_checks() {
  Rig r;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  kms.initialize();
  r.plug(1, true);
  CHECK(kms.detect(kHdmi, true));
  DisplayTiming m = mode_1080p();
  CHECK(kms.check_mode(kHdmi, m) == ModeCheck::Ok);
  m.clock_khz = 410000;
  CHECK(kms.check_mode(kHdmi, m) == ModeCheck::ClockHigh);
  m.clock_khz = 200000;   // above single-link TMDS: the HDMI sink gives no higher limit
  CHECK(kms.check_mode(kHdmi, m) == ModeCheck::ClockHigh);
  m = mode_1080p();
  m.hdisplay = 17000, m.hsync_start = 17001, m.hsync_end = 17002, m.htotal = 17003;
  CHECK(kms.check_mode(kHdmi, m) == ModeCheck::TooLarge);
  CHECK(kms.check_mode(kHdmi, DisplayTiming()) == ModeCheck::Invalid);
  // DVI-I with a digital sink: dual link carries up to 330 MHz.
  r.plug(0, true);
  CHECK(kms.detect(kDvi, true));
  m = mode_1080p();
  m.clock_khz = 268000;
  CHECK(kms.check_mode(kDvi, m) == ModeCheck::Ok);
  m.clock_khz = 340000;
  CHECK(kms.check_mode(kDvi, m) == ModeCheck::ClockHigh);
}

void test_mode_set() {
  Rig r;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  kms.initialize();
  kms.set_clocks(WatermarkClocks{1000000, 725000}, WatermarkClocks{1000000, 725000});
  r.plug(1, true);
  CHECK(kms.detect(kHdmi, true));
  const DisplayTiming m = mode_1080p();
  // Refusals before any table runs.
  CHECK(kms.set_mode(kHdmi, 6, m, surface(1920, 1080)) == KmsStatus::BadCrtc);
  CHECK(kms.set_mode(99, 0, m, surface(1920, 1080)) == KmsStatus::BadOutput);
  CHECK(kms.set_mode(kVga, 0, fallback_timings()[0], surface(640, 480)) == KmsStatus::NotConnected);
  ScanoutBuffer bad = surface(1920, 1080);
  bad.pitch_pixels = 1930;
  CHECK(kms.set_mode(kHdmi, 0, m, bad) == KmsStatus::BadSurface);
  bad = surface(1280, 720);
  CHECK(kms.set_mode(kHdmi, 0, m, bad) == KmsStatus::BadSurface);
  bad = surface(1920, 1080);
  bad.address = 0x80;   // DCE4 surfaces are 256-byte aligned
  CHECK(kms.set_mode(kHdmi, 0, m, bad) == KmsStatus::BadSurface);
  CHECK(!kms.crtc_enabled(0));
  // The mode set: the source and the encoder set-up, the PLL before the timing, the transmitter enable last.
  r.atom.runs.clear();
  CHECK(kms.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::Ok);
  CHECK(kms.last_atom_error() == amd_radeon::AtomCall::Ok);
  const int select = first_run(r.atom, cmd::kSelectCRTCSource), pll = first_run(r.atom, cmd::kSetPixelClock),
            timing = first_run(r.atom, cmd::kSetCRTCUsingDTDTiming), enable = last_run(r.atom, cmd::kUNIPHYTransmitterControl);
  CHECK(select >= 0 && pll > select && timing > pll && enable > timing);
  CHECK(first_run(r.atom, cmd::kDIGxEncoderControl) > timing);   // DIG outputs are programmed at DPMS on
  CHECK(kms.crtc_enabled(0) && kms.crtc_output(0) == kHdmi && kms.active_crtcs() == 1);
  WatermarkMode wm[6];
  kms.watermark_modes(ArrayView<WatermarkMode>(wm, 6));
  CHECK(wm[0].enabled && wm[0].pixel_clock_khz == 148500 && wm[0].htotal == 2200 && wm[0].hdisplay == 1920 && !wm[1].enabled);
  // A page flip of the running CRTC; of a CRTC that is off: refused.
  CHECK(kms.flip(0, 0x100000) == KmsStatus::Ok);
  CHECK(kms.flip(1, 0x100000) == KmsStatus::BadCrtc && kms.flip(6, 0) == KmsStatus::BadCrtc);
  // The same output on another CRTC: the first is switched off.
  CHECK(kms.set_mode(kHdmi, 1, m, surface(1920, 1080)) == KmsStatus::Ok);
  CHECK(!kms.crtc_enabled(0) && kms.crtc_enabled(1) && kms.active_crtcs() == 2);
  // Disable.
  CHECK(kms.disable(1) == KmsStatus::Ok && kms.active_crtcs() == 0 && kms.crtc_output(1) == kMaxOutputs);
  CHECK(kms.disable(1) == KmsStatus::Ok && kms.disable(7) == KmsStatus::BadCrtc);
  // A table that fails: the CRTC stays off and the error is kept.
  r.atom.runs.clear();
  r.atom.fail_run = 3;
  CHECK(kms.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::AtomFailed);
  CHECK(!kms.crtc_enabled(0) && kms.last_atom_error() == amd_radeon::AtomCall::Failed);
  r.atom.fail_run = -1;
  // Suspend keeps the mode; resume sets it again.
  CHECK(kms.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::Ok);
  kms.suspend();
  CHECK(!kms.crtc_enabled(0) && kms.active_crtcs() == 0);
  CHECK(kms.resume() == KmsStatus::Ok && kms.crtc_enabled(0) && kms.crtc_output(0) == kHdmi);
  // A monitor that left during the suspend is not set again.
  kms.suspend();
  r.plug(1, false);
  CHECK(kms.resume() == KmsStatus::NotConnected && !kms.crtc_enabled(0));
  // An output behind a router is not driven.
  AmdEvergreenOutputs routed = r.outputs;
  routed.outputs[kHdmi].router = true;
  AmdEvergreenKms other(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, routed, r.config);
  r.plug(1, true);
  CHECK(other.detect(kHdmi, true) && other.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::Unsupported);
  kms.shutdown();
  for (uint32_t pin = 0; pin < 3; ++pin) CHECK(r.gpu.mmio.peek(0x6024 + 0xC * pin) == 0);
}

void test_displayport() {
  Rig r;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  kms.initialize();
  kms.set_clocks(WatermarkClocks{1000000, 725000}, WatermarkClocks{1000000, 725000});
  r.plug(2, true);
  CHECK(kms.detect(kDp, true));
  const DisplayTiming m = mode_1080p();
  CHECK(kms.check_mode(kDp, m) == ModeCheck::Ok);
  // The sink never reports clock recovery: the link does not train and the CRTC is switched off again.
  const KmsStatus untrained = kms.set_mode(kDp, 0, m, surface(1920, 1080));
  CHECK(untrained == KmsStatus::NoLink);
  CHECK(!kms.crtc_enabled(0) && !kms.last_link_trained());
  CHECK(r.links.dpcd.writes > 0 && r.links.dpcd.dpcd[0x100] != 0);   // the link rate was written for training
  // A sink that reports every lane locked trains.
  r.links.dpcd.dpcd[0x202] = 0x77;
  r.links.dpcd.dpcd[0x203] = 0x77;
  r.links.dpcd.dpcd[0x204] = 0x01;
  CHECK(kms.set_mode(kDp, 0, m, surface(1920, 1080)) == KmsStatus::Ok);
  CHECK(kms.crtc_enabled(0) && kms.last_link_trained());
  // A mode no lane count and rate carries.
  DisplayTiming big = m;
  r.links.dpcd.dpcd[0x001] = 0x06;   // 1.62 Gbit/s
  r.links.dpcd.dpcd[0x002] = 0x81;   // one lane
  CHECK(kms.detect(kDp, true) && kms.check_mode(kDp, big) == ModeCheck::NoLink);
}

void test_screen() {
  Rig r;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  Clocks clocks;
  std::vector<uint8_t> vram(16u << 20, 0x55);
  AmdEvergreenScreenMemory mem;
  mem.cpu = ByteView(vram.data(), vram.size());
  mem.mc_address = 0;
  mem.bus_address = 0xE0000000;
  mem.vram_bytes = 1u << 30;
  AmdEvergreenScreen screen(kms, clocks, mem, "Radeon HD 5870");
  r.plug(1, true);
  CHECK(screen.initialize());
  CHECK(screen.primary_output() == kHdmi && screen.mode_count() == 2 && screen.current_mode() == 0);
  CHECK(screen.width() == 1920 && screen.height() == 1080);
  CHECK(vram[0] == 0 && vram[1920 * 4 * 1080 - 1] == 0 && vram[1920 * 4 * 1080] == 0x55);   // cleared before the scan-out
  screen.fill_rect(0, 0, 2, 1, 0x00FF8040);
  CHECK(vram[0] == 0x40 && vram[1] == 0x80 && vram[2] == 0xFF);
  uint64_t base = 0, bytes = 0;
  CHECK(screen.framebuffer_range(&base, &bytes) && base == 0xE0000000 && bytes == 1920ull * 4 * 1080);
  DisplayMode dm;
  CHECK(screen.mode_info(1, &dm) && dm.width == 1280 && dm.height == 720 && !screen.mode_info(2, &dm));
  CHECK(screen.set_mode(1) && screen.width() == 1280 && screen.current_mode() == 1);
  ConnectorInfo info;
  CHECK(screen.connector_info(kHdmi, &info) && info.connected && info.type == ConnectorType::Hdmi && strcmp(info.name, "HDMI-1") == 0);
  CHECK(info.preferred_width == 1920 && info.preferred_height == 1080);
  CHECK(screen.connector_info(kVga, &info) && !info.connected && strcmp(info.name, "VGA-1") == 0 && !screen.connector_info(9, &info));
  CHECK(screen.mode_available(kHdmi, 1280, 720) && !screen.mode_available(kHdmi, 800, 600));
  MonitorMode mm[4];
  CHECK(screen.device_modes(kHdmi, mm, 4) == 2 && mm[0].preferred && mm[0].refresh_millihz == 60000);
  CHECK(screen.set_display_mode(kHdmi, 1920, 1080) && screen.width() == 1920 && !screen.set_display_mode(kHdmi, 800, 600));
  CHECK(screen.read_edid(kHdmi, ByteView(vram.data() + (8u << 20), 512)) == 256);
  // Unplugged: refresh reports the change, and the screen has no output to show on.
  r.plug(1, false);
  CHECK(screen.refresh_connectors() && screen.primary_output() == kMaxOutputs && screen.mode_count() == 0);
  screen.suspend();
  CHECK(screen.resume() || screen.last_status() == KmsStatus::NotConnected);
  screen.shutdown();
  CHECK(screen.width() == 0 && kms.active_crtcs() == 0);
  // No monitor anywhere: initialize fails.
  Rig empty;
  AmdEvergreenKms k2(empty.gpu.hw, empty.atom, empty.arena, empty.image, empty.links, nullptr, empty.outputs, empty.config);
  AmdEvergreenScreen s2(k2, clocks, mem, "none");
  empty.links.ddc_sink[kHdmi].present = false;
  CHECK(!s2.initialize() && s2.mode_count() == 0);
}

// The mode-set lock: detection, the state queries the power management makes and mode sets from several threads.
void test_threads() {
  Rig r;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  kms.initialize();
  kms.set_clocks(WatermarkClocks{1000000, 725000}, WatermarkClocks{1000000, 725000});
  r.plug(1, true);
  CHECK(kms.detect(kHdmi, true));
  const DisplayTiming m = mode_1080p();
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> bad{0};
  std::vector<std::thread> readers;
  for (uint32_t t = 0; t < 3; ++t) {
    readers.emplace_back([&] {
      while (!stop.load()) {
        WatermarkMode wm[6];
        kms.watermark_modes(ArrayView<WatermarkMode>(wm, 6));
        const uint32_t mask = kms.active_crtcs();
        if (mask & ~3u) bad.fetch_add(1);
        if (!kms.connected(kHdmi)) bad.fetch_add(1);
        DisplayTiming list[8];
        if (kms.modes(kHdmi, ArrayView<DisplayTiming>(list, 8)) != 2) bad.fetch_add(1);
      }
    });
  }
  uint32_t ok = 0;
  for (uint32_t i = 0; i < 40; ++i) {
    ok += kms.set_mode(kHdmi, i & 1, m, surface(1920, 1080)) == KmsStatus::Ok;
    if (i % 5 == 0) (void)kms.disable(i & 1);
  }
  stop.store(true);
  for (std::thread& t : readers) t.join();
  CHECK(ok == 40 && bad.load() == 0);
}

}  // namespace

int main() {
  test_config_and_depth();
  test_init_and_detect();
  test_mode_checks();
  test_mode_set();
  test_displayport();
  test_screen();
  test_threads();
  if (g_failed) {
    printf("AmdEvergreenKmsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenKmsTest: all passed\n");
  return 0;
}
