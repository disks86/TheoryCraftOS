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

// The quirk predicates of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md section 16, generated into IntelGen4QuirkTable.hpp):
// every one of the 49 rows against every device of the PCI table, with and without VT-d, compared with an expectation written by hand
// from the document (so a generator mistake shows), lookups outside the table, and the predicates against the unit's other per-chip
// answers that carry the same quirk (MSI, the physical status page, the display reset, HiZ, DRPS). The paths that carry out each quirk
// are tested where they live; the status file maps every number to its test.
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Quirks.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Section 16 by hand: the groups as letters (a 965G, b 965GM, c G45, d GM45, e Ironlake), then "v" for "with VT-d" and "m" for "mobile".
struct Expected {
  uint32_t number;
  const char* chips;
};
constexpr Expected kExpected[] = {
    {1, "abcde"},  {2, "cde"},    {3, "e"},      {4, "abcde"},  {5, "abcd"},   {6, "a"},      {7, "b"},      {8, "cd"},
    {9, "e"},      {10, "ab"},    {11, "e"},     {12, "ab"},    {13, "a"},     {14, "c"},     {15, "abcde"}, {16, "abcde"},
    {17, "abcde"}, {18, "e"},     {19, "cd"},    {20, "ab"},    {21, "bcd"},   {22, "ev"},    {23, "evm"},   {24, "abcde"},
    {25, "abcde"}, {26, "ab"},    {27, "e"},     {28, "e"},     {29, "abcde"}, {30, "abcde"}, {31, "abcde"}, {32, "abcde"},
    {33, "abcde"}, {34, "abcd"},  {35, "abcd"},  {36, "abcde"}, {37, "abcde"}, {38, "abcde"}, {39, "abcde"}, {40, "e"},
    {41, "ab"},    {42, "e"},     {43, "cd"},    {44, "ab"},    {45, "e"},     {46, "e"},     {47, "e"},     {48, "ab"},
    {49, "a"},
};
static_assert(sizeof(kExpected) / sizeof(kExpected[0]) == 49);

bool expected(const Expected& row, Group group, bool mobile, bool vtd) {
  const char letter = static_cast<char>('a' + static_cast<int>(group));
  if (strchr(row.chips, letter) == nullptr) return false;
  if (strchr(row.chips, 'v') != nullptr && !vtd) return false;
  if (strchr(row.chips, 'm') != nullptr && !mobile) return false;
  return true;
}

void test_matrix() {
  CHECK(kQuirkCount == 49);
  for (const Expected& e : kExpected) {
    const QuirkRow* row = find_quirk(e.number);
    CHECK(row != nullptr && row->number == e.number && row->condition[0] != 0 && row->action[0] != 0);
    for (const DeviceRow& d : kDeviceTable) {
      for (bool vtd : {false, true}) {
        const bool got = quirk_applies(e.number, d.group, d.mobile, vtd);
        if (got != expected(e, d.group, d.mobile, vtd)) {
          printf("  quirk %u on %s (vtd %d): %d\n", e.number, d.name, vtd, got);
          ++g_failed;
        }
      }
    }
  }
  // Only the stepping-limited row says so.
  for (uint32_t n = 1; n <= kQuirkCount; ++n) CHECK(find_quirk(n)->stepping == (n == kQuirkMediaSwitchVertexCache));
}

void test_lookup() {
  CHECK(find_quirk(0) == nullptr && find_quirk(50) == nullptr && find_quirk(0xFFFFFFFFu) == nullptr);
  CHECK(!quirk_applies(0, Group::Ironlake, true, true) && !quirk_applies(50, Group::Ironlake, true, true));
  // The masks: Ironlake mobile with VT-d has every Ironlake row; without, 22 and 23 drop out; desktop drops 23 only.
  const uint64_t ilk_m_vtd = quirk_mask(Group::Ironlake, true, true);
  CHECK((ilk_m_vtd >> 21 & 1) && (ilk_m_vtd >> 22 & 1));
  CHECK(quirk_mask(Group::Ironlake, true, false) == (ilk_m_vtd & ~((1ull << 21) | (1ull << 22))));
  CHECK(quirk_mask(Group::Ironlake, false, true) == (ilk_m_vtd & ~(1ull << 22)));
  CHECK((quirk_mask(Group::I965G, false, false) >> 48) == 1);   // quirk 49
  CHECK(quirk_mask(Group::I965G, false, true) == quirk_mask(Group::I965G, false, false));   // VT-d changes nothing before Ironlake
  CHECK(!gtt_write_combining_allowed(Group::Ironlake, false, true) && gtt_write_combining_allowed(Group::Ironlake, false, false));
  CHECK(gtt_write_combining_allowed(Group::G45, false, true));
}

// The other per-chip answers of the unit that carry a quirk must agree with the table.
void test_consistency() {
  for (const DeviceRow& d : kDeviceTable) {
    const Features f = features(d.group, d.mobile);
    CHECK(quirk_applies(kQuirkNoMsi, d.group, d.mobile, false) == (!uses_msi(d.group) && d.group != Group::I965G));
    CHECK(quirk_applies(12, d.group, d.mobile, false) == f.physical_status_page);
    CHECK(quirk_applies(20, d.group, d.mobile, false) == f.reset_disturbs_display);
    CHECK(quirk_applies(19, d.group, d.mobile, false) == is_g4x(d.group));
    CHECK(quirk_applies(46, d.group, d.mobile, false) == f.hiz_in_hardware);
    CHECK(quirk_applies(2, d.group, d.mobile, false) == !is_gen4(d.group));
    CHECK(quirk_applies(5, d.group, d.mobile, false) == (d.group != Group::Ironlake));
    CHECK(f.drps == (d.group == Group::Ironlake && d.mobile));
  }
}

}  // namespace

int main() {
  test_matrix();
  test_lookup();
  test_consistency();
  if (g_failed) {
    printf("IntelGen4QuirksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4QuirksTest: all passed\n");
  return 0;
}
