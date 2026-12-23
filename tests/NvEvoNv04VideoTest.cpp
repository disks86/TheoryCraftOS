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

// The NV04-style analog load detection (DisplayEvo.md 12.1.8) and video overlays (13.1, 13.2) of the NvEvo unit against the VGA port
// model: the NV04 blue-ramp sense with a monitor, without one, with a sense that drops half way, and with a display that never blanks
// (Timeout, everything restored); the NV17 test-point method for a VGA DAC and a TV DAC (each pin mask, component and SCART), the second
// DAC's register offset and POWERCTRL_4, the head flip when the routed head is off, the VBIOS test values, the TV GPIOs set and put back,
// and every register restored; the overlay sine approximation and colour words; PVIDEO double buffering with FORMAT last, the head
// choice, the downscale limits of NV10 and NV30, and the rejected frames; the NV04 overlay's scaler step, CSC offsets and update toggle.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoNv04.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Load.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Overlay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using nvevotest::FakeNvEvoBios;
using nvevotest::FakeNvEvoNv04;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoNv04Config config_of(uint32_t chipset, uint16_t pci) {
  NvEvoNv04Config c;
  const Optional<NvEvoChip> chip = nv_evo_identify_chipset(chipset);
  if (chip.has_value()) CHECK(nv_evo_nv04_config(chip.value(), pci, c) == NvEvoStatus::Ok);
  return c;
}

NvEvoChip chip_of(uint32_t chipset) { return nv_evo_identify_chipset(chipset).value(); }

struct Nv04Rig {
  FakeDriverTime time;
  FakeNvEvoNv04 fake{time, false};
  NvEvoNv04Vga vga{fake.bar0(), time, config_of(0x10, 0x0100)};
  FakeNvEvoBios bios;
  NvEvoGpio gpio{fake.bar0(), chip_of(0x10)};
  NvEvoNv04LoadDetect detect{vga, bios, gpio};

  Nv04Rig() {
    vga.set_locked(0, false);
    FakeNvEvoNv04::Head& h = fake.head(0);
    h.cr[0x17] = 0x43;
    h.cr[0x28] = 0x83;
    h.cr[0x1a] = 0xc4;
    h.sr[1] = 0x21;
    h.palette[0] = 0x11, h.palette[1] = 0x22, h.palette[2] = 0x33;
    fake.bar0().poke(0x6813c6, 0xff);
    fake.bar0().poke(nv04::kTestControl, 0x00010000);
    fake.bar0().poke(nv04::kGeneralControl, 0x00130130);
  }
  bool restored() {
    FakeNvEvoNv04::Head& h = fake.head(0);
    return h.cr[0x17] == 0x43 && h.cr[0x28] == 0x83 && h.cr[0x1a] == 0xc4 && h.sr[1] == 0x21 && h.palette[0] == 0x11 && h.palette[1] == 0x22 &&
           h.palette[2] == 0x33 && fake.bar0().peek(0x6813c6) == 0xff && fake.bar0().peek(nv04::kTestControl) == 0x00010000 &&
           fake.bar0().peek(nv04::kGeneralControl) == 0x00130130;
  }
};

void nv04_sense() {
  {
    Nv04Rig r;
    uint32_t lowest = 0xff;
    r.fake.sense = [&](uint8_t blue) {
      lowest = blue < lowest ? blue : lowest;
      return true;
    };
    bool present = false;
    CHECK(r.detect.detect_vga_sense(present) == NvEvoStatus::Ok && present && lowest == 8 && r.restored());
    // During the ramp: sync on, screen on, DAC powered, 8-bit palette and 75-ohm bits off with pixel mix, mask 0.
    CHECK(r.fake.bar0().wrote_in_order({{nv04::kTestControl, 0}, {0x6813c6, 0}, {nv04::kGeneralControl, 0x00000130}}));
    CHECK(r.fake.bar0().wrote_in_order({{0x6013d4, 0x17}, {0x6013d5, 0xc3}, {0x6013d4, 0x28}, {0x6013d5, 0x00}, {0x6013d4, 0x1a}, {0x6013d5, 0x04}}));
  }
  {
    Nv04Rig r;
    r.fake.sense = [](uint8_t blue) { return blue < 0x10; };   // the sense drops part way up the ramp: no monitor
    bool present = true;
    CHECK(r.detect.detect_vga_sense(present) == NvEvoStatus::Ok && !present && r.restored());
  }
  {
    Nv04Rig r;   // no sense at all
    bool present = true;
    CHECK(r.detect.detect_vga_sense(present) == NvEvoStatus::Ok && !present && r.restored());
  }
  {
    Nv04Rig r;
    r.fake.sense = [](uint8_t) { return true; };
    r.fake.blank_stuck = true;   // the display never blanks
    bool present = true;
    CHECK(r.detect.detect_vga_sense(present) == NvEvoStatus::Timeout && r.restored());
  }
}

struct Nv17Rig {
  FakeDriverTime time;
  FakeNvEvoNv04 fake{time, false};
  NvEvoNv04Vga vga{fake.bar0(), time, config_of(0x17, 0x0171)};
  FakeNvEvoBios bios;
  NvEvoGpio gpio{fake.bar0(), chip_of(0x17)};
  NvEvoNv04LoadDetect detect{vga, bios, gpio};
  uint32_t sense_bits = 0;   // what TEST_CONTROL of the DAC reports in bits 31:28 while a head's test point is on

  Nv17Rig() {
    vga.set_locked(0, false);
    vga.set_locked(1, false);
    for (const uint32_t dac : {0x680608u, 0x680670u}) {
      fake.bar0().define(dac).on_read([this](uint64_t v) -> uint64_t {
        const bool on = (fake.bar0().peek(0x680608) & nv04::test_control::kTestPoint) != 0 ||
                        (fake.bar0().peek(0x682608) & nv04::test_control::kTestPoint) != 0;
        return on ? (v & 0x0fffffffu) | sense_bits : v;
      });
    }
    fake.bar0().poke(0x680608, 0x00010000);
    fake.bar0().poke(0x680670, 0x00010000);
    fake.bar0().poke(0x682608, 0x00000000);
    fake.bar0().poke(0x680610, 0x12345678);
    fake.bar0().poke(0x682610, 0x0badf00d);
    fake.bar0().poke(0x68052c, 0x00000111);
    fake.bar0().poke(nv04::kPowerCtrl2, 0xffffffff);
    fake.bar0().poke(nv04::kPowerCtrl4, 0xffffffff);
    bios.gpio(1, gpio_function::kTvDac0, 0, 1);
  }
  bool restored() {
    return fake.bar0().peek(0x680608) == 0x00010000 && fake.bar0().peek(0x680670) == 0x00010000 && fake.bar0().peek(0x682608) == 0 &&
           fake.bar0().peek(0x680610) == 0x12345678 && fake.bar0().peek(0x682610) == 0x0badf00d && fake.bar0().peek(0x68052c) == 0x111 &&
           fake.bar0().peek(nv04::kPowerCtrl2) == 0xffffffff && fake.bar0().peek(nv04::kPowerCtrl4) == 0xffffffff;
  }
};

void nv17_test_point() {
  {
    Nv17Rig r;   // VGA DAC 0 with a monitor: bit 28 set; head 1 (DACCLK bit 8) is running
    r.sense_bits = 0x10000000;
    NvEvoNv04Sense s = NvEvoNv04Sense::None;
    CHECK(r.detect.detect_test_point(0, false, false, s) == NvEvoStatus::Ok && s == NvEvoNv04Sense::Present && r.restored());
    CHECK(r.fake.bar0().wrote_in_order({{0x680608, 0}, {nv04::kPowerCtrl2, 0xd7ffffff}, {0x68052c, 0x100}, {0x68052c, 0x101},
                                        {0x682610, 0x94050140}, {0x682608, 0x1000}}));
    CHECK(r.fake.bar0().writes_to(nv04::kPowerCtrl4).empty());
    // The TV GPIO went to VGA (0) and back (the line's original value).
    CHECK(!r.fake.bar0().writes_to(0x600818).empty());
  }
  {
    Nv17Rig r;   // no monitor
    NvEvoNv04Sense s = NvEvoNv04Sense::Present;
    CHECK(r.detect.detect_test_point(0, false, false, s) == NvEvoStatus::Ok && s == NvEvoNv04Sense::None && r.restored());
  }
  {
    Nv17Rig r;   // the routed head is off (CR1A 7:6 = 3): flip to head 0; second DAC: +0x68 and POWERCTRL_4
    r.fake.head(1).cr[0x1a] = 0xc0;
    r.sense_bits = 0x10000000;
    r.bios.dac_load_ = 0x155;
    NvEvoNv04Sense s;
    r.fake.bar0().poke(0x680594, 0x00000100);   // DACCLK of DAC 1 (0x68052c + 0x68): routed to head 1
    CHECK(r.detect.detect_test_point(1, false, false, s) == NvEvoStatus::Ok && s == NvEvoNv04Sense::Present);
    CHECK(r.fake.bar0().wrote_in_order({{0x680670, 0}, {nv04::kPowerCtrl4, 0xffffffcf}, {0x680594, 0x000}, {0x680594, 0x001},
                                        {0x680610, 0x80000000u | 0x155 | 0x155 << 10 | 0x155 << 20}}));
    CHECK(r.fake.bar0().peek(0x680594) == 0x100 && r.fake.bar0().peek(nv04::kPowerCtrl4) == 0xffffffff && r.fake.bar0().peek(0x680670) == 0x00010000);
  }
  // TV DAC: pin masks.
  struct Case {
    uint32_t bits;
    bool component;
    NvEvoNv04Sense want;
  };
  const Case cases[] = {{0x20000000, false, NvEvoNv04Sense::Composite}, {0x40000000, false, NvEvoNv04Sense::Composite},
                        {0xc0000000, false, NvEvoNv04Sense::SVideo},    {0xe0000000, true, NvEvoNv04Sense::Component},
                        {0xe0000000, false, NvEvoNv04Sense::Scart},     {0x00000000, false, NvEvoNv04Sense::None},
                        {0x80000000, false, NvEvoNv04Sense::None}};
  for (const Case& c : cases) {
    Nv17Rig r;
    r.sense_bits = c.bits;
    NvEvoNv04Sense s;
    CHECK(r.detect.detect_test_point(0, true, c.component, s) == NvEvoStatus::Ok && s == c.want && r.restored());
    CHECK(r.fake.bar0().wrote_in_order({{0x682610, 0x8a0280a0}}));
  }
  {
    Nv17Rig r;   // the VBIOS TV value
    r.bios.tv_dac_load_ = 0x90;
    NvEvoNv04Sense s;
    CHECK(r.detect.detect_test_point(0, true, false, s) == NvEvoStatus::Ok);
    CHECK(r.fake.bar0().wrote_in_order({{0x682610, 0x80000000u | 0x90 | 0x90 << 10 | 0x90 << 20}}));
  }
  {
    Nv17Rig r;
    NvEvoNv04Sense s;
    CHECK(r.detect.detect_test_point(2, false, false, s) == NvEvoStatus::BadArgument);
    r.fake.bar0().set_dead(true);
    CHECK(r.detect.detect_test_point(0, false, false, s) == NvEvoStatus::DeviceLost);
  }
  {
    // The test-point method needs the GeForce4-class display.
    FakeDriverTime time;
    FakeNvEvoNv04 fake(time, false);
    NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x11, 0x0110));
    FakeNvEvoBios bios;
    NvEvoGpio gpio(fake.bar0(), chip_of(0x11));
    NvEvoNv04LoadDetect d(vga, bios, gpio);
    NvEvoNv04Sense s;
    CHECK(d.detect_test_point(0, false, false, s) == NvEvoStatus::BadArgument && fake.bar0().write_count() == 0);
  }
  CHECK(nv_evo_nv17_tv_sense(0xe, true) == NvEvoNv04Sense::Component && nv_evo_nv17_tv_sense(0x6, false) == NvEvoNv04Sense::None);
}

void overlay_words() {
  CHECK(nv_evo_overlay_sin(90, 4096) == 4096 && nv_evo_overlay_sin(0, 4096) == 0 && nv_evo_overlay_sin(180, 4096) == 0);
  CHECK(nv_evo_overlay_sin(30, 4096) == 2048 && nv_evo_overlay_sin(270, 4096) == -4096 && nv_evo_overlay_sin(450, 4096) == 4096);
  CHECK(nv_evo_overlay_sin(210, 4096) == -2048);
  CHECK(nv_evo_pvideo_chrominance(4096, 0) == 0x00001000u && nv_evo_pvideo_chrominance(4096, 90) == 0x10000000u);
  CHECK(nv_evo_pvideo_chrominance(4096, 270) == 0xf0000000u && nv_evo_pvideo_chrominance(4096, 180) == 0x0000f000u);
  CHECK(nv_evo_pvideo_luminance(512, 4096) == 0x00001000u && nv_evo_pvideo_luminance(0, 0) == 0xfe000000u && nv_evo_pvideo_luminance(1024, 8191) == 0x02001fffu);
}

NvEvoOverlayFrame frame_720() {
  NvEvoOverlayFrame f;
  f.head = 1;
  f.offset = 0x400000;
  f.pitch = 1440;
  f.yuyv = true;
  f.src_width = 720, f.src_height = 480;
  f.dst_x = 100, f.dst_y = -20, f.dst_width = 1440, f.dst_height = 960;
  f.color_key = true, f.key = 0x01ff00ff;
  return f;
}

void pvideo() {
  drivertest::RegisterModel m("bar0", 0x1000000);
  m.poke(0x600860, 0x1010);
  m.poke(0x602860, 0x0000);
  NvEvoPvideo pv(m, config_of(0x17, 0x0171), 16u << 20);
  CHECK(pv.next_buffer() == 0);
  CHECK(pv.show(frame_720()) == NvEvoStatus::Ok);
  using namespace nv04::pvideo;
  CHECK(m.wrote_in_order({{kUvBase, 0}, {kUvLimit, 0xffffff}, {kBase, 0}, {kLimit, 0xffffff}, {kLuminance, 0x1000}, {kChrominance, 0x1000},
                          {kOffset, 0x400000}, {kSizeIn, 480u << 16 | 720}, {kPointIn, 0}, {kDsDx, 0x80000}, {kDtDy, 0x80000},
                          {kPointOut, 0xffecu << 16 | 100}, {kSizeOut, 960u << 16 | 1440}, {kColorKey, 0xff00ff},
                          {kFormat, 1440u | kFormatYuyv | kFormatColorKey}, {kStop, 0}, {kBuffer, 1}}));
  CHECK(m.writes_to(kUvOffset).empty());
  CHECK(m.peek(0x600860) == 0x0010 && m.peek(0x602860) == 0x1000);   // the overlay moved to head 1
  CHECK(pv.next_buffer() == 1);
  // The second frame goes to buffer 1: planar, BT.709, head 0.
  NvEvoOverlayFrame f = frame_720();
  f.head = 0, f.planar = true, f.bt709 = true, f.color_key = false, f.uv_offset = 0x500000, f.dst_width = 90, f.dst_height = 60;
  f.hue = 90, f.saturation = 2048, f.brightness = 600, f.contrast = 5000;
  m.clear_log();
  CHECK(pv.show(f) == NvEvoStatus::Ok);
  CHECK(m.wrote_in_order({{kUvOffset + 4, 0x500000}, {kLuminance + 4, 88u << 16 | 5000}, {kChrominance + 4, 2048u << 16},
                          {kDsDx + 4, (720u << 20) / 90}, {kFormat + 4, 1440u | kFormatPlanar | kFormatYuyv | kFormatBt709}, {kStop, 0}, {kBuffer, 0x10}}));
  CHECK(m.writes_to(kColorKey).empty() && m.peek(0x600860) == 0x1010 && m.peek(0x602860) == 0);
  // Limits: below src >> 3 before NV30; NV30+: src >> 1.
  f.dst_width = 89;
  CHECK(pv.show(f) == NvEvoStatus::BadArgument);
  NvEvoPvideo nv30(m, config_of(0x30, 0x0301), 16u << 20);
  f.head = 0, f.dst_width = 360, f.dst_height = 240;
  CHECK(nv30.show(f) == NvEvoStatus::Ok);
  f.dst_width = 359;
  CHECK(nv30.show(f) == NvEvoStatus::BadArgument);
  // Rejected frames.
  const auto bad = [&](void (*edit)(NvEvoOverlayFrame&)) {
    NvEvoOverlayFrame x = frame_720();
    edit(x);
    m.clear_log();
    return pv.show(x) == NvEvoStatus::BadArgument && m.write_count() == 0;
  };
  CHECK(bad([](NvEvoOverlayFrame& x) { x.head = 2; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.src_width = 0; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.planar = true, x.pitch = 1441; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.pitch = 0x10000; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.offset = (16u << 20) - 1440 * 479; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.planar = true, x.uv_offset = 16u << 20; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.hue = 360; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.brightness = 1025; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.saturation = 8192; }));
  NvEvoPvideo on_nv04(m, config_of(0x04, 0x0020), 16u << 20);
  NvEvoOverlayFrame h0 = frame_720();
  h0.head = 0;
  CHECK(on_nv04.show(h0) == NvEvoStatus::BadArgument);
  pv.hide();
  CHECK(m.peek(kStop) == 1);
}

void nv04_overlay() {
  drivertest::RegisterModel m("bar0", 0x1000000);
  NvEvoNv04Overlay ov(m, config_of(0x04, 0x0020));
  NvEvoOverlayFrame f;
  f.offset = 0x200000, f.pitch = 640, f.src_width = 320, f.src_height = 240;
  f.dst_x = 10, f.dst_y = 20, f.dst_width = 640, f.dst_height = 480;
  f.color_key = true, f.key = 0x1f, f.yuyv = true, f.nv04_brightness = 10;
  m.poke(nv04::ov04::kSuState, 0x5);
  CHECK(ov.show(f) == NvEvoStatus::Ok);
  using namespace nv04::ov04;
  CHECK(m.wrote_in_order({{kOeState, 0}, {kSuState, 0}, {kRmState, 0}, {kStepSize, 0x03fd03fe}, {kControlY, 1}, {kControlX, 0x111},
                          {kBuff0Start, 0x200000}, {kBuff0Pitch, 640}, {kWindowStart, 20u << 16 | 10}, {kWindowSize, 480u << 16 | 640},
                          {kFifoThreshold, 0x38}, {kFifoBurst, 3}, {kKey, 0x1f}, {kRedCsc, 0x5f}, {kGreenCsc, 0x48}, {kBlueCsc, 0x7f},
                          {kCscAdjust, 0}, {kOverlay, 0x111}, {kSuState, 0x10000}}));
  f.color_key = false, f.yuyv = false;
  CHECK(ov.show(f) == NvEvoStatus::Ok && m.peek(kOverlay) == 1);
  ov.hide();
  CHECK(m.peek(kOverlay) == 0 && m.peek(kOeState) == 0 && m.peek(kSuState) == 0 && m.peek(kRmState) == 0);
  const auto bad = [&](void (*edit)(NvEvoOverlayFrame&)) {
    NvEvoOverlayFrame x = f;
    edit(x);
    m.clear_log();
    return ov.show(x) == NvEvoStatus::BadArgument && m.write_count() == 0;
  };
  CHECK(bad([](NvEvoOverlayFrame& x) { x.dst_width = 300; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.planar = true; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.head = 1; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.src_height = 1; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.nv04_brightness = 0x6a; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.nv04_brightness = -0x3f; }));
  CHECK(bad([](NvEvoOverlayFrame& x) { x.dst_x = -1; }));
  NvEvoNv04Overlay on_nv10(m, config_of(0x10, 0x0100));
  CHECK(on_nv10.show(f) == NvEvoStatus::BadArgument);
}

}  // namespace

int main() {
  nv04_sense();
  nv17_test_point();
  overlay_words();
  pvideo();
  nv04_overlay();
  if (g_failed) {
    printf("NvEvoNv04VideoTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvEvoNv04VideoTest: all passed\n");
  return 0;
}
