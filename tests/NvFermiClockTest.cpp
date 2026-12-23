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

// NvFermiClock against a BAR0 register model: every source of read_div (crystal, 108 MHz, HREF, both SPPLLs with and without the
// source divider), the domain PLLs with their own reference, the MPLL chain, the final divider, the GF108 ROP gap and a dead bus; then
// the path choice of 15.2 step 1 (fixed sources, SPPLL0 dividers, the PLL search with VBIOS limits, HUB06's PLL for HUB01) and the five
// programming stages in order, with the lock timeout, duplicate domains and the HUB06 safety check.
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClock.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace vb = hardware::nv_vbios;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
constexpr uint32_t kXtal = 27000;

// A board in a known state (the expected values are worked by hand from 15.2).
void board(RegisterModel& b) {
  b.poke(0x00e800, 1);
  b.poke(0x00e804, 0x00000000 | 64 << 8 | 1);   // SPPLL0: 27000 * 64 = 1728000
  b.poke(0x00e820, 1);
  b.poke(0x00e824, 32 << 8 | 1);                 // SPPLL1: 864000
  b.poke(0x137100, (1u << 0) | (1u << 7) | (1u << 8));
  // GPC on its PLL: ref read_div(0, 0x137120) = crystal; P 2, N 50, M 1 = 675000; final divider (1 << 8) -> 3: 450000.
  b.poke(0x137000, 0x00020001);
  b.poke(0x137004, 2 << 16 | 50 << 8 | 1);
  b.poke(0x137250, 0x80000000u | 1 << 8);
  // ROP on dividers: SPPLL0 with source divider 4 (6): 576000, no final divider.
  b.poke(0x137164, 3);
  b.poke(0x1371d4, 0x80000004u);
  // HUB07: HREF 100000, final divider 2 (4): 50000.
  b.poke(0x137168, 2);
  b.poke(0x137258, 0x80000002u);
  // HUB06 on PLL 0x1370e0 with reference 108000 (0x13713c = 0x30000): N 20 = 2160000.
  b.poke(0x13713c, 0x30000);
  b.poke(0x1370e0, 1);
  b.poke(0x1370e4, 1 << 16 | 20 << 8 | 1);
  // HUB01 on HUB06's PLL with final divider 6 << 8 (8): 540000.
  b.poke(0x137270, 0x80000000u | 6 << 8);
  // COPY on SPPLL1 (idx > 2: no source divider): 864000.
  b.poke(0x137184, 0x103);
  // PMU: crystal. VDEC: source 1 (none): 0.
  b.poke(0x137198, 1);
  // Memory: MPLL (0x1373f0 bit 1) from its source PLL (crystal * 10) times 4: 1080000.
  b.poke(0x1373f0, 2);
  b.poke(0x132020, 1);
  b.poke(0x132024, 1 << 16 | 10 << 8 | 1);
  b.poke(0x132000, 1);
  b.poke(0x132004, 1 << 16 | 4 << 8 | 1);
}

void reading() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  RegisterModel bar0("bar0", kBar0);
  board(bar0);
  NvFermiClocks clocks;
  CHECK(nvf_clock_read_all(gf100, bar0, kXtal, &clocks) == NvFermiStatus::Ok);
  CHECK(clocks.khz(NvFermiClockDomain::Gpc) == 450000);
  CHECK(clocks.core_khz == 225000);
  CHECK(clocks.khz(NvFermiClockDomain::Rop) == 576000);
  CHECK(clocks.khz(NvFermiClockDomain::Hub07) == 50000);
  CHECK(clocks.khz(NvFermiClockDomain::Hub06) == 2160000);
  CHECK(clocks.khz(NvFermiClockDomain::Hub01) == 540000);
  CHECK(clocks.khz(NvFermiClockDomain::Copy) == 864000);
  CHECK(clocks.khz(NvFermiClockDomain::Pmu) == kXtal);
  CHECK(clocks.khz(NvFermiClockDomain::Vdec) == 0);
  CHECK(clocks.memory_khz == 1080000);
  CHECK(bar0.write_count() == 0);

  // 108 MHz fixed source, and the SPPLL1 source divider of idx <= 2 in bits 13:8.
  bar0.poke(0x137160 + 0x0c * 4, 0x30000);
  CHECK(nvf_clock_read_domain(bar0, kXtal, NvFermiClockDomain::Pmu) == 108000);
  bar0.poke(0x137164, 0x103);
  bar0.poke(0x1371d4, 0x80000500u);   // (0x500 >> 8) & 0x3f = 5 -> 7
  CHECK(nvf_clock_read_domain(bar0, kXtal, NvFermiClockDomain::Rop) == 864000u * 2 / 7);
  bar0.poke(0x1371d4, 0x00000500u);   // no bit 31: divider 2
  CHECK(nvf_clock_read_domain(bar0, kXtal, NvFermiClockDomain::Rop) == 864000);
  // Memory from its divider path: read_div(0, 0x137300, 0x137310).
  bar0.poke(0x1373f0, 0);
  bar0.poke(0x137300, 0x103);
  bar0.poke(0x137310, 0x80000500u);
  CHECK(nvf_clock_read_memory(bar0, kXtal) == 864000u * 2 / 7);
  // PLLs that are off, or with M or P of 0, give 0; an unknown PLL register gives 0.
  bar0.poke(0x137000, 0);
  CHECK(nvf_clock_read_domain(bar0, kXtal, NvFermiClockDomain::Gpc) == 0);
  bar0.poke(0x137000, 1);
  bar0.poke(0x137004, 0 << 16 | 50 << 8 | 1);
  CHECK(nvf_clock_read_pll(bar0, kXtal, 0x137000) == 0);
  bar0.poke(0x137004, 2 << 16 | 50 << 8 | 0);
  CHECK(nvf_clock_read_pll(bar0, kXtal, 0x137000) == 0);
  CHECK(nvf_clock_read_pll(bar0, kXtal, 0x137060) == 0);
  bar0.poke(0x00e800, 0);
  CHECK(nvf_clock_read_pll(bar0, kXtal, kNvfSppll0) == 0);

  // GF108: no ROP domain.
  const NvFermiChip gf108 = nvfermitest::chip(0xc1);
  RegisterModel b108("bar0", kBar0);
  board(b108);
  CHECK(nvf_clock_read_all(gf108, b108, kXtal, &clocks) == NvFermiStatus::Ok && clocks.khz(NvFermiClockDomain::Rop) == 0);
  CHECK(clocks.khz(NvFermiClockDomain::Gpc) == 450000);
  CHECK(!nvf_clock_domain_present(gf108, NvFermiClockDomain::Rop) && nvf_clock_domain_present(gf100, NvFermiClockDomain::Rop));

  // A dead bus and a crystal of 0.
  CHECK(nvf_clock_read_all(gf100, b108, 0, &clocks) == NvFermiStatus::BadArgument);
  b108.set_dead(true);
  CHECK(nvf_clock_read_all(gf100, b108, kXtal, &clocks) == NvFermiStatus::NoDevice);
}

void divider() {
  uint32_t d = 0;
  CHECK(nvf_clock_divide(1728000, 576000, &d) == 576000 && d == 4);
  CHECK(nvf_clock_divide(27000, 540000, &d) == 27000 && d == 0);          // clamped to 2
  CHECK(nvf_clock_divide(10000000, 1000, &d) == 10000000u * 2 / 65 && d == 63);   // clamped to 65
  CHECK(nvf_clock_divide(864000, 700000, &d) == 864000 && d == 0);
  CHECK(nvf_clock_divide(1000, 0, &d) == 0 && d == 0);
}

vb::NvVbiosPllLimits gpc_limits() {
  vb::NvVbiosPllLimits l;
  l.reg = 0x137000;
  l.vco1_min = 500000;
  l.vco1_max = 1400000;
  l.vco1_in_min = 0;
  l.n1_min = 8;
  l.n1_max = 255;
  l.m1_min = 1;
  l.m1_max = 1;
  l.p_min = 1;
  l.p_max = 63;
  return l;
}

void choosing() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  RegisterModel bar0("bar0", kBar0);
  board(bar0);
  NvFermiClockSetting s;
  // Fixed sources.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 27000, nullptr, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.source == 0 && s.source_divider == 0 && s.final_divider == 0 && s.khz == 27000);
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Hub07, 108000, nullptr, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.source == 0x30000 && s.khz == 108000);
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Rop, 100000, nullptr, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.source == 2 && s.khz == 100000);
  // SPPLL0 with the source divider, exact: the PLL is not tried.
  const vb::NvVbiosPllLimits limits = gpc_limits();
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 576000, &limits, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.source == 3 && s.source_divider == 0x80000404u && s.final_divider == 0 && s.khz == 576000 && s.coefficients == 0);
  // 700000: dividers give 864000; the PLL (ref = crystal, P = 1400000 / 700000 = 2, M 1, N 51.85 rounded up to 52) gives 702000.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 700000, &limits, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(s.pll_path && s.coefficients == (2u << 16 | 52u << 8 | 1u) && s.pll_khz == 702000 && s.khz == 702000 && s.final_divider == 0);
  // Without limits the dividers win.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 700000, nullptr, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.khz == 864000);
  // The PLL with a final divider: 300000 -> P = 4 (1400000 / 300000), N = 44.4 -> 44: 297000; dividers: 1728000 / 11 -> 314181 (d 9);
  // the PLL path is closer.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 300000, &limits, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(s.pll_path && s.coefficients == (4u << 16 | 44u << 8 | 1u) && s.khz == 297000);
  // The PMU domain has no PLL path at all.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Pmu, 700000, &limits, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.coefficients == 0);

  // HUB01: its divider path keeps its source (crystal here); HUB06's PLL (2160000) with divider 8 gives 540000 exactly.
  NvFermiClockSetting hub06;
  hub06.domain = NvFermiClockDomain::Hub06;
  hub06.pll_path = true;
  hub06.pll_khz = 2160000;
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Hub01, 540000, nullptr, &hub06, &s) == NvFermiStatus::Ok);
  CHECK(s.pll_path && s.coefficients == 0 && s.final_divider == (0x80000000u | 6u << 8) && s.khz == 540000);
  // HUB06 moving to its dividers: no PLL path for HUB01.
  hub06.pll_path = false;
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Hub01, 540000, nullptr, &hub06, &s) == NvFermiStatus::Ok);
  CHECK(!s.pll_path && s.khz == kXtal);
  // No HUB06 setting: the running PLL 0x1370e0.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Copy, 540000, nullptr, nullptr, &s) == NvFermiStatus::Ok);
  CHECK(s.pll_path && s.khz == 540000);

  // Refusals.
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 0, nullptr, nullptr, &s) == NvFermiStatus::BadArgument);
  CHECK(nvf_clock_calc(nvfermitest::chip(0xc1), bar0, kXtal, NvFermiClockDomain::Rop, 100000, nullptr, nullptr, &s) ==
        NvFermiStatus::Unsupported);
  // VDEC on source 1 (no clock) with HUB06's PLL off: nothing gives a clock.
  bar0.poke(0x1370e0, 0);
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Vdec, 400000, nullptr, nullptr, &s) == NvFermiStatus::DeviceError);
  CHECK(bar0.write_count() == 0);
}

void programming() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  board(bar0);
  bar0.poke(0x1371d8, 0x7fff0000u);   // bits outside 0x80003f3f survive stage 0
  const vb::NvVbiosPllLimits limits = gpc_limits();
  NvFermiClockSetting set[2];
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Gpc, 300000, &limits, nullptr, &set[0]) == NvFermiStatus::Ok);
  CHECK(nvf_clock_calc(gf100, bar0, kXtal, NvFermiClockDomain::Hub07, 108000, nullptr, nullptr, &set[1]) == NvFermiStatus::Ok);
  bar0.clear_log();
  CHECK(nvf_clock_program(bar0, time, set) == NvFermiStatus::Ok);
  const uint32_t sel = (1u << 0) | (1u << 7) | (1u << 8);
  CHECK(bar0.wrote_exactly({
      // Stage 0: HUB07's divider-path source (GPC is on its PLL path).
      {0x1371d8, 0x7fff0000u & ~0x80003f3fu},
      {0x137168, 0x30000},
      // Stage 1: both to the divider path.
      {0x137100, sel & ~1u},
      {0x137100, sel & ~1u & ~4u},
      // Stage 2: GPC's PLL off, reprogrammed, locked (bit 17 stays set in the model), sync; HUB07's PLL off.
      {0x137000, 0x00020001},
      {0x137000, 0x00020000},
      {0x137004, 4u << 16 | 44u << 8 | 1u},
      {0x137000, 0x00020001},
      {0x137000, 0x00020001},
      {0x137000, 0x00020011},
      {0x137000, 0x00020015},
      {0x137040, 0},
      {0x137040, 0},
      // Stage 3: GPC to the PLL path.
      {0x137100, (sel & ~1u & ~4u) | 1u},
      // Stage 4: the final dividers within 0x3f3f (bit 31 of 0x137250 is outside the mask and kept).
      {0x137250, 0x80000000u},
      {0x137258, 0x80000000u},
  }));

  // The lock never comes: Timeout after 2 s, GPC stays on its divider path.
  RegisterModel b2("bar0", kBar0);
  FakeDriverTime t2;
  board(b2);
  b2.poke(0x137000, 1);
  CHECK(nvf_clock_program(b2, t2, ArrayView<const NvFermiClockSetting>(set, 1)) == NvFermiStatus::Timeout);
  CHECK(t2.total_delay_us() >= kNvfWaitUs && (b2.peek(0x137100) & 1u) == 0 && b2.writes_to(0x137250).empty());

  // Refused before any write: an empty set, a domain twice, a PLL path without coefficients, coefficients on a PLL-less domain, HUB06
  // leaving its PLL while HUB01 (not in the set) runs from it.
  RegisterModel b3("bar0", kBar0);
  board(b3);
  CHECK(nvf_clock_program(b3, t2, ArrayView<const NvFermiClockSetting>()) == NvFermiStatus::BadArgument);
  NvFermiClockSetting twice[2] = {set[1], set[1]};
  CHECK(nvf_clock_program(b3, t2, twice) == NvFermiStatus::BadArgument);
  NvFermiClockSetting bad = set[0];
  bad.coefficients = 0;
  CHECK(nvf_clock_program(b3, t2, ArrayView<const NvFermiClockSetting>(&bad, 1)) == NvFermiStatus::BadArgument);
  bad.domain = NvFermiClockDomain::Copy;
  bad.coefficients = 0x10101;
  CHECK(nvf_clock_program(b3, t2, ArrayView<const NvFermiClockSetting>(&bad, 1)) == NvFermiStatus::BadArgument);
  NvFermiClockSetting hub06;
  CHECK(nvf_clock_calc(gf100, b3, kXtal, NvFermiClockDomain::Hub06, 27000, nullptr, nullptr, &hub06) == NvFermiStatus::Ok && !hub06.pll_path);
  CHECK(nvf_clock_program(b3, t2, ArrayView<const NvFermiClockSetting>(&hub06, 1)) == NvFermiStatus::BadArgument);
  CHECK(b3.write_count() == 0);
  // With HUB01 moved off the PLL in the same set it is allowed.
  NvFermiClockSetting pair[2] = {hub06, {}};
  CHECK(nvf_clock_calc(gf100, b3, kXtal, NvFermiClockDomain::Hub01, 27000, nullptr, &hub06, &pair[1]) == NvFermiStatus::Ok);
  CHECK(nvf_clock_program(b3, t2, pair) == NvFermiStatus::Ok);
  CHECK((b3.peek(0x137100) & ((1u << 7) | (1u << 8))) == 0 && (b3.peek(0x1370e0) & 1u) == 0);
}

}  // namespace

int main() {
  reading();
  divider();
  choosing();
  programming();
  return nvfermitest::report("NvFermiClockTest");
}
