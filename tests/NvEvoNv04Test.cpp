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

// The NV04-style display of the NvEvo unit (DisplayEvo.md 6.1, 6.2, 7.1, 12.1.1 to 12.1.7, 16) against the VGA port model of
// FakeNvEvoNv04.hpp: the chip facts, indexed access, the lock, head ownership with the NV11 quirk (taking and never taking), sequencer
// reset and VGA protect, the retrace wait (passing, stuck, dead), the PLL decode / encode of every register form with the write order,
// the reference clock and C51 rule, PLL_COEFF_SELECT, the NV11 VPLL check, the 12.1.2 timing values and encoding worked out by hand for
// 640x480 (plain, flat panel, interlaced, rejected modes), the FIFO arbitration of NV04, NV10, NV20 and C51 with hand-computed values and
// its failures, the inputs from the memory registers and from nForce PCI words, the state save and load (round trip, order rules, CR53
// only in retrace, failures still releasing the protect), DPMS, the cursor, and init / set_mode / fini.
#include <stdio.h>
#include <string.h>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoNv04.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Mode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Pll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04State.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"

using namespace hardware::nv_evo;
using drivertest::EventLog;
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
  CHECK(chip.has_value());
  if (chip.has_value()) CHECK(nv_evo_nv04_config(chip.value(), pci, c) == NvEvoStatus::Ok);
  return c;
}

NvEvoNv04Mode mode_640x480() {
  NvEvoNv04Mode m;
  m.clock_khz = 25175;
  m.hdisplay = 640, m.hsync_start = 656, m.hsync_end = 752, m.htotal = 800;
  m.vdisplay = 480, m.vsync_start = 490, m.vsync_end = 492, m.vtotal = 525;
  return m;
}

int64_t index_of_write(const drivertest::RegisterModel& m, uint64_t offset, uint64_t value) {
  const auto all = m.writes();
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return static_cast<int64_t>(i);
  return -1;
}

void config_facts() {
  NvEvoNv04Config c = config_of(0x04, 0x0020);
  CHECK(c.heads == 1 && !c.gf4 && !c.nv10() && c.pll == NvEvoNv04PllForm::Single);
  c = config_of(0x11, 0x0110);
  CHECK(c.heads == 2 && c.nv11 && !c.gf4 && c.dither_nv11() && !c.retrace_wait());
  c = config_of(0x17, 0x0171);
  CHECK(c.heads == 2 && c.gf4 && c.retrace_wait() && c.dither_nv11());
  c = config_of(0x20, 0x0201);
  CHECK(c.heads == 1 && !c.gf4);
  c = config_of(0x25, 0x0251);
  CHECK(c.gf4 && !c.retrace_wait() && c.nv20());
  CHECK(config_of(0x30, 0x0301).pll == NvEvoNv04PllForm::Folded && config_of(0x35, 0x0331).pll == NvEvoNv04PllForm::Folded);
  CHECK(config_of(0x31, 0x0311).pll == NvEvoNv04PllForm::TwoRegister && config_of(0x34, 0x0321).pll == NvEvoNv04PllForm::Single);
  CHECK(config_of(0x40, 0x0040).pll == NvEvoNv04PllForm::TwoRegister && config_of(0x4e, 0x0240).c51_fifo());
  CHECK(config_of(0x1a, 0x01a0).nforce() && config_of(0x1f, 0x01f0).nforce2());
  CHECK(config_of(0x43, 0x0140).vio_offset(1) == 0x2000 && config_of(0x17, 0x0171).vio_offset(1) == 0);
  // Not an NV04-style display.
  const Optional<NvEvoChip> nv50 = nv_evo_identify_chipset(0x50);
  NvEvoNv04Config bad;
  CHECK(nv50.has_value() && nv_evo_nv04_config(nv50.value(), 0, bad) == NvEvoStatus::BadArgument);
}

void vga_access() {
  FakeDriverTime time;
  EventLog log;
  FakeNvEvoNv04 fake(time, false, &log);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x17, 0x0171));
  // Locked: extended writes are dropped; unlocked they take.
  vga.set_crtc(0, 0x28, 0x03);
  CHECK(fake.locked_writes_dropped == 1 && fake.head(0).cr[0x28] == 0);
  vga.set_locked(0, false);
  CHECK(vga.lock_state(0) == 0x03);
  vga.set_crtc(0, 0x28, 0x03);
  CHECK(vga.crtc(0, 0x28) == 0x03);
  vga.update_crtc(0, 0x28, 0x80, 0xff);
  CHECK(fake.head(0).cr[0x28] == 0x83);
  // Heads have their own CRTC ports.
  vga.set_locked(1, false);
  vga.set_crtc(1, 0x28, 0x02);
  CHECK(fake.head(1).cr[0x28] == 0x02 && fake.head(0).cr[0x28] == 0x83);
  // CR58 file.
  vga.set_cr58(0, 5, 0xab);
  CHECK(fake.head(0).cr58[5] == 0xab && vga.cr58(0, 5) == 0xab);
  // Attribute registers: the input status read resets the flip-flop each time.
  fake.head(0).attr_data = true;   // a stray earlier write
  vga.set_attr(0, 0x10, 0x41, false);
  CHECK(fake.head(0).ar[0x10] == 0x41 && vga.attr(0, 0x10, false) == 0x41);
  vga.attr_display_on(0);
  CHECK(fake.head(0).attr_index == 0x20);
  // Palette round trip and single entries.
  uint8_t pal[768];
  for (uint32_t i = 0; i < 768; ++i) pal[i] = static_cast<uint8_t>(i * 7);
  CHECK(vga.write_palette(0, ArrayView<const uint8_t>(pal)) == NvEvoStatus::Ok);
  uint8_t back[768] = {};
  CHECK(vga.read_palette(0, ArrayView<uint8_t>(back)) == NvEvoStatus::Ok && memcmp(pal, back, 768) == 0);
  uint8_t small[10];
  CHECK(vga.read_palette(0, ArrayView<uint8_t>(small)) == NvEvoStatus::BadArgument);
  NvEvoNv04Rgb c;
  c.r = 1, c.g = 2, c.b = 3;
  vga.set_palette_entry(0, 9, c);
  const NvEvoNv04Rgb e = vga.palette_entry(0, 9);
  CHECK(e.r == 1 && e.g == 2 && e.b == 3 && fake.head(0).palette[27] == 1);
  // Head ownership: CR44 of head 0, and PRMVIO follows it before NV40.
  CHECK(vga.select_head(1) == NvEvoStatus::Ok && fake.head(0).cr[0x44] == 3);
  vga.set_seq(1, 0x04, 0x0e);
  CHECK(fake.head(1).sr[4] == 0x0e && fake.head(0).sr[4] == 0);
  CHECK(vga.select_head(0) == NvEvoStatus::Ok && fake.head(0).cr[0x44] == 0);
  CHECK(vga.select_head(2) == NvEvoStatus::BadArgument);
  // Sequencer reset around SR01, and VGA protect.
  log.clear();
  vga.set_screen_off(0, true);
  CHECK(log.in_order({"sr0.00=01", "sr0.01=20", "sr0.00=03"}));
  log.clear();
  vga.protect(0, true);
  CHECK(log.in_order({"sr0.00=01", "sr0.01=20"}) && !log.contains("sr0.00=03"));
  vga.protect(0, false);
  CHECK(log.in_order({"sr0.01=00", "sr0.00=03"}));
  log.clear();
  vga.protect(0, true);
  vga.protect(0, false, false);
  CHECK(!log.contains("sr0.01=00") && log.contains("sr0.00=03") && fake.head(0).sr[1] == 0x20);
  // A one-head chip has nothing to select.
  FakeNvEvoNv04 single(time, false);
  NvEvoNv04Vga one(single.bar0(), time, config_of(0x04, 0x0020));
  CHECK(one.select_head(0) == NvEvoStatus::Ok && one.select_head(1) == NvEvoStatus::BadArgument && single.bar0().write_count() == 0);
}

void nv11_owner() {
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, false);
  fake.nv11 = true;
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x11, 0x0110));
  vga.set_locked(0, false);   // CR2E is an extended register
  // The write takes on the second try; CR1F of both heads is read before each CR44 write, CR2E written twice.
  fake.owner_ignored_writes = 1;
  CHECK(vga.select_head(1) == NvEvoStatus::Ok && fake.head(0).cr[0x44] == 3);
  const auto w = fake.bar0().writes();
  uint32_t owner_writes = 0, dummies = 0;
  for (const auto& x : w) {
    owner_writes += x.offset == 0x6013d4 && x.value == 0x44;
    dummies += x.offset == 0x6013d4 && x.value == 0x2e;
  }
  CHECK(owner_writes == 4 && dummies == 4);   // two CR44 writes and two read-backs; CR2E twice per try
  CHECK(fake.bar0().read_count(0x6013d5) >= 4 && fake.bar0().read_count(0x6033d5) >= 2);
  // Never takes: Timeout after kOwnerTries.
  fake.owner_ignored_writes = 100;
  CHECK(vga.select_head(0) == NvEvoStatus::Timeout);
  // Tied heads read as 4 through 0x1084 bit 28.
  fake.owner_ignored_writes = 0;
  fake.bar0().poke(0x001084, 1u << 28);
  CHECK(vga.owner() == 4 && vga.select_head(0) == NvEvoStatus::Timeout);
}

void retrace() {
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, false);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x17, 0x0171));
  time.advance(1000);   // outside retrace: waits for the next one, then its end
  CHECK(vga.wait_vertical_retrace(0) == NvEvoStatus::Ok);
  const uint64_t phase = time.now_us() % fake.frame_us;
  CHECK(phase >= fake.retrace_us && phase < fake.retrace_us + 100);
  fake.retrace_stuck = true, fake.retrace_stuck_value = false;
  uint64_t before = time.now_us();
  CHECK(vga.wait_vertical_retrace(0) == NvEvoStatus::Timeout && time.now_us() - before >= NvEvoNv04Vga::kRetraceTimeoutUs);
  fake.retrace_stuck_value = true;   // starts but never ends
  before = time.now_us();
  CHECK(vga.wait_vertical_retrace(0) == NvEvoStatus::Timeout && time.now_us() - before >= NvEvoNv04Vga::kRetraceTimeoutUs);
  fake.bar0().set_dead(true);
  CHECK(vga.wait_vertical_retrace(0) == NvEvoStatus::DeviceLost);
}

void pll() {
  // Single register: M 13, N 212, log2P 2 from a 14.318 MHz crystal.
  const NvEvoNv04Config nv17 = config_of(0x17, 0x0171);
  NvEvoNv04PllRegisters regs;
  regs.coeff = 0x0002d40d;
  NvEvoNv04PllCoeffs c = nv_evo_nv04_pll_decode(nv17, NvEvoNv04PllId::Vpll1, regs);
  CHECK(c.m1 == 13 && c.n1 == 212 && c.log2p == 2 && !c.two_stage && c.m2 == 1 && c.n2 == 1);
  CHECK(nv_evo_nv04_pll_khz(c, 14318) == 58373);
  NvEvoNv04PllCoeffs zero;
  CHECK(nv_evo_nv04_pll_khz(zero, 14318) == 0);
  NvEvoNv04PllRegisters out;
  regs.coeff = 0xabc00000u;
  CHECK(nv_evo_nv04_pll_encode(nv17, NvEvoNv04PllId::Vpll1, c, regs, out) == NvEvoStatus::Ok && out.coeff == 0xabc2d40du);
  NvEvoNv04PllCoeffs two = c;
  two.two_stage = true, two.n2 = 4, two.m2 = 3;
  CHECK(nv_evo_nv04_pll_encode(nv17, NvEvoNv04PllId::Vpll1, two, regs, out) == NvEvoStatus::BadArgument);
  two.log2p = 8;
  CHECK(nv_evo_nv04_pll_encode(nv17, NvEvoNv04PllId::Vpll1, two, regs, out) == NvEvoStatus::BadArgument);
  // NV30 folded: M1 5, N1 0x40, P 1, M2 3, N2 0x15.
  const NvEvoNv04Config nv30 = config_of(0x30, 0x0301);
  regs = {};
  regs.coeff = 0x022940b5;
  c = nv_evo_nv04_pll_decode(nv30, NvEvoNv04PllId::Vpll1, regs);
  CHECK(c.m1 == 5 && c.n1 == 0x40 && c.log2p == 1 && c.two_stage && c.m2 == 3 && c.n2 == 0x15);
  CHECK(nv_evo_nv04_pll_khz(c, 27000) == 27000u * 0x40 * 0x15 / 15 / 2);
  regs.coeff = 0;
  CHECK(nv_evo_nv04_pll_encode(nv30, NvEvoNv04PllId::Vpll1, c, regs, out) == NvEvoStatus::Ok && out.coeff == 0x022940b5);
  c.m1 = 16;
  CHECK(nv_evo_nv04_pll_encode(nv30, NvEvoNv04PllId::Vpll1, c, regs, out) == NvEvoStatus::BadArgument);
  c.m1 = 5, c.n2 = 0x20;
  CHECK(nv_evo_nv04_pll_encode(nv30, NvEvoNv04PllId::Vpll1, c, regs, out) == NvEvoStatus::BadArgument);
  // Second stage off (bit 7 clear): one stage.
  regs.coeff = 0x00014005;
  CHECK(!nv_evo_nv04_pll_decode(nv30, NvEvoNv04PllId::Vpll1, regs).two_stage);
  // Two-register (NV40 0x40): second register with bit 31.
  const NvEvoNv04Config nv40 = config_of(0x40, 0x0040);
  regs = {};
  regs.coeff = 0x00011e0a, regs.coeff_b = 0x80000403;
  c = nv_evo_nv04_pll_decode(nv40, NvEvoNv04PllId::Vpll2, regs);
  CHECK(c.two_stage && c.m1 == 10 && c.n1 == 0x1e && c.m2 == 3 && c.n2 == 4 && c.log2p == 1);
  regs.coeff_b = 0x00000403;
  CHECK(!nv_evo_nv04_pll_decode(nv40, NvEvoNv04PllId::Vpll2, regs).two_stage);
  // Curie above 0x40: the 0x680580 flag forces one stage; encode sets or clears it and ORs 0x11f for one stage.
  const NvEvoNv04Config nv43 = config_of(0x43, 0x0140);
  regs.coeff_b = 0x80000403, regs.r580 = 0x100;
  CHECK(!nv_evo_nv04_pll_decode(nv43, NvEvoNv04PllId::Vpll1, regs).two_stage);
  CHECK(nv_evo_nv04_pll_decode(nv43, NvEvoNv04PllId::Vpll2, regs).two_stage);
  NvEvoNv04PllCoeffs one;
  one.m1 = 7, one.n1 = 100, one.log2p = 3;
  regs = {};
  regs.coeff_b = 0x12345678;
  CHECK(nv_evo_nv04_pll_encode(nv43, NvEvoNv04PllId::Vpll1, one, regs, out) == NvEvoStatus::Ok);
  CHECK(out.coeff == 0x00036407 && out.coeff_b == (0x12340000u | 0x80000000u | 0x11fu) && out.r580 == 0x100);
  NvEvoNv04PllCoeffs dual = one;
  dual.two_stage = true, dual.n2 = 5, dual.m2 = 2;
  regs.r580 = 0x10000100;
  CHECK(nv_evo_nv04_pll_encode(nv43, NvEvoNv04PllId::Vpll2, dual, regs, out) == NvEvoStatus::Ok);
  CHECK(out.coeff_b == (0x12340000u | 0x80000502u) && out.r580 == 0x100);
  // Register offsets.
  CHECK(nv_evo_nv04_pll_register_b(NvEvoNv04PllId::Vpll1) == 0x680578 && nv_evo_nv04_pll_register_b(NvEvoNv04PllId::Vpll2) == 0x68057c);
  CHECK(nv_evo_nv04_pll_register_b(NvEvoNv04PllId::Core) == 0x680570 && nv_evo_nv04_pll_register_b(NvEvoNv04PllId::Memory) == 0x680574);

  // Write order on Curie (0x43, VPLL2): 0xc040 bits 19:18 cleared, 0x680580, second, first, 0xc040 restored; no POWERCTRL_1 field.
  drivertest::RegisterModel m("bar0", 0x1000000);
  m.poke(0x00c040, 0xffffffff);
  NvEvoNv04PllRegisters target;
  target.coeff = 0x00011e0a, target.coeff_b = 0x80000403, target.r580 = 0;
  m.poke(0x680580, 0x10000000);
  nv_evo_nv04_pll_write(m, nv43, NvEvoNv04PllId::Vpll2, target);
  CHECK(m.wrote_exactly({{0x00c040, 0xfff3ffff}, {0x680580, 0}, {0x68057c, 0x80000403}, {0x680520, 0x00011e0a}, {0x00c040, 0xffffffff}}));
  // Unchanged: nothing written.
  m.clear_log();
  nv_evo_nv04_pll_write(m, nv43, NvEvoNv04PllId::Vpll2, target);
  CHECK(m.write_count() == 0);
  // NV34 (one register): the POWERCTRL_1 field of VPLL1 (bits 11:8) is 1 during the change.
  drivertest::RegisterModel m34("bar0", 0x1000000);
  m34.poke(0x001584, 0x00000f55);
  NvEvoNv04PllRegisters t34;
  t34.coeff = 0x0002d40d;
  nv_evo_nv04_pll_write(m34, config_of(0x34, 0x0321), NvEvoNv04PllId::Vpll1, t34);
  CHECK(m34.wrote_exactly({{0x001584, 0x00000155}, {0x680508, 0x0002d40d}, {0x001584, 0x00000f55}}));
  // NV11 (below 0x17): no power fields at all.
  drivertest::RegisterModel m11("bar0", 0x1000000);
  nv_evo_nv04_pll_write(m11, config_of(0x11, 0x0110), NvEvoNv04PllId::Core, t34);
  CHECK(m11.wrote_exactly({{0x680500, 0x0002d40d}}));

  // Crystal and reference clock.
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, true);
  constexpr uint32_t kStraps[4][2] = {{0, 13500}, {0x40, 14318}, {0x400000, 27000}, {0x400040, 25000}};
  for (const auto& s : kStraps) {
    fake.bar0().poke(0x101000, s[0] | 0x10);
    CHECK(nv_evo_nv04_crystal_khz(fake.bar0()) == s[1]);
  }
  NvEvoNv04Vga c51(fake.bar0(), time, config_of(0x4e, 0x0240));
  CHECK(nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll1, 0) == 25000);
  CHECK(nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll1, 27000) == 27000);
  fake.bar0().poke(0x680524, 0x20);
  fake.head(0).cr[0x27] = 0xa2;
  CHECK(nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll1, 27000) == 200000);
  CHECK(nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll2, 27000) == 27000);
  fake.head(0).cr[0x27] = 0xa3;
  CHECK(nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll1, 0) == 25000);
  fake.bar0().poke(0x680524, 0x80);
  CHECK(nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll2, 0) == 25000 && nv_evo_nv04_refclk_khz(c51, NvEvoNv04PllId::Vpll1, 0) == 25000);

  // PLL_COEFF_SELECT.
  CHECK(nv_evo_nv04_pll_select(nv17, 0xffffffff, 0) == 0x300f0f00u);
  CHECK(nv_evo_nv04_pll_select(nv43, 0, 1) == 0x20000804u);
  CHECK(nv_evo_nv04_pll_select(nv40, 0x00000004, 0) == 0x10000704u);
}

void nv11_vpll() {
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, false);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x11, 0x0110));
  FakeNvEvoBios bios;
  // No limits: NotFound, nothing written.
  CHECK(nv_evo_nv11_vpll_check(vga, bios) == NvEvoStatus::NotFound && fake.bar0().write_count() == 0);
  bios.has_vpll_limits_ = true;
  for (auto& l : bios.vpll_limits_) l.m1_min = 1, l.m1_max = 13, l.n1_min = 20, l.n1_max = 255, l.log2p_min = 0, l.log2p_max = 6;
  fake.bar0().poke(0x680508, 0x0002d40d);   // in range
  fake.bar0().poke(0x680520, 0x00ff0000);   // M 0, N 0, log2P 7: far outside
  CHECK(nv_evo_nv11_vpll_check(vga, bios) == NvEvoStatus::Ok);
  CHECK(fake.bar0().wrote_exactly({{0x680520, 0x00fe140d}}));
  // In range now: a second run writes nothing.
  fake.bar0().clear_log();
  CHECK(nv_evo_nv11_vpll_check(vga, bios) == NvEvoStatus::Ok && fake.bar0().write_count() == 0);
  // Other chips: nothing to do.
  NvEvoNv04Vga nv17(fake.bar0(), time, config_of(0x17, 0x0171));
  FakeNvEvoBios empty;
  CHECK(nv_evo_nv11_vpll_check(nv17, empty) == NvEvoStatus::Ok);
  // Limits checks.
  NvEvoNv04PllCoeffs in;
  in.m1 = 13, in.n1 = 20, in.log2p = 6;
  CHECK(nv_evo_nv04_pll_in_limits(in, bios.vpll_limits_[0]));
  in.n1 = 19;
  CHECK(!nv_evo_nv04_pll_in_limits(in, bios.vpll_limits_[0]));
}

void timing() {
  NvEvoNv04Timing t;
  CHECK(nv_evo_nv04_timing(mode_640x480(), false, t) == NvEvoStatus::Ok);
  CHECK(t.horiz_display == 79 && t.horiz_start == 83 && t.horiz_end == 95 && t.horiz_total == 95 && t.horiz_blank_start == 79 && t.horiz_blank_end == 99);
  CHECK(t.vert_display == 479 && t.vert_start == 489 && t.vert_end == 491 && t.vert_total == 523 && t.vert_blank_start == 479 && t.vert_blank_end == 524);
  NvEvoNv04HeadState s;
  CHECK(nv_evo_nv04_encode_timing(mode_640x480(), t, 2560, s) == NvEvoStatus::Ok);
  const uint8_t want[0x19] = {0x5f, 0x4f, 0x4f, 0x83, 0x53, 0x9f, 0x0b, 0x3e, 0x00, 0x40, 0, 0, 0, 0, 0, 0,
                              0xe9, 0x2b, 0xdf, 0x40, 0x00, 0xdf, 0x0c, 0x43, 0xff};
  CHECK(memcmp(s.cr, want, sizeof want) == 0);
  CHECK(s.cr[0x19] == 0x20 && s.cr[0x1a] == 0x04 && s.cr[0x25] == 0x10 && s.cr[0x2d] == 0x00 && s.cr[0x39] == 0xff && s.cr[0x41] == 0x00);
  CHECK(s.cr[0x42] == 0x00 && s.misc == 0xe3);
  const uint8_t sr[5] = {0, 0x21, 0x0f, 0, 0x0e};
  const uint8_t gr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
  CHECK(memcmp(s.sr, sr, 5) == 0 && memcmp(s.gr, gr, 9) == 0);
  CHECK(s.ar[0] == 0 && s.ar[15] == 15 && s.ar[0x10] == 0x01 && s.ar[0x12] == 0x0f && s.ar[0x14] == 0);
  // Misc output polarities.
  NvEvoNv04Mode m = mode_640x480();
  m.polarity_given = true, m.hsync_negative = true;
  CHECK(nv_evo_nv04_encode_timing(m, t, 2560, s) == NvEvoStatus::Ok && s.misc == 0x63);
  m.polarity_given = false, m.vdisplay = 350, m.vsync_start = 387, m.vsync_end = 389, m.vtotal = 449;
  NvEvoNv04Timing t2;
  CHECK(nv_evo_nv04_timing(m, false, t2) == NvEvoStatus::Ok && nv_evo_nv04_encode_timing(m, t2, 2560, s) == NvEvoStatus::Ok && s.misc == 0xa3);
  m.double_scan = true;   // 700 lines
  CHECK(nv_evo_nv04_encode_timing(m, t2, 2560, s) == NvEvoStatus::Ok && s.misc == 0xe3 && (s.cr[0x09] & 0x80) != 0);
  m = mode_640x480();
  m.hdisplay = 1280, m.hsync_start = 1328, m.hsync_end = 1440, m.htotal = 1688, m.vdisplay = 1024, m.vsync_start = 1025, m.vsync_end = 1028,
  m.vtotal = 1066, m.half_clock = true;
  CHECK(nv_evo_nv04_timing(m, false, t2) == NvEvoStatus::Ok && nv_evo_nv04_encode_timing(m, t2, 5120, s) == NvEvoStatus::Ok);
  CHECK(s.misc == 0x23 && s.sr[1] == 0x29 && s.cr[0x1a] == 0x00);
  // Pitch bits: 5120 / 8 = 0x280.
  CHECK(s.cr[0x13] == 0x80 && s.cr[0x19] == 0x40);
  // htotal 1688 / 8 - 5 = 206: bit 8 clear; a wide mode sets the CR2D bits: 2560 wide.
  m.hdisplay = 2560, m.hsync_start = 2608, m.hsync_end = 2640, m.htotal = 2720;
  m.vdisplay = 1600, m.vsync_start = 1603, m.vsync_end = 1609, m.vtotal = 1646;
  CHECK(nv_evo_nv04_timing(m, false, t2) == NvEvoStatus::Ok && nv_evo_nv04_encode_timing(m, t2, 20480, s) == NvEvoStatus::Ok);
  // horiz: display 319, start 327, total 335, blank start 319 (bit 8 set in all); vertical 1599, 1602, 1644: bit 10 set.
  // horizBlankEnd 339 has bit 6 set (CR25 bit 4).
  CHECK(s.cr[0x2d] == 0x0f && s.cr[0x25] == 0x1f && s.cr[0x41] == 0x00);
  CHECK(s.cr[0x42] == 0x40 && s.cr[0x13] == 0x00 && s.cr[0x19] == 0x40);   // 20480 / 8 = 0xa00
  // Flat panel override.
  CHECK(nv_evo_nv04_timing(mode_640x480(), true, t) == NvEvoStatus::Ok);
  CHECK(t.vert_start == 520 && t.vert_end == 521 && t.vert_blank_start == 520 && t.horiz_start == 90 && t.horiz_end == 93 && t.horiz_blank_end == 99);
  // Interlaced: vertTotal odd, CR39 the half line, CR2D bit 4.
  m = mode_640x480();
  m.vtotal = 526, m.interlaced = true;
  CHECK(nv_evo_nv04_timing(m, false, t) == NvEvoStatus::Ok && t.vert_total == 525);
  CHECK(nv_evo_nv04_encode_timing(m, t, 2560, s) == NvEvoStatus::Ok && s.cr[0x39] == ((95 / 2) & ~1) && (s.cr[0x2d] & 0x10) == 0);
  // Rejected modes and pitches.
  const auto bad = [](void (*edit)(NvEvoNv04Mode&)) {
    NvEvoNv04Mode x = mode_640x480();
    edit(x);
    NvEvoNv04Timing y;
    return nv_evo_nv04_timing(x, false, y) == NvEvoStatus::BadArgument;
  };
  CHECK(bad([](NvEvoNv04Mode& x) { x.clock_khz = 0; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.hdisplay = 4; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.hsync_start = 600; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.hsync_end = x.hsync_start; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.htotal = 700; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.vsync_end = 490; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.vtotal = 491; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.vdisplay = 2; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.hdisplay = 4096, x.hsync_start = 4100, x.hsync_end = 4200, x.htotal = 4400; }));
  CHECK(bad([](NvEvoNv04Mode& x) { x.vdisplay = 4096, x.vsync_start = 4097, x.vsync_end = 4098, x.vtotal = 4200; }));
  CHECK(nv_evo_nv04_encode_pitch(2561, s) == NvEvoStatus::BadArgument && nv_evo_nv04_encode_pitch(0, s) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_nv04_encode_pitch(32768, s) == NvEvoStatus::BadArgument && nv_evo_nv04_encode_pitch(32760, s) == NvEvoStatus::Ok);
}

void arbitration() {
  NvEvoNv04Arb a;
  // NV04, hand-computed (12.1.5): lwm 41 raised to 384, burst 128.
  NvEvoNv04ArbInput in;
  in.pclk_khz = 25175, in.mclk_khz = 100000, in.nvclk_khz = 90000, in.bpp = 16, in.cas = 2, in.page_miss = 4;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x04, 0x0020), in, a) == NvEvoStatus::Ok);
  CHECK(a.burst == 128 && a.lwm == 384 && a.cr1b == 3 && a.cr20 == 48 && a.cr47 == 0);
  // A drain the loop cannot satisfy: extra runs down to 0 and the last watermark is kept.
  in.pclk_khz = 400000, in.bpp = 32;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x04, 0x0020), in, a) == NvEvoStatus::Ok && a.lwm == 650 && a.cr20 == 81);
  // NV10, hand-computed: burst 212 -> 128, lwm 230.
  NvEvoNv04ArbInput n;
  n.pclk_khz = 65000, n.mclk_khz = 166000, n.nvclk_khz = 120000, n.bpp = 32, n.mem_type = 1, n.mem_width = 128, n.page_miss = 5;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x11, 0x0110), n, a) == NvEvoStatus::Ok);
  CHECK(a.burst == 128 && a.lwm == 230 && a.cr1b == 3 && a.cr20 == 28);
  // Two heads: the longer FIFO and doubled latency move the watermark up.
  n.two_heads = true;
  NvEvoNv04Arb b;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x11, 0x0110), n, b) == NvEvoStatus::Ok && b.lwm > a.lwm);
  // Memory slower than the scanout: rejected.
  n.mclk_khz = 10000;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x11, 0x0110), n, a) == NvEvoStatus::BadArgument);
  n.mclk_khz = 166000, n.bpp = 24;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x11, 0x0110), n, a) == NvEvoStatus::BadArgument);
  n.bpp = 32, n.nvclk_khz = 0;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x11, 0x0110), n, a) == NvEvoStatus::BadArgument);
  // NV20+: fixed; C51 / C512: burst 128 and watermark 0x480 as register values.
  NvEvoNv04ArbInput none;
  CHECK(nv_evo_nv04_arbitrate(config_of(0x25, 0x0251), none, a) == NvEvoStatus::Ok && a.cr1b == 4 && a.cr20 == 192 && a.cr47 == 0);
  CHECK(nv_evo_nv04_arbitrate(config_of(0x4e, 0x0240), none, a) == NvEvoStatus::Ok && a.cr1b == 0x80 && a.cr20 == 0x80 && a.cr47 == 0x04);
  CHECK(nv_evo_nv04_arbitrate(config_of(0x4c, 0x03d0), none, a) == NvEvoStatus::Ok && a.cr47 == 0x04);

  // Inputs from the registers (NV11): MPLL / NVPLL from a 14.318 MHz crystal, CFG0/CFG1, 128-bit.
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, false);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x11, 0x0110));
  fake.bar0().poke(0x101000, 0x40 | 0x10);
  fake.bar0().poke(0x680500, 0x0001780e);   // NVPLL: 14318 * 0x78 / 14 >> 1
  fake.bar0().poke(0x680504, 0x0001900e);   // MPLL: 14318 * 0x90 / 14 >> 1
  fake.bar0().poke(0x100200, 1);
  fake.bar0().poke(0x100204, 0x80000053);
  NvEvoNv04ArbInput got;
  CHECK(nv_evo_nv04_arb_inputs(vga, Optional<NvEvoNforceMemory>(), got) == NvEvoStatus::Ok);
  CHECK(got.nvclk_khz == 14318u * 0x78 / 14 / 2 && got.mclk_khz == 14318u * 0x90 / 14 / 2);
  CHECK(got.mem_type == 1 && got.mem_width == 128 && got.cas == 3 && got.page_miss == 6);
  fake.bar0().set_dead(true);
  CHECK(nv_evo_nv04_arb_inputs(vga, Optional<NvEvoNforceMemory>(), got) == NvEvoStatus::DeviceLost);
  fake.bar0().set_dead(false);
  // nForce: mclk = 400000 / P (P 0 means 4), the PCI type bit; nForce2: config 0x4c / 1000. Without the words: BadArgument.
  NvEvoNv04Vga nforce(fake.bar0(), time, config_of(0x1a, 0x01a0));
  CHECK(nv_evo_nv04_arb_inputs(nforce, Optional<NvEvoNforceMemory>(), got) == NvEvoStatus::BadArgument);
  NvEvoNforceMemory pci;
  pci.pci_0_3_6c = 0x0000, pci.pci_0_1_7c = 1u << 12;
  CHECK(nv_evo_nv04_arb_inputs(nforce, Optional<NvEvoNforceMemory>(pci), got) == NvEvoStatus::Ok);
  CHECK(got.mclk_khz == 100000 && got.mem_type == 1 && got.mem_width == 64 && got.cas == 3 && got.page_miss == 10);
  pci.pci_0_3_6c = 0x0500;
  CHECK(nv_evo_nv04_arb_inputs(nforce, Optional<NvEvoNforceMemory>(pci), got) == NvEvoStatus::Ok && got.mclk_khz == 80000);
  NvEvoNv04Vga nforce2(fake.bar0(), time, config_of(0x1f, 0x01f0));
  pci.pci_0_5_4c = 200000000, pci.pci_0_1_7c = 0;
  CHECK(nv_evo_nv04_arb_inputs(nforce2, Optional<NvEvoNforceMemory>(pci), got) == NvEvoStatus::Ok && got.mclk_khz == 200000 && got.mem_type == 0);
}

// Fills the model of an NV17 with recognisable values so a save sees them.
void seed(FakeNvEvoNv04& fake) {
  for (uint32_t h = 0; h < 2; ++h) {
    FakeNvEvoNv04::Head& hd = fake.head(h);
    for (uint32_t i = 0; i < 0xa0; ++i) hd.cr[i] = static_cast<uint8_t>(0x10 + i + h);
    hd.cr[0x44] = 0;
    hd.cr[0x11] = 0x8e;   // CR00-07 protected as a VBIOS leaves it
    for (uint32_t i = 0; i < 16; ++i) hd.cr58[i] = static_cast<uint8_t>(0xc0 + i + h);
    for (uint32_t i = 0; i < 0x15; ++i) hd.ar[i] = static_cast<uint8_t>(0x30 + i);
    for (uint32_t i = 0; i < 5; ++i) hd.sr[i] = static_cast<uint8_t>(0x01 + i * 2);
    hd.sr[1] = 0x01;
    for (uint32_t i = 0; i < 9; ++i) hd.gr[i] = static_cast<uint8_t>(0x50 + i);
    hd.misc = static_cast<uint8_t>(0x67 + h);
    for (uint32_t i = 0; i < 768; ++i) hd.palette[i] = static_cast<uint8_t>(i ^ h);
    const uint32_t o = h * 0x2000;
    fake.bar0().poke(0x600860 + o, 0x10 + h);
    fake.bar0().poke(0x600810 + o, 0x04010101);
    fake.bar0().poke(0x600804 + o, 2);
    fake.bar0().poke(0x600800 + o, 0x100000 * (h + 1));
    fake.bar0().poke(0x680600 + o, 0x00100130);
    fake.bar0().poke(0x680848 + o, 0x31110011 + h);
  }
  fake.bar0().poke(0x680508, 0x0002d40d);
  fake.bar0().poke(0x680520, 0x0001640d);
  fake.bar0().poke(0x68050c, 0x10000700);
}

void state_round_trip() {
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, false);
  fake.check_retrace = true;
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x17, 0x0171));
  NvEvoNv04StateIo io(vga, 64u << 20);
  FakeNvEvoBios bios;
  seed(fake);
  vga.set_locked(0, false);
  vga.set_locked(1, false);
  NvEvoNv04HeadState saved[2];
  for (uint32_t h = 0; h < 2; ++h) CHECK(io.save(h, saved[h]) == NvEvoStatus::Ok);
  CHECK(saved[1].cr[0x28] == 0x10 + 0x28 + 1 && saved[1].cr58[3] == 0xc4 && saved[1].ar[0x14] == 0x44 && saved[1].misc == 0x68);
  CHECK(saved[1].palette[5] == (5 ^ 1) && saved[1].engine_ctrl == 0x11 && saved[1].start == 0x200000 && saved[1].fp_tg_control == 0x31110012);
  CHECK(saved[0].vpll.coeff == 0x0002d40d && saved[1].vpll.coeff == 0x0001640d && saved[0].pll_select == 0x10000700 && saved[0].vpll_khz == 0);
  CHECK(saved[0].cr[0x11] == 0x8e);
  // Scramble the hardware, then load the saved state back.
  FakeNvEvoNv04::Head before = fake.head(1);
  for (uint32_t i = 0x19; i < 0xa0; ++i)
    if (i != 0x1f && i != 0x44) fake.head(1).cr[i] = 0;
  for (uint32_t i = 0; i < 0x19; ++i) fake.head(1).cr[i] = 0;
  memset(fake.head(1).palette, 0, 768);
  memset(fake.head(1).cr58, 0, 16);
  memset(fake.head(1).ar, 0, sizeof fake.head(1).ar);
  fake.head(1).misc = 0;
  fake.bar0().poke(0x602860, 0);
  fake.bar0().poke(0x680520, 0);
  fake.bar0().clear_log();
  time.advance(3000);   // not in retrace: the load must wait for it
  CHECK(io.load(1, saved[1], bios) == NvEvoStatus::Ok);
  CHECK(fake.retrace_violations == 0);
  const FakeNvEvoNv04::Head& after = fake.head(1);
  CHECK(memcmp(after.palette, before.palette, 768) == 0 && memcmp(after.cr58, before.cr58, 16) == 0);
  CHECK(memcmp(after.ar, before.ar, 0x15) == 0 && after.misc == before.misc && after.sr[1] == 0x01 && after.sr[0] == 0x03);
  bool crs = true;
  for (const uint32_t i : {0x00u, 0x07u, 0x11u, 0x18u, 0x19u, 0x1au, 0x1bu, 0x20u, 0x25u, 0x28u, 0x2du, 0x30u, 0x31u, 0x2fu, 0x33u, 0x39u, 0x3bu,
                           0x41u, 0x42u, 0x45u, 0x4bu, 0x52u, 0x53u, 0x54u, 0x59u, 0x5bu})
    crs = crs && after.cr[i] == before.cr[i];
  CHECK(crs && after.cr[0x47] == 0);   // CR47 is NV20+: neither saved nor loaded on an NV17
  CHECK(fake.bar0().peek(0x602860) == 0x11 && fake.bar0().peek(0x680520) == 0x0001640d && fake.bar0().peek(0x602800) == 0x200000);
  // Order rules: ENGINE_CTRL before CR33; the overlay stopped; CR11 unprotected before CR00 and restored after; START last of the
  // extended registers; PLL_COEFF_SELECT written; the head selected first.
  const int64_t engine = index_of_write(fake.bar0(), 0x602860, 0x11);
  const int64_t cr33 = index_of_write(fake.bar0(), 0x6033d4, 0x33);
  CHECK(engine >= 0 && cr33 > engine);
  CHECK(fake.bar0().wrote_in_order({{0x6013d4, 0x44}, {0x6013d5, 3}, {0x0c03c4, 0}, {0x0c03c5, 1}}));
  CHECK(fake.bar0().wrote_in_order({{0x008704, 1}, {0x008140, 0}, {0x008908, (64u << 20) - 1}, {0x001588, 0}}));
  CHECK(fake.bar0().wrote_in_order({{0x6033d4, 0x11}, {0x6033d5, 0x0e}, {0x6033d4, 0x00}, {0x6033d4, 0x11}, {0x6033d5, 0x8e}}));
  CHECK(fake.bar0().wrote_in_order({{0x68050c, 0x10000700}, {0x602800, 0x200000}, {0x6833c6, 0xff}}));
  CHECK(fake.bar0().violations().empty());

  // A computed state programs the VPLL through the VBIOS; its failure still ends the protect, and is returned.
  NvEvoNv04HeadState computed = saved[0];
  computed.vpll_khz = 65000;
  bios.vpll_status_ = NvEvoStatus::Timeout;
  fake.bar0().clear_log();
  CHECK(io.load(0, computed, bios) == NvEvoStatus::Timeout && bios.called("vpll head0 65000"));
  CHECK(fake.head(0).sr[0] == 0x03 && (fake.head(0).sr[1] & 0x20) == 0);
  // A retrace that never comes: Timeout, CR53/CR54/CR58 left alone, the protect ended.
  bios.vpll_status_ = NvEvoStatus::Ok;
  fake.retrace_stuck = true;
  fake.head(1).cr[0x53] = 0x77;
  CHECK(io.load(1, saved[1], bios) == NvEvoStatus::Timeout && fake.head(1).cr[0x53] == 0x77 && fake.head(1).sr[0] == 0x03);
  CHECK(fake.retrace_violations == 0);
  fake.retrace_stuck = false;
  // A saved state with the screen off keeps it off.
  NvEvoNv04HeadState off = saved[0];
  off.sr[1] = 0x21;
  CHECK(io.load(0, off, bios) == NvEvoStatus::Ok && fake.head(0).sr[1] == 0x21);
  // Bad head, dead device.
  CHECK(io.save(2, saved[0]) == NvEvoStatus::BadArgument && io.load(2, saved[0], bios) == NvEvoStatus::BadArgument);
  fake.bar0().set_dead(true);
  CHECK(io.save(0, saved[0]) == NvEvoStatus::DeviceLost);
}

void state_nv40_and_nv04() {
  // NV40: PRMVIO per head, the cursor fix-up after CR2F, CR85/CR86, the 0x680900 bit; two-register PLL with SEL_CLK.
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, true);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x40, 0x0040));
  NvEvoNv04StateIo io(vga, 256u << 20);
  FakeNvEvoBios bios;
  vga.set_locked(1, false);
  fake.head(1).cr[0x85] = 0x12;
  fake.bar0().poke(0x682300, 0x00400020);
  fake.bar0().poke(0x68057c, 0x80000203);
  fake.bar0().poke(0x680524, 0x55);
  fake.bar0().poke(0x682900, 0x10000);
  NvEvoNv04HeadState s;
  CHECK(io.save(1, s) == NvEvoStatus::Ok && s.cr[0x85] == 0x12 && s.vpll.coeff_b == 0x80000203 && s.sel_clk == 0x55 && s.r900 == 0x10000);
  fake.bar0().clear_log();
  CHECK(io.load(1, s, bios) == NvEvoStatus::Ok);
  CHECK(fake.bar0().wrote_in_order({{0x6033d4, 0x2f}, {0x682300, 0x00400020}}));
  CHECK(fake.bar0().wrote_in_order({{0x680524, 0x55}}) && fake.head(1).cr[0x85] == 0x12);
  CHECK(fake.bar0().wrote_in_order({{0x0c23c4, 0}, {0x0c23c5, 1}}));   // head 1's own sequencer
  // NV04: one head, none of the NV10+ registers.
  FakeNvEvoNv04 f04(time, false);
  NvEvoNv04Vga v04(f04.bar0(), time, config_of(0x04, 0x0020));
  NvEvoNv04StateIo io04(v04, 8u << 20);
  v04.set_locked(0, false);
  CHECK(io04.save(0, s) == NvEvoStatus::Ok);
  f04.bar0().clear_log();
  CHECK(io04.load(0, s, bios) == NvEvoStatus::Ok);
  bool none = true;
  for (const auto& w : f04.bar0().writes())
    none = none && w.offset != 0x680404 && w.offset != 0x600860 && w.offset != 0x008704 && w.offset != 0x680848 && !(w.offset == 0x6013d4 && w.value == 0x41);
  CHECK(none);
}

void dpms() {
  FakeDriverTime time;
  EventLog log;
  FakeNvEvoNv04 fake(time, false, &log);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x17, 0x0171));
  FakeNvEvoBios bios;
  NvEvoNv04Display display(vga, bios, 0);
  vga.set_locked(1, false);
  fake.head(1).cr[0x1a] = 0x04 | 0xc0;
  fake.head(1).cr[0x17] = 0x43;
  log.clear();
  const uint64_t t0 = time.now_us();
  CHECK(display.set_dpms(1, NvEvoDpms::Standby) == NvEvoStatus::Ok);
  CHECK(log.in_order({"cr0.44=03", "sr1.00=01", "sr1.01=20", "cr1.17=c3", "sr1.00=03", "cr1.1a=84"}));
  CHECK(time.now_us() - t0 == NvEvoNv04Display::kDpmsSettleUs);
  CHECK(display.set_dpms(1, NvEvoDpms::Suspend) == NvEvoStatus::Ok && fake.head(1).cr[0x1a] == 0x44 && (fake.head(1).sr[1] & 0x20) != 0);
  CHECK(display.set_dpms(1, NvEvoDpms::Off) == NvEvoStatus::Ok && fake.head(1).cr[0x1a] == 0xc4 && fake.head(1).cr[0x17] == 0x43);
  CHECK(display.set_dpms(1, NvEvoDpms::On) == NvEvoStatus::Ok && fake.head(1).cr[0x1a] == 0x04 && fake.head(1).cr[0x17] == 0xc3);
  CHECK((fake.head(1).sr[1] & 0x20) == 0 && fake.head(1).sr[0] == 0x03);
  CHECK(display.set_dpms(2, NvEvoDpms::On) == NvEvoStatus::BadArgument);
}

void cursor() {
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, true);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x43, 0x0140));
  FakeNvEvoBios bios;
  NvEvoNv04Display display(vga, bios, 0);
  vga.set_locked(0, false);
  fake.bar0().poke(0x680300, 0x00200010);
  CHECK(display.set_cursor(0, 0x01234800, true, false) == NvEvoStatus::Ok);
  CHECK(fake.head(0).cr[0x30] == 0x91 && fake.head(0).cr[0x31] == 0xa5 && fake.head(0).cr[0x2f] == 0x01);
  CHECK(fake.bar0().wrote_in_order({{0x6013d4, 0x30}, {0x6013d4, 0x31}, {0x6013d4, 0x2f}, {0x680300, 0x00200010}}));
  CHECK(display.set_cursor(0, 0x400, true, false) == NvEvoStatus::BadArgument);
  CHECK(display.set_cursor(0, 0x800, false, true) == NvEvoStatus::Ok && fake.head(0).cr[0x31] == 0x06 && fake.head(0).cr[0x30] == 0x80);
  fake.bar0().clear_log();
  CHECK(display.show_cursor(0, true) == NvEvoStatus::Ok && fake.head(0).cr[0x31] == 0x07);
  CHECK(fake.bar0().writes_to(0x680300).size() == 1);
  CHECK(display.move_cursor(0, -5, 300) == NvEvoStatus::Ok && fake.bar0().peek(0x680300) == 0x012cfffbu);
  CHECK(display.move_cursor(0, 40000, 0) == NvEvoStatus::BadArgument && display.move_cursor(3, 0, 0) == NvEvoStatus::BadArgument);
  // Before NV40 no fix-up write.
  FakeNvEvoNv04 f17(time, false);
  NvEvoNv04Vga v17(f17.bar0(), time, config_of(0x17, 0x0171));
  NvEvoNv04Display d17(v17, bios, 0);
  v17.set_locked(1, false);
  CHECK(d17.set_cursor(1, 0x10000, true, false) == NvEvoStatus::Ok && f17.bar0().writes_to(0x682300).empty());
  CHECK(f17.head(1).cr[0x31] == (0x20u << 2 | 1u));
}

void init_mode_fini() {
  FakeDriverTime time;
  FakeNvEvoNv04 fake(time, false);
  NvEvoNv04Vga vga(fake.bar0(), time, config_of(0x17, 0x0171));
  FakeNvEvoBios bios;
  NvEvoNv04Display display(vga, bios, 32u << 20);
  seed(fake);
  fake.head(0).cr[0x52] = 0x20;
  fake.head(1).cr[0x52] = 0x50;
  fake.head(0).cr[0x4b] = 0x01;
  fake.head(1).cr[0x4b] = 0x02;
  NvEvoNv04ModeRequest q;
  NvEvoNv04HeadState current;
  CHECK(display.set_mode(q, current) == NvEvoStatus::BadArgument);   // before init
  CHECK(display.fini() == NvEvoStatus::BadArgument);
  CHECK(display.init() == NvEvoStatus::Ok && display.initialized());
  CHECK(!fake.head(0).locked && !fake.head(1).locked && fake.head(0).cr[0x44] == 0);
  CHECK(display.saved(1).cr[0x52] == 0x50 && display.saved(0).palette[7] == 7);

  // Mode set on head 1, TMDS, 1024x768 at 24 bpp.
  q.head = 1;
  q.mode.clock_khz = 65000;
  q.mode.hdisplay = 1024, q.mode.hsync_start = 1048, q.mode.hsync_end = 1184, q.mode.htotal = 1344;
  q.mode.vdisplay = 768, q.mode.vsync_start = 771, q.mode.vsync_end = 777, q.mode.vtotal = 806;
  q.output = NvEvoNv04Output::Tmds;
  q.fb_offset = 0x100003, q.pitch = 4096, q.depth = 24, q.x = 8, q.y = 2;
  q.arb.cr1b = 4, q.arb.cr20 = 0xc0;
  CHECK(display.set_mode(q, current) == NvEvoStatus::Ok);
  CHECK(bios.called("vpll head1 65000"));
  CHECK(fake.head(1).cr[0x28] == 0x83 && fake.head(1).cr[0x3b] == 0x88 && fake.head(1).cr[0x52] == 0x20 && fake.head(1).cr[0x4b] == 0x02);
  CHECK(fake.head(1).cr[0x59] == 0 && fake.head(1).cr[0x1b] == 4 && fake.head(1).cr[0x20] == 0xc0 && fake.head(1).cr[0x53] == 0);
  CHECK(fake.bar0().peek(0x602800) == 0x100000u + 2 * 4096 + 8 * 4 && fake.bar0().peek(0x602860) == 0);
  CHECK(fake.bar0().peek(0x602810) == 0x04011100u && fake.bar0().peek(0x602804) == 2 && fake.bar0().peek(0x602830) == 765);
  CHECK(fake.bar0().peek(0x682600) == 0x20100130u && fake.bar0().peek(0x682404) == 0x02000000u && fake.bar0().peek(0x6828c0) == 0x100);
  CHECK(fake.bar0().peek(0x68050c) == ((0x10000700u & 0x300f0a00u) | 0x500u | 0x800u | 0x20000000u));
  CHECK(fake.bar0().peek(0x602140) == 1 && (fake.head(1).cr[0x17] & 0x80) != 0 && (fake.head(1).sr[1] & 0x20) == 0);
  CHECK(fake.bar0().wrote_in_order({{0x602140, 0}, {0x602804, 1}, {0x602804, 2}, {0x602100, 1}, {0x602140, 1}}));
  CHECK(current.vpll_khz == 65000);
  // Head 0 computed (not loaded): CR52 + 4, CR4B | 0x80, ENGINE_CTRL owns the I2C, 16 bpp alternate mode, NV11+ long pipe.
  NvEvoNv04ModeRequest q0 = q;
  q0.head = 0, q0.depth = 16, q0.output = NvEvoNv04Output::Lvds, q0.off_chip = true, q0.pitch = 2048;
  NvEvoNv04HeadState s0;
  CHECK(nv_evo_nv04_compute(vga.config(), q0, display.saved(0), display.saved(0), 0, s0) == NvEvoStatus::Ok);
  CHECK(s0.cr[0x52] == 0x24 && s0.cr[0x4b] == 0x81 && s0.engine_ctrl == 0x10 && s0.cr[0x3b] == 0x11 && s0.cr[0x59] == 1);
  CHECK(s0.general_control == 0x20101130u && s0.cr[0x28] == 0x82 && (s0.cr[0x1c] & 0x20) == 0 && s0.pll_select == 0x10000700u);
  q0.depth = 32;
  CHECK(nv_evo_nv04_compute(vga.config(), q0, display.saved(0), display.saved(0), 0, s0) == NvEvoStatus::BadArgument);
  q0.depth = 8, q0.head = 2;
  CHECK(nv_evo_nv04_compute(vga.config(), q0, display.saved(0), display.saved(0), 0, s0) == NvEvoStatus::BadArgument);
  q0.head = 0, q0.fb_offset = 0xfffff000u, q0.y = 100;
  CHECK(nv_evo_nv04_compute(vga.config(), q0, display.saved(0), display.saved(0), 0, s0) == NvEvoStatus::BadArgument);
  // Pan: START and the pitch / FIFO registers.
  NvEvoNv04Arb arb;
  arb.cr1b = 3, arb.cr20 = 0x40;
  CHECK(display.set_scanout(1, 0x200000, 8192, 24, 0, 1, arb) == NvEvoStatus::Ok);
  CHECK(fake.bar0().peek(0x602800) == 0x202000u && fake.head(1).cr[0x13] == 0x00 && fake.head(1).cr[0x42] == ((display.saved(1).cr[0x42] & ~0x40) | 0x00));
  CHECK(fake.head(1).cr[0x1b] == 3 && fake.head(1).cr[0x20] == 0x40 && (fake.head(1).cr[0x19] & 0xe0) == 0x80);
  CHECK(display.set_scanout(1, 0, 8191, 24, 0, 0, arb) == NvEvoStatus::BadArgument);
  // A failing commit (VPLL) is returned.
  bios.vpll_status_ = NvEvoStatus::BadArgument;
  CHECK(display.set_mode(q, current) == NvEvoStatus::BadArgument);
  bios.vpll_status_ = NvEvoStatus::Ok;

  // fini: every head back to the saved state, CR21 and the lock state as found.
  CHECK(display.fini() == NvEvoStatus::Ok && !display.initialized());
  CHECK(fake.bar0().peek(0x602800) == 0x200000 && fake.head(1).cr[0x28] == display.saved(1).cr[0x28]);
  CHECK(fake.head(0).locked && fake.head(1).locked && fake.head(0).cr[0x21] == display.saved(0).cr[0x21]);
  CHECK(fake.bar0().peek(0x680520) == 0x0001640d);

  // init failing on the NV11 VPLL check relocks.
  FakeNvEvoNv04 f11(time, false);
  NvEvoNv04Vga v11(f11.bar0(), time, config_of(0x11, 0x0110));
  FakeNvEvoBios no_limits;
  NvEvoNv04Display d11(v11, no_limits, 0);
  CHECK(d11.init() == NvEvoStatus::NotFound && !d11.initialized() && f11.head(0).locked && f11.head(1).locked);
  // init failing on a dead device relocks too (the write is dropped, but it is made).
  FakeNvEvoNv04 dead(time, false);
  NvEvoNv04Vga vd(dead.bar0(), time, config_of(0x17, 0x0171));
  NvEvoNv04Display dd(vd, bios, 0);
  dead.bar0().poke(0x600804, 0xffffffff);
  CHECK(dd.init() == NvEvoStatus::DeviceLost && !dd.initialized() && dead.head(0).locked);
}

}  // namespace

int main() {
  config_facts();
  vga_access();
  nv11_owner();
  retrace();
  pll();
  nv11_vpll();
  timing();
  arbitration();
  state_round_trip();
  state_nv40_and_nv04();
  dpms();
  cursor();
  init_mode_fini();
  if (g_failed) {
    printf("NvEvoNv04Test: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvEvoNv04Test: all passed\n");
  return 0;
}
