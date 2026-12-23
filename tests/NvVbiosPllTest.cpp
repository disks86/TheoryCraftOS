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

// NvVbiosPll: the PLL limits table of every version with the fixed maps and fix-ups, the three coefficient searches (checked against
// an exhaustive search over the same limits), and the register writes of pll_set per generation (docs/Hardware/Nvidia/VideoBios.md
// section 12). Truncation and bit-flip loops over the table.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_vbios;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar0 = 0x1000000;
constexpr uint32_t kTable = 0x400;

VbiosBuilder base_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 16, kImageTypePcAt, true);
  return b;
}

bool open_rom(const VbiosBuilder& b, NvVbiosRom* rom) { return rom->open(b.view()) == NvVbiosRomStatus::Ok; }

uint64_t diff(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

void test_crystal_and_maps() {
  CHECK(crystal_from_straps(0) == 13500);
  CHECK(crystal_from_straps(1u << 6) == 14318);
  CHECK(crystal_from_straps(1u << 22) == 27000);
  CHECK(crystal_from_straps((1u << 22) | (1u << 6) | 0x1234) == 25000);

  uint32_t reg = 0;
  CHECK(pll_register_for_type(0x30, kPllCore, &reg) && reg == 0x680500);
  CHECK(pll_register_for_type(0x30, kPllMemory, &reg) && reg == 0x680504);
  CHECK(pll_register_for_type(0x11, kPllVpll1, &reg) && reg == 0x680520);
  CHECK(pll_register_for_type(0x44, kPllCore, &reg) && reg == 0x004000);
  CHECK(pll_register_for_type(0x67, kPllMemory, &reg) && reg == 0x004020);
  CHECK(pll_register_for_type(0x40, kPllVpll0, &reg) && reg == 0x680508);
  CHECK(!pll_register_for_type(0x40, kPllShader, &reg) && reg == 0);
  CHECK(pll_register_for_type(0x50, kPllNvio, &reg) && reg == 0x4000);
  CHECK(pll_register_for_type(0x50, kPllZ, &reg) && reg == 0xe810);
  CHECK(pll_register_for_type(0x50, kPllR2, &reg) && reg == 0xe824);
  CHECK(pll_register_for_type(0x50, kPllVpll1, &reg) && reg == 0x614900);
  CHECK(pll_register_for_type(0x84, kPllVdec, &reg) && reg == 0x4030);
  CHECK(pll_register_for_type(0xac, kPllR1, &reg) && reg == 0xe818);
  CHECK(!pll_register_for_type(0x92, kPllZ, &reg));      // G84 - G98 map has no ZPLL
  CHECK(!pll_register_for_type(0x92, kPllNvio, &reg));
  CHECK(!pll_register_for_type(0xa3, kPllCore, &reg));   // GT215 is outside the fixed maps
  CHECK(!pll_register_for_type(0xc0, kPllCore, &reg));
}

// Version 0x40: two entries (core 0x137000, VPLL0 0x00e800) each pointing at a limits block.
VbiosBuilder table40() {
  VbiosBuilder b = base_rom();
  b.bytes(kTable, {0x40, 4, 11, 2});
  const uint32_t e0 = kTable + 4, e1 = e0 + 11;
  b.u8(e0, kPllCore);
  b.u16(e0 + 1, 0x500);
  b.u32(e0 + 3, 0x137000);
  b.u16(e0 + 7, 100);
  b.u16(e0 + 9, 27);
  b.u8(e1, kPllVpll0);
  b.u16(e1 + 1, 0x520);
  b.u32(e1 + 3, 0x00e800);
  b.u16(e1 + 9, 0);   // reference 0: the crystal
  // Core block: VCO 1000 - 2000 MHz, input 13 - 50 MHz, M 1 - 255, N 8 - 255, P 1 - 63.
  b.u16(0x500, 1000);
  b.u16(0x502, 2000);
  b.u16(0x504, 13);
  b.u16(0x506, 50);
  b.bytes(0x508, {1, 255, 8, 255, 1, 63});
  // VPLL block: VCO 1000 - 2000 MHz, input 25 - 100, M 1 - 4, N 30 - 120, P 1 - 32.
  b.u16(0x520, 1000);
  b.u16(0x522, 2000);
  b.u16(0x524, 25);
  b.u16(0x526, 100);
  b.bytes(0x528, {1, 4, 30, 120, 1, 32});
  return b;
}

void test_table40() {
  VbiosBuilder b = table40();
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosPllContext c;
  c.chipset = 0xc4;
  c.chip = 0xc4;
  c.crystal_khz = 27000;
  NvVbiosPllLimits l;
  CHECK(find_pll_limits(rom, kTable, c, true, kPllCore, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.version == 0x40 && l.type == kPllCore && l.reg == 0x137000 && l.ref_khz == 27000);
  CHECK(l.vco1_min == 1000000 && l.vco1_max == 2000000 && l.vco1_in_min == 13000 && l.vco1_in_max == 50000);
  CHECK(l.m1_min == 1 && l.m1_max == 255 && l.n1_min == 8 && l.n1_max == 255 && l.p_min == 1 && l.p_max == 63 && l.vco2_max == 0);

  CHECK(find_pll_limits(rom, kTable, c, false, 0x00e800, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.type == kPllVpll0 && l.ref_khz == 27000 && l.n1_min == 30 && l.n1_max == 120 && l.m1_max == 4);
  c.crystal_khz = 25000;
  CHECK(find_pll_limits(rom, kTable, c, true, kPllVpll0, &l) == NvVbiosTableStatus::Ok && l.ref_khz == 25000);

  // A PLL that is not in the table is absent, with the version kept so the caller does not fall back.
  CHECK(find_pll_limits(rom, kTable, c, true, kPllMemory, &l) == NvVbiosTableStatus::Absent && l.version == 0x40);
  CHECK(find_pll_limits(rom, 0, c, true, kPllCore, &l) == NvVbiosTableStatus::Absent && l.version == 0);

  // Bad headers.
  b.u8(kTable + 1, 3);
  CHECK(open_rom(b, &rom) && find_pll_limits(rom, kTable, c, true, kPllCore, &l) == NvVbiosTableStatus::Invalid);
  b.u8(kTable + 1, 4);
  b.u8(kTable + 2, 10);
  CHECK(open_rom(b, &rom) && find_pll_limits(rom, kTable, c, true, kPllCore, &l) == NvVbiosTableStatus::Invalid);
  b.u8(kTable + 2, 11);
  b.u8(kTable, 0x60);
  CHECK(open_rom(b, &rom) && find_pll_limits(rom, kTable, c, true, kPllCore, &l) == NvVbiosTableStatus::UnknownVersion);
  // A block pointer beyond the image.
  VbiosBuilder far = table40();
  far.u16(kTable + 4 + 1, 0x1ffc);
  CHECK(open_rom(far, &rom) && find_pll_limits(rom, kTable, c, true, kPllCore, &l) == NvVbiosTableStatus::Truncated);
}

void test_table50() {
  VbiosBuilder b = base_rom();
  b.bytes(kTable, {0x50, 5, 19, 1, 0xee});
  const uint32_t e = kTable + 5;
  b.u8(e, kPllVpll1);
  b.u16(e + 1, 27);
  b.u16(e + 3, 100);
  b.u16(e + 5, 1600);
  b.u16(e + 7, 3200);
  b.u16(e + 9, 27);
  b.u16(e + 11, 27);
  b.bytes(e + 13, {1, 1, 59, 118, 1, 31});
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosPllContext c;
  c.chipset = 0x172;
  NvVbiosPllLimits l;
  CHECK(find_pll_limits(rom, kTable, c, true, kPllVpll1, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.ref_khz == 27000 && l.vco1_min == 1600000 && l.vco1_max == 3200000 && l.vco1_in_min == 27000 && l.vco1_in_max == 27000);
  CHECK(l.m1_min == 1 && l.m1_max == 1 && l.n1_min == 59 && l.n1_max == 118 && l.p_min == 1 && l.p_max == 31 && l.reg == 0);
  // Version 0x50 has no registers: a lookup by register finds nothing.
  CHECK(find_pll_limits(rom, kTable, c, false, 0x00e800, &l) == NvVbiosTableStatus::Absent);
  // The 0x50 entry must hold the fields.
  b.u8(kTable + 2, 18);
  CHECK(open_rom(b, &rom) && find_pll_limits(rom, kTable, c, true, kPllVpll1, &l) == NvVbiosTableStatus::Invalid);
}

void test_table30() {
  VbiosBuilder b = base_rom();
  b.bytes(kTable, {0x30, 4, 7, 1});
  const uint32_t e = kTable + 4;
  b.u8(e, kPllVpll0);
  b.u16(e + 1, 0x600);
  b.u32(e + 3, 0x614100);
  b.u16(0x600, 100);
  b.u16(0x602, 400);
  b.u16(0x604, 400);
  b.u16(0x606, 1000);
  b.u16(0x608, 2);
  b.u16(0x60a, 50);
  b.u16(0x60c, 25);
  b.u16(0x60e, 400);
  b.bytes(0x610, {2, 255, 1, 255, 1, 31, 1, 31});
  b.u8(0x619, 6);
  b.u8(0x61b, 3);
  b.u32(0x61c, 27000);
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosPllContext c;
  c.chipset = 0x92;
  c.chip = 0x92;
  NvVbiosPllLimits l;
  CHECK(find_pll_limits(rom, kTable, c, false, 0x614100, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.type == kPllVpll0 && l.vco1_min == 100000 && l.vco1_max == 400000 && l.vco2_min == 400000 && l.vco2_max == 1000000);
  CHECK(l.vco1_in_min == 2000 && l.vco2_in_min == 50000 && l.vco1_in_max == 25000 && l.vco2_in_max == 400000);
  CHECK(l.n1_min == 2 && l.n1_max == 255 && l.m1_min == 1 && l.m1_max == 255 && l.n2_min == 1 && l.n2_max == 31 && l.m2_min == 1 && l.m2_max == 31);
  CHECK(l.p_max == 6 && l.p_max_usable == 6 && l.p_bias == 3 && l.ref_khz == 27000);
}

// Version 0x20 with two entries; the second is longer than 0x22 bytes so it carries a reference clock.
VbiosBuilder table20(uint8_t entry_length) {
  VbiosBuilder b = base_rom();
  b.bytes(kTable, {0x21, 4, entry_length, 2});
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t e = kTable + 4 + i * entry_length;
    b.u32(e, i == 0 ? 0x680500 : 0x680508);
    b.u16(e + 4, 100 + i);
    b.u16(e + 6, 300);
    b.u16(e + 8, 0);
    b.u16(e + 10, 0);
    b.u16(e + 12, 1);
    b.u16(e + 14, 0);
    b.u16(e + 16, 40);
    b.u16(e + 18, 0);
    b.bytes(e + 20, {1, 255, 1, 13, 0, 0, 0, 0});
    b.u8(e + 29, 7);
    b.u8(e + 30, 1);
    if (entry_length > 0x22) b.u32(e + 31, 13500);
  }
  return b;
}

void test_table20() {
  VbiosBuilder b = table20(0x23);
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosPllContext c;
  c.chipset = 0x34;
  c.chip = 0x34;
  c.crystal_khz = 14318;
  NvVbiosPllLimits l;
  CHECK(find_pll_limits(rom, kTable, c, true, kPllVpll0, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.reg == 0x680508 && l.vco1_min == 101000 && l.vco1_max == 300000 && l.vco1_in_min == 1000 && l.vco1_in_max == 40000);
  CHECK(l.p_max == 7 && l.p_max_usable == 6 && l.p_bias == 1 && l.ref_khz == 13500 && l.m1_max == 13);
  // VPLL1 has no entry: the first entry is the default, and stands for VPLL1's register.
  CHECK(find_pll_limits(rom, kTable, c, true, kPllVpll1, &l) == NvVbiosTableStatus::Ok && l.reg == 0x680520 && l.vco1_min == 100000);
  // A chip byte of 0x60 or more keeps the table's max P.
  c.chip = 0x60;
  CHECK(find_pll_limits(rom, kTable, c, false, 0x680500, &l) == NvVbiosTableStatus::Ok && l.p_max_usable == 7);
  // Without the reference clock field, the crystal.
  VbiosBuilder s = table20(0x1f);
  CHECK(open_rom(s, &rom) && find_pll_limits(rom, kTable, c, false, 0x680508, &l) == NvVbiosTableStatus::Ok && l.ref_khz == 14318);
  VbiosBuilder z = table20(0x1e);
  CHECK(open_rom(z, &rom) && find_pll_limits(rom, kTable, c, false, 0x680508, &l) == NvVbiosTableStatus::Invalid);
}

void test_table10_and_bmp() {
  VbiosBuilder b = base_rom();
  b.u8(kTable, 0x10);
  const uint32_t v = kTable + 1;
  b.u32(v + 0, 100000);
  b.u32(v + 4, 350000);
  b.u32(v + 8, 400000);
  b.u32(v + 12, 1000000);
  b.u32(v + 16, 1000);
  b.u32(v + 20, 50000);
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosBmpInfo bmp;
  bmp.pll_limits_table.present = true;
  bmp.pll_limits_table.value = kTable;
  NvVbiosPllContext c;
  c.chipset = 0x35;
  c.chip = 0x35;
  c.bmp = &bmp;
  c.crystal_khz = 13500;
  NvVbiosPllLimits l;
  // BIT pointer 0: the BMP's pointer (header of one byte).
  CHECK(find_pll_limits(rom, 0, c, true, kPllMemory, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.version == 0x10 && l.reg == 0x680504 && l.vco1_min == 100000 && l.vco1_max == 350000 && l.vco2_min == 400000);
  CHECK(l.vco2_max == 1000000 && l.vco1_in_min == 1000 && l.vco2_in_min == 50000 && l.vco1_in_max == kPllUnlimited);
  CHECK(l.p_max == 7 && l.p_max_usable == 6 && l.n1_min == 1 && l.n1_max == 255 && l.m1_max == 13 && l.n2_min == 4);
  CHECK(l.n2_max == 0x1f && l.m2_max == 4 && l.ref_khz == 13500);
  c.chip = 0x36;
  CHECK(find_pll_limits(rom, 0, c, false, 0x680500, &l) == NvVbiosTableStatus::Ok && l.n1_min == 5 && l.n2_max == 0x28);
  // The BMP form reads only the version byte, so an 0x2x version there uses the one-entry layout at +1.
  b.u8(kTable, 0x20);
  CHECK(open_rom(b, &rom) && find_pll_limits(rom, 0, c, false, 0x680500, &l) == NvVbiosTableStatus::Ok);
}

void test_fallback() {
  NvVbiosBmpInfo bmp;
  bmp.max_vco_khz = 300000;
  bmp.min_vco_khz = 90000;
  NvVbiosPllContext c;
  c.chipset = 0x10;
  c.chip = 0x10;
  c.crystal_khz = 13500;
  NvVbiosPllLimits l;
  CHECK(fallback_pll_limits(c, true, kPllVpll0, &l) && l.reg == 0x680508 && l.vco1_min == 128000 && l.vco1_max == 256000);
  CHECK(l.m1_min == 7 && l.m1_max == 13 && l.p_max == 4 && l.n1_max == 255 && l.ref_khz == 13500 && l.vco2_max == 0);
  c.bmp = &bmp;
  c.crystal_khz = 14318;
  c.chip = 0x11;
  CHECK(fallback_pll_limits(c, false, 0x680520, &l) && l.vco1_min == 90000 && l.vco1_max == 300000 && l.m1_min == 1 && l.m1_max == 14);
  CHECK(l.p_max == 4);
  c.chip = 0x17;
  CHECK(fallback_pll_limits(c, false, 0x680520, &l) && l.p_max == 5);
  c.chip = 0x1a;
  CHECK(fallback_pll_limits(c, false, 0x680520, &l) && l.p_max == 4);
  c.chip = 0x05;
  CHECK(fallback_pll_limits(c, false, 0x680520, &l) && l.m1_min == 8 && l.m1_max == 14);
  CHECK(!fallback_pll_limits(c, true, kPllShader, &l));
  // C51: SEL_CLK selects the 200 / 25 MHz reference per VPLL.
  c.chipset = 0x4e;
  c.chip = 0x51;
  c.c51_state = true;
  c.sel_clk = 0x20;
  c.cr27 = 0xa2;
  CHECK(fallback_pll_limits(c, false, 0x680508, &l) && l.ref_khz == 200000);
  c.cr27 = 0xa3;
  CHECK(fallback_pll_limits(c, false, 0x680508, &l) && l.ref_khz == 25000);
  CHECK(fallback_pll_limits(c, false, 0x680520, &l) && l.ref_khz == 14318);   // VPLL1 needs bit 7
  c.sel_clk = 0x80;
  CHECK(fallback_pll_limits(c, false, 0x680520, &l) && l.ref_khz == 25000);
}

// --- Algorithms --------------------------------------------------------------------------------------------------------------------------

NvVbiosPllLimits nv04_vpll() {
  NvVbiosPllLimits l;
  l.vco1_min = 128000;
  l.vco1_max = 350000;
  l.vco1_in_min = 0;
  l.vco1_in_max = kPllUnlimited;
  l.n1_min = 1;
  l.n1_max = 255;
  l.m1_min = 1;
  l.m1_max = 13;
  l.p_min = 0;
  l.p_max = 6;
  l.p_max_usable = 6;
  l.ref_khz = 13500;
  return l;
}

// Exhaustive search of the single-stage space: the least error the algorithm can find.
uint64_t best_single(const NvVbiosPllLimits& l, uint32_t m_max, uint32_t f) {
  uint64_t best = ~uint64_t{0};
  for (uint32_t p = l.p_min; p <= l.p_max_usable; ++p) {
    const uint64_t clk = uint64_t{f} << p;
    if (clk < l.vco1_min || clk > l.vco1_max) continue;
    for (uint32_t m = l.m1_min; m <= m_max; ++m) {
      const uint64_t n = (clk * m + l.ref_khz / 2) / l.ref_khz;
      if (n < l.n1_min || n > l.n1_max) continue;
      const uint64_t div = uint64_t{1} << p;
      const uint64_t calc = ((n * l.ref_khz + div / 2) / div + m / 2) / m;
      if (diff(calc, f) < best) best = diff(calc, f);
    }
  }
  return best;
}

void test_single() {
  const NvVbiosPllLimits l = nv04_vpll();
  NvVbiosPllContext c;
  c.chip = 0x30;
  c.bios_major = 0x60;
  NvVbiosPllCoefficients k;
  for (uint32_t f = 25000; f <= 340000; f += 7919) {
    const uint32_t got = pll_calc_single(l, c, f, &k);
    CHECK(got != 0 && k.n2 == 1 && k.m2 == 1);
    const uint64_t div = uint64_t{1} << k.p;
    CHECK(got == ((uint64_t{k.n1} * l.ref_khz + div / 2) / div + k.m1 / 2) / k.m1);
    CHECK(diff(got, f) == best_single(l, l.m1_max, f));
    CHECK((uint64_t{f} << k.p) >= l.vco1_min && (uint64_t{f} << k.p) <= l.vco1_max + f / 200);
  }
  // An exact frequency: 13.5 MHz x 20 / 1 / 2^1 = 135 MHz.
  CHECK(pll_calc_single(l, c, 135000, &k) == 135000);
  // BIOS below 0x60: M max shrinks with the target on chips below NV40 (6 above 150 MHz, 4 above 200, 2 above 340).
  c.bios_major = 0x05;
  CHECK(pll_calc_single(l, c, 210000, &k) != 0 && k.m1 <= 4);
  CHECK(diff(k.khz, 210000) == best_single(l, 4, 210000));
  c.chip = 0x11;   // below NV17: 6 above 250 MHz
  CHECK(pll_calc_single(l, c, 260000, &k) != 0 && k.m1 <= 6);
  // A target below VCO min << maxP widens the VCO range to f x maxP .. twice that.
  NvVbiosPllLimits low = l;
  low.vco1_min = 300000;
  low.p_max_usable = 2;
  CHECK(pll_calc_single(low, c, 20000, &k) == 0 || (uint64_t{20000} << k.p) >= 40000);
  // Nothing fits: no reference.
  NvVbiosPllLimits none = l;
  none.ref_khz = 0;
  CHECK(pll_calc_single(none, c, 100000, &k) == 0 && k.khz == 0);
  CHECK(pll_calc_single(l, c, 0, &k) == 0);
}

void test_double() {
  NvVbiosPllLimits l;
  l.vco1_min = 100000;
  l.vco1_max = 400000;
  l.vco2_min = 400000;
  l.vco2_max = 1000000;
  l.vco1_in_min = 1000;
  l.vco1_in_max = 25000;
  l.vco2_in_min = 5000;
  l.vco2_in_max = 400000;
  l.n1_min = 1;
  l.n1_max = 255;
  l.m1_min = 1;
  l.m1_max = 13;
  l.n2_min = 4;
  l.n2_max = 40;
  l.m2_min = 1;
  l.m2_max = 4;
  l.p_max = 7;
  l.p_max_usable = 6;
  l.ref_khz = 27000;
  NvVbiosPllContext c;
  c.chip = 0x40;
  NvVbiosPllCoefficients k;
  for (uint32_t f = 50000; f <= 480000; f += 13001) {
    const uint32_t got = pll_calc_double(l, c, f, &k);
    CHECK(got != 0);
    const uint64_t vco1 = uint64_t{l.ref_khz} * k.n1 / k.m1;
    const uint64_t vco2 = vco1 * k.n2 / k.m2;
    CHECK(got == (vco2 >> k.p));
    CHECK(vco1 >= l.vco1_min && vco1 <= l.vco1_max && vco2 >= l.vco2_min && k.n2 / k.m2 >= 4 && k.n2 / k.m2 <= 10);
    CHECK(diff(got, f) * 200 <= f);   // within 0.5 %
  }
  // log2P: the largest with f <= (vco2 max - 0.5 %) / 2 >> log2P, capped at the usable max.
  CHECK(pll_calc_double(l, c, 30000, &k) != 0 && k.p == 5);   // 30000 <= 497500 >> 4, > 497500 >> 5
  CHECK(pll_calc_double(l, c, 600000, &k) != 0 && k.p == 0);
  // Fixed gain: the second stage is bypassed.
  NvVbiosPllLimits fixed = l;
  fixed.n2_min = fixed.n2_max = 1;
  fixed.m2_min = fixed.m2_max = 1;
  fixed.vco2_in_min = 0;
  fixed.vco1_max = 1000000;
  fixed.vco2_in_max = kPllUnlimited;
  CHECK(pll_calc_double(fixed, c, 337500, &k) == 337500 && k.n2 == 1 && k.m2 == 1);
  // The NV04 choice: no VCO2 or a single-stage PLL use the single search.
  NvVbiosPllCoefficients s;
  CHECK(pll_calc_nv04(l, c, true, 135000, &s) == pll_calc_single(l, c, 135000, &k) && s.n2 == 1);
  NvVbiosPllLimits one = l;
  one.vco2_max = 0;
  CHECK(pll_calc_nv04(one, c, false, 135000, &s) == pll_calc_single(one, c, 135000, &k));
  CHECK(pll_calc_nv04(l, c, false, 135000, &s) == pll_calc_double(l, c, 135000, &k));
}

NvVbiosPllLimits gt215_vpll() {
  NvVbiosPllLimits l;
  l.vco1_min = 1600000;
  l.vco1_max = 3200000;
  l.vco1_in_min = 27000;
  l.vco1_in_max = 27000;
  l.m1_min = 1;
  l.m1_max = 1;
  l.n1_min = 59;
  l.n1_max = 118;
  l.p_min = 1;
  l.p_max = 31;
  l.ref_khz = 27000;
  return l;
}

void test_gt215() {
  NvVbiosPllLimits l = gt215_vpll();
  NvVbiosPllCoefficients k;
  // 148.5 MHz: P = 3200000 / 148500 = 21; t = 148500 x 21 = 3118500; N = 115, rem 13500 (= ref / 2, so no decrement); fN = 0.
  CHECK(pll_calc_gt215(l, 148500, true, &k) == 148500 && k.p == 21 && k.m1 == 1 && k.n1 == 115 && k.fn == 0);
  // A fractional target: the output formula with fN reproduces the target within one part in 8192 of the reference.
  for (uint32_t f = 100000; f <= 600000; f += 12345) {
    const uint32_t got = pll_calc_gt215(l, f, true, &k);
    CHECK(got != 0 && k.n1 >= l.n1_min && k.n1 <= l.n1_max);
    const int64_t fraction = static_cast<int16_t>(k.fn);
    const int64_t exact_times = int64_t{l.ref_khz} * (int64_t{k.n1} * 8192 + fraction + 4096);
    CHECK(static_cast<int64_t>(got) == exact_times / (8192 * int64_t{k.m1} * k.p));
    CHECK(diff(got, f) <= 2);
  }
  // Integer PLLs: the best of the M range, N rounded.
  NvVbiosPllLimits core = l;
  core.vco1_min = 500000;
  core.vco1_max = 1400000;
  core.vco1_in_min = 5000;
  core.vco1_in_max = 30000;
  core.m1_max = 255;
  core.n1_min = 8;
  core.n1_max = 255;
  core.p_max = 63;
  for (uint32_t f = 100000; f <= 700000; f += 33333) {
    const uint32_t got = pll_calc_gt215(core, f, false, &k);
    CHECK(got != 0 && k.fn == 0 && got == uint64_t{core.ref_khz} * k.n1 / k.m1 / k.p);
    // Exhaustive check of the same M range.
    const uint32_t p = core.vco1_max / f < core.p_max ? core.vco1_max / f : core.p_max;
    const uint32_t lm = (core.ref_khz + core.vco1_in_max) / core.vco1_in_max;
    const uint32_t hm = (core.ref_khz + core.vco1_in_min) / core.vco1_in_min;
    uint64_t best = ~uint64_t{0};
    for (uint32_t m = lm; m <= hm; ++m) {
      const uint64_t t = uint64_t{f} * p * m;
      uint64_t n = t / core.ref_khz;
      if (t % core.ref_khz >= core.ref_khz / 2) ++n;
      if (n < core.n1_min || n > core.n1_max) continue;
      const uint64_t r = uint64_t{core.ref_khz} * n / m / p;
      if (diff(r, f) < best) best = diff(r, f);
    }
    CHECK(diff(got, f) == best);
  }
  // Out of range: N above its maximum for every M.
  NvVbiosPllLimits tight = l;
  tight.n1_max = 60;
  CHECK(pll_calc_gt215(tight, 148500, true, &k) == 0);
  CHECK(pll_calc_gt215(l, 0, true, &k) == 0);
}

// --- Programming -------------------------------------------------------------------------------------------------------------------------

void test_generations() {
  CHECK(pll_generation(0x04) == NvVbiosPllGeneration::Nv04);
  CHECK(pll_generation(0x35) == NvVbiosPllGeneration::Nv04);
  CHECK(pll_generation(0x4e) == NvVbiosPllGeneration::Nv40);
  CHECK(pll_generation(0x67) == NvVbiosPllGeneration::Nv40);
  CHECK(pll_generation(0x50) == NvVbiosPllGeneration::Nv50);
  CHECK(pll_generation(0xac) == NvVbiosPllGeneration::Nv50);
  CHECK(pll_generation(0xa3) == NvVbiosPllGeneration::Gt215);
  CHECK(pll_generation(0xaf) == NvVbiosPllGeneration::Gt215);
  CHECK(pll_generation(0xc0) == NvVbiosPllGeneration::Gf100);
  CHECK(pll_generation(0x13b) == NvVbiosPllGeneration::Gf100);
  CHECK(pll_generation(0x140) == NvVbiosPllGeneration::Gv100);
  CHECK(pll_generation(0x162) == NvVbiosPllGeneration::Tu102);
  CHECK(pll_generation(0x170) == NvVbiosPllGeneration::Ga100);
  CHECK(pll_generation(0x1b2) == NvVbiosPllGeneration::Ga100);
}

void test_programming() {
  NvVbiosPllCoefficients k;
  k.n1 = 0x55;
  k.m1 = 0x0d;
  k.n2 = 0x21;
  k.m2 = 0x03;
  k.p = 5;
  k.fn = 0xf123;

  {  // NV04 single stage
    RegisterModel regs("bar0", kBar0);
    NvVbiosPllLimits l = nv04_vpll();
    l.reg = 0x680508;
    NvVbiosPllCoefficients one = k;
    one.n2 = one.m2 = 1;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Nv04, l, one) == NvVbiosPllStatus::Ok);
    CHECK(regs.wrote_exactly({{0x680508, 0x0d | 0x55 << 8 | 5 << 16}}));
    // A two-stage result belongs to NV30NV40.md's sequence.
    l.vco2_max = 1000000;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Nv40, l, k) == NvVbiosPllStatus::Unsupported);
  }
  {  // NV50 VPLL
    RegisterModel regs("bar0", kBar0);
    regs.define(0x614104).reset_value(0xff00ff00);
    regs.define(0x614108).reset_value(0xffffffff);
    NvVbiosPllLimits l;
    l.type = kPllVpll0;
    l.reg = 0x614100;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Nv50, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.peek(0x614100) == 0x10000611);
    CHECK(regs.peek(0x614104) == (0xff00ff00u | 0x0d << 16 | 0x55));
    CHECK(regs.peek(0x614108) == (0x8000ff00u | 5u << 28 | 0x03 << 16 | 0x21));
    CHECK(regs.violations().empty());
  }
  {  // NV50 memory and others
    RegisterModel regs("bar0", kBar0);
    regs.define(0x4008).reset_value(0xffffffff);
    regs.define(0x4028).reset_value(0xffffffff);
    NvVbiosPllLimits l;
    l.type = kPllMemory;
    l.reg = 0x4008;
    l.p_bias = 2;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Nv50, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.peek(0x4008) == (0xfe00ffffu | 5u << 22 | 2u << 19 | 5u << 16) && regs.peek(0x400c) == (0x55u << 8 | 0x0d));
    l.type = kPllCore;
    l.reg = 0x4028;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Nv50, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.peek(0x4028) == (0xfff8ffffu | 5u << 16) && regs.peek(0x402c) == (0x55u << 8 | 0x0d));
  }
  {  // GT215 VPLL; other PLLs are not this document's
    RegisterModel regs("bar0", kBar0);
    regs.define(0x614104).reset_value(0xffffffff);
    NvVbiosPllLimits l;
    l.type = kPllVpll0;
    l.reg = 0x614100;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Gt215, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.peek(0x614100) == 0x50000610 && regs.peek(0x614104) == (0xffc00000u | 5u << 16 | 0x0du << 8 | 0x55));
    CHECK(regs.peek(0x614108) == 0xf123);
    l.type = kPllCore;
    l.reg = 0x4200;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Gt215, l, k) == NvVbiosPllStatus::Unsupported);
  }
  {  // GF100
    RegisterModel regs("bar0", kBar0);
    regs.define(0x61410c).reset_value(0x3);
    NvVbiosPllLimits l;
    l.type = kPllVpll0;
    l.reg = 0x614100;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Gf100, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.peek(0x61410c) == 0x103 && regs.peek(0x614104) == (5u << 16 | 0x55u << 8 | 0x0d));
    CHECK(regs.peek(0x614110) == 0xf1230000u);
  }
  {  // GV100, TU102, GA100 per head
    RegisterModel regs("bar0", kBar0);
    NvVbiosPllLimits l;
    l.type = kPllVpll1;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Gv100, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.wrote_exactly({{0xef50, 0xf1230000u}, {0xef44, 5u << 16 | 0x55u << 8 | 0x0d}}));
    regs.clear_log();
    CHECK(program_pll(regs, NvVbiosPllGeneration::Tu102, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.wrote_exactly({{0xef50, 0xf1230000u}, {0xef44, 5u << 16 | 0x55u << 8 | 0x0d}, {0xef4c, 0x900}, {0xef40, 0x02000014}}));
    regs.clear_log();
    l.type = kPllVpll3;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Ga100, l, k) == NvVbiosPllStatus::Ok);
    CHECK(regs.wrote_exactly({{0xefc0, 0x02080004}, {0xefd8, 0x55u << 16 | 0xf123}, {0xefc4, 5u << 16 | 0x0d}, {0xe9cc, 1}}));
    l.type = kPllCore;
    CHECK(program_pll(regs, NvVbiosPllGeneration::Ga100, l, k) == NvVbiosPllStatus::Unsupported);
  }
}

void test_set_pll() {
  // TU102 with a 0x50 table: VPLL0 at 148.5 MHz.
  VbiosBuilder b = base_rom();
  b.bytes(kTable, {0x50, 4, 19, 1});
  const uint32_t e = kTable + 4;
  b.u8(e, kPllVpll0);
  b.u16(e + 1, 27);
  b.u16(e + 5, 1600);
  b.u16(e + 7, 3200);
  b.u16(e + 9, 27);
  b.u16(e + 11, 27);
  b.bytes(e + 13, {1, 1, 59, 118, 1, 31});
  NvVbiosRom rom;
  CHECK(open_rom(b, &rom));
  NvVbiosPllContext c;
  c.chipset = 0x164;
  RegisterModel regs("bar0", kBar0);
  NvVbiosPllCoefficients k;
  CHECK(set_pll(rom, kTable, c, regs, true, kPllVpll0, 148500, &k) == NvVbiosPllStatus::Ok && k.khz == 148500);
  CHECK(regs.wrote_exactly({{0xef10, 0}, {0xef04, 21u << 16 | 115u << 8 | 1}, {0xef0c, 0x900}, {0xef00, 0x02000014}}));
  CHECK(set_pll(rom, kTable, c, regs, true, kPllVpll1, 148500, &k) == NvVbiosPllStatus::NoLimits);
  b.u8(e + 16, 60);   // N max 60: nothing reaches 148.5 MHz
  CHECK(open_rom(b, &rom) && set_pll(rom, kTable, c, regs, true, kPllVpll0, 148500, &k) == NvVbiosPllStatus::NoSolution);
  b.u8(kTable + 2, 5);
  CHECK(open_rom(b, &rom) && set_pll(rom, kTable, c, regs, true, kPllVpll0, 148500, &k) == NvVbiosPllStatus::TableError);

  // NV40 without a table: the BMP fall-back, single-stage VPLL.
  NvVbiosPllContext old;
  old.chipset = 0x43;
  old.chip = 0x43;
  old.bios_major = 0x05;
  old.crystal_khz = 13500;
  RegisterModel r2("bar0", kBar0);
  CHECK(set_pll(rom, 0, old, r2, true, kPllVpll0, 135000, &k) == NvVbiosPllStatus::Ok && k.khz == 135000);
  CHECK(r2.wrote_exactly({{0x680508, k.m1 | k.n1 << 8 | k.p << 16}}));
  CHECK(set_pll(rom, 0, old, r2, true, kPllShader, 135000, &k) == NvVbiosPllStatus::NoLimits);
}

// Truncation and bit flips over the 0x40 table: never a crash, and every Ok result is within its own limits' ranges.
void test_truncation_and_flips() {
  const VbiosBuilder whole = table40();
  NvVbiosPllContext c;
  c.chipset = 0xc4;
  c.crystal_khz = 27000;
  for (size_t cut = kTable; cut <= 0x530; ++cut) {
    std::vector<uint8_t> bytes(whole.rom.begin(), whole.rom.begin() + static_cast<long>(cut));
    NvVbiosRom rom;
    if (rom.open(ConstByteView(bytes.data(), bytes.size())) != NvVbiosRomStatus::Ok) continue;
    NvVbiosPllLimits l;
    const NvVbiosTableStatus s = find_pll_limits(rom, kTable, c, true, kPllVpll0, &l);
    CHECK(cut >= 0x52e ? s == NvVbiosTableStatus::Ok : s != NvVbiosTableStatus::Ok);
  }
  for (size_t at = kTable; at < kTable + 26; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      VbiosBuilder b = table40();
      b.u8(at, static_cast<uint8_t>(b.rom[at] ^ (1u << bit)));
      NvVbiosRom rom;
      if (!open_rom(b, &rom)) continue;
      NvVbiosPllLimits l;
      if (find_pll_limits(rom, kTable, c, true, kPllCore, &l) == NvVbiosTableStatus::Ok) {
        NvVbiosPllCoefficients k;
        RegisterModel regs("bar0", kBar0);
        static_cast<void>(pll_calc_gt215(l, 400000, false, &k));
        static_cast<void>(set_pll(rom, kTable, c, regs, true, kPllCore, 400000, &k));
        CHECK(regs.violations().empty());
      }
    }
  }
}

}  // namespace

int main() {
  test_crystal_and_maps();
  test_table40();
  test_table50();
  test_table30();
  test_table20();
  test_table10_and_bmp();
  test_fallback();
  test_single();
  test_double();
  test_gt215();
  test_generations();
  test_programming();
  test_set_pll();
  test_truncation_and_flips();
  if (g_failed != 0) {
    printf("NvVbiosPllTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosPllTest: all passed\n");
  return 0;
}
