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

// The URB partition and the constant buffer of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 11.3, 11.4): the three tiers of
// counts per chip, the section fences, the URB_FENCE 64-byte erratum at every offset in a cache line, CS_URB_STATE, the CURBE layout
// (WM, clip planes, VS at least one unit), its contents, CONSTANT_BUFFER valid and empty, the 965 depth workaround, and every failure.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Urb.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_allocation() {
  UrbLayout l;
  // Ironlake, small entries: the chip's preferred counts (VS 128, SF 48).
  CHECK(allocate_urb(Group::Ironlake, {2, 2, 4}, &l) == MemStatus::Ok);
  CHECK(l.tier == UrbLayout::Tier::ChipPreferred && l.nr_vs == 128 && l.nr_sf == 48 && l.nr_gs == 8 && l.nr_clip == 10 && l.nr_cs == 4);
  CHECK(l.gs_start == 256 && l.clip_start == 272 && l.sf_start == 292 && l.cs_start == 388 && l.urb_rows == 1024);
  // G4X, VS 64 entries of 3 rows: 192 + 24 + 30 + 8*2 + 4*2 = 270 <= 384.
  CHECK(allocate_urb(Group::G45, {3, 2, 2}, &l) == MemStatus::Ok);
  CHECK(l.tier == UrbLayout::Tier::ChipPreferred && l.nr_vs == 64);
  // G4X, 5-row entries: 64 * 5 = 320 + 40 + 50 > 384: the table's counts (32 * 5 + 40 + 50 + 8 * 12 + 4 * 32 = 474 > 384) do not
  // fit either; the minimum: 80 + 20 + 25 + 12 + 32 = 169.
  CHECK(allocate_urb(Group::G45, {5, 12, 32}, &l) == MemStatus::Ok);
  CHECK(l.tier == UrbLayout::Tier::Minimum && l.nr_vs == 16 && l.cs_start + l.nr_cs * l.cs_rows <= 384);
  // 965: chip preferred equals the table's: 32 * 4 + 32 + 40 + 8 * 4 + 4 * 4 = 248 <= 256.
  CHECK(allocate_urb(Group::I965G, {4, 4, 4}, &l) == MemStatus::Ok);
  CHECK(l.tier == UrbLayout::Tier::ChipPreferred);
  // The table's preferred tier on G4X: 64 * 4 + 32 + 40 + 32 + 16 = 376 fits... use 5 rows and small CS: 320+40+50+8+4 = 422 > 384;
  // table: 160 + 40 + 50 + 8 + 4 = 262.
  CHECK(allocate_urb(Group::GM45, {5, 1, 1}, &l) == MemStatus::Ok);
  CHECK(l.tier == UrbLayout::Tier::TablePreferred && l.nr_vs == 32);
  // 965 with the largest entries: minimum 16*5 + 4*5 + 5*5 + 12 + 32 = 169 fits 256; a CS of 32 rows on the table tier would not.
  CHECK(allocate_urb(Group::I965GM, {5, 12, 32}, &l) == MemStatus::Ok && l.tier == UrbLayout::Tier::Minimum);
  // Limits.
  CHECK(allocate_urb(Group::G45, {0, 1, 1}, &l) == MemStatus::BadArgument);
  CHECK(allocate_urb(Group::G45, {6, 1, 1}, &l) == MemStatus::BadArgument);
  CHECK(allocate_urb(Group::G45, {1, 13, 1}, &l) == MemStatus::BadArgument);
  CHECK(allocate_urb(Group::G45, {1, 1, 33}, &l) == MemStatus::BadArgument);
  CHECK(vue_rows(0) == 1 && vue_rows(4) == 1 && vue_rows(5) == 2 && vue_rows(20) == 5);
}

void test_fence() {
  UrbLayout l;
  CHECK(allocate_urb(Group::Ironlake, {2, 2, 4}, &l) == MemStatus::Ok);
  std::vector<uint32_t> space(64, 0xDEADBEEF);
  IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(emit_urb(GenIndex::Ironlake, l, 0, w) == MemStatus::Ok);
  CHECK(w.count() == 5);
  CHECK(space[0] == (0x60000001u | (0x3Fu << 8)));
  CHECK(space[1] == (256u | (272u << 10) | (292u << 20)));
  CHECK(space[2] == (388u | (0u << 10) | (1024u << 20)));
  CHECK(space[3] == 0x60010000u && space[4] == (4u | (3u << 4)));

  // The erratum: at every dword offset in a 16-dword line, the three dwords stay in one line.
  for (uint32_t offset = 0; offset < 32; ++offset) {
    std::vector<uint32_t> s(64, 0xDEADBEEF);
    IntelMemCommandWriter v(ArrayView<uint32_t>(s.data(), s.size()));
    CHECK(emit_urb(GenIndex::G4x, l, offset, v) == MemStatus::Ok);
    const uint32_t pad = urb_fence_padding(offset);
    const uint32_t at = offset + pad;
    CHECK((at & 15u) <= 12u);
    CHECK((at / 16) == ((at + 2) / 16));
    CHECK(pad == ((offset & 15u) > 12 ? 16 - (offset & 15u) : 0));
    for (uint32_t i = 0; i < pad; ++i) CHECK(s[i] == 0);
    CHECK(s[pad] == (0x60000001u | (0x3Fu << 8)));
  }
  // The writer's own position counts too.
  {
    std::vector<uint32_t> s(64, 0);
    IntelMemCommandWriter v(ArrayView<uint32_t>(s.data(), s.size()));
    for (int i = 0; i < 13; ++i) CHECK(v.emit(0));
    CHECK(emit_urb(GenIndex::G4x, l, 0, v) == MemStatus::Ok);
    CHECK(v.count() == 16 + 5);
  }
  // Too small.
  for (uint32_t size = 0; size < 5; ++size) {
    std::vector<uint32_t> s(size + 1, 0);
    IntelMemCommandWriter v(ArrayView<uint32_t>(s.data(), size));
    CHECK(emit_urb(GenIndex::G4x, l, 0, v) == MemStatus::NoSpace);
  }
  // A layout whose fences do not fit their fields.
  UrbLayout bad = l;
  bad.cs_start = 1024;
  std::vector<uint32_t> s(64, 0);
  IntelMemCommandWriter v(ArrayView<uint32_t>(s.data(), s.size()));
  CHECK(emit_urb(GenIndex::G4x, bad, 0, v) == MemStatus::BadArgument);
  bad = l;
  bad.cs_rows = 0;
  CHECK(emit_urb(GenIndex::G4x, bad, 0, v) == MemStatus::BadArgument);
}

void test_curbe() {
  CurbeLayout l;
  CHECK(layout_curbe({}, &l) == MemStatus::Ok);
  CHECK(l.wm_units == 0 && l.clip_units == 0 && l.vs_units == 1 && l.total_units == 1);   // VS at least one unit
  CHECK(layout_curbe({20, true, 2, 33}, &l) == MemStatus::Ok);
  CHECK(l.wm_start == 0 && l.wm_units == 2);
  CHECK(l.clip_start == 2 && l.clip_units == 2);   // (6 + 2) * 4 = 32 floats
  CHECK(l.vs_start == 4 && l.vs_units == 3 && l.total_units == 7);
  CHECK(l.read_offset(l.vs_start) == 8 && l.read_length(l.vs_units) == 6);
  CHECK(layout_curbe({0, true, 0, 0}, &l) == MemStatus::Ok && l.clip_units == 2);   // 24 floats
  CHECK(layout_curbe({0, false, 1, 0}, &l) == MemStatus::BadArgument);
  CHECK(layout_curbe({0, true, 9, 0}, &l) == MemStatus::BadArgument);
  CHECK(layout_curbe({16 * 31, false, 0, 16}, &l) == MemStatus::Ok && l.total_units == 32);
  CHECK(layout_curbe({16 * 31 + 1, false, 0, 16}, &l) == MemStatus::NoSpace);
  CHECK(layout_curbe({0xFFFFFFF0u, false, 0, 0}, &l) == MemStatus::NoSpace);   // no overflow on huge counts

  CHECK(layout_curbe({3, true, 1, 2}, &l) == MemStatus::Ok);
  std::vector<uint32_t> out(l.total_units * 16, 0xDEADBEEF);
  const uint32_t wm[3] = {1, 2, 3}, plane[4] = {10, 11, 12, 13}, vs[2] = {20, 21};
  CHECK(fill_curbe(l, ArrayView<const uint32_t>(wm), ArrayView<const uint32_t>(plane), ArrayView<const uint32_t>(vs),
                   ArrayView<uint32_t>(out.data(), out.size())) == MemStatus::Ok);
  CHECK(out[0] == 1 && out[2] == 3 && out[3] == 0 && out[15] == 0);
  CHECK(out[16] == 0 && out[18] == 0xBF800000u && out[19] == 0x3F800000u);    // plane 0: (0, 0, -1, 1)
  CHECK(out[16 + 20] == 0x3F800000u && out[16 + 23] == 0x3F800000u);          // plane 5: (1, 0, 0, 1)
  CHECK(out[16 + 24] == 10 && out[16 + 27] == 13 && out[16 + 28] == 0);
  CHECK(out[48] == 20 && out[49] == 21 && out[63] == 0);
  // Failures: wrong output size, too much data, planes that are not whole.
  CHECK(fill_curbe(l, ArrayView<const uint32_t>(wm), ArrayView<const uint32_t>(plane), ArrayView<const uint32_t>(vs),
                   ArrayView<uint32_t>(out.data(), out.size() - 1)) == MemStatus::BadArgument);
  CHECK(fill_curbe(l, ArrayView<const uint32_t>(wm), ArrayView<const uint32_t>(plane, 3), ArrayView<const uint32_t>(vs),
                   ArrayView<uint32_t>(out.data(), out.size())) == MemStatus::BadArgument);
  std::vector<uint32_t> big(17, 1);
  CHECK(fill_curbe(l, ArrayView<const uint32_t>(big.data(), big.size()), ArrayView<const uint32_t>(plane), ArrayView<const uint32_t>(vs),
                   ArrayView<uint32_t>(out.data(), out.size())) == MemStatus::BadArgument);
  std::vector<uint32_t> planes(4 * 7, 1);   // more planes than laid out (the layout has 1 user plane: 28 floats in 32)
  CHECK(fill_curbe(l, ArrayView<const uint32_t>(wm), ArrayView<const uint32_t>(planes.data(), planes.size()), ArrayView<const uint32_t>(vs),
                   ArrayView<uint32_t>(out.data(), out.size())) == MemStatus::BadArgument);
}

void test_constant_buffer() {
  std::vector<uint32_t> s(8, 0xDEADBEEF);
  IntelMemCommandWriter w(ArrayView<uint32_t>(s.data(), s.size()));
  CHECK(emit_constant_buffer(GenIndex::G4x, true, 0x00123440, 7, w) == MemStatus::Ok);
  CHECK(s[0] == (0x60020000u | (1u << 8)) && s[1] == (0x00123440u | 6u));
  CHECK(emit_constant_buffer(GenIndex::G4x, false, 0, 0, w) == MemStatus::Ok);
  CHECK(s[2] == 0x60020000u && s[3] == 0);
  CHECK(emit_constant_buffer(GenIndex::G4x, true, 0x00123450, 7, w) == MemStatus::BadArgument);   // not 64-byte aligned
  CHECK(emit_constant_buffer(GenIndex::G4x, true, 0x00123440, 0, w) == MemStatus::BadArgument);
  CHECK(emit_constant_buffer(GenIndex::G4x, true, 0x00123440, 33, w) == MemStatus::BadArgument);
  CHECK(emit_constant_buffer(GenIndex::G4x, false, 0x40, 0, w) == MemStatus::BadArgument);
  CHECK(w.count() == 4);

  CHECK(emit_curbe_depth_workaround(Group::I965GM, true, w) == MemStatus::Ok);
  CHECK(w.count() == 6 && s[4] == 0x79090000u && s[5] == 0);
  CHECK(emit_curbe_depth_workaround(Group::I965GM, false, w) == MemStatus::Ok && w.count() == 6);
  CHECK(emit_curbe_depth_workaround(Group::G45, true, w) == MemStatus::Ok && w.count() == 6);
  CHECK(emit_constant_buffer(GenIndex::G4x, false, 0, 0, w) == MemStatus::Ok);
  CHECK(emit_curbe_depth_workaround(Group::I965G, true, w) == MemStatus::NoSpace);
}

}  // namespace

int main() {
  test_allocation();
  test_fence();
  test_curbe();
  test_constant_buffer();
  if (g_failed) {
    printf("IntelGen4UrbTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4UrbTest: all passed\n");
  return 0;
}
