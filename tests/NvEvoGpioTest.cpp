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

// GPIO of the NvEvo unit (DisplayEvo.md 12.13, 14.5, VideoBios.md "GPIO registers" and "GPIO reset") against register models: the line
// fields of NV10, NV50/G94, GF119/GK104 and GA102 with the 0xd604 latch, sensing, functions with polarity, the reset to defaults in the
// NV50 and GF119 forms, the power check, the edge interrupts of every implementation, GSP-RM ownership and a dead device.
#include <stdio.h>
#include "FakeNvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::RegisterModel;
using nvevotest::FakeNvEvoBios;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

void counts() {
  RegisterModel bar("bar0", 0x1000000);
  CHECK(NvEvoGpio(bar, chip(0x04)).lines() == 0);
  CHECK(NvEvoGpio(bar, chip(0x20)).lines() == 14 && NvEvoGpio(bar, chip(0x20)).interrupt_lines() == 16);
  CHECK(NvEvoGpio(bar, chip(0x50)).lines() == 16 && NvEvoGpio(bar, chip(0x50)).interrupt_lines() == 16);
  CHECK(NvEvoGpio(bar, chip(0x94)).lines() == 32 && NvEvoGpio(bar, chip(0x94)).interrupt_lines() == 32);
  CHECK(NvEvoGpio(bar, chip(0x172)).lines() == 32);
  NvEvoGpio none(bar, chip(0x04));
  bool level = false;
  CHECK(none.drive(0, false, true) == NvEvoStatus::Unsupported);
  CHECK(none.sense(0, level) == NvEvoStatus::Unsupported);
  CHECK(none.init_interrupts() == NvEvoStatus::Unsupported);
  CHECK(bar.writes().empty());
  CHECK(gpio_function::hpd(0) == 0x07 && gpio_function::hpd(6) == 0x60 && gpio_function::hpd(7) == 0xff);
}

void nv10() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoGpio g(bar, chip(0x20));
  bar.poke(0x600818, 0xffffffffu & ~0x00110011u);
  // Line 1: 16-bit field at shift 16, mask 0x11: D in bit 4, value in bit 0.
  CHECK(g.drive(1, true, true) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x600818) == 0xffffffeeu);
  CHECK(g.drive(0, false, true) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x600818) == 0xffffffefu);
  // Line 5: 0x60081c, shift 12, mask 3: D bit 1, value bit 0.
  CHECK(g.drive(5, true, false) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x60081c) == 0x2000u);
  // Line 12: 0x600850, shift 8.
  CHECK(g.drive(12, false, true) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x600850) == 0x100u);
  CHECK(g.drive(14, false, true) == NvEvoStatus::BadArgument);
  // Sense: lines 0/1 bit 8 of the shifted field, others bit 2.
  bool level = false;
  bar.poke(0x600818, 0x01000000u);
  CHECK(g.sense(1, level) == NvEvoStatus::Ok && level);
  CHECK(g.sense(0, level) == NvEvoStatus::Ok && !level);
  bar.poke(0x600850, 0x400u);
  CHECK(g.sense(12, level) == NvEvoStatus::Ok && level);
  CHECK(g.sense(13, level) == NvEvoStatus::Ok && !level);
  FakeNvEvoBios bios;
  CHECK(g.reset(bios) == NvEvoStatus::Unsupported);
  // Interrupts: 0x1104 / 0x1144, lines 0-15.
  bar.define(0x1104).write_one_to_clear();
  CHECK(g.init_interrupts() == NvEvoStatus::Ok);
  CHECK(bar.writes_to(0x1144).back() == 0);
  CHECK(g.set_interrupt(3, true, true, true) == NvEvoStatus::Ok && bar.peek(0x1144) == 0x00080008u);
  CHECK(g.set_interrupt(16, true, false, true) == NvEvoStatus::BadArgument);
  bar.poke(0x1104, 0x00090009u);
  NvEvoGpioEvents ev;
  CHECK(g.service_interrupt(ev) == NvEvoStatus::Ok);
  CHECK(ev.rising == 0x8 && ev.falling == 0x8 && bar.peek(0x1104) == 0);   // line 0's edge was not enabled but is acknowledged
  CHECK(bar.writes_to(0x1104).back() == 0x00090009u);
}

void nv50_g94() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoGpio g(bar, chip(0x94));
  // Line 9: 0xe108 shift 4: bit 1 = output enable (!D), bit 0 = value.
  bar.poke(0xe108, 0xffffff0fu);
  CHECK(g.drive(9, false, true) == NvEvoStatus::Ok);
  CHECK(bar.peek(0xe108) == 0xffffff3fu);   // bits 5:4 = OE, high; bits 7:6 of the field (OUT_NEG and IN) untouched
  CHECK(g.drive(9, true, false) == NvEvoStatus::Ok);
  CHECK(bar.peek(0xe108) == 0xffffff0fu);
  // Lines 16-23 and 24-31 on G94.
  CHECK(g.drive(17, false, false) == NvEvoStatus::Ok && bar.peek(0xe280) == 0x20u);
  CHECK(g.drive(30, true, true) == NvEvoStatus::Ok && bar.peek(0xe284) == 0x01000000u);
  bool level = false;
  bar.poke(0xe284, 0x04000000u);
  CHECK(g.sense(30, level) == NvEvoStatus::Ok && level);
  CHECK(g.drive(32, false, false) == NvEvoStatus::BadArgument);
  // NV50: only 16 lines.
  NvEvoGpio n(bar, chip(0x50));
  CHECK(n.drive(16, false, false) == NvEvoStatus::BadArgument);
  CHECK(n.set_interrupt(16, true, false, true) == NvEvoStatus::BadArgument);

  // Reset, NV50 form: drive each used entry to its default, then the special-function masks.
  FakeNvEvoBios bios;
  bios.gpio(2, 0x01, 0x0, 0x1, true, 1, 0);    // panel power, default on: OE + 1; NVIO special
  bios.gpio(20, 0x09, 0x2, 0x1, false, 0, 1);  // fan, default off: input; SOR special at line 20 (0xe28c, bit 4)
  bios.gpio(7, 0xff, 0, 0, true, 1, 1);        // unused
  RegisterModel b2("bar0", 0x1000000);
  NvEvoGpio g2(b2, chip(0x94));
  CHECK(g2.reset(bios) == NvEvoStatus::Ok);
  CHECK(b2.peek(0xe104) == 0x300u);          // line 2: OE | 1
  CHECK(b2.peek(0xe280) == 0x0u);            // line 20: input, 0
  CHECK(b2.peek(0xe100) == 0x4u);            // line 2: unk0 in bit 2
  CHECK(b2.peek(0xe28c) == 0x00100000u);     // line 20: unk1 in bit 16 + 4
  CHECK(b2.writes_to(0xe104).size() == 1 && b2.writes_to(0xe100).size() == 1);   // the unused entry wrote nothing

  // Interrupts: 0xe054/0xe050 and (G94) 0xe074/0xe070.
  RegisterModel b3("bar0", 0x1000000);
  b3.define(0xe054).write_one_to_clear();
  b3.define(0xe074).write_one_to_clear();
  b3.poke(0xe054, 0x1);
  b3.poke(0xe074, 0x2);
  NvEvoGpio g3(b3, chip(0x94));
  CHECK(g3.init_interrupts() == NvEvoStatus::Ok);
  CHECK(b3.peek(0xe054) == 0 && b3.peek(0xe074) == 0 && b3.writes_to(0xe050).back() == 0 && b3.writes_to(0xe070).back() == 0);
  CHECK(g3.set_interrupt(17, false, true, true) == NvEvoStatus::Ok && b3.peek(0xe070) == 0x00020000u);
  CHECK(g3.set_interrupt(1, true, false, true) == NvEvoStatus::Ok && b3.peek(0xe050) == 0x2u);
  b3.poke(0xe054, 0x00010002u);
  b3.poke(0xe074, 0x00020000u);
  NvEvoGpioEvents ev;
  CHECK(g3.service_interrupt(ev) == NvEvoStatus::Ok);
  CHECK(ev.rising == 0x2 && ev.falling == (1u << 17) && ev.any());
  CHECK(g3.set_interrupt(17, false, true, false) == NvEvoStatus::Ok && b3.peek(0xe070) == 0);
}

void gf119_gk104_ga102() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoGpio g(bar, chip(0xd9));
  bar.poke(0xd610 + 5 * 4, 0x0000c0ffu);
  CHECK(g.drive(5, false, true) == NvEvoStatus::Ok);
  CHECK(bar.wrote_in_order({{0xd624, 0x0000f0ffu}, {0xd604, 1}}));   // OE bit 13, OUT bit 12, then the latch
  CHECK(g.drive(5, true, false) == NvEvoStatus::Ok && bar.peek(0xd624) == 0x0000c0ffu);
  bool level = false;
  bar.poke(0xd624, 0x4000u);
  CHECK(g.sense(5, level) == NvEvoStatus::Ok && level);

  // Reset, GF119 form: default, unk0 into the low byte, unk1 routes special input unk1 - 1 to the line.
  FakeNvEvoBios bios;
  bios.gpio(3, 0x01, 0x0, 0x1, true, 0x42, 0);
  bios.gpio(4, 0x07, 0x2, 0x3, false, 0x00, 5);
  RegisterModel b2("bar0", 0x1000000);
  b2.poke(0xd610 + 3 * 4, 0x55u);
  NvEvoGpio g2(b2, chip(0xd9));
  CHECK(g2.reset(bios) == NvEvoStatus::Ok);
  CHECK(b2.peek(0xd61c) == 0x3042u);         // OE | OUT, low byte unk0
  CHECK(b2.peek(0xd620) == 0x0u);            // input, 0
  CHECK(b2.peek(0xd740 + 4 * 4) == 4u);      // special input 4 = line 4
  // An input select past the 24 special inputs is refused, and the other entries are still reset.
  bios.gpio(6, 0x09, 0x0, 0x1, true, 0, 30);
  RegisterModel b3("bar0", 0x1000000);
  NvEvoGpio g3(b3, chip(0xd9));
  CHECK(g3.reset(bios) == NvEvoStatus::BadArgument);
  CHECK(b3.peek(0xd628) == 0x3000u && b3.peek(0xd61c) == 0x3042u);
  // An entry with a line past the block.
  FakeNvEvoBios bad;
  bad.gpio(40, 0x01, 0, 1);
  CHECK(g3.reset(bad) == NvEvoStatus::BadArgument);

  // GK104 interrupts: 0xdc00/0xdc08 and 0xdc80/0xdc88.
  RegisterModel b4("bar0", 0x1000000);
  b4.define(0xdc00).write_one_to_clear();
  b4.define(0xdc80).write_one_to_clear();
  NvEvoGpio g4(b4, chip(0xe4));
  CHECK(g4.init_interrupts() == NvEvoStatus::Ok);
  CHECK(g4.set_interrupt(20, true, true, true) == NvEvoStatus::Ok && b4.peek(0xdc88) == 0x00100010u);
  b4.poke(0xdc80, 0x00100000u);
  NvEvoGpioEvents ev;
  CHECK(g4.service_interrupt(ev) == NvEvoStatus::Ok && ev.falling == (1u << 20) && ev.rising == 0 && b4.peek(0xdc80) == 0);
  // GK104 lines are GF119-style.
  CHECK(g4.drive(31, false, false) == NvEvoStatus::Ok && b4.peek(0xd610 + 31 * 4) == 0x2000u);

  // GA102: lines at 0x021200, latch 0xd604; interrupts 0x021640/0x021648 and 0x02164c/0x021654.
  RegisterModel b5("bar0", 0x1000000);
  b5.define(0x021640).write_one_to_clear();
  b5.define(0x02164c).write_one_to_clear();
  NvEvoGpio g5(b5, chip(0x172));
  CHECK(g5.drive(2, false, true) == NvEvoStatus::Ok);
  CHECK(b5.wrote_in_order({{0x021208, 0x3000u}, {0xd604, 1}}));
  CHECK(g5.set_interrupt(2, true, false, true) == NvEvoStatus::Ok && b5.peek(0x021648) == 0x4u);
  CHECK(g5.set_interrupt(18, true, false, true) == NvEvoStatus::Ok && b5.peek(0x021654) == 0x4u);
  b5.poke(0x021640, 0x4u);
  b5.poke(0x02164c, 0x4u);
  CHECK(g5.service_interrupt(ev) == NvEvoStatus::Ok && ev.rising == ((1u << 2) | (1u << 18)));
  // Reset on GA102 writes the low byte of the GA102 line register.
  FakeNvEvoBios b;
  b.gpio(1, 0x01, 0, 1, true, 0x19);
  CHECK(g5.reset(b) == NvEvoStatus::Ok && b5.peek(0x021204) == 0x3019u);

  // TU102 under GSP-RM: the block is GSP-RM's.
  RegisterModel b6("bar0", 0x1000000);
  NvEvoGpio g6(b6, chip(0x162), true);
  CHECK(g6.drive(0, false, true) == NvEvoStatus::GspOwned);
  CHECK(g6.service_interrupt(ev) == NvEvoStatus::GspOwned);
  CHECK(g6.reset(b) == NvEvoStatus::GspOwned);
  CHECK(b6.writes().empty());
}

void functions() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoGpio g(bar, chip(0xd9));
  FakeNvEvoBios bios;
  bios.gpio(3, gpio_function::kPanelPower, 0x0, 0x1);          // active high output
  bios.gpio(4, gpio_function::kHpd0, 0x2, 0x3);                // an input, asserted when high
  bios.gpio(8, gpio_function::kPowerAlert, 0x2, 0x2);          // an input, asserted when low (log[1] bit 0 = 0)
  bios.gpio(9, gpio_function::kHpd0, 0x2, 0x3);                // a second HPD0 on another line
  NvEvoGpioEntry e;
  CHECK(NvEvoGpio::find(bios, gpio_function::kHpd0, NvEvoGpio::kAnyLine, e) == NvEvoStatus::Ok && e.line == 4);
  CHECK(NvEvoGpio::find(bios, gpio_function::kHpd0, 9, e) == NvEvoStatus::Ok && e.line == 9);
  CHECK(NvEvoGpio::find(bios, gpio_function::kHpd1, NvEvoGpio::kAnyLine, e) == NvEvoStatus::NotFound);
  CHECK(NvEvoGpio::find(bios, 0xff, NvEvoGpio::kAnyLine, e) == NvEvoStatus::BadArgument);
  CHECK(g.set(bios, gpio_function::kPanelPower, NvEvoGpio::kAnyLine, true) == NvEvoStatus::Ok && bar.peek(0xd61c) == 0x3000u);
  CHECK(g.set(bios, gpio_function::kPanelPower, NvEvoGpio::kAnyLine, false) == NvEvoStatus::Ok && bar.peek(0xd61c) == 0x2000u);
  CHECK(g.set(bios, gpio_function::kHpd1, NvEvoGpio::kAnyLine, false) == NvEvoStatus::NotFound);
  bool on = false;
  bar.poke(0xd620, 0x4000u);
  CHECK(g.get(bios, gpio_function::kHpd0, NvEvoGpio::kAnyLine, on) == NvEvoStatus::Ok && on);
  bar.poke(0xd620, 0);
  CHECK(g.get(bios, gpio_function::kHpd0, NvEvoGpio::kAnyLine, on) == NvEvoStatus::Ok && !on);
  // Power check: the alert line is active low.
  bool missing = true;
  bar.poke(0xd630, 0x4000u);
  CHECK(g.power_missing(bios, missing) == NvEvoStatus::Ok && !missing);
  bar.poke(0xd630, 0);
  CHECK(g.power_missing(bios, missing) == NvEvoStatus::Ok && missing);
  FakeNvEvoBios empty;
  CHECK(g.power_missing(empty, missing) == NvEvoStatus::Ok && !missing);
}

void dead() {
  RegisterModel bar("bar0", 0x1000000);
  NvEvoGpio g(bar, chip(0xe4));
  bar.set_dead(true);
  bool level = false;
  NvEvoGpioEvents ev;
  CHECK(g.sense(0, level) == NvEvoStatus::DeviceLost);
  CHECK(g.service_interrupt(ev) == NvEvoStatus::DeviceLost && !ev.any());
  CHECK(g.init_interrupts() == NvEvoStatus::DeviceLost);
  FakeNvEvoBios bios;
  bios.gpio(1, gpio_function::kPowerEvent, 0x2, 0x3);
  bool missing = false;
  CHECK(g.power_missing(bios, missing) == NvEvoStatus::DeviceLost);
  // Only the enable registers were written, never a status register with the all-ones value.
  for (const auto& w : bar.writes()) CHECK(w.offset != 0xdc00 && w.offset != 0xdc80);
}

}  // namespace

int main() {
  counts();
  nv10();
  nv50_g94();
  gf119_gk104_ga102();
  functions();
  dead();
  if (g_failed) {
    printf("NvEvoGpioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoGpioTest: all passed\n");
  return 0;
}
