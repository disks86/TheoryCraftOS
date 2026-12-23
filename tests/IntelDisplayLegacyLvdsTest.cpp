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

// The LVDS port (DisplayLegacy.md section 12.14) against the register model: which chips have the port and where, the dual channel
// rule (clock above 112999 kHz, the VBT, the firmware's B channel only when it lit the panel), the colour depth of the A3 pair, the
// pre-enable value on Gen3 (pipe B only, border without the fitter), Gen4 (dithering at 18 bpp), Ibex Peak and Cougar Point (pipe select
// 30:29), the firmware bits it keeps, and the sequences: PPS values written back before power on, LVDS_PORT_EN before the panel power,
// the backlight last, the reverse on disable, a panel that never reports on (port off again) or off (port off anyway).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

// PP_STATUS follows PP_CONTROL POWER_ON unless `stuck`.
static void model_pps(Rig& rig, uint64_t base, const bool* stuck = nullptr) {
  rig.mmio.define(base + 4).on_write([&rig, base, stuck](uint64_t v) {
    if (stuck && *stuck) return;
    rig.mmio.poke(base, (v & 1u) ? 0x80000008u : 0u);
  });
}

static void test_registers() {
  CHECK(lvds_register(make_chip(Platform::GM45, Pch::None, true))->offset == 0x61180);
  CHECK(lvds_register(make_chip(Platform::I830))->offset == 0x61180);
  CHECK(!lvds_register(make_chip(Platform::G45)) && !lvds_register(make_chip(Platform::I945G)));
  CHECK(lvds_register(make_chip(Platform::SandyBridge, Pch::CougarPoint))->offset == 0xE1180);
  CHECK(lvds_register(make_chip(Platform::Ironlake, Pch::IbexPeak))->offset == 0xE1180);
  CHECK(!lvds_register(make_chip(Platform::Haswell, Pch::LynxPointH)) && !lvds_register(make_chip(Platform::Valleyview)));
  Rig desktop(Platform::G45);
  IntelDisplayLegacyLvds none(desktop.io);
  LvdsSettings s;
  IntelDisplayLegacyPps pps(desktop.io, 0);
  CHECK(!none.exists() && !none.value(s) && none.pre_enable(s, nullptr) == DisplayStatus::WrongPlatform);
  CHECK(none.enable(pps, nullptr, 0) == DisplayStatus::WrongPlatform && none.disable(pps, nullptr) == DisplayStatus::WrongPlatform);
}

static void test_channels_and_depth() {
  Rig rig(Platform::GM45, Pch::None, true);
  rig.mmio.poke(0x61180, reg::kLvdsPortEn | reg::kLvdsB0b3PowerUp | reg::kLvdsClkbPowerUp | reg::kLvdsA3PowerUp | reg::kLvdsDetected);
  IntelDisplayLegacyLvds lit(rig.io);
  CHECK(lit.firmware_lit() && lit.firmware_bpp() == 24 && lit.detected());
  CHECK(lit.dual_channel(113000, 0));    // above 112999 kHz: dual whatever the VBT says
  CHECK(!lit.dual_channel(112999, 0));   // the VBT
  CHECK(lit.dual_channel(70000, 1) && lit.dual_channel(70000, -1));   // no VBT: the firmware's B channel
  Rig off(Platform::GM45, Pch::None, true);
  off.mmio.poke(0x61180, reg::kLvdsB0b3PowerUp | reg::kLvdsClkbPowerUp);   // B bits, but not lit
  IntelDisplayLegacyLvds dark(off.io);
  CHECK(!dark.firmware_lit() && dark.firmware_bpp() == 18 && !dark.dual_channel(70000, -1) && !dark.detected());
  Rig half(Platform::GM45, Pch::None, true);
  half.mmio.poke(0x61180, reg::kLvdsPortEn | reg::kLvdsB0b3PowerUp);   // clock B down: single
  IntelDisplayLegacyLvds h(half.io);
  CHECK(!h.dual_channel(70000, -1));
}

static void test_values() {
  {  // i945GM: pipe B only; border without the fitter; no dithering bit on Gen3.
    Rig rig(Platform::I945GM, Pch::None, true);
    rig.mmio.poke(0x61180, reg::kLvdsA3PowerUp | reg::kLvdsEnableDither | 0x00000800u);   // a firmware bit that is kept
    IntelDisplayLegacyLvds lvds(rig.io);
    LvdsSettings s;
    s.pipe = 0;
    CHECK(!lvds.value(s));
    s.pipe = 1;
    const uint32_t v = *lvds.value(s);
    CHECK(v == (reg::kLvdsPortEn | reg::kLvdsPipeSelMask | reg::kLvdsA0a2ClkaPowerUp | reg::kLvdsA3PowerUp | reg::kLvdsEnableDither | 0x800u |
                reg::kLvdsBorderEnable | reg::kLvdsHsyncPolarity | reg::kLvdsVsyncPolarity));
    s.panel_fitter = true;
    s.hsync_high = true;
    s.vsync_high = true;
    s.dual_channel = true;
    s.bpp = 18;
    CHECK(*lvds.value(s) == (reg::kLvdsPortEn | reg::kLvdsPipeSelMask | reg::kLvdsA0a2ClkaPowerUp | reg::kLvdsEnableDither | 0x800u |
                             reg::kLvdsB0b3PowerUp | reg::kLvdsClkbPowerUp));
    s.bpp = 16;
    CHECK(!lvds.value(s));
  }
  {  // GM45 pipe A: dithering follows the depth, the border is left as it was.
    Rig rig(Platform::GM45, Pch::None, true);
    rig.mmio.poke(0x61180, reg::kLvdsPipeSelMask | reg::kLvdsBorderEnable | reg::kLvdsB0b3PowerUp | reg::kLvdsClkbPowerUp);
    IntelDisplayLegacyLvds lvds(rig.io);
    LvdsSettings s;
    s.pipe = 0;
    s.hsync_high = s.vsync_high = true;
    CHECK(*lvds.value(s) == (reg::kLvdsPortEn | reg::kLvdsA0a2ClkaPowerUp | reg::kLvdsBorderEnable | reg::kLvdsEnableDither));   // 18 bpp
    s.bpp = 24;
    CHECK(*lvds.value(s) == (reg::kLvdsPortEn | reg::kLvdsA0a2ClkaPowerUp | reg::kLvdsBorderEnable | reg::kLvdsA3PowerUp));
    s.pipe = 2;
    CHECK(!lvds.value(s));
  }
  {  // Cougar Point: 30:29 pipe select, transcoder C allowed; Ibex Peak bit 30, two pipes.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
    IntelDisplayLegacyLvds lvds(rig.io);
    LvdsSettings s;
    s.pipe = 2;
    s.hsync_high = s.vsync_high = true;
    CHECK(*lvds.value(s) == (reg::kLvdsPortEn | reg::kLvdsA0a2ClkaPowerUp | (2u << 29)));
    Rig ibx(Platform::Ironlake, Pch::IbexPeak, true);
    IntelDisplayLegacyLvds il(ibx.io);
    CHECK(!il.value(s));
    s.pipe = 1;
    CHECK(*il.value(s) == (reg::kLvdsPortEn | reg::kLvdsA0a2ClkaPowerUp | reg::kLvdsPipeSelMask));
  }
}

static void test_sequences() {
  {  // GM45: pre-enable keeps the firmware PPS values; enable writes them back, then PORT_EN, POWER_ON, the backlight.
    Rig rig(Platform::GM45, Pch::None, true);
    model_pps(rig, 0x61200);
    rig.mmio.poke(0x61208, 0x01F40FA0);
    rig.mmio.poke(0x6120C, 0x01F40FA0);
    rig.mmio.poke(0x61210, 0x270F06);
    IntelDisplayLegacyLvds lvds(rig.io);
    IntelDisplayLegacyPps pps(rig.io, 0);
    IntelDisplayLegacyBacklight bl(rig.io, nullptr, {0, 2, 0});
    BacklightSetup b;
    b.pipe = 1;
    b.clocks = {320000, 100000};
    CHECK(bl.setup(b) == DisplayStatus::Ok);
    CHECK(lvds.enable(pps, &bl, 100) == DisplayStatus::WrongState);
    LvdsSettings s;
    CHECK(lvds.pre_enable(s, &pps) == DisplayStatus::Ok);
    const uint32_t v = *lvds.value(s);
    CHECK(rig.mmio.writes_to(0x61180) == std::vector<uint64_t>{v} && rig.mmio.read_count(0x61180) >= 2);
    rig.mmio.clear_log();
    CHECK(lvds.enable(pps, &bl, 100) == DisplayStatus::Ok);
    CHECK(rig.mmio.wrote_in_order({{0x61180, v}, {0x61208, 0x01F40FA0}, {0x61210, 0x270F06}, {0x61204, 0xABCD0001}, {0x61254, 0x0F420064}}));
    CHECK((rig.mmio.peek(0x61250) & 0x80000000u) != 0);
    rig.mmio.clear_log();
    CHECK(lvds.disable(pps, &bl) == DisplayStatus::Ok);
    CHECK(rig.mmio.wrote_in_order({{0x61254, 0x0F420000}, {0x61204, 0xABCD0000}, {0x61180, v & ~reg::kLvdsPortEn}}));
    CHECK((rig.mmio.peek(0x61250) & 0x80000000u) == 0);
  }
  {  // A panel that never reports on: Timeout and the port turned off again. One that never reports off: the port goes off anyway.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint, true);
    bool stuck = true;
    model_pps(rig, 0xC7200, &stuck);
    IntelDisplayLegacyLvds lvds(rig.io);
    IntelDisplayLegacyPps pps(rig.io, 0);
    LvdsSettings s;
    s.pipe = 0;
    CHECK(lvds.pre_enable(s, &pps) == DisplayStatus::Ok);
    CHECK(lvds.enable(pps, nullptr, 0) == DisplayStatus::Timeout);
    CHECK((rig.mmio.peek(0xE1180) & reg::kLvdsPortEn) == 0 && rig.time.total_delay_us() >= IntelDisplayLegacyPps::kPanelOnTimeoutUs);
    stuck = false;
    CHECK(lvds.enable(pps, nullptr, 0) == DisplayStatus::Ok && (rig.mmio.peek(0xE1180) & reg::kLvdsPortEn) != 0);
    stuck = true;
    CHECK(lvds.disable(pps, nullptr) == DisplayStatus::Timeout && (rig.mmio.peek(0xE1180) & reg::kLvdsPortEn) == 0);
    s.pipe = 3;
    CHECK(lvds.pre_enable(s, &pps) == DisplayStatus::InvalidArgument);
  }
}

int main() {
  test_registers();
  test_channels_and_depth();
  test_values();
  test_sequences();
  if (g_failed) {
    printf("IntelDisplayLegacyLvdsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyLvdsTest: all passed\n");
  return 0;
}
