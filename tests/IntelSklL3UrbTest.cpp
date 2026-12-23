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

// L3 configurations and the URB of Gen9Skylake.md 11.1: both tables typed from the document, the way size of every GT, the register
// value, the closest-row choice, the idle flush, the URB size and the allocation algorithm worked out by hand for single-stage and
// four-stage requests, the refusals, and the URB and push-constant packets (dwords encoded by hand).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklL3Urb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

IntelSklIdentity id_of(uint16_t device) {
  IntelSklIdentity id;
  if (!identify(device, 0, &id)) printf("unknown device %04x\n", device);
  return id;
}

void test_tables() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  const IntelSklLimits bxt2 = limits_of(id_of(0x1A85));
  const IntelSklLimits glk2 = limits_of(id_of(0x3185));
  // Multi-bank table (11.1): SLM, URB, All, DC, RO.
  const uint8_t multi[8][5] = {{0, 48, 48, 0, 0}, {0, 48, 0, 16, 32}, {0, 32, 0, 16, 48}, {0, 32, 0, 0, 64},
                               {0, 32, 64, 0, 0}, {32, 16, 48, 0, 0}, {32, 16, 0, 16, 32}, {32, 16, 0, 32, 16}};
  const uint8_t single[6][5] = {{0, 32, 48, 0, 0}, {0, 32, 0, 8, 40}, {0, 32, 0, 32, 16}, {16, 16, 48, 0, 0}, {16, 16, 0, 40, 8}, {16, 16, 0, 16, 32}};
  ArrayView<const L3Config> m = l3_configs(gt2);
  CHECK(m.size() == 8);
  for (uint32_t i = 0; i < 8 && i < m.size(); ++i)
    CHECK(m[i].slm == multi[i][0] && m[i].urb == multi[i][1] && m[i].all == multi[i][2] && m[i].dc == multi[i][3] && m[i].ro == multi[i][4]);
  ArrayView<const L3Config> s = l3_configs(bxt2);
  CHECK(s.size() == 6);
  for (uint32_t i = 0; i < 6 && i < s.size(); ++i)
    CHECK(s[i].slm == single[i][0] && s[i].urb == single[i][1] && s[i].all == single[i][2] && s[i].dc == single[i][3] && s[i].ro == single[i][4]);
  // Gemini Lake 2x6 has two banks: the multi-bank table.
  CHECK(l3_configs(glk2).size() == 8);
  CHECK(&default_l3_config(gt2) == &m[0] && &default_l3_config(bxt2) == &s[0]);

  // Way sizes: 2 * banks, 4 * banks on the single-bank part.
  CHECK(l3_way_kib(gt2) == 8);
  CHECK(l3_way_kib(limits_of(id_of(0x1906))) == 4);    // SKL GT1, 2 banks
  CHECK(l3_way_kib(limits_of(id_of(0x1926))) == 16);   // GT3, 8 banks
  CHECK(l3_way_kib(limits_of(id_of(0x1932))) == 24);   // GT4, 12 banks
  CHECK(l3_way_kib(bxt2) == 4);
  CHECK(l3_way_kib(glk2) == 4);

  // Register values: SLM flag bit 0, URB 7:1, RO 17:11, DC 24:18, All 31:25.
  CHECK(l3cntlreg_value(m[0]) == (48u << 1 | 48u << 25));
  CHECK(l3cntlreg_value(m[1]) == (48u << 1 | 32u << 11 | 16u << 18));
  CHECK(l3cntlreg_value(m[5]) == (1u | 16u << 1 | 48u << 25));
  CHECK(l3cntlreg_value(m[7]) == (1u | 16u << 1 | 16u << 11 | 32u << 18));
  CHECK(l3cntlreg_value(s[4]) == (1u | 16u << 1 | 8u << 11 | 40u << 18));
  const L3Config* back = nullptr;
  CHECK(l3_config_from_value(gt2, l3cntlreg_value(m[6]), &back) && back == &m[6]);
  CHECK(!l3_config_from_value(gt2, l3cntlreg_value(s[1]), &back));   // a single-bank row is not a multi-bank one
  CHECK(!l3_config_from_value(gt2, 0, &back));
}

void test_choice() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  const IntelSklLimits bxt2 = limits_of(id_of(0x1A85));
  ArrayView<const L3Config> m = l3_configs(gt2);
  ArrayView<const L3Config> s = l3_configs(bxt2);
  // Exact rows come back.
  for (uint32_t i = 0; i < m.size(); ++i) CHECK(choose_l3_config(gt2, L3Weights{m[i].slm, m[i].urb, m[i].all, m[i].dc, m[i].ro}) == &m[i]);
  for (uint32_t i = 0; i < s.size(); ++i) CHECK(choose_l3_config(bxt2, L3Weights{s[i].slm, s[i].urb, s[i].all, s[i].dc, s[i].ro}) == &s[i]);
  // Scale does not matter.
  CHECK(choose_l3_config(gt2, L3Weights{0, 3, 3, 0, 0}) == &m[0]);
  CHECK(choose_l3_config(gt2, L3Weights{0, 1, 2, 0, 0}) == &m[4]);   // 32/96 URB, 64/96 All
  // Compute with SLM picks only SLM rows; without SLM never one.
  const L3Config* c = choose_l3_config(gt2, L3Weights{1, 0, 1, 0, 0});
  CHECK(c != nullptr && c->slm != 0 && c == &m[5]);
  c = choose_l3_config(gt2, L3Weights{0, 0, 0, 1, 1});
  CHECK(c != nullptr && c->slm == 0 && c == &m[2]);   // DC and RO only: row 2 (URB 1/3, DC 1/6, RO 1/2) is 2/3 away, rows 1 and 3 one
  c = choose_l3_config(bxt2, L3Weights{1, 1, 0, 1, 1});
  CHECK(c != nullptr && c->slm != 0);
  CHECK(choose_l3_config(gt2, L3Weights{0, 0, 0, 0, 0}) == nullptr);
}

void test_emit_l3() {
  const IntelSklIdentity id = id_of(0x1912);
  const IntelSklLimits gt2 = limits_of(id);
  const IntelMemCommands commands(id.mem_device());
  uint32_t buf[16] = {};
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_l3_config(commands, w, gt2, default_l3_config(gt2), false) == MemStatus::Ok);
    CHECK(w.count() == 3);
    CHECK(buf[0] == 0x11000001u && buf[1] == kL3Cntlreg && buf[2] == (48u << 1 | 48u << 25));
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_l3_config(commands, w, gt2, l3_configs(gt2)[5], true) == MemStatus::Ok);
    CHECK(w.count() == 9);
    // PIPE_CONTROL: CS stall (20), render target flush (12), DC flush (5), depth cache flush (0).
    CHECK(buf[0] == 0x7A000004u && buf[1] == (1u << 20 | 1u << 12 | 1u << 5 | 1u) && buf[2] == 0 && buf[5] == 0);
    CHECK(buf[6] == 0x11000001u && buf[7] == kL3Cntlreg && buf[8] == (1u | 16u << 1 | 48u << 25));
  }
  {
    // A row of the other table is refused.
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_l3_config(commands, w, gt2, L3Config{16, 16, 0, 40, 8}, false) == MemStatus::BadArgument);
    CHECK(w.count() == 0);
  }
  {
    uint32_t small[8] = {};
    IntelMemCommandWriter w{ArrayView<uint32_t>(small)};
    CHECK(emit_l3_config(commands, w, gt2, default_l3_config(gt2), true) != MemStatus::Ok);   // the flush fits, the LRI does not
  }
}

void test_urb_size() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  CHECK(urb_size_kib(gt2, default_l3_config(gt2)) == 384);   // 11.1's example: 48 * 8
  CHECK(urb_size_kib(gt2, l3_configs(gt2)[2]) == 256);
  CHECK(urb_size_kib(gt2, l3_configs(gt2)[5]) == 128);
  const IntelSklLimits gt3 = limits_of(id_of(0x1926));
  CHECK(urb_size_kib(gt3, default_l3_config(gt3)) == 384);   // 48 * 16 / 2 slices
  const IntelSklLimits gt4 = limits_of(id_of(0x1932));
  CHECK(urb_size_kib(gt4, default_l3_config(gt4)) == 336);   // min(48 * 24, 1008) / 3
  const IntelSklLimits bxt2 = limits_of(id_of(0x1A85));
  CHECK(urb_size_kib(bxt2, default_l3_config(bxt2)) == 128);   // 32 * 4
  CHECK(urb_size_kib(gt2, L3Config{0, 0, 0, 0, 0}) == 0);
}

void test_allocate_vs_only() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  UrbRequest r;
  r.entry_rows[kUrbVs] = 2;
  UrbAllocation a;
  CHECK(allocate_urb(gt2, 384, r, &a) == MemStatus::Ok);
  // 48 chunks, 4 for push constants; VS needs 1 (64 entries of 128 bytes), wants 28, gets the remaining 43.
  CHECK(a.total_chunks == 48 && a.push_chunks == 4);
  CHECK(a.chunks[kUrbVs] == 44 && a.chunks[kUrbHs] == 0 && a.chunks[kUrbDs] == 0 && a.chunks[kUrbGs] == 0);
  CHECK(a.entries[kUrbVs] == 1856);   // 2816 clamped to the maximum
  CHECK(a.start[kUrbVs] == 4 && a.start[kUrbHs] == 4 && a.start[kUrbDs] == 4 && a.start[kUrbGs] == 4);
  CHECK(a.entries[kUrbHs] == 0 && a.entries[kUrbDs] == 0 && a.entries[kUrbGs] == 0);

  uint32_t buf[8] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_urb(w, a) == MemStatus::Ok && w.count() == 8);
  CHECK(buf[0] == 0x78300000u && buf[1] == (4u << 25 | 1u << 16 | 1856u));
  CHECK(buf[2] == 0x78310000u && buf[3] == (4u << 25));
  CHECK(buf[4] == 0x78320000u && buf[5] == (4u << 25));
  CHECK(buf[6] == 0x78330000u && buf[7] == (4u << 25));
  IntelSklCommandWalker walker(ArrayView<const uint32_t>(buf), packet::kRender);
  WalkedCommand c;
  uint32_t n = 0;
  while (walker.next(&c)) ++n;
  CHECK(n == 4 && walker.error() == WalkError::None);
}

void test_allocate_four_stages() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  UrbRequest r;
  for (bool& a : r.active) a = true;
  r.entry_rows[kUrbVs] = 4;
  r.entry_rows[kUrbHs] = 2;
  r.entry_rows[kUrbDs] = 6;
  r.entry_rows[kUrbGs] = 10;
  UrbAllocation a;
  CHECK(allocate_urb(gt2, 384, r, &a) == MemStatus::Ok);
  // Worked by hand: needs 2, 1, 2, 2; wants 56, 10, 51, 48; 37 chunks shared: 12, 2, 11, 10, remainder 2 to the GS.
  CHECK(a.chunks[kUrbVs] == 14 && a.chunks[kUrbHs] == 3 && a.chunks[kUrbDs] == 13 && a.chunks[kUrbGs] == 14);
  CHECK(a.entries[kUrbVs] == 448 && a.entries[kUrbHs] == 192 && a.entries[kUrbDs] == 272 && a.entries[kUrbGs] == 179);
  CHECK(a.start[kUrbVs] == 4 && a.start[kUrbHs] == 18 && a.start[kUrbDs] == 21 && a.start[kUrbGs] == 34);
  uint32_t used = a.push_chunks;
  for (uint32_t s = 0; s < kUrbStageCount; ++s) used += a.chunks[s];
  CHECK(used == a.total_chunks);

  // HS active with LP's minimum 1: one granule of 8.
  const IntelSklLimits bxt3 = limits_of(id_of(0x0A84));
  UrbRequest lp;
  lp.active[kUrbHs] = true;
  lp.entry_rows[kUrbVs] = 1;
  lp.entry_rows[kUrbHs] = 1;
  CHECK(allocate_urb(bxt3, 192, lp, &a) == MemStatus::Ok);   // LP 3x6: 2 banks, 48 ways * 4 KiB
  CHECK(a.entries[kUrbHs] >= 8 && a.entries[kUrbHs] % 8 == 0 && a.entries[kUrbHs] <= 256);
  CHECK(a.entries[kUrbVs] >= 40 && a.entries[kUrbVs] <= 704);   // minimum 34 rounded up to 40
}

void test_allocate_failures() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  UrbAllocation a;
  UrbRequest r;
  r.entry_rows[kUrbVs] = 0;
  CHECK(allocate_urb(gt2, 384, r, &a) == MemStatus::BadArgument);
  r.entry_rows[kUrbVs] = 513;
  CHECK(allocate_urb(gt2, 384, r, &a) == MemStatus::BadArgument);
  r.entry_rows[kUrbVs] = 512;
  CHECK(allocate_urb(gt2, 384, r, &a) == MemStatus::NoSpace);   // 64 entries of 32 KiB do not fit 352 KiB
  r.entry_rows[kUrbVs] = 1;
  CHECK(allocate_urb(gt2, 24, r, &a) == MemStatus::BadArgument);   // smaller than the 32 KiB push area
  CHECK(allocate_urb(gt2, 384, r, nullptr) == MemStatus::BadArgument);
  // Broxton 2x6: 128 KiB, 12 chunks after the push constants; VS minimum 34 entries of 4 KiB needs 17.
  const IntelSklLimits bxt2 = limits_of(id_of(0x1A85));
  r.entry_rows[kUrbVs] = 64;
  CHECK(allocate_urb(bxt2, urb_size_kib(bxt2, default_l3_config(bxt2)), r, &a) == MemStatus::NoSpace);
  // Inactive stage sizes are not looked at.
  UrbRequest idle;
  idle.entry_rows[kUrbGs] = 0;
  CHECK(allocate_urb(gt2, 384, idle, &a) == MemStatus::Ok && a.entry_rows[kUrbGs] == 1);
  // emit_urb refuses a broken allocation.
  UrbAllocation bad;
  uint32_t buf[8] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_urb(w, bad) == MemStatus::BadArgument && w.count() == 0);
  // Every too-small writer fails.
  CHECK(allocate_urb(gt2, 384, UrbRequest{}, &a) == MemStatus::Ok);
  for (uint32_t size = 0; size < 8; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_urb(small, a) == MemStatus::NoSpace);
  }
  // Start beyond the 7-bit field.
  a.start[kUrbVs] = 128;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(emit_urb(w2, a) == MemStatus::BadArgument);
}

void test_push_constants() {
  const IntelSklLimits gt2 = limits_of(id_of(0x1912));
  uint32_t buf[10] = {};
  PushConstantSplit split;
  split.kib[kPushVs] = 8;
  split.kib[kPushGs] = 4;
  split.kib[kPushPs] = 20;
  IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
  CHECK(emit_push_constant_alloc(w, gt2, split) == MemStatus::Ok && w.count() == 10);
  CHECK(buf[0] == 0x79120000u && buf[1] == 8u);                 // VS: offset 0, 8 KiB
  CHECK(buf[2] == 0x79130000u && buf[3] == 0u);                 // HS: none
  CHECK(buf[4] == 0x79140000u && buf[5] == 0u);                 // DS: none
  CHECK(buf[6] == 0x79150000u && buf[7] == (8u << 16 | 4u));    // GS: offset 8
  CHECK(buf[8] == 0x79160000u && buf[9] == (12u << 16 | 20u));  // PS: offset 12
  split.kib[kPushPs] = 21;
  IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
  CHECK(emit_push_constant_alloc(w2, gt2, split) == MemStatus::BadArgument && w2.count() == 0);
  split.kib[kPushPs] = 20;
  for (uint32_t size = 0; size < 10; ++size) {
    IntelMemCommandWriter small{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_push_constant_alloc(small, gt2, split) == MemStatus::NoSpace);
  }
}

}  // namespace

int main() {
  test_tables();
  test_choice();
  test_emit_l3();
  test_urb_size();
  test_allocate_vs_only();
  test_allocate_four_stages();
  test_allocate_failures();
  test_push_constants();
  if (g_failed) {
    printf("IntelSklL3UrbTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklL3UrbTest: all passed\n");
  return 0;
}
