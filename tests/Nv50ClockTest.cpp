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

// I1 and I2 of the NV50 unit against docs/Hardware/Nvidia/NV50Tesla.md 15.1, 15.2 and 15.3. The expected frequencies are worked out
// by hand from the document's formulas for register values chosen in each case (the arithmetic is in the comments):
//  - the nv50 tree on G80, G84, G94, G98 and GT200: the three reference-PLL variants, one- and two-stage PLLs, the 0xc040 bit 20 dom6
//    rule (and its GT200 exception), the shader from the host clock, memory in bypass, vdec and dom6;
//  - MCP77/79: the post-divided PLLs, cclk, host and vdec; GT215 and MCP89: the source controls with the VCO path, a bypassed PLL, the
//    host selection and MCP89's reference register;
//  - the single-stage search of 15.1 (an exact match, the VCO-lowering rule, the end on the input minimum, refusals);
//  - the HWSQ byte code of 15.2 byte by byte (short forms, flags, events, waits, packing with the extra 0x7f word), every refusal, and
//    the upload-and-run sequences of G84 and G94 with the timeout;
//  - the engine reclock script of 15.1 steps 1-6 executed by a sequencer model written from 15.2 (tests/FakeNv50Hwsq.hpp): the order,
//    which writes happen with memory paused, and the clocks read back afterwards.
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50Hwsq.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Hwsq.hpp"

using namespace hardware::nv_nv50;
using drivertest::RegisterModel;

namespace {

constexpr uint32_t kCrystal = 27000;

struct Rig {
  explicit Rig(uint16_t chipset) : chip(nv50test::chip(chipset)) { bar0.poke(0, (uint32_t{chipset} << 20) | 0xa1); }
  Nv50Clocks read() {
    Nv50Clocks c;
    CHECK(nv50_clock_read(chip, bar0, kCrystal, &c));
    return c;
  }
  Nv50Chip chip;
  RegisterModel bar0{"bar0", 0x1000000};
};

void nv50_tree_g84() {
  Rig r(0x84);
  // Reference PLL (G84-G92): 0xe81c P = 1, N = 0x20, M = 3: (27000 x 32 / 3) >> 1 = 144000.
  r.bar0.poke(0x00e81c, (1u << 16) | (0x20u << 8) | 3);
  // NVPLL: P = 1, N1 = 16, M1 = 2: 144000 x 16 / 2 = 1152000; core (select 3) = >> 1 = 576000.
  r.bar0.poke(0x004028, 0x80000000u | (1u << 16));
  r.bar0.poke(0x00402c, (0x10u << 8) | 2);
  // SPLL two-stage ((ctrl & 0x40000100) == 0x40000000), P = 1: 144000 x 10 / 1 x 3 / 2 = 2160000; shader (select 3) >> 1 = 1080000.
  r.bar0.poke(0x004020, 0xc0000000u | (1u << 16));
  r.bar0.poke(0x004024, (3u << 24) | (2u << 16) | (0x0au << 8) | 1);
  // MPLL from href (0xc040 bit 16): 100000 x 8 / 1 = 800000, P = 1: memory 400000.
  r.bar0.poke(0x004008, 0x80000000u | (1u << 16));
  r.bar0.poke(0x00400c, (8u << 8) | 1);
  // CLK_DIVS (0x4700): vdec P = 2, dom6 P = 1.
  r.bar0.poke(0x004700, 0x201);
  // 0xc040: core 3, shader 3, MPLL href, vdec 3 (core), host 2 (hclk), dom6 3 (hclkm3).
  r.bar0.poke(0x00c040, 0x2c010c33);
  Nv50Clocks c = r.read();
  CHECK(c.core == 576000 && c.shader == 1080000 && c.memory == 400000);
  CHECK(c.host == 277780 && c.dom6 == 833340 / 2 && c.vdec == 576000 / 4);
  CHECK(nv50_clock_pll_reference(r.chip, r.bar0, kCrystal, kPllNv) == 144000);
  CHECK(nv50_clock_pll_reference(r.chip, r.bar0, kCrystal, kPllM) == 100000);
  // 0xc040 bit 20: NVPLL reads as dom6 and the core P is not applied.
  r.bar0.poke(0x00c040, 0x2c110c33);
  c = r.read();
  CHECK(c.core == 416670 && nv50_clock_read_pll(r.chip, r.bar0, kCrystal, kPllNv) == 416670);
  // A PLL with bit 31 clear, or M1 = 0, gives 0; a second stage with M2 = 0 gives 0.
  r.bar0.poke(0x00c040, 0x2c010c33);
  r.bar0.poke(0x004028, 0);
  CHECK(nv50_clock_read_pll(r.chip, r.bar0, kCrystal, kPllNv) == 0);
  r.bar0.poke(0x004024, (3u << 24) | (0x0au << 8) | 1);
  CHECK(nv50_clock_read_pll(r.chip, r.bar0, kCrystal, kPllS) == 0);
  // dom6 selections 0 and 2.
  r.bar0.poke(0x00c040, 0x00000000);
  CHECK(r.read().dom6 == 100000 && r.read().host == 100000);
  r.bar0.poke(0x00c040, 0x08000000);
  CHECK(r.read().dom6 == 277780);
}

void nv50_tree_g94_g98() {
  Rig r(0x94);
  // 0xc050: SPLL 1 (crystal), MPLL 0 (reference PLL 1), NVPLL 2 (href).
  r.bar0.poke(0x00c050, (2u << 11) | (0u << 2) | 1u);
  // Reference PLL 1: 0xe844 P = 1, N = 16, M = 1, plus 0xe84c P = 1: (27000 x 16) >> 2 = 108000.
  r.bar0.poke(0x00e844, (1u << 16) | (0x10u << 8) | 1);
  r.bar0.poke(0x00e84c, 1u << 16);
  // Reference PLL 0 (XPLL's): 0xe81c N = 4, M = 1: 108000.
  r.bar0.poke(0x00e81c, (4u << 8) | 1);
  r.bar0.poke(0x004028, 0x80000000u);
  r.bar0.poke(0x00402c, (6u << 8) | 1);     // 100000 x 6 = 600000
  r.bar0.poke(0x004020, 0x80000000u);
  r.bar0.poke(0x004024, (40u << 8) | 1);    // 27000 x 40 = 1080000
  r.bar0.poke(0x004008, 0x80000000u);
  r.bar0.poke(0x00400c, (5u << 8) | 1);     // 108000 x 5 = 540000
  r.bar0.poke(0x004030, 0x80000000u);
  r.bar0.poke(0x004034, (5u << 8) | 1);     // XPLL 108000 x 5 = 540000
  r.bar0.poke(0x004800, 0x100);             // CLK_DIVS of G94: vdec P = 1
  r.bar0.poke(0x00c040, 0x00000833);        // vdec 2 = XPLL (bit 24 clear), host 0 = href
  Nv50Clocks c = r.read();
  CHECK(c.core == 600000 && c.shader == 1080000 && c.memory == 540000 && c.vdec == 270000 && c.host == 100000);
  // Bit 24: vdec source 2 is NVPLL (600000 >> 1).
  r.bar0.poke(0x00c040, 0x01000833);
  CHECK(r.read().vdec == 300000);

  Rig g98(0x98);
  g98.bar0.poke(0x004700, 0x200);           // vdec P = 2
  g98.bar0.poke(0x00c040, 0x00000800);      // vdec 2 = hclkm3d2
  CHECK(g98.read().vdec == 416670 / 4);
  g98.bar0.poke(0x00c040, 0x00000400);      // 1 = off
  CHECK(g98.read().vdec == 0);
}

void nv50_tree_g80_gt200() {
  Rig r(0x50);
  // 0xe18c bit 2: NVPLL and SPLL use reference PLL 1 at 0xe828: bit 24 -> crystal x 2, N = 9 + 1, M = 0 + 1: 54000 x 10 = 540000.
  r.bar0.poke(0x00e18c, 1u << 2);
  r.bar0.poke(0x00e828, (1u << 24) | (9u << 8));
  r.bar0.poke(0x004028, 0x80000000u | (1u << 16));
  r.bar0.poke(0x00402c, (2u << 8) | 1);     // 540000 x 2 = 1080000 >> 1 = 540000
  // dom6 on G80: the reference PLL 0xe810 (from the crystal) >> 2: 27000 x 16 = 432000 >> 2 = 108000.
  r.bar0.poke(0x00e810, 0x80000000u);
  r.bar0.poke(0x00e814, (0x10u << 8) | 1);
  // Memory in bypass (0x4008 bit 9), P = 1, 0xc040 bits 15:14 = 2: href >> 1.
  r.bar0.poke(0x004008, (1u << 9) | (1u << 16));
  // 0xc040: core 3, shader 0 with bit 7 (host), memory href, host 3 (hclk).
  r.bar0.poke(0x00c040, 0x30008083);
  Nv50Clocks c = r.read();
  CHECK(c.core == 540000 && c.dom6 == 108000 && c.shader == 277780 && c.memory == 50000 && c.vdec == 0 && c.host == 277780);
  // Shader 0 without bit 7: the crystal.
  r.bar0.poke(0x00c040, 0x30008003);
  CHECK(r.read().shader == 27000);

  Rig gt200(0xa0);
  // GT200: bit 20 does not turn NVPLL into dom6; it only drops the core P. Reference PLL 0 at 0xe81c: crystal x 4, N 1, M 1.
  gt200.bar0.poke(0x00e81c, 0);
  gt200.bar0.poke(0x004028, 0x80000000u | (1u << 16));
  gt200.bar0.poke(0x00402c, (5u << 8) | 1);   // 108000 x 5 = 540000
  gt200.bar0.poke(0x00c040, 0x00100003);      // vdec 0 = the core on GT200
  c = gt200.read();
  CHECK(c.core == 540000 && c.vdec == 540000);
}

void mcp77_tree() {
  Rig r(0xaa);
  // NVPLL: href x 12 / 1 = 1200000 / post 2 = 600000, P = 1: core 300000.
  r.bar0.poke(0x004028, 0x80000000u | (1u << 16));
  r.bar0.poke(0x00402c, (0x0cu << 8) | 1);
  r.bar0.poke(0x004040, 2u << 16);
  // SPLL: href x 16 = 1600000 / 2^1 = 800000.
  r.bar0.poke(0x004020, 0x80000000u);
  r.bar0.poke(0x004024, (0x10u << 8) | 1);
  r.bar0.poke(0x004070, 1u << 16);
  r.bar0.poke(0x004600, 1u << 8);           // vdec P = 1
  // 0xc054: core 3, shader 3, host 2 (hclkm4), cclk enabled (25:24 = 3, bit 9) from hclkm2d3 (2), vdec from the core (bit 22).
  r.bar0.poke(0x00c054, 0x03480a33);
  Nv50Clocks c = r.read();
  CHECK(c.core == 300000 && c.shader == 800000 && c.host == 400000 && c.cclk == 66666 && c.vdec == 150000 && c.memory == 0);
  // Host 3 = cclk; cclk without its enable = core; vdec without bit 22 = 500 MHz >> P.
  r.bar0.poke(0x00c054, 0x000c0033);
  c = r.read();
  CHECK(c.cclk == 300000 && c.host == 300000 && c.vdec == 250000);
  // A post-divider of 0 (the PLL turned off by 15.1 step 6) reads 0.
  r.bar0.poke(0x004040, 0);
  CHECK(r.read().core == 0);
}

void gt215_tree() {
  for (uint16_t chipset : {uint16_t{0xa3}, uint16_t{0xaf}}) {
    Rig r(chipset);
    if (chipset == 0xaf) r.bar0.poke(0x00471c, 25);   // MCP89: reference 25 MHz
    const uint32_t ref = chipset == 0xaf ? 25000 : kCrystal;
    // Source 0: enabled, VCO path (3), VCO = PLL 0xe820, divider 2 + 2 = 4: (ref x 32) x 2 / 4.
    r.bar0.poke(0x004120, 0x100u | (3u << 12) | (2u << 4) | 1u | (2u << 16));
    r.bar0.poke(0x00e820, 1);
    r.bar0.poke(0x00e824, (0x20u << 8) | 1);
    const uint32_t source0 = ref * 32 * 2 / 4;
    // Core PLL: enabled, M 1, N 4, P 2: source0 x 4 / 2.
    r.bar0.poke(0x004200, 1);
    r.bar0.poke(0x004204, (2u << 16) | (4u << 8) | 1);
    // Shader PLL bypassed: source 0x11 (100/108 MHz select with bit 6: 108000).
    r.bar0.poke(0x004220, 1u << 3);
    r.bar0.poke(0x004120 + 0x11 * 4, 0x100u | (2u << 12) | 0x40u);
    // Memory PLL off; display: 108 MHz alternative output; vdec: the crystal; PMU source disabled; host: source 0x1d = 100 MHz.
    r.bar0.poke(0x004120 + 0x20 * 4, 0x100u | 0x400u);
    r.bar0.poke(0x004120 + 0x21 * 4, 0x100u);
    r.bar0.poke(0x004120 + 0x1d * 4, 0x100u | (2u << 12));
    Nv50Clocks c = r.read();
    CHECK(c.core == source0 * 4 / 2 && c.shader == 108000 && c.memory == 0);
    CHECK(c.display == 108000 && c.vdec == kCrystal && c.pmu == 0 && c.host == 100000);
    // Source 0 with bit 9 and select 0: off. Host 2: the fixed 277 MHz output.
    r.bar0.poke(0x004120 + 0x21 * 4, 0x300u);
    r.bar0.poke(0x00c040, 0x20000000);
    c = r.read();
    CHECK(c.vdec == 0 && c.host == 277000);
  }
}

void dead_and_arguments() {
  Rig r(0x84);
  Nv50Clocks c;
  CHECK(!nv50_clock_read(r.chip, r.bar0, 0, &c));
  CHECK(!nv50_clock_read(r.chip, r.bar0, kCrystal, nullptr));
  r.bar0.set_dead(true);
  CHECK(!nv50_clock_read(r.chip, r.bar0, kCrystal, &c));
}

void pll_search() {
  Nv50PllLimits l;
  l.vco_min = 500000;
  l.vco_max = 1500000;
  l.in_min = 5000;
  l.in_max = 50000;
  l.m_min = 1;
  l.m_max = 255;
  l.n_min = 1;
  l.n_max = 255;
  l.p_min = 0;
  l.p_max = 3;
  // 576 MHz from 27 MHz: M = 3, N = 64 is exact (27000 x 64 / 3).
  Nv50PllSolution s = nv50_pll_search(l, kCrystal, 576000);
  CHECK(s.khz == 576000 && s.n == 64 && s.m == 3 && s.p == 0);
  // 10 MHz with maxP 2: 10000 << 2 < vco_min, so the VCO range becomes [10000 x 2, 2 x 10000 x 2] = [20000, 40000]; P = 0 is below it;
  // P = 1: M = 1..5 give 13500, 6750, 9000, 10125, 10800; M = 6 (4500 < in_min) ends the search. Best: N 3, M 4, P 1 = 10125.
  l.p_max = 2;
  s = nv50_pll_search(l, kCrystal, 10000);
  CHECK(s.khz == 10125 && s.n == 3 && s.m == 4 && s.p == 1);
  // Refusals: no reference, M range empty, P beyond the 3-bit field, nothing within N.
  CHECK(nv50_pll_search(l, 0, 576000).khz == 0);
  Nv50PllLimits bad = l;
  bad.m_min = 0;
  CHECK(nv50_pll_search(bad, kCrystal, 576000).khz == 0);
  bad = l;
  bad.p_max = 8;
  CHECK(nv50_pll_search(bad, kCrystal, 576000).khz == 0);
  bad = l;
  bad.n_max = 2;
  bad.p_max = 3;
  CHECK(nv50_pll_search(bad, kCrystal, 576000).khz == 0);
}

std::vector<uint8_t> bytes_of(const Nv50HwsqScript& s) { return std::vector<uint8_t>(s.bytes().begin(), s.bytes().end()); }

void hwsq_encoding() {
  Nv50HwsqScript s;
  s.write(0x001234, 0x11223344);
  s.write(0x001238, 0x11225566);   // data: low half only; address: low half only
  s.write(0x001238, 0x11225566);   // the same data: no data op
  s.write(0x020000, 0x11225566);   // a new high address half
  s.override_flag(16, true);
  s.override_flag(16, false);
  s.release_flag(16);
  s.wait_event(0, 1);
  s.wait_us(3);
  s.wait_us(8);
  s.wait_us(1000000);
  CHECK(s.finish() == Nv50HwsqStatus::Ok);
  const std::vector<uint8_t> expected = {0xe2, 0x44, 0x33, 0x22, 0x11, 0xe0, 0x34, 0x12, 0x00, 0x00,
                                         0x42, 0x66, 0x55, 0x40, 0x38, 0x12,
                                         0x40, 0x38, 0x12,
                                         0xe0, 0x00, 0x00, 0x02, 0x00,
                                         0xb0, 0xd0, 0x90, 0x5f, 0x00, 0x01,
                                         0x03, 0x06, 0x29, 0x7f};
  CHECK(bytes_of(s) == expected);
  // 34 bytes: (34 + 4) / 4 = 9 words, the tail padded with 0x7f.
  CHECK(s.word_count() == 9 && s.words()[0] == 0x223344e2u && s.words()[8] == 0x7f7f7f29u);

  // A script ending on a word boundary still gets one more word of 0x7f.
  Nv50HwsqScript boundary;
  boundary.wait_event(0, 1);   // 5f 00 01, then the end byte: four bytes
  CHECK(boundary.finish() == Nv50HwsqStatus::Ok && boundary.bytes().size() == 4 && boundary.word_count() == 2);
  CHECK(boundary.words()[0] == 0x7f01005fu);
  CHECK(boundary.words()[1] == 0x7f7f7f7fu);

  // Masks follow the shadow; an unchanged value writes nothing.
  Nv50HwsqScript m;
  CHECK(m.track(0x00c040, 0x000000f3));
  m.mask(0x00c040, 0x000000b3, 0x00000081);   // 0xf3 & ~0xb3 | 0x81 = 0xc1
  m.mask(0x00c040, 0x000000b3, 0x00000081);   // unchanged
  uint32_t v = 0;
  CHECK(m.shadow(0x00c040, &v) && v == 0xc1);
  CHECK(m.finish() == Nv50HwsqStatus::Ok && m.bytes().size() == 11);

  // Refusals.
  Nv50HwsqScript a;
  a.override_flag(32, true);
  CHECK(a.finish() == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript b;
  b.write(0x1000000, 1);
  CHECK(b.finish() == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript c;
  c.write(0x001002, 1);
  CHECK(c.finish() == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript d;
  d.wait_event(0, 2);
  CHECK(d.finish() == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript e;
  e.mask(0x004028, 1, 1);   // not tracked
  CHECK(e.finish() == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript f;
  f.wait_us(uint64_t{4} << 32);   // above 3 x 4^15
  CHECK(f.finish() == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript g;
  for (int i = 0; i < 600; ++i) g.wait_us(1);
  CHECK(g.finish() == Nv50HwsqStatus::TooLong);
  Nv50HwsqScript h;
  for (uint32_t i = 0; i < Nv50HwsqScript::kMaxShadow; ++i) CHECK(h.track(i * 4, 0));
  CHECK(!h.track(0x8000, 0) && h.track(0, 5));   // full; an address already tracked is updated
}

void hwsq_run() {
  for (uint16_t chipset : {uint16_t{0x84}, uint16_t{0x94}}) {
    Rig r(chipset);
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    r.bar0.poke(kHwsqDebug6, 0x0000000c);
    Nv50HwsqScript s;
    s.write(0x001580, 0xabcd);
    CHECK(s.finish() == Nv50HwsqStatus::Ok);
    CHECK(nv50_hwsq_run(r.chip, r.bar0, time, s) == Nv50HwsqStatus::Ok);
    const uint32_t code = chipset == 0x84 ? 0x001400 : 0x080000;
    std::vector<RegisterModel::Write> order = {{kHwsqDebug6, 0x4}, {kHwsqStart, 0}};
    if (chipset == 0x94) order.push_back({kHwsqEntryHigh, 0});
    order.push_back({code, s.words()[0]});
    order.push_back({code + 4, s.words()[1]});
    order.push_back({code + 8, s.words()[2]});
    order.push_back({kHwsqDebug6, 0x1c});
    order.push_back({kHwsqTrigger, chipset == 0x84 ? 3u : 1u});
    CHECK(r.bar0.wrote_in_order(order));
    CHECK(sequencer.runs == 1 && sequencer.logged("w 0x1580 0xabcd") && sequencer.logged("end"));
    CHECK(r.bar0.writes_to(kHwsqEntryHigh).size() == (chipset == 0x94 ? 1u : 0u));
    // A sequencer that never finishes: 2 s, then Timeout.
    sequencer.hang = true;
    const uint64_t before = time.total_delay_us();
    CHECK(nv50_hwsq_run(r.chip, r.bar0, time, s) == Nv50HwsqStatus::Timeout);
    CHECK(time.total_delay_us() - before >= kHwsqTimeoutUs);
  }
  // More words than the chip's buffer (64 on G84), a script with an error, a dead device.
  Rig r(0x84);
  drivertest::FakeDriverTime time;
  Nv50HwsqScript big;
  for (int i = 0; i < 30; ++i) big.write(0x001580 + 0x10000 * static_cast<uint32_t>(i), static_cast<uint32_t>(i) << 16);
  CHECK(big.finish() == Nv50HwsqStatus::Ok && big.word_count() > 64);
  CHECK(nv50_hwsq_run(r.chip, r.bar0, time, big) == Nv50HwsqStatus::TooLong && r.bar0.writes().empty());
  Nv50HwsqScript bad;
  bad.wait_event(40, 0);
  (void)bad.finish();
  CHECK(nv50_hwsq_run(r.chip, r.bar0, time, bad) == Nv50HwsqStatus::BadOperand);
  Nv50HwsqScript ok;
  CHECK(ok.finish() == Nv50HwsqStatus::Ok);
  r.bar0.set_dead(true);
  CHECK(nv50_hwsq_run(r.chip, r.bar0, time, ok) == Nv50HwsqStatus::DeviceLost);
}

Nv50PllLimits board_limits() {
  Nv50PllLimits l;
  l.vco_min = 400000;
  l.vco_max = 1400000;
  l.in_min = 1000;
  l.in_max = 400000;
  l.m_min = 1;
  l.m_max = 255;
  l.n_min = 1;
  l.n_max = 255;
  l.p_min = 0;
  l.p_max = 3;
  return l;
}

// A G94 whose NVPLL runs from href and SPLL from the crystal (0xc050), core and shader from their PLLs.
void g94_clocks(Rig& r) {
  r.bar0.poke(0x00c050, (2u << 11) | 1u);
  r.bar0.poke(0x004028, 0x80000000u);
  r.bar0.poke(0x00402c, (6u << 8) | 1);
  r.bar0.poke(0x004020, 0x80000000u);
  r.bar0.poke(0x004024, (40u << 8) | 1);
  r.bar0.poke(0x004800, 0);
  r.bar0.poke(0x00c040, 0x00000033);
}

void engine_reclock() {
  {
    // Core 250 MHz: NVPLL 100000 x 5 / 1 with P = 1; shader = 2 x core and P > 0, so the shader runs from NVPLL with P - 1 = 0.
    Rig r(0x94);
    g94_clocks(r);
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    Nv50ClockTarget target;
    target.core = 250000;
    target.shader = 500000;
    Nv50ClockPlan plan;
    CHECK(nv50_clock_set(r.chip, r.bar0, time, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::Ok);
    CHECK(plan.core.khz == 250000 && plan.core.n == 5 && plan.core.m == 1 && plan.core.p == 1 && plan.shader_from_core);
    const Nv50Clocks c = r.read();
    CHECK(c.core == 250000 && c.shader == 500000);
    // 15.1 steps 1-6, in order; every clock write with memory paused.
    const std::vector<std::string> expected = {
        "w 0x2504 0x1", "wait 8", "flag 16 = 1", "event 0 = 1",
        "w 0xc040 0x81 paused",                     // step 3, G92+: 0x33 & ~0xb3 | 0x81
        "w 0x4028 0x80090000 paused",               // step 4: 0x80000000 | 1 << 19 | 1 << 16
        "w 0x402c 0x501 paused",
        "w 0x4020 0x0 paused",                      // step 5: (P - 1) << 19 | (P - 1) << 16 under 0xc03f0100
        "w 0xc040 0xa3 paused",                     // 0x81 & ~0x00100033 | 0x23
        "flag 16 = 0", "event 0 = 0", "w 0x2504 0x0", "end"};
    CHECK(sequencer.log == expected);
  }
  {
    // Shader not twice the core: SPLL from its own search, selected with 0x33.
    Rig r(0x84);
    r.bar0.poke(0x00e81c, (1u << 8) | 1);   // the reference PLL: 27000
    r.bar0.poke(0x00c040, 0x00000033);
    r.bar0.poke(0x004028, 0x80000000u);
    r.bar0.poke(0x00402c, (20u << 8) | 1);
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    Nv50ClockTarget target;
    target.core = 576000;
    target.shader = 1296000;   // 27000 x 48
    Nv50ClockPlan plan;
    CHECK(nv50_clock_set(r.chip, r.bar0, time, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::Ok);
    CHECK(!plan.shader_from_core && plan.shader.khz == 1296000 && plan.core.khz == 576000);
    const Nv50Clocks c = r.read();
    CHECK(c.core == 576000 && c.shader == 1296000);
    // G80-G86: the detach mask of step 3 sets bit 20 (0x33 & ~0x001000b0 | 0x00100080 = 0x00100083), the final select clears it.
    CHECK(sequencer.logged("w 0xc040 0x100083 paused") && (r.bar0.peek(0x00c040) & 0x00100033) == 0x33);
    CHECK(sequencer.logged("w 0x4024 0x3001 paused") && sequencer.logged("w 0x402c 0x4003 paused"));   // 27000 x 48, 27000 x 64 / 3
  }
  {
    // vdec and dom6 on G94: vdec = the core >> 1 (300 MHz from a 600 MHz core), dom6 = hclkm3 >> 2 = 208335.
    Rig r(0x94);
    g94_clocks(r);
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    Nv50ClockTarget target;
    target.vdec = 300000;
    target.dom6 = 208335;
    Nv50ClockPlan plan;
    CHECK(nv50_clock_set(r.chip, r.bar0, time, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::Ok);
    CHECK(plan.vdec && plan.vdec_source == 3 && plan.vdec_divider == 1 && plan.dom6 && plan.dom6_source == 3 && plan.dom6_divider == 2);
    const Nv50Clocks c = r.read();
    CHECK(c.core == 600000 && c.vdec == 300000 && c.dom6 == 208335);
    // Each through the safe source: the select cleared before the divider is set.
    CHECK(sequencer.logged("w 0x4800 0x102 paused") && sequencer.logged("w 0xc040 0xc000c33 paused"));
    CHECK(!sequencer.logged("w 0x4028 0x80090000 paused"));   // core and shader untouched
    CHECK(sequencer.position("w 0xc040 0xc33 paused") > sequencer.position("w 0x4800 0x100 paused"));
  }
  {
    // Refusals and failures.
    Rig r(0x94);
    g94_clocks(r);
    drivertest::FakeDriverTime time;
    Nv50ClockTarget target;
    target.core = 300000;
    target.shader = 500000;   // below twice the core
    Nv50ClockPlan plan;
    CHECK(nv50_clock_plan(r.chip, r.bar0, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::NoSolution);
    Nv50PllLimits impossible = board_limits();
    impossible.n_max = 1;
    target.shader = 0;
    CHECK(nv50_clock_plan(r.chip, r.bar0, kCrystal, impossible, board_limits(), target, &plan) == Nv50ClockStatus::NoSolution);
    // The sequencer hangs: ScriptFailed.
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    sequencer.hang = true;
    target.core = 250000;
    CHECK(nv50_clock_set(r.chip, r.bar0, time, kCrystal, board_limits(), board_limits(), target) == Nv50ClockStatus::ScriptFailed);
    // Other trees, G80 vdec and GT200 dom6, a dead device.
    Rig mcp(0xaa), gt(0xa3), g80(0x50), gt200(0xa0);
    CHECK(nv50_clock_plan(mcp.chip, mcp.bar0, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::Unsupported);
    CHECK(nv50_clock_plan(gt.chip, gt.bar0, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::Unsupported);
    Nv50ClockTarget vdec;
    vdec.vdec = 100000;
    CHECK(nv50_clock_plan(g80.chip, g80.bar0, kCrystal, board_limits(), board_limits(), vdec, &plan) == Nv50ClockStatus::Unsupported);
    Nv50ClockTarget dom6;
    dom6.dom6 = 100000;
    CHECK(nv50_clock_plan(gt200.chip, gt200.bar0, kCrystal, board_limits(), board_limits(), dom6, &plan) == Nv50ClockStatus::Unsupported);
    CHECK(nv50_clock_plan(r.chip, r.bar0, kCrystal, board_limits(), board_limits(), target, nullptr) == Nv50ClockStatus::BadArgument);
    r.bar0.set_dead(true);
    CHECK(nv50_clock_plan(r.chip, r.bar0, kCrystal, board_limits(), board_limits(), target, &plan) == Nv50ClockStatus::DeviceLost);
  }
}

}  // namespace

int main() {
  nv50_tree_g84();
  nv50_tree_g94_g98();
  nv50_tree_g80_gt200();
  mcp77_tree();
  gt215_tree();
  dead_and_arguments();
  pll_search();
  hwsq_encoding();
  hwsq_run();
  engine_reclock();
  return nv50test::report("Nv50ClockTest");
}
