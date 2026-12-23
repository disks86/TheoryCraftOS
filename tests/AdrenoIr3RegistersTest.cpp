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

// Host test of the register-range rules and footprints (AdrenoIr3Registers) against docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 5.1
// (numbering, merged registers) and 5.4 (FULLREGFOOTPRINT, HALFREGFOOTPRINT).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Registers.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

RegisterRange full(uint8_t id, uint8_t count = 1) { return {id, count, false}; }
RegisterRange half(uint8_t id, uint8_t count = 1) { return {id, count, true}; }

void test_check_range() {
  const ChipInfo a430 = chip(0x04030000), a530 = chip(0x05030000), a630 = chip(0x06030001);
  CHECK(check_range(a630, full(0, 4)) == RangeStatus::Ok);
  CHECK(check_range(a630, full(0xbc, 4)) == RangeStatus::Ok);           // r47.x-r47.w
  CHECK(check_range(a630, full(0xbd, 4)) == RangeStatus::CrossesFile);  // runs into the shared file
  CHECK(check_range(a630, full(0, 0)) == RangeStatus::Empty);
  CHECK(check_range(a630, full(0xc0, 4)) == RangeStatus::Ok);           // r48 shared
  CHECK(check_range(a630, full(0xdc, 4)) == RangeStatus::Ok);           // r55.x-w
  CHECK(check_range(a630, full(0xdd, 4)) == RangeStatus::CrossesFile);
  CHECK(check_range(a430, full(0xc0)) == RangeStatus::InvalidRegister); // no shared registers before A5xx
  CHECK(check_range(a530, full(0xc0)) == RangeStatus::Ok);
  CHECK(check_range(a630, full(0xe0)) == RangeStatus::InvalidRegister); // reserved
  CHECK(check_range(a630, full(0xfc)) == RangeStatus::InvalidRegister); // "not used"
  CHECK(check_range(a630, full(0xf4)) == RangeStatus::Ok);              // a0.x
  CHECK(check_range(a630, full(0xf4, 2)) == RangeStatus::CrossesFile);  // a0.x is one register
  CHECK(check_range(a430, full(0xf5)) == RangeStatus::InvalidRegister); // a1.x from A5xx
  CHECK(check_range(a530, full(0xf5)) == RangeStatus::Ok);
  CHECK(check_range(a630, full(0xf8, 4)) == RangeStatus::Ok);           // p0.x-p0.w on A6xx
  CHECK(check_range(a630, full(0xf8, 5)) != RangeStatus::Ok);
  CHECK(check_range(a530, full(0xf8)) == RangeStatus::Ok);              // p0.x only before A6xx
  CHECK(check_range(a530, full(0xf8, 2)) != RangeStatus::Ok);
  CHECK(check_range(a530, full(0xf9)) == RangeStatus::InvalidRegister);
}

void test_overlap() {
  const ChipInfo a530 = chip(0x05030000), a630 = chip(0x06030001);
  // Same class, same kind: by regid.
  CHECK(ranges_overlap(a630, full(0, 4), full(3)));
  CHECK(!ranges_overlap(a630, full(0, 4), full(4)));
  CHECK(ranges_overlap(a530, half(8, 2), half(9)));
  // Separate files (A5xx): hr0.x and r0.x are different storage.
  CHECK(!ranges_overlap(a530, half(0), full(0)));
  // Merged (A6xx): hr0.x and hr0.y lie in r0.x; hr1.x (regid 4) lies in r0.z.
  CHECK(ranges_overlap(a630, half(0), full(0)));
  CHECK(ranges_overlap(a630, half(1), full(0)));
  CHECK(!ranges_overlap(a630, half(2), full(0)));
  CHECK(ranges_overlap(a630, half(2), full(1)));
  CHECK(ranges_overlap(a630, full(2), half(4)));
  CHECK(ranges_overlap(a630, full(1, 2), half(5)));      // r0.y-r0.z against hr1.y (full regid 2)
  CHECK(!ranges_overlap(a630, full(0, 2), half(4, 4)));  // r0.x-r0.y against hr1.x-w (full regids 2, 3)
  // Merged rule inside the shared file, counted from 0xc0.
  CHECK(ranges_overlap(a630, half(0xc2), full(0xc1)));
  CHECK(!ranges_overlap(a630, half(0xc2), full(0xc0)));
  // Different classes never overlap: a GPR and a shared register, a0.x and p0.x.
  CHECK(!ranges_overlap(a630, full(0xbf), full(0xc0)));
  CHECK(!ranges_overlap(a630, full(0xf4), full(0xf8)));
  CHECK(ranges_overlap(a630, full(0xf8, 4), full(0xfa)));
  CHECK(!ranges_overlap(a630, full(0xf8), full(0xf9)));
  CHECK(!ranges_overlap(a630, full(0, 0), full(0)));
}

void test_footprint_separate() {
  const ChipInfo a530 = chip(0x05030000);
  RegisterFootprint fp(a530);
  CHECK(!fp.merged());
  CHECK_EQ(fp.full_footprint(), 0);
  CHECK_EQ(fp.half_footprint(), 0);
  CHECK_EQ(fp.occupancy_regs(), 1);
  CHECK(fp.use(full(0, 4)) == RangeStatus::Ok);    // r0
  CHECK_EQ(fp.full_footprint(), 1);
  CHECK(fp.use(full(13)) == RangeStatus::Ok);      // r3.y
  CHECK_EQ(fp.full_footprint(), 4);
  CHECK(fp.use(half(22)) == RangeStatus::Ok);      // hr5.z
  CHECK_EQ(fp.half_footprint(), 6);
  CHECK_EQ(fp.full_footprint(), 4);                // half use stays in its own file
  CHECK(fp.use(full(0xf4)) == RangeStatus::Ok);    // a0.x: no footprint
  CHECK(fp.use(full(0xf8)) == RangeStatus::Ok);    // p0.x: no footprint
  CHECK_EQ(fp.full_footprint(), 4);
  CHECK(!fp.uses_shared());
  CHECK(fp.use(full(0xc5)) == RangeStatus::Ok);    // r49.y shared: no footprint
  CHECK(fp.uses_shared());
  CHECK_EQ(fp.max_shared_regid(), 0xc5);
  CHECK_EQ(fp.full_footprint(), 4);
  // A refused range records nothing.
  CHECK(fp.use(full(0xbd, 4)) == RangeStatus::CrossesFile);
  CHECK(fp.use(full(0xe0)) == RangeStatus::InvalidRegister);
  CHECK(fp.use(full(0, 0)) == RangeStatus::Empty);
  CHECK_EQ(fp.full_footprint(), 4);
  CHECK_EQ(fp.occupancy_regs(), 4);
}

void test_footprint_merged() {
  const ChipInfo a630 = chip(0x06030001);
  RegisterFootprint fp(a630);
  CHECK(fp.merged());
  CHECK(fp.use(half(0, 4)) == RangeStatus::Ok);    // hr0.x-w: r0.x-r0.y
  CHECK_EQ(fp.full_footprint(), 1);
  CHECK_EQ(fp.half_footprint(), 0);
  CHECK(fp.use(half(39)) == RangeStatus::Ok);      // hr9.w: full regid 19 = r4.w
  CHECK_EQ(fp.full_footprint(), 5);
  CHECK_EQ(fp.half_footprint(), 0);
  CHECK(fp.use(full(8)) == RangeStatus::Ok);       // r2.x: lower than r4
  CHECK_EQ(fp.full_footprint(), 5);
  CHECK(fp.use(full(0xbc, 4)) == RangeStatus::Ok); // r47
  CHECK_EQ(fp.full_footprint(), 48);
  CHECK_EQ(fp.occupancy_regs(), 48);
  // Shared halves fold too: hr49.x (0xc4) is full shared regid 0xc2.
  CHECK(fp.use(half(0xc4)) == RangeStatus::Ok);
  CHECK_EQ(fp.max_shared_regid(), 0xc2);
  CHECK(fp.use(full(0xf9)) == RangeStatus::Ok);    // p0.y exists on A6xx
  CHECK_EQ(fp.full_footprint(), 48);
}

}  // namespace

int main() {
  test_check_range();
  test_overlap();
  test_footprint_separate();
  test_footprint_merged();
  if (g_failed) {
    printf("AdrenoIr3RegistersTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3RegistersTest: all passed\n");
  return 0;
}
