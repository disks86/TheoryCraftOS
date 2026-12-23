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

// Vc4DisplayPixelValve against a register model of a pixel valve: the exact writes of 12.3 for progressive HDMI at two pixels per clock (BCM2711),
// interlaced VEC with odd field first (BCM2835, 525 lines) and without (BCM2711, 625 lines), BCM2712 HDMI, DSI1 with pixel repetition; the FIFO levels;
// refusals that write nothing; VIDEN off with its 1 ms poll and 20 ms wait (also when the bit never clears); the vblank interrupt; the handover check.
// Expected register values are worked out by hand from Vc4Display.md.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  RegisterModel regs{"pv", 0x100};
  FakeDriverTime time;
  Rig() { regs.define(reg::kPvIntstat).write_one_to_clear(); }
};

const PixelValveInfo& pv(Chip chip, const char* compatible) { return *pixel_valve_by_compatible(chip_info(chip), compatible); }

const DisplayMode k1080p{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false};
const DisplayMode kNtsc{13500, 720, 734, 798, 858, 480, 486, 492, 525, true, false};
const DisplayMode kPal{13500, 720, 732, 796, 864, 576, 581, 586, 625, true, false};

void hdmi_bcm2711() {
  Rig rig;
  PixelValve valve(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2"), rig.time);
  rig.regs.poke(reg::kPvControl, 1);   // running: the reset clears EN first
  CHECK(valve.configure(k1080p, Encoder::Hdmi0) == PvStatus::Ok);
  CHECK(rig.regs.wrote_exactly({
      {0x00, 0x0},                 // clear EN
      {0x00, 0x2},                 // set FIFO_CLR
      {0x0c, (74u << 16) | 22},    // HBP 148 / 2, HSYNC 44 / 2
      {0x10, (44u << 16) | 960},   // HFP 88 / 2, HACTIVE 1920 / 2
      {0x04, 0x2},                 // CONTINUOUS
      {0x08, 0},
      {0x14, (36u << 16) | 5},
      {0x18, (4u << 16) | 1080},
      {0x34, 8u << 2},             // RGB_PIXEL_MUX_MODE no swap
      {0x00, 0x06177002},          // FIFO_CLR, level 238 (46 low, 3 high), CLR_AT_START, TRIGGER_UNDERFLOW, WAIT_HSTART, CLK_SELECT 0
  }));
  CHECK(rig.regs.violations().empty());
  // Double-clocked modes: HDMI repeats pixels itself, so nothing changes.
  rig.regs.clear_log();
  DisplayMode doubled = k1080p;
  doubled.double_clock = true;
  CHECK(valve.configure(doubled, Encoder::Hdmi0) == PvStatus::Ok);
  CHECK(rig.regs.peek(0x10) == ((44u << 16) | 960) && reg::kPvControlPixelRep.take(static_cast<uint32_t>(rig.regs.peek(0))) == 0);
}

void vec_ntsc_bcm2835() {
  Rig rig;
  PixelValve valve(rig.regs, chip_info(Chip::Bcm2835), pv(Chip::Bcm2835, "brcm,bcm2835-pixelvalve2"), rig.time);
  CHECK(valve.configure(kNtsc, Encoder::Vec) == PvStatus::Ok);
  // Field values: vdisplay 240, vsync 243..246, vtotal 262: vbp 16, vsync 3, vfp 3; odd first: vfp_even 4; field delay 858 / 2 + 1 = 430.
  CHECK(rig.regs.wrote_exactly({
      {0x00, 0x0},
      {0x00, 0x2},
      {0x0c, (60u << 16) | 64},
      {0x10, (14u << 16) | 720},
      {0x1c, (16u << 16) | 3},
      {0x20, (4u << 16) | 240},
      {0x04, 0x32},                // CONTINUOUS | INTERLACE | ODD_FIRST
      {0x08, 430},
      {0x14, (16u << 16) | 3},
      {0x18, (3u << 16) | 240},
      {0x00, 0x0016f00a},          // level 45 (GEN4), CLK_SELECT 2 (VEC)
  }));
}

void vec_pal_bcm2711() {
  Rig rig;
  PixelValve valve(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve3"), rig.time);
  CHECK(valve.configure(kPal, Encoder::Vec) == PvStatus::Ok);
  // Field: 288, 290..293, 312: vbp 19 (+1 = 20 in VERTA), vsync 3, vfp 2; field delay 864 / 2 + 1 = 433.
  CHECK(rig.regs.peek(0x1c) == ((19u << 16) | 3) && rig.regs.peek(0x20) == ((2u << 16) | 288));
  CHECK(rig.regs.peek(0x14) == ((20u << 16) | 3) && rig.regs.peek(0x18) == ((2u << 16) | 288));
  CHECK(rig.regs.peek(0x04) == (0x12u | (433u << 6)));   // CONTINUOUS | INTERLACE | ODD_DELAY
  CHECK(rig.regs.writes_to(0x08).size() == 1 && rig.regs.peek(0x08) == 0);
  CHECK(rig.regs.peek(0x00) == (0x2u | (46u << 15) | 0x7000u | (2u << 2)));   // level 64 - 18, no high bits
}

void hdmi_bcm2712_and_dsi() {
  {
    Rig rig;
    PixelValve valve(rig.regs, chip_info(Chip::Bcm2712D0), pv(Chip::Bcm2712D0, "brcm,bcm2712-pixelvalve1"), rig.time);
    CHECK(valve.configure(k1080p, Encoder::Hdmi1) == PvStatus::Ok);
    CHECK(rig.regs.peek(0x04) == (0x2u | (1u << 29)));   // ODD_TIMING on GEN6
    CHECK(rig.regs.peek(0x94) == 0x111);
    CHECK(rig.regs.peek(0x0c) == ((148u << 16) | 44) && rig.regs.peek(0x10) == ((88u << 16) | 1920));
    CHECK(rig.regs.peek(0x00) == (0x2u | (46u << 15) | 0x7000u));
    CHECK(rig.regs.peek(0x34) == (8u << 2));
  }
  {
    Rig rig;
    PixelValve valve(rig.regs, chip_info(Chip::Bcm2835), pv(Chip::Bcm2835, "brcm,bcm2835-pixelvalve1"), rig.time);
    DisplayMode panel{25000, 800, 810, 820, 830, 480, 481, 482, 483, false, true};
    CHECK(valve.configure(panel, Encoder::Dsi1) == PvStatus::Ok);
    CHECK(rig.regs.peek(0x30) == 1600);                  // HACT_ACT = hdisplay * rep
    CHECK(rig.regs.peek(0x10) == ((20u << 16) | 1600));  // HFP and HACTIVE doubled
    CHECK(rig.regs.peek(0x04) == (0x2u | 0x8u));          // CONTINUOUS | DSI
    CHECK(rig.regs.peek(0x00) == (0x2u | (45u << 15) | (4u << 21) | (1u << 4) | 0x7000u));   // DSIV_24, PIXEL_REP 1, CLK_SELECT 0
    CHECK(rig.regs.writes_to(0x34).empty());              // no PV_MUX_CFG on GEN4
  }
  {
    // BCM2711 HDMI1 (output 5): level 32.
    Rig rig;
    PixelValve valve(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve4"), rig.time);
    CHECK(valve.configure(k1080p, Encoder::Hdmi1) == PvStatus::Ok);
    CHECK(rig.regs.peek(0x00) == (0x2u | (32u << 15) | 0x7000u));
  }
}

void levels() {
  const PixelValveInfo& pv0 = pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve0");
  CHECK(fifo_level(Generation::Gen5, pv0, reg::kPvControlFormatDsiv16) == 52);
  CHECK(fifo_level(Generation::Gen5, pv0, reg::kPvControlFormatDsic16) == 52);
  CHECK(fifo_level(Generation::Gen4, pv0, reg::kPvControlFormatDsiv18) == 50);
  CHECK(fifo_level(Generation::Gen4, pv0, reg::kPvControlFormat24) == 45);
  CHECK(fifo_level(Generation::Gen6, pv0, reg::kPvControlFormatDsiv24) == 46);
  CHECK(fifo_level_bits(Generation::Gen4, 0xff) == (0x3fu << 15));   // no high field on GEN4
  CHECK(fifo_level_bits(Generation::Gen5, 0xff) == ((0x3fu << 15) | (3u << 25)));
  CHECK(pv_format_for(Encoder::Dsi1) == reg::kPvControlFormatDsiv24 && pv_format_for(Encoder::Dsi0) == reg::kPvControlFormat24);
  const FieldTiming field = field_timing(kNtsc);
  CHECK(field.vdisplay == 240 && field.vtotal == 262);
  CHECK(pv_status_name(PvStatus::BadMode)[0] != '?');
}

void refusals() {
  Rig rig;
  PixelValve pv1(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve1"), rig.time);
  CHECK(pv1.configure(k1080p, Encoder::Smi) == PvStatus::Smi);
  PixelValve pv2(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2"), rig.time);
  CHECK(pv2.configure(k1080p, Encoder::Vec) == PvStatus::NoSuchEncoder);
  CHECK(pv2.configure(k1080p, Encoder::Hdmi1) == PvStatus::NoSuchEncoder);
  DisplayMode bad = k1080p;
  bad.hsync_start = 1900;   // before the end of the active area
  CHECK(pv2.configure(bad, Encoder::Hdmi0) == PvStatus::BadMode);
  bad = k1080p;
  bad.vtotal = 1000;
  CHECK(pv2.configure(bad, Encoder::Hdmi0) == PvStatus::BadMode);
  bad = DisplayMode{};
  CHECK(pv2.configure(bad, Encoder::Hdmi0) == PvStatus::BadMode);
  // A blanking wider than 16 bits.
  PixelValve pv0(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve0"), rig.time);
  bad = DisplayMode{1000, 100, 70000, 70010, 70020, 100, 101, 102, 103, false, false};
  CHECK(pv0.configure(bad, Encoder::Dpi) == PvStatus::BadMode);
  bad = DisplayMode{1000, 70000, 70001, 70002, 70003, 100, 101, 102, 103, false, false};
  CHECK(pv0.configure(bad, Encoder::Dpi) == PvStatus::BadMode);
  // An interlaced mode whose halved field values collapse out of order.
  bad = DisplayMode{1000, 100, 101, 102, 103, 3, 3, 3, 3, true, false};
  CHECK(pv0.configure(bad, Encoder::Dpi) == PvStatus::Ok);   // 1, 1, 1, 1 per field is still ordered
  rig.regs.clear_log();
  bad = DisplayMode{1000, 100, 101, 102, 103, 1, 1, 1, 1, true, false};   // field vdisplay 0
  CHECK(pv0.configure(bad, Encoder::Dpi) == PvStatus::BadMode);
  CHECK(rig.regs.write_count() == 0);
}

void start_stop() {
  {
    Rig rig;
    PixelValve valve(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2"), rig.time);
    rig.regs.poke(0x00, 0x06177002);
    valve.enable();
    CHECK(rig.regs.peek(0x00) == 0x06177003);
    rig.regs.poke(0x04, 0x2);
    valve.video_on();
    CHECK(rig.regs.peek(0x04) == 0x3);
    CHECK(valve.video_off());
    CHECK(rig.regs.peek(0x04) == 0x2);
    CHECK(rig.time.total_delay_us() == kAfterVideoOffUs);   // cleared at the first look, then the 20 ms
    valve.reset();
    CHECK(rig.regs.peek(0x00) == 0x06177002);
  }
  {
    // VIDEN never clears: the poll gives up after 1 ms and the 20 ms wait still follows.
    Rig rig;
    rig.regs.define(0x04).reset_value(0x3).read_only(0x1);
    PixelValve valve(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2"), rig.time);
    CHECK(!valve.video_off());
    CHECK(rig.time.total_delay_us() >= kVidenPollUs + kAfterVideoOffUs && rig.time.total_delay_us() < kVidenPollUs + kAfterVideoOffUs + 100);
  }
}

void interrupts_and_handover() {
  Rig rig;
  PixelValve valve(rig.regs, chip_info(Chip::Bcm2711), pv(Chip::Bcm2711, "brcm,bcm2711-pixelvalve2"), rig.time);
  valve.enable_vblank();
  CHECK(rig.regs.peek(reg::kPvInten) == 0x80);
  rig.regs.poke(reg::kPvIntstat, reg::kPvIntVfpStart | reg::kPvIntVfpEnd);
  rig.regs.clear_log();
  CHECK(valve.handle_interrupt());
  CHECK(rig.regs.wrote_exactly({{reg::kPvIntstat, reg::kPvIntVfpStart}}));
  CHECK(rig.regs.peek(reg::kPvIntstat) == reg::kPvIntVfpEnd);
  rig.regs.clear_log();
  CHECK(!valve.handle_interrupt() && rig.regs.write_count() == 0);
  valve.disable_vblank();
  CHECK(rig.regs.peek(reg::kPvInten) == 0);

  rig.regs.poke(0x00, 0x1);
  rig.regs.poke(0x04, 0x3);
  CHECK(valve.running_for_handover());
  rig.regs.poke(0x00, 0x1 | (1u << 2));   // CLK_SELECT 1: not HDMI
  CHECK(!valve.running_for_handover());
  rig.regs.poke(0x00, 0x1);
  rig.regs.poke(0x04, 0x2);
  CHECK(!valve.running_for_handover());
  rig.regs.poke(0x00, 0x0);
  rig.regs.poke(0x04, 0x3);
  CHECK(!valve.running_for_handover());
}

}  // namespace

int main() {
  hdmi_bcm2711();
  vec_ntsc_bcm2835();
  vec_pal_bcm2711();
  hdmi_bcm2712_and_dsi();
  levels();
  refusals();
  start_stop();
  interrupts_and_handover();
  if (g_failed) {
    printf("Vc4DisplayPixelValveTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayPixelValveTest: all passed\n");
  return 0;
}
