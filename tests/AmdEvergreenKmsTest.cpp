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
// list, drawing into the surface, connector info), the lock under several threads, and the outputs behind the Nutmeg and Travis DP
// bridges and another external encoder (ExternalEncoderControl's INIT, DDC_SETUP, ENCODER_SETUP, ENABLE, DISABLE and DACLOAD_DETECTION,
// the bridge's DPCD and EDID over its AUX, the Nutmeg's fixed link rate, the panel mode, the Travis D3 order).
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
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"

using namespace hardware;
using namespace hardware::amd_evergreen;
using namespace drivertest;
using namespace amdevgtest;
namespace cmd = hardware::amd_radeon::atom::cmd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kDvi = 0, kHdmi = 1, kDp = 2, kVga = 3, kLvds = 4;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// An I2C GPIO expander (the DDC router): registers 0..3 at one address; reads are "write the register, read a byte", writes "register,
// value". Every transfer is logged; `present` false fails them.
class FakeExpander final : public hardware::II2cBus {
 public:
  uint8_t address = 0x20;
  uint8_t regs[4] = {0, 0, 0, 0xFF};
  bool present = true;
  uint32_t transfers = 0;
  bool transfer(ArrayView<Message> messages) override {
    ++transfers;
    if (!present) return false;
    uint8_t reg = 0;
    for (Message& m : messages) {
      if (m.address != address) return false;
      if (!m.read && m.data.size() == 1) {
        reg = m.data[0] & 3;
      } else if (!m.read && m.data.size() == 2) {
        regs[m.data[0] & 3] = m.data[1];
      } else if (m.read && m.data.size() == 1) {
        m.data[0] = regs[reg];
      } else {
        return false;
      }
    }
    return true;
  }
};

struct Links final : IAmdEvergreenDisplayLinks {
  FakeEdidSink ddc_sink[kMaxOutputs];
  FakeDpcdSink dpcd;
  FakeEdidSink aux_edid;
  FakeExpander expander;
  // The AUX channels: the DisplayPort's by default; the tests add a bridge's.
  FakeDpcdSink* aux_of[kMaxOutputs] = {};
  FakeEdidSink* aux_i2c_of[kMaxOutputs] = {};
  uint32_t routed_output = kMaxOutputs;   // the output whose router line is the expander
  Links() {
    aux_of[kDp] = &dpcd;
    aux_i2c_of[kDp] = &aux_edid;
  }
  II2cBus* ddc(uint32_t output) override { return output < kMaxOutputs ? &ddc_sink[output] : nullptr; }
  IDpcdAux* aux(uint32_t output) override { return output < kMaxOutputs ? aux_of[output] : nullptr; }
  II2cBus* aux_i2c(uint32_t output) override { return output < kMaxOutputs ? aux_i2c_of[output] : nullptr; }
  II2cBus* router(uint32_t output) override { return output == routed_output ? &expander : nullptr; }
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
  FakeAmdEvergreenGpu gpu;
  FakeAmdRadeonAtom atom;
  DmaArena arena{8u << 20};
  Links links;
  std::vector<uint8_t> bios;
  amd_atom::AmdAtomImage image;
  amd_atom::AtomDisplayPaths paths;
  AmdEvergreenOutputs outputs;
  AmdEvergreenKmsConfig config;

  explicit Rig(uint16_t device = 0x6898, const BoardOptions& board = BoardOptions()) : gpu(chip(device)), bios(evergreen_board_image(board)) {
    atom.table(cmd::kExternalEncoderControl, 2, 3);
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
    if (read_outputs(image, gpu.chip, BoardIds{device, 0, 0}, paths, &outputs) != OutputsStatus::Ok) ++g_failed;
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

DisplayTiming vga_timing_of(const std::vector<uint8_t>& e) {
  DisplayTiming list[8];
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
  // The DP VCO of the DCE6 audio DTO: Aruba's raw default display clock, 600 MHz below 539 MHz (none given included); none before DCE6.
  CHECK(r.config.dp_vco_10khz == 0);
  CHECK(dp_vco_of(chip(0x9900), 0) == 60000 && dp_vco_of(chip(0x9900), 53899) == 60000);
  CHECK(dp_vco_of(chip(0x9900), 53900) == 53900 && dp_vco_of(chip(0x9900), 62500) == 62500 && dp_vco_of(chip(0x9900), 80000) == 80000);
  CHECK(dp_vco_of(chip(0x6738), 60000) == 0 && dp_vco_of(chip(0x6718), 0) == 0 && dp_vco_of(chip(0x68E0), 60000) == 0);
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
  // An output behind a router without an I2C record is not driven.
  AmdEvergreenOutputs routed = r.outputs;
  routed.outputs[kHdmi].router = true;
  AmdEvergreenKms other(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, routed, r.config);
  r.plug(1, true);
  CHECK(other.detect(kHdmi, true) && other.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::Unsupported);
  CHECK(r.links.expander.transfers == 0);
  // A usable router: its DDC path (pins 0x03, state 0x01) before the EDID read, its clock/data path (pins 0x0C, state 0x04) in the
  // mode set's prepare; the pins become outputs (direction bits cleared), the other bits are kept.
  amd_radeon::DdcRouter router;
  router.valid = true, router.address = 0x20;
  router.ddc_valid = true, router.ddc_mux_pins = 0x03, router.ddc_mux_state = 0x01;
  router.cd_valid = true, router.cd_mux_pins = 0x0C, router.cd_mux_state = 0x04;
  routed.outputs[kHdmi].ddc_router = router;
  routed.outputs[kHdmi].router_lines.valid = true;
  CHECK(routed.outputs[kHdmi].router_usable() && routed.outputs[kHdmi].drivable());
  r.links.routed_output = kHdmi;
  r.links.expander.regs[1] = 0xF0;
  {
    AmdEvergreenKms routed_kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, routed, r.config);
    const uint32_t edid_reads = r.links.ddc_sink[kHdmi].transfers;
    CHECK(routed_kms.detect(kHdmi, true) && routed_kms.router_errors() == 0);
    CHECK(r.links.expander.regs[3] == 0xFC && r.links.expander.regs[1] == 0xF1 && r.links.ddc_sink[kHdmi].transfers > edid_reads);
    CHECK(routed_kms.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::Ok);
    CHECK(r.links.expander.regs[3] == 0xF0 && r.links.expander.regs[1] == 0xF5);
    routed_kms.shutdown();
  }
  {
    // Without a clock/data record the mode set leaves the router alone.
    AmdEvergreenOutputs ddc_only = routed;
    ddc_only.outputs[kHdmi].ddc_router.cd_valid = false;
    AmdEvergreenKms routed_kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, ddc_only, r.config);
    CHECK(routed_kms.detect(kHdmi, true));
    const uint32_t before = r.links.expander.transfers;
    CHECK(routed_kms.set_mode(kHdmi, 0, m, surface(1920, 1080)) == KmsStatus::Ok && r.links.expander.transfers == before);
    routed_kms.shutdown();
  }
  {
    // The router does not answer: the DDC read is skipped (the pin still says a sink is there), the error counted, and the mode set's
    // prepare fails.
    r.links.expander.present = false;
    AmdEvergreenKms routed_kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, routed, r.config);
    const uint32_t edid_reads = r.links.ddc_sink[kHdmi].transfers;
    CHECK(routed_kms.detect(kHdmi, true) && routed_kms.router_errors() == 1 && r.links.ddc_sink[kHdmi].transfers == edid_reads);
    CHECK(routed_kms.set_mode(kHdmi, 0, m, surface(1920, 1080)) != KmsStatus::Ok);
    // No router line at all for a usable router: the same.
    r.links.expander.present = true;
    r.links.routed_output = kMaxOutputs;
    CHECK(routed_kms.detect(kHdmi, true) && routed_kms.router_errors() == 2);
    routed_kms.shutdown();
  }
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

// The runs of ExternalEncoderControl with one action (byte 3 of the 2.3 form).
std::vector<FakeAmdRadeonAtom::Run> external_runs(const FakeAmdRadeonAtom& atom, uint32_t action) {
  std::vector<FakeAmdRadeonAtom::Run> v;
  for (const auto& run : atom.of(cmd::kExternalEncoderControl))
    if (FakeAmdRadeonAtom::u8(run, 3) == action) v.push_back(run);
  return v;
}
int first_action(const FakeAmdRadeonAtom& atom, uint32_t index, uint32_t action, size_t from = 0) {
  for (size_t i = from; i < atom.runs.size(); ++i)
    if (atom.runs[i].index == index && FakeAmdRadeonAtom::u8(atom.runs[i], 3) == action) return static_cast<int>(i);
  return -1;
}
int last_action(const FakeAmdRadeonAtom& atom, uint32_t index, uint32_t action) {
  for (size_t i = atom.runs.size(); i > 0; --i)
    if (atom.runs[i - 1].index == index && FakeAmdRadeonAtom::u8(atom.runs[i - 1], 3) == action) return static_cast<int>(i - 1);
  return -1;
}

// A bridge's DPCD 1.1 with the given rate code and lane count, its link status locked so that training succeeds.
void bridge_dpcd(FakeDpcdSink& d, uint8_t rate, uint8_t lanes) {
  d.dpcd[0x000] = 0x11;
  d.dpcd[0x001] = rate;
  d.dpcd[0x002] = static_cast<uint8_t>(0x80 | lanes);
  d.dpcd[0x003] = 0x00;
  d.dpcd[0x202] = 0x77;
  d.dpcd[0x203] = 0x77;
  d.dpcd[0x204] = 0x01;
}

std::vector<uint8_t> vga_edid() {
  EdidBuilder e(false);
  e.base_dtd(0, 65000, 1024, 24, 136, 320, 768, 3, 6, 38, false, false);
  return e.build();
}
std::vector<uint8_t> panel_edid() {
  EdidBuilder e;
  e.base_dtd(0, 76000, 1366, 48, 32, 194, 768, 3, 6, 32, false, false);
  return e.build();
}

// RadeonKmsCore 12.10-12.12, Platform 5 and AtomBios.md 12.8/12.10 on a Sumo (DCE4.1, the IGPs these bridges sit on) with the bridges
// board: a Nutmeg DP-to-VGA (one lane, its DPCD saying 1.62 Gbit/s) and a Travis DP-to-LVDS (two lanes at 2.7 Gbit/s).
void test_bridges() {
  namespace def = amd_radeon::atom::def;
  BoardOptions board;
  board.bridges = true;
  Rig r(0x9640, board);
  CHECK(r.outputs.count == 5 && r.outputs.outputs[kVga].bridge == OutputBridge::Nutmeg && r.outputs.outputs[kLvds].bridge == OutputBridge::Travis);
  FakeDpcdSink nutmeg, travis;
  FakeEdidSink vga_monitor, panel;
  bridge_dpcd(nutmeg, 0x06, 1);
  bridge_dpcd(travis, 0x0A, 2);
  vga_monitor.edid = vga_edid();
  panel.edid = panel_edid();
  r.links.aux_of[kVga] = &nutmeg, r.links.aux_i2c_of[kVga] = &vga_monitor;
  r.links.aux_of[kLvds] = &travis, r.links.aux_i2c_of[kLvds] = &panel;
  // The EDID reads each DDC_SETUP preceded, and the BIOS_0 bits the bridge's load detection reports.
  uint32_t monitor_reads_at_setup = 0xFFFF;
  uint32_t load_bits = 0;
  const uint32_t bios0 = amd_radeon::AmdRadeonBios::scratch_register(r.gpu.chip.radeon(), 0);
  uint32_t d3_at_disable = 0xFF;
  auto adjust = r.atom.answer;
  r.atom.answer = [&](uint32_t index, amd_radeon::AtomArgs& args, std::vector<uint8_t>& scratch) {
    adjust(index, args, scratch);
    if (index == cmd::kExternalEncoderControl && args.view()[3] == def::kExternalEncoderActionV3DdcSetup) {
      monitor_reads_at_setup = vga_monitor.transfers;
    }
    if (index == cmd::kExternalEncoderControl && args.view()[3] == def::kExternalEncoderActionV3DacloadDetection) {
      r.gpu.mmio.poke(bios0, load_bits);
    }
    if (index == cmd::kUNIPHYTransmitterControl && args.view()[3] == def::kAtomTransmitterActionDisable) {
      d3_at_disable = travis.dpcd[0x600];
    }
  };
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, r.outputs, r.config);
  kms.initialize();
  kms.set_clocks(WatermarkClocks{1000000, 725000}, WatermarkClocks{1000000, 725000});
  // Start-up: the ENCODER_INIT of both bridges with their connector ids (and the transmitter INIT of every DIG).
  const auto inits = external_runs(r.atom, def::kExternalEncoderActionV3EncoderInit);
  CHECK(inits.size() == 2);
  if (inits.size() == 2) {
    CHECK(FakeAmdRadeonAtom::u16(inits[0], 0) == r.outputs.outputs[kVga].connector_object_id);
    CHECK(FakeAmdRadeonAtom::u16(inits[1], 0) == r.outputs.outputs[kLvds].connector_object_id);
    CHECK(FakeAmdRadeonAtom::u8(inits[0], 2) == def::kExternalEncoderConfigV3Encoder1 && FakeAmdRadeonAtom::u8(inits[0], 4) == 0);
  }
  CHECK(count_runs(r.atom, cmd::kUNIPHYTransmitterControl) == 5);

  // The VGA monitor behind the Nutmeg: DDC_SETUP (2.7 Gbit/s, the one lane), then its EDID over the bridge's AUX; an analog sink.
  r.atom.runs.clear();
  CHECK(kms.detect(kVga, false) && kms.connected(kVga) && !kms.digital_sink(kVga));
  const auto setups = external_runs(r.atom, def::kExternalEncoderActionV3DdcSetup);
  CHECK(setups.size() == 1 && monitor_reads_at_setup == 0 && vga_monitor.transfers > 0);
  if (setups.size() == 1) {
    CHECK(FakeAmdRadeonAtom::u8(setups[0], 2) == (def::kExternalEncoderConfigV3Encoder1 | def::kExternalEncoderConfigV3Dplinkrate270ghz));
    CHECK(FakeAmdRadeonAtom::u8(setups[0], 4) == def::kAtomEncoderModeDp && FakeAmdRadeonAtom::u8(setups[0], 5) == 1);
  }
  CHECK(r.links.ddc_sink[kVga].transfers == 0);   // the GPIO DDC line is not the bridge's
  uint8_t edid[512];
  CHECK(kms.copy_edid(kVga, ByteView(edid, sizeof edid)) == 128);
  DisplayTiming modes[16];
  CHECK(kms.modes(kVga, ArrayView<DisplayTiming>(modes, 16)) == 1 && modes[0].hdisplay == 1024 && modes[0].clock_khz == 65000);
  // The Nutmeg runs at 2.7 Gbit/s whatever its DPCD says: one lane carries 90 MHz at 24 bits per pixel, so 1080p does not fit.
  CHECK(kms.check_mode(kVga, modes[0]) == ModeCheck::Ok && kms.check_mode(kVga, mode_1080p()) == ModeCheck::NoLink);
  // The mode set.
  r.atom.runs.clear();
  CHECK(kms.set_mode(kVga, 0, modes[0], surface(1024, 768)) == KmsStatus::Ok);
  CHECK(kms.last_link_trained() && kms.crtc_enabled(0));
  CHECK(nutmeg.dpcd[0x100] == 0x0A && nutmeg.dpcd[0x101] == 0x81);   // 2.7 Gbit/s, one lane, enhanced framing
  const auto select = r.atom.of(cmd::kSelectCRTCSource);
  CHECK(select.size() == 1 && !select.empty() && FakeAmdRadeonAtom::u8(select[0], 2) == def::kAtomEncoderModeCrt);
  const auto adjusts = r.atom.of(cmd::kAdjustDisplayPll);
  CHECK(!adjusts.empty() && FakeAmdRadeonAtom::u8(adjusts[0], 5) == 0x22 && FakeAmdRadeonAtom::u8(adjusts[0], 3) == def::kAtomEncoderModeDp);
  // DPMS on: DIG SETUP, SETUP_PANEL_MODE with internal DP1 (DPCD 0x00D bit 0 clear), the bridge's ENCODER_SETUP, the transmitter enable,
  // training, video on, the bridge's ENABLE last.
  const int dig_setup = first_action(r.atom, cmd::kDIGxEncoderControl, def::kAtomEncoderCmdSetup);
  const int panel_mode = first_action(r.atom, cmd::kDIGxEncoderControl, def::kAtomEncoderCmdSetupPanelMode);
  const int bridge_setup = first_action(r.atom, cmd::kExternalEncoderControl, def::kExternalEncoderActionV3EncoderSetup);
  const int enable = first_action(r.atom, cmd::kUNIPHYTransmitterControl, def::kAtomTransmitterActionEnable);
  const int bridge_on = last_action(r.atom, cmd::kExternalEncoderControl, def::kAtomEnable);
  CHECK(dig_setup >= 0 && panel_mode > dig_setup && bridge_setup > panel_mode && enable > bridge_setup && bridge_on > enable);
  CHECK(bridge_on == static_cast<int>(r.atom.runs.size()) - 1);
  if (panel_mode >= 0) CHECK(FakeAmdRadeonAtom::u8(r.atom.runs[static_cast<size_t>(panel_mode)], 4) == 0x11);
  if (bridge_on >= 0) {
    const auto& run = r.atom.runs[static_cast<size_t>(bridge_on)];
    CHECK(FakeAmdRadeonAtom::u16(run, 0) == 6500 && FakeAmdRadeonAtom::u8(run, 5) == 1 && FakeAmdRadeonAtom::u8(run, 6) == 2);
  }
  // Off: the bridge's DISABLE before the transmitter's; a VGA bridge takes D3 before the transmitter is off.
  r.atom.runs.clear();
  CHECK(kms.disable(0) == KmsStatus::Ok);
  const int bridge_off = first_action(r.atom, cmd::kExternalEncoderControl, def::kAtomDisable);
  const int tx_off = first_action(r.atom, cmd::kUNIPHYTransmitterControl, def::kAtomTransmitterActionDisable);
  CHECK(bridge_off >= 0 && tx_off > bridge_off && nutmeg.dpcd[0x600] == 2);
  // The eDP configuration bit set: internal DP2, and the alternate scrambler reset written for training.
  nutmeg.dpcd[0x00D] = 0x01;
  CHECK(kms.detect(kVga, true));
  r.atom.runs.clear();
  CHECK(kms.set_mode(kVga, 0, modes[0], surface(1024, 768)) == KmsStatus::Ok);
  const int dp2 = first_action(r.atom, cmd::kDIGxEncoderControl, def::kAtomEncoderCmdSetupPanelMode);
  CHECK(dp2 >= 0);
  if (dp2 >= 0) CHECK(FakeAmdRadeonAtom::u8(r.atom.runs[static_cast<size_t>(dp2)], 4) == 0x01);
  CHECK(nutmeg.dpcd[0x10A] == 1);
  CHECK(kms.disable(0) == KmsStatus::Ok);
  nutmeg.dpcd[0x00D] = 0;

  // No EDID behind the bridge: an unforced probe finds nothing (no load detection); a forced one asks the bridge's DACLOAD_DETECTION,
  // whose BIOS_0 CRT2 bits decide.
  vga_monitor.present = false;
  r.atom.runs.clear();
  CHECK(!kms.detect(kVga, false) && external_runs(r.atom, def::kExternalEncoderActionV3DacloadDetection).empty());
  load_bits = def::kAtomS0Crt2Mask;
  CHECK(kms.detect(kVga, true) && !kms.digital_sink(kVga) && external_runs(r.atom, def::kExternalEncoderActionV3DacloadDetection).size() == 1);
  CHECK(kms.modes(kVga, ArrayView<DisplayTiming>(modes, 16)) >= 1 && modes[0].hdisplay == 640);   // the fallback modes
  load_bits = def::kAtomS0Crt1Mask;   // another device's load
  CHECK(!kms.detect(kVga, true));
  vga_monitor.present = true;
  // A DDC_SETUP that fails: the read is skipped and counted.
  r.atom.runs.clear();
  r.atom.fail_run = 0;
  const uint32_t reads = vga_monitor.transfers;
  CHECK(!kms.detect(kVga, false) && kms.bridge_errors() == 1 && vga_monitor.transfers == reads);
  CHECK(kms.last_atom_error() == amd_radeon::AtomCall::Failed);
  r.atom.fail_run = -1;
  // A bridge whose AUX does not answer: the EDID is not there either, and no mode fits a link that cannot be known.
  nutmeg.present = false;
  vga_monitor.present = false;
  load_bits = def::kAtomS0Crt2Mask;
  CHECK(kms.detect(kVga, true) && kms.check_mode(kVga, fallback_timings()[0]) == ModeCheck::NoLink);
  CHECK(kms.set_mode(kVga, 0, fallback_timings()[0], surface(640, 480)) == KmsStatus::BadMode);
  nutmeg.present = true;
  vga_monitor.present = true;
  CHECK(kms.detect(kVga, true));

  // The panel behind the Travis: no BIOS panel, its EDID over the bridge's AUX.
  CHECK(kms.detect(kLvds, false) && kms.digital_sink(kLvds));
  CHECK(kms.modes(kLvds, ArrayView<DisplayTiming>(modes, 16)) == 1 && modes[0].hdisplay == 1366);
  r.atom.runs.clear();
  CHECK(kms.set_mode(kLvds, 1, modes[0], surface(1366, 768)) == KmsStatus::Ok && kms.last_link_trained());
  CHECK(travis.dpcd[0x100] == 0x06 && travis.dpcd[0x101] == 0x82);   // 76 MHz at 24 bits per pixel: two lanes at 1.62 Gbit/s
  const auto travis_select = r.atom.of(cmd::kSelectCRTCSource);
  CHECK(!travis_select.empty() && FakeAmdRadeonAtom::u8(travis_select[0], 2) == def::kAtomEncoderModeLvds);
  CHECK(last_action(r.atom, cmd::kExternalEncoderControl, def::kAtomEnable) >= 0);
  CHECK(first_action(r.atom, cmd::kUNIPHYTransmitterControl, def::kAtomTransmitterActionLcdBlon) >= 0);
  // Off: a Travis driving a panel before DCE5 takes D3 only after the transmitter is off.
  d3_at_disable = 0xFF;
  CHECK(kms.disable(1) == KmsStatus::Ok);
  CHECK(d3_at_disable == 1 && travis.dpcd[0x600] == 2);
  // A mode the bridge's link cannot carry (one lane at 1.62 Gbit/s carries 54 MHz).
  bridge_dpcd(travis, 0x06, 1);
  CHECK(kms.detect(kLvds, true));
  DisplayTiming fast = modes[0];
  fast.clock_khz = 120000;
  CHECK(kms.check_mode(kLvds, fast) == ModeCheck::NoLink);
  kms.shutdown();

  // ExternalEncoderControl 2.1 has no DDC_SETUP action: nothing runs and the EDID is read all the same.
  Rig old(0x9640, board);
  old.atom.table(cmd::kExternalEncoderControl, 2, 1);
  old.links.aux_of[kVga] = &nutmeg, old.links.aux_i2c_of[kVga] = &vga_monitor;
  AmdEvergreenKms k2(old.gpu.hw, old.atom, old.arena, old.image, old.links, nullptr, old.outputs, old.config);
  const uint32_t before = vga_monitor.transfers;
  CHECK(k2.detect(kVga, false) && vga_monitor.transfers > before && old.atom.of(cmd::kExternalEncoderControl).empty());
  // On a DCE4 discrete chip RadeonKmsCore runs no ENCODER_INIT or ENCODER_SETUP; DDC_SETUP and ENABLE still run.
  Rig cypress(0x6898, board);
  cypress.links.aux_of[kVga] = &nutmeg, cypress.links.aux_i2c_of[kVga] = &vga_monitor;
  AmdEvergreenKms k3(cypress.gpu.hw, cypress.atom, cypress.arena, cypress.image, cypress.links, nullptr, cypress.outputs, cypress.config);
  k3.initialize();
  k3.set_clocks(WatermarkClocks{1000000, 725000}, WatermarkClocks{1000000, 725000});
  CHECK(external_runs(cypress.atom, def::kExternalEncoderActionV3EncoderInit).empty());
  CHECK(k3.detect(kVga, false) && external_runs(cypress.atom, def::kExternalEncoderActionV3DdcSetup).size() == 1);
  CHECK(k3.set_mode(kVga, 0, vga_timing_of(vga_edid()), surface(1024, 768)) == KmsStatus::Ok);
  CHECK(external_runs(cypress.atom, def::kExternalEncoderActionV3EncoderSetup).empty() &&
        external_runs(cypress.atom, def::kAtomEnable).size() == 1);
  k3.shutdown();
  // A bridge ExternalEncoderControl cannot address is listed but refused.
  AmdEvergreenOutputs bad = r.outputs;
  bad.outputs[kVga].bridge_enum = 0;
  AmdEvergreenKms k4(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, bad, r.config);
  (void)k4.detect(kVga, true);
  CHECK(k4.set_mode(kVga, 0, fallback_timings()[0], surface(640, 480)) == KmsStatus::Unsupported);
}

// Another external encoder (not a DP bridge) on the HDMI path of a Cypress: the connector's own rules detect it, the encoder mode is
// the connector's, and the external encoder's ENABLE and DISABLE run in the DPMS order with the TMDS lanes.
void test_other_external_encoder() {
  namespace def = amd_radeon::atom::def;
  Rig r;
  AmdEvergreenOutputs outputs = r.outputs;
  outputs.outputs[kHdmi].bridge = OutputBridge::Other;
  outputs.outputs[kHdmi].bridge_encoder = 0x0E;
  outputs.outputs[kHdmi].bridge_enum = 2;
  AmdEvergreenKms kms(r.gpu.hw, r.atom, r.arena, r.image, r.links, nullptr, outputs, r.config);
  kms.initialize();
  kms.set_clocks(WatermarkClocks{1000000, 725000}, WatermarkClocks{1000000, 725000});
  r.plug(1, true);
  CHECK(kms.detect(kHdmi, true) && r.links.ddc_sink[kHdmi].transfers > 0);
  CHECK(external_runs(r.atom, def::kExternalEncoderActionV3DdcSetup).empty());
  r.atom.runs.clear();
  CHECK(kms.set_mode(kHdmi, 0, mode_1080p(), surface(1920, 1080)) == KmsStatus::Ok);
  const int on = last_action(r.atom, cmd::kExternalEncoderControl, def::kAtomEnable);
  CHECK(on >= 0 && on > first_action(r.atom, cmd::kUNIPHYTransmitterControl, def::kAtomTransmitterActionEnable));
  if (on >= 0) {
    const auto& run = r.atom.runs[static_cast<size_t>(on)];
    CHECK(FakeAmdRadeonAtom::u8(run, 2) == def::kExternalEncoderConfigV3Encoder2 && FakeAmdRadeonAtom::u8(run, 5) == 4);
    CHECK(FakeAmdRadeonAtom::u8(run, 4) == def::kAtomEncoderModeDvi && FakeAmdRadeonAtom::u16(run, 0) == 14850);
  }
  const auto adjusts = r.atom.of(cmd::kAdjustDisplayPll);
  CHECK(!adjusts.empty() && FakeAmdRadeonAtom::u8(adjusts[0], 5) == 0);   // not a DP bridge
  r.atom.runs.clear();
  CHECK(kms.disable(0) == KmsStatus::Ok && first_action(r.atom, cmd::kExternalEncoderControl, def::kAtomDisable) >= 0);
  kms.shutdown();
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
  test_bridges();
  test_other_external_encoder();
  if (g_failed) {
    printf("AmdEvergreenKmsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenKmsTest: all passed\n");
  return 0;
}
