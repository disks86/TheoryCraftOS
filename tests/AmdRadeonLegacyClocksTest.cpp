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

// The legacy clocks (RadeonKmsCore/AmdRadeonLegacyClocks) against docs/Hardware/AMD/RadeonKmsCore.md 15.1: the read-back worked out
// by hand for a 27 MHz reference, the divider choice at each post-divider boundary with rounding and the VCO gain, the exact PLL
// write sequence and waits of an engine clock change, and the refusals.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyClocks.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using PllWrite = FakeAmdRadeonPll::Write;

struct Board {
  explicit Board(Family family, uint32_t flags = flag::kAgp)
      : mmio("mmio", 0x10000), pll(mmio), access(mmio, AmdRadeonChip(family, flags, 0x5148), time), clocks(access) {}
  FakeDriverTime time;
  RegisterModel mmio;
  FakeAmdRadeonPll pll;
  AmdRadeonRegisterAccess access;
  AmdRadeonLegacyClocks clocks;
};

void read_back() {
  Board b(Family::R200);
  b.pll.regs[0x0a] = 12 | 90u << 8 | 74u << 16;
  b.pll.regs[0x0d] = 0xff01;   // engine /1
  b.pll.regs[0x12] = 0x0002;   // memory /2
  LegacyClocks c;
  CHECK(b.clocks.read(2700, &c) && c.engine == 33300 && c.memory == 20250);
  b.pll.regs[0x0d] = 0x4;      // /8
  b.pll.regs[0x12] = 0x3;      // /4
  CHECK(b.clocks.read(2700, &c) && c.engine == 33300 / 8 && c.memory == 40500 / 4);
  b.pll.regs[0x0d] = 0x7;      // not a divider code: /1
  CHECK(b.clocks.read(2700, &c) && c.engine == 33300);
  b.pll.regs[0x0a] = 0;
  CHECK(!b.clocks.read(2700, &c) && !b.clocks.read(0, &c));
  CHECK(AmdRadeonLegacyClocks::post_divider(0) == 1 && AmdRadeonLegacyClocks::post_divider(1) == 1 &&
        AmdRadeonLegacyClocks::post_divider(0xfa) == 2);
}

void dividers() {
  LegacySpllDividers d;
  // 90 MHz: /8, 9000 * 8 * 12 / 5400 = 160.
  CHECK(AmdRadeonLegacyClocks::engine_dividers(9000, 2700, 12, &d) && d.post == 8 && d.source == 4 && d.feedback == 160 && d.gain == 4);
  // 149.99 MHz is still /8; 150 MHz is /4.
  CHECK(AmdRadeonLegacyClocks::engine_dividers(14999, 2700, 6, &d) && d.post == 8 && d.feedback == 133);
  CHECK(!AmdRadeonLegacyClocks::engine_dividers(14999, 2700, 12, &d));   // 266.6: past 8 bits
  CHECK(AmdRadeonLegacyClocks::engine_dividers(15000, 2700, 12, &d) && d.post == 4 && d.source == 3);
  // 200 MHz: /4, 960000 / 5400 = 177.78 → 178 (rounded).
  CHECK(AmdRadeonLegacyClocks::engine_dividers(20000, 2700, 12, &d) && d.post == 4 && d.feedback == 178 && d.gain == 4);
  // 500 MHz: /2, VCO 1000 MHz → gain 7; 1200000 / 5400 = 222.2 → 222.
  CHECK(AmdRadeonLegacyClocks::engine_dividers(50000, 2700, 12, &d) && d.post == 2 && d.source == 2 && d.feedback == 222 && d.gain == 7);
  // 700 MHz: /1, 156 (155.6 rounded), VCO 700 MHz → gain 4.
  CHECK(AmdRadeonLegacyClocks::engine_dividers(70000, 2700, 12, &d) && d.post == 1 && d.source == 1 && d.feedback == 156 && d.gain == 4);
  // A feedback divider past 8 bits, or zero inputs.
  CHECK(!AmdRadeonLegacyClocks::engine_dividers(150000, 2700, 12, &d));
  CHECK(!AmdRadeonLegacyClocks::engine_dividers(0, 2700, 12, &d) && !AmdRadeonLegacyClocks::engine_dividers(9000, 0, 12, &d) &&
        !AmdRadeonLegacyClocks::engine_dividers(9000, 2700, 0, &d));
  CHECK(!AmdRadeonLegacyClocks::engine_dividers(100, 2700, 1, &d));   // rounds to 0
}

void change() {
  Board b(Family::R200);
  b.pll.regs[0x01] = 0x11;
  b.pll.regs[0x0d] = 0xff01;
  b.pll.regs[0x0c] = 7u << 11;
  b.pll.regs[0x0a] = 12 | 90u << 8 | 74u << 16;
  CHECK(b.clocks.set_engine_clock(20000, 2700));
  const std::vector<PllWrite> expected = {
      {0x01, 0x01},   {0x0d, 0xff00}, {0x0c, 0x3801}, {0x0c, 0x3803}, {0x0a, 12 | 90u << 8 | 178u << 16},
      {0x0c, 0x2003}, {0x0c, 0x2002}, {0x0c, 0x2000}, {0x0d, 0xff03}, {0x01, 0x11}};
  CHECK(b.pll.writes == expected && b.pll.violations == 0);
  CHECK(b.time.total_delay_us() == 10 + 2 + 200 + 2 + 200 + 20 + 10);
  LegacyClocks c;
  CHECK(b.clocks.read(2700, &c) && c.engine == 2 * 178 * 2700 / 12 / 4);   // 200.25 MHz
  // Refusals: nothing written.
  b.pll.writes.clear();
  CHECK(!b.clocks.set_engine_clock(150000, 2700) && b.pll.writes.empty());
  b.pll.regs[0x0a] = 90u << 8;   // reference divider 0
  CHECK(!b.clocks.set_engine_clock(20000, 2700) && b.pll.writes.empty());
  Board avivo(Family::RV515, flag::kPcie);
  CHECK(!avivo.clocks.set_engine_clock(20000, 2700) && !avivo.clocks.read(2700, &c) && avivo.mmio.writes().empty());
}

}  // namespace

int main() {
  read_back();
  dividers();
  change();
  if (g_failed != 0) {
    printf("AmdRadeonLegacyClocksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonLegacyClocksTest: all passed\n");
  return 0;
}
