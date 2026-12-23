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

// The PGRAPH topology of the Maxwell/Pascal unit against section 7.8 and 7.9 step 8 of docs/Hardware/Nvidia/MaxwellPascal.md. The
// expected values were worked out by hand from the document's rules (not by running the code): the tile maps of the general algorithm,
// the ROP mapping words, the SM ID words, the skip table and the ZCULL banks; plus the refusals of impossible counts and dead reads.
#include <memory>
#include <vector>
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::RegisterModel;
using nvmaxtest::chip;

namespace {

struct Layout {
  uint32_t gpc_reg;    // 0x409604
  uint32_t rops;       // 0x12006c (GM200+)
  std::vector<uint32_t> tpc_nr;
  std::vector<std::vector<uint32_t>> ppc_masks;
  std::vector<uint32_t> pes;
};

void load(nvmaxtest::Bar0& bar0, const Layout& l) {
  bar0.poke(reg::kGrFecsGpcCount, l.gpc_reg);
  bar0.poke(reg::kRingEnumLtc, l.rops);
  for (uint32_t g = 0; g < l.tpc_nr.size(); ++g) {
    bar0.poke(0x502608 + 0x8000 * g, l.tpc_nr[g]);
    for (uint32_t p = 0; p < l.ppc_masks[g].size(); ++p) bar0.poke(0x500c30 + 0x8000 * g + 4 * p, l.ppc_masks[g][p]);
    if (g < l.pes.size()) bar0.poke(0x500c50 + 0x8000 * g, l.pes[g]);
  }
}

std::vector<RegisterModel::Write> as_writes(const NvMaxwellRegWrites& w) {
  std::vector<RegisterModel::Write> out;
  for (const NvMaxwellRegWrite& item : w.view()) out.push_back({item.offset, item.value});
  return out;
}

void test_row_offset() {
  const uint8_t kTable[][2] = {{15, 6}, {14, 5}, {13, 2}, {11, 7}, {10, 6}, {7, 1}, {5, 1}, {3, 2}, {2, 1}, {1, 1},
                               {4, 3},  {6, 5},  {8, 3},  {9, 5},  {12, 5}, {16, 3}, {30, 7}, {19, 3}, {24, 5}};
  for (const auto& row : kTable) CHECK_EQ(nvmaxwell_screen_tile_row_offset(row[0]), row[1]);
}

void test_gm107_read_and_maps() {
  nvmaxtest::Bar0 bar0;
  load(bar0, {0x00020003, 0, {3, 2, 3}, {{0x3, 0x4}, {0x3, 0}, {0x1, 0x6}}, {}});
  NvMaxwellGrTopology t;
  CHECK(nvmaxwell_gr_read_topology(chip(0x117), bar0, &t) == NvMaxwellStatus::Ok);
  CHECK_EQ(t.gpc_nr, 3);
  CHECK_EQ(t.rop_nr, 2);   // GM107: bits 20:16 of 0x409604
  CHECK_EQ(t.tpc_total, 8);
  CHECK_EQ(t.tpc_max, 3);
  CHECK_EQ(t.ppc_nr, 2);
  CHECK_EQ(t.ppc_tpc_nr[0][0], 2);
  CHECK_EQ(t.ppc_tpc_nr[2][1], 2);
  CHECK(!t.ppc_present(1, 1));
  CHECK_EQ(t.ppc_tpc_min, 1);
  CHECK_EQ(t.ppc_tpc_max, 2);
  CHECK_EQ(bar0.read_count(reg::kRingEnumLtc), 0u);
  CHECK_EQ(bar0.read_count(0x500c50), 0u);   // no PES masks before GP102
  // TPC-major SM order.
  const uint8_t sm[8][2] = {{0, 0}, {1, 0}, {2, 0}, {0, 1}, {1, 1}, {2, 1}, {0, 2}, {2, 2}};
  CHECK_EQ(t.sm_nr, 8);
  for (uint32_t s = 0; s < 8; ++s) CHECK(t.sm[s].gpc == sm[s][0] && t.sm[s].tpc == sm[s][1]);
  // General tile algorithm, worked by hand: map = {0, 2, 1}, mul = 2, denom = 18.
  const uint8_t tiles[8] = {0, 2, 1, 0, 2, 1, 0, 2};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(t.tile[i], tiles[i]);
  CHECK_EQ(t.row_offset, 3);
}

void test_fixed_tables() {
  // GM204 with 4 GPCs of 4 TPCs takes the fixed 4/16 table; GM107 with the same counts uses the general algorithm.
  NvMaxwellGrTopology t;
  t.gpc_nr = 4;
  t.tpc_max = 4;
  t.tpc_total = 16;
  for (uint32_t g = 0; g < 4; ++g) t.tpc_nr[g] = 4;
  CHECK(nvmaxwell_gr_build_maps(chip(0x124), &t) == NvMaxwellStatus::Ok);
  const uint8_t fixed[16] = {0, 1, 2, 3, 2, 3, 0, 1, 3, 0, 1, 2, 1, 2, 3, 0};
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(t.tile[i], fixed[i]);
  CHECK_EQ(t.row_offset, 4);
  CHECK(nvmaxwell_gr_build_maps(chip(0x117), &t) == NvMaxwellStatus::Ok);
  CHECK_EQ(t.row_offset, 3);
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(t.tile[i], i % 4);   // equal GPCs: round robin

  NvMaxwellGrTopology two;
  two.gpc_nr = 2;
  two.tpc_max = 4;
  two.tpc_total = 8;
  two.tpc_nr[0] = two.tpc_nr[1] = 4;
  CHECK(nvmaxwell_gr_build_maps(chip(0x13b), &two) == NvMaxwellStatus::Ok);   // GP10B is "GM200 and later" too
  const uint8_t fixed2[8] = {0, 1, 1, 0, 0, 1, 1, 0};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(two.tile[i], fixed2[i]);
  CHECK_EQ(two.row_offset, 1);

  NvMaxwellGrTopology six;
  six.gpc_nr = 6;
  six.tpc_max = 4;
  six.tpc_total = 24;
  for (uint32_t g = 0; g < 6; ++g) six.tpc_nr[g] = 4;
  CHECK(nvmaxwell_gr_build_maps(chip(0x120), &six) == NvMaxwellStatus::Ok);
  const uint8_t fixed6[24] = {0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2, 0, 1, 2, 3, 4, 5, 3, 4, 5, 0, 1, 2};
  for (uint32_t i = 0; i < 24; ++i) CHECK_EQ(six.tile[i], fixed6[i]);
  CHECK_EQ(six.row_offset, 5);

  // Inconsistent counts are refused.
  NvMaxwellGrTopology bad = two;
  bad.tpc_total = 7;
  CHECK(nvmaxwell_gr_build_maps(chip(0x124), &bad) == NvMaxwellStatus::BadTopology);
  bad = two;
  bad.tpc_max = 3;
  CHECK(nvmaxwell_gr_build_maps(chip(0x124), &bad) == NvMaxwellStatus::BadTopology);
  CHECK(nvmaxwell_gr_build_maps(chip(0x124), nullptr) == NvMaxwellStatus::BadArgument);
}

void test_gp107_floorsweep() {
  nvmaxtest::Bar0 bar0;
  load(bar0, {0x2, 2, {3, 3}, {{0x7}, {0x7}}, {0x1, 0x1}});
  NvMaxwellGrTopology t;
  CHECK(nvmaxwell_gr_read_topology(chip(0x137), bar0, &t) == NvMaxwellStatus::Ok);
  CHECK_EQ(t.rop_nr, 2);
  const uint8_t tiles[6] = {0, 1, 0, 1, 0, 1};
  for (uint32_t i = 0; i < 6; ++i) CHECK_EQ(t.tile[i], tiles[i]);
  CHECK_EQ(t.row_offset, 5);

  NvMaxwellRopMapping rop;
  CHECK(nvmaxwell_gr_rop_mapping(t, &rop) == NvMaxwellStatus::Ok);
  CHECK_EQ(rop.data[0], 0x02008020u);
  CHECK_EQ(rop.d0, 0x08580000u);   // ntpcv 24, shift 2, 32 % 24 = 8
  CHECK_EQ(rop.d1, 0x11044110u);

  auto writes = std::make_unique<NvMaxwellRegWrites>();   // (about 6 KiB: kept off the stack)
  NvMaxwellRegWrites* w = writes.get();
  CHECK(nvmaxwell_gr_floorsweep(chip(0x137), t, w) == NvMaxwellStatus::Ok);
  std::vector<RegisterModel::Write> expected;
  const uint8_t sm[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0, 2}, {1, 2}};
  for (uint32_t s = 0; s < 6; ++s) {
    const uint32_t g = sm[s][0], tpc = sm[s][1];
    expected.push_back({0x504698 + 0x8000 * g + 0x800 * tpc, s});
    expected.push_back({0x500c10 + 0x8000 * g + 4 * tpc, s});
    expected.push_back({0x504088 + 0x8000 * g + 0x800 * tpc, s});
  }
  expected.push_back({0x405870, 0x33});
  expected.push_back({0x406028, 0x33});
  for (uint32_t i = 1; i < 4; ++i) {
    expected.push_back({0x405870 + 4 * i, 0});
    expected.push_back({0x406028 + 4 * i, 0});
  }
  expected.push_back({0x418bb8, 0x605});
  for (uint32_t i = 0; i < 6; ++i) expected.push_back({0x418b08 + 4 * i, i == 0 ? 0x02008020u : 0u});
  expected.push_back({0x41bfd0, 0x605 | 0x08580000});
  expected.push_back({0x41bfe4, 0x11044110});
  for (uint32_t i = 0; i < 6; ++i) expected.push_back({0x41bf00 + 4 * i, i == 0 ? 0x02008020u : 0u});
  expected.push_back({0x4078bc, 0x605});
  for (uint32_t i = 0; i < 6; ++i) expected.push_back({0x40780c + 4 * i, i == 0 ? 0x02008020u : 0u});
  for (uint32_t i = 0; i < 8; ++i) expected.push_back({0x4064d0 + 4 * i, 0});   // every PPC at the minimum: nothing skipped
  expected.push_back({0x406500, 0});
  expected.push_back({0x405b00, 0x602});
  expected.push_back({0x4041c4, 0x3f});   // 3 bits per GPC on GP107
  expected.push_back({0x405b60, 0x11011000});
  expected.push_back({0x405b64, 0x00001202});
  expected.push_back({0x405ba0, 0x00040200});
  expected.push_back({0x405ba4, 0x00050301});
  for (uint32_t i = 2; i < 16; ++i) expected.push_back({0x405ba0 + 4 * i, 0});
  const std::vector<RegisterModel::Write> got = as_writes(*w);
  CHECK_EQ(got.size(), expected.size());
  for (uint32_t i = 0; i < got.size() && i < expected.size(); ++i) {
    if (got[i].offset != expected[i].offset || got[i].value != expected[i].value) {
      printf("  write %u: got 0x%llx = 0x%llx, wanted 0x%llx = 0x%llx\n", i, (unsigned long long)got[i].offset,
             (unsigned long long)got[i].value, (unsigned long long)expected[i].offset, (unsigned long long)expected[i].value);
      ++nvmaxtest::g_failed;
      break;
    }
  }
  // apply() writes them in this order.
  nvmaxtest::Bar0 out;
  w->apply(out);
  CHECK(out.wrote_exactly(expected));

  // ZCULL (7.9 step 8): tile_nr = gpc_max * tpc_max = 6, one bank word.
  CHECK(nvmaxwell_gr_zcull(chip(0x137), t, w) == NvMaxwellStatus::Ok);
  CHECK(as_writes(*w).size() == 8);
  nvmaxtest::Bar0 z;
  w->apply(z);
  CHECK(z.wrote_exactly({{0x418980, 0x00221100}, {0x500914, 0x503}, {0x500910, 0x40006}, {0x500918, 0x155556},
                         {0x508914, 0x503}, {0x508910, 0x40006}, {0x508918, 0x155556}, {0x41bfd4, 0x155556}}));

  uint32_t pes = 0;
  CHECK(nvmaxwell_gr_swdx_pes_mask(chip(0x137), t, &pes) == NvMaxwellStatus::Ok);
  CHECK_EQ(pes, 0x11u);
}

void test_gp104_skip_and_pes() {
  nvmaxtest::Bar0 bar0;
  load(bar0, {0x4, 4, {5, 5, 5, 4}, {{0x3, 0xc, 0x10}, {0x3, 0xc, 0x10}, {0x3, 0xc, 0x10}, {0x3, 0xc, 0}}, {0x5, 0x13, 0x7, 0x3}});
  NvMaxwellGrTopology t;
  CHECK(nvmaxwell_gr_read_topology(chip(0x134), bar0, &t) == NvMaxwellStatus::Ok);
  CHECK_EQ(t.tpc_total, 19);
  CHECK_EQ(t.ppc_tpc_min, 1);
  CHECK_EQ(t.ppc_tpc_max, 2);
  CHECK_EQ(t.row_offset, 3);
  uint32_t pes = 0;
  CHECK(nvmaxwell_gr_swdx_pes_mask(chip(0x134), t, &pes) == NvMaxwellStatus::Ok);
  CHECK_EQ(pes, 0x3735u);   // bits 3:0 of each GPC's mask, four bits per GPC
  auto writes = std::make_unique<NvMaxwellRegWrites>();
  NvMaxwellRegWrites* w = writes.get();
  CHECK(nvmaxwell_gr_floorsweep(chip(0x134), t, w) == NvMaxwellStatus::Ok);
  nvmaxtest::Bar0 out;
  w->apply(out);
  // Each two-TPC PPC skips its lowest TPC (down to the minimum of 1): bits 0 and 2 of every GPC.
  CHECK_EQ(out.peek(0x4064d0), 0x05050505u);
  CHECK_EQ(out.peek(0x4064d4), 0u);
  CHECK_EQ(out.peek(0x4041c4), 0x7fffu | (0xfu << 15));   // 5 bits per GPC
  CHECK_EQ(out.peek(0x405b00), 0x1304u);
  CHECK(out.writes_to(0x419f78).empty());
  // SM 18 is (GPC 2, TPC 4): Pascal word g + gpc_max * (t / 4) = 2 + 6 = 8, byte 0.
  CHECK_EQ(out.peek(0x405ba0 + 4 * 8) & 0xff, 18u);
  // SM 4 is (GPC 0, TPC 1).
  CHECK_EQ((out.peek(0x405b60 + 4) >> 0) & 0xff, 0x01u);
  CHECK_EQ(out.writes_to(0x405b60 + 4 * 4).size(), 1u);   // ceil(19 / 4) = 5 words
  CHECK(out.writes_to(0x405b60 + 4 * 5).empty());

  // ZCULL on a chip with fixed maxima: tile_nr = 6 * 5 = 30, four bank words; the banks count per GPC.
  CHECK(nvmaxwell_gr_zcull(chip(0x134), t, w) == NvMaxwellStatus::Ok);
  nvmaxtest::Bar0 z;
  w->apply(z);
  CHECK_EQ(z.writes_to(0x418980).size(), 1u);
  CHECK_EQ(z.writes_to(0x41898c).size(), 1u);
  CHECK(z.writes_to(0x418990).empty());
  CHECK_EQ(z.peek(0x500918), (0x800000u + 18) / 19);

  // Before GP102 there is no SWDX PES mask.
  for (uint16_t chipset : {0x117, 0x124, 0x12b, 0x130, 0x13b}) CHECK(nvmaxwell_gr_swdx_pes_mask(chip(chipset), t, &pes) == NvMaxwellStatus::Unsupported);
}

void test_gm107_alpha_beta() {
  NvMaxwellGrTopology t;
  t.gpc_nr = 1;
  t.ppc_nr = 2;
  t.tpc_nr[0] = 5;
  t.tpc_max = 5;
  t.tpc_total = 5;
  t.ppc_tpc_mask[0][0] = 0x7;
  t.ppc_tpc_nr[0][0] = 3;
  t.ppc_tpc_mask[0][1] = 0x18;
  t.ppc_tpc_nr[0][1] = 2;
  t.ppc_tpc_min = 2;
  t.ppc_tpc_max = 3;
  CHECK(nvmaxwell_gr_build_maps(chip(0x117), &t) == NvMaxwellStatus::Ok);
  auto writes = std::make_unique<NvMaxwellRegWrites>();
  NvMaxwellRegWrites* w = writes.get();
  CHECK(nvmaxwell_gr_floorsweep(chip(0x117), t, w) == NvMaxwellStatus::Ok);
  nvmaxtest::Bar0 out;
  w->apply(out);
  // i = 0: atarget 1, btarget 4, alpha first: PPC 0 to alpha, PPC 1 to beta.
  CHECK_EQ(out.peek(0x406800), 0x7u);
  CHECK_EQ(out.peek(0x406c00), 0x18u);
  // i = 31: atarget 4, btarget 1, beta first.
  CHECK_EQ(out.peek(0x406800 + 0x20 * 31), 0x18u);
  CHECK_EQ(out.peek(0x406c00 + 0x20 * 31), 0x7u);
  CHECK_EQ(out.writes_to(0x406804).size(), 0u);   // one word per four GPCs
  // GM107-only writes, and none of the GM200+ ones.
  CHECK_EQ(out.writes_to(0x500c08).size(), 5u);
  CHECK_EQ(out.peek(0x500c8c), 5u);
  CHECK_EQ(out.peek(0x406500), 1u);
  CHECK(out.writes_to(0x4041c4).empty() && out.writes_to(0x405b60).empty());
  for (uint32_t i = 0; i < 8; ++i) CHECK(out.writes_to(0x4064d0 + 4 * i) == std::vector<uint64_t>{0});
  // 0x419f78 bit 3 cleared with a read-modify-write.
  nvmaxtest::Bar0 rmw;
  rmw.poke(0x419f78, 0x00010beb);
  w->apply(rmw);
  CHECK_EQ(rmw.peek(0x419f78), 0x00010be3u);
}

void test_read_failures() {
  NvMaxwellGrTopology t;
  {
    nvmaxtest::Bar0 bar0;
    bar0.set_dead(true);
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::DeviceLost);
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x0, 2, {}, {}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::BadTopology);   // no GPC
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x3, 2, {3, 3, 3}, {{1}, {1}, {1}}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x137), bar0, &t) == NvMaxwellStatus::BadTopology);   // GP107 has at most 2 GPCs
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x1, 2, {5}, {{1, 2}}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::BadTopology);   // GM20x: at most 4 TPCs per GPC
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x1, 2, {2}, {{0x1, 0x4}}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::BadTopology);   // PPC names TPC 2 of a 2-TPC GPC
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x1, 2, {2}, {{0, 0}}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::BadTopology);   // no PPC at all
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x8, 2, {4, 4, 4, 4, 4, 4, 4, 4}, {{3, 0xc}, {3, 0xc}, {3, 0xc}, {3, 0xc}, {3, 0xc}, {3, 0xc}, {3, 0xc}, {3, 0xc}}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x117), bar0, &t) == NvMaxwellStatus::BadTopology);   // 32 TPCs: past the ROP mapping rule
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x1, 2, {2}, {{0x3, 0}}, {}});
    bar0.poke(0x502608, 0xbadf1100);
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::PrivError);
  }
  {
    nvmaxtest::Bar0 bar0;
    load(bar0, {0x1, 2, {2}, {{0x3, 0}}, {}});
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, nullptr) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_gr_read_topology(chip(0x124), bar0, &t) == NvMaxwellStatus::Ok);
    CHECK_EQ(t.rop_nr, 2);
  }
}

void test_floorsweep_failures() {
  auto writes = std::make_unique<NvMaxwellRegWrites>();
  NvMaxwellRegWrites* w = writes.get();
  NvMaxwellGrTopology t;
  CHECK(nvmaxwell_gr_floorsweep(chip(0x124), t, w) == NvMaxwellStatus::BadTopology);   // empty
  CHECK(nvmaxwell_gr_zcull(chip(0x124), t, w) == NvMaxwellStatus::BadTopology);
  CHECK(nvmaxwell_gr_floorsweep(chip(0x124), t, nullptr) == NvMaxwellStatus::BadArgument);
  // A GM200-scheme SM ID word holds four TPCs per GPC.
  t.gpc_nr = 1;
  t.ppc_nr = 1;
  t.tpc_nr[0] = 5;
  t.tpc_max = 5;
  t.tpc_total = 5;
  t.ppc_tpc_mask[0][0] = 0x1f;
  t.ppc_tpc_nr[0][0] = 5;
  t.ppc_tpc_min = t.ppc_tpc_max = 5;
  CHECK(nvmaxwell_gr_build_maps(chip(0x12b), &t) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_gr_floorsweep(chip(0x12b), t, w) == NvMaxwellStatus::BadTopology);
  // An SM list that names a TPC the GPC does not have.
  NvMaxwellGrTopology broken = t;
  broken.sm[0].tpc = 7;
  CHECK(nvmaxwell_gr_floorsweep(chip(0x134), broken, w) == NvMaxwellStatus::BadTopology);
  NvMaxwellRopMapping rop;
  NvMaxwellGrTopology big;
  big.tpc_total = 32;
  CHECK(nvmaxwell_gr_rop_mapping(big, &rop) == NvMaxwellStatus::BadTopology);
  CHECK(nvmaxwell_gr_rop_mapping(t, nullptr) == NvMaxwellStatus::BadArgument);
  // A full write list reports the overflow instead of dropping writes silently.
  auto full = std::make_unique<NvMaxwellRegWrites>();
  for (uint32_t i = 0; i < NvMaxwellRegWrites::kCapacity; ++i) full->add(i * 4, 0);
  full->add(0, 0);
  CHECK(full->overflow);
  CHECK_EQ(full->count, NvMaxwellRegWrites::kCapacity);
}

}  // namespace

int main() {
  test_row_offset();
  test_gm107_read_and_maps();
  test_fixed_tables();
  test_gp107_floorsweep();
  test_gp104_skip_and_pes();
  test_gm107_alpha_beta();
  test_read_failures();
  test_floorsweep_failures();
  return nvmaxtest::report("NvMaxwellGrTopologyTest");
}
