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

// NvTuringGr against register models built from docs/Hardware/Nvidia/TuringAndLater.md 7.3 and the Pascal sequence it refers to
// (MaxwellPascal.md 7.8, 7.9, 11.4, 11.5): the screen tile map worked by hand, the topology read and each way it is refused, init_fs
// steps 1 to 5 with every word computed by hand for a harvested GPC whose PES numbering differs from the TPC numbering, ZCULL, the ZBC
// writes on both sides for Turing and GA102, the whole init in order with the Turing and GA102 differences, the idle timeout, the
// context-switch reset pulses with their delays, the golden-context write and GA102's GR vectors.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGr.hpp"

using namespace hardware::nv_turing;
using drivertest::DmaArena;
using drivertest::RegisterModel;
using S = NvTuringGrStatus;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

void put32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
std::vector<uint8_t> pairs(std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
  std::vector<uint8_t> out;
  for (const auto& [a, v] : entries) {
    put32(out, a);
    put32(out, v);
  }
  return out;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// A NET_img.bin with every region GA10x requires; only the non-context lists carry entries.
std::vector<uint8_t> net_image() {
  struct Region {
    uint32_t id;
    std::vector<uint8_t> bytes;
  };
  const std::vector<Region> regions = {
      {0, std::vector<uint8_t>(16, 1)}, {1, std::vector<uint8_t>(16, 2)}, {2, std::vector<uint8_t>(16, 3)}, {3, std::vector<uint8_t>(16, 4)},
      {4, {}}, {5, {}}, {7, {}}, {28, {}}, {34, {}},
      {48, pairs({{0x404000, 0x48}})}, {49, pairs({{0x404004, 0x49}})}, {50, pairs({{0x404008, 0x50}})}, {51, pairs({{0x40400c, 0x51}})},
  };
  std::vector<uint8_t> out;
  put32(out, 1);
  put32(out, static_cast<uint32_t>(regions.size()));
  uint32_t offset = 8 + 12 * static_cast<uint32_t>(regions.size());
  for (const Region& r : regions) {
    put32(out, r.id);
    put32(out, static_cast<uint32_t>(r.bytes.size()));
    put32(out, offset);
    offset += static_cast<uint32_t>(r.bytes.size());
  }
  for (const Region& r : regions) out.insert(out.end(), r.bytes.begin(), r.bytes.end());
  return out;
}

// Two GPCs: GPC0 has four TPCs in PPC0 {0,1} and PPC1 {2,3}; GPC1 has three, PPC0 {1} and PPC1 {0,2}, so its PES numbering differs.
void define_topology(RegisterModel& bar0, uint32_t gpcs = 2) {
  bar0.define(0x409604).reset_value(0x00030000u | gpcs);
  bar0.define(0x12006c).reset_value(5);
  bar0.define(0x502608).reset_value(4);
  bar0.define(0x50a608).reset_value(3);
  bar0.define(0x500c30).reset_value(0x3);
  bar0.define(0x500c34).reset_value(0xc);
  bar0.define(0x500c38).reset_value(0);
  bar0.define(0x508c30).reset_value(0x2);
  bar0.define(0x508c34).reset_value(0x5);
  bar0.define(0x508c38).reset_value(0);
  bar0.define(0x500c50).reset_value(0xfffffff3);   // PES masks: only bits 3:0 are used
  bar0.define(0x508c50).reset_value(0x5);
}

void tile_map() {
  // The fixed maps of GM200 and later.
  NvTuringGrTopology topo;
  topo.gpc_nr = 4, topo.tpc_total = 16, topo.tpc_max = 4;
  for (int g = 0; g < 4; ++g) topo.tpc_nr[g] = 4;
  CHECK(nv_turing_gr_tile_map(&topo));
  const uint8_t want16[] = {0, 1, 2, 3, 2, 3, 0, 1, 3, 0, 1, 2, 1, 2, 3, 0};
  for (int i = 0; i < 16; ++i) CHECK(topo.tile[i] == want16[i]);
  CHECK(topo.screen_tile_row_offset == 4 && topo.tile[16] == 0);
  topo = {};
  topo.gpc_nr = 6, topo.tpc_total = 24, topo.tpc_max = 4;
  for (int g = 0; g < 6; ++g) topo.tpc_nr[g] = 4;
  CHECK(nv_turing_gr_tile_map(&topo) && topo.screen_tile_row_offset == 5 && topo.tile[6] == 3 && topo.tile[23] == 2);
  topo = {};
  topo.gpc_nr = 2, topo.tpc_total = 8, topo.tpc_max = 4;
  topo.tpc_nr[0] = topo.tpc_nr[1] = 4;
  CHECK(nv_turing_gr_tile_map(&topo) && topo.screen_tile_row_offset == 1 && topo.tile[1] == 1 && topo.tile[3] == 0);
  // Error diffusion worked by hand: tpc_nr {2, 1, 2}: sorted map {0, 2, 1}, mul 1, denom 6, frac {6, 6, 3}, err {3, 5, 4}.
  topo = {};
  topo.gpc_nr = 3, topo.tpc_total = 5, topo.tpc_max = 2;
  topo.tpc_nr[0] = 2, topo.tpc_nr[1] = 1, topo.tpc_nr[2] = 2;
  CHECK(nv_turing_gr_tile_map(&topo));
  const uint8_t want5[] = {0, 2, 1, 0, 2};
  for (int i = 0; i < 5; ++i) CHECK(topo.tile[i] == want5[i]);
  CHECK(topo.screen_tile_row_offset == 1);   // 5 -> 1
  // tpc_nr {4, 3}: map {0, 1}, denom 8, frac {8, 6}, err {4, 6}: tiles 0 1 0 1 0 0 1; 7 -> row offset 1.
  topo = {};
  topo.gpc_nr = 2, topo.tpc_total = 7, topo.tpc_max = 4;
  topo.tpc_nr[0] = 4, topo.tpc_nr[1] = 3;
  CHECK(nv_turing_gr_tile_map(&topo));
  const uint8_t want7[] = {0, 1, 0, 1, 0, 0, 1};
  for (int i = 0; i < 7; ++i) CHECK(topo.tile[i] == want7[i]);
  // Row offsets: the table, then the first prime that does not divide the count.
  struct Row {
    uint8_t total, row;
  };
  for (const Row r : {Row{15, 6}, Row{14, 5}, Row{13, 2}, Row{11, 7}, Row{10, 6}, Row{3, 2}, Row{1, 1}, Row{12, 5}, Row{9, 5}, Row{4, 3},
                      Row{30, 7}, Row{36, 5}}) {
    topo = {};
    topo.gpc_nr = 1, topo.tpc_total = r.total, topo.tpc_max = r.total, topo.tpc_nr[0] = r.total;
    CHECK(nv_turing_gr_tile_map(&topo) && topo.screen_tile_row_offset == r.row);
    for (int i = 0; i < r.total; ++i) CHECK(topo.tile[i] == 0);
  }
  // Counts outside the arrays.
  topo = {};
  CHECK(!nv_turing_gr_tile_map(&topo));
  topo.gpc_nr = 9, topo.tpc_total = 9, topo.tpc_max = 1;
  CHECK(!nv_turing_gr_tile_map(&topo));
}

void topology() {
  {
    RegisterModel bar0("bar0", 0x1000000);
    define_topology(bar0);
    NvTuringGrTopology topo;
    CHECK(nv_turing_gr_read_topology(chip(0x164), bar0, &topo) == S::Ok);
    CHECK(topo.gpc_nr == 2 && topo.rop_nr == 5 && topo.tpc_nr[0] == 4 && topo.tpc_nr[1] == 3 && topo.tpc_total == 7 && topo.tpc_max == 4);
    CHECK(topo.ppc_nr == 3 && topo.ppc_tpc_nr[0][0] == 2 && topo.ppc_tpc_nr[0][1] == 2 && topo.ppc_tpc_nr[1][0] == 1 && topo.ppc_tpc_nr[1][1] == 2);
    CHECK(topo.ppc_tpc_min == 1 && topo.ppc_tpc_max == 2);
    // TPC-major: (0,0) (1,0) (0,1) (1,1) (0,2) (1,2) (0,3).
    const uint8_t g[] = {0, 1, 0, 1, 0, 1, 0}, t[] = {0, 0, 1, 1, 2, 2, 3};
    CHECK(topo.sm_nr == 7);
    for (int s = 0; s < 7; ++s) CHECK(topo.sm_gpc[s] == g[s] && topo.sm_tpc[s] == t[s]);
    CHECK(topo.tile[0] == 0 && topo.tile[1] == 1 && topo.tile[6] == 1 && topo.screen_tile_row_offset == 1);
    CHECK(bar0.writes().empty());
  }
  // Refusals.
  struct Bad {
    uint32_t reg, value;
    S status;
  };
  for (const Bad b : {Bad{0x409604, 0, S::BadTopology}, Bad{0x409604, 7, S::BadTopology} /* TU104: 6 GPCs at most */,
                      Bad{0x502608, 7, S::BadTopology}, Bad{0x500c34, 0x1c, S::BadTopology} /* TPC 4 of a 4-TPC GPC */,
                      Bad{0x500c34, 0x6, S::BadTopology} /* TPC 1 in two PPCs */, Bad{0x500c34, 0x4, S::BadTopology} /* TPC 3 in no PPC */,
                      Bad{0x12006c, 0, S::BadTopology}, Bad{0x12006c, 17, S::BadTopology}, Bad{0x409604, 0xffffffff, S::Dead},
                      Bad{0x50a608, 0xffffffff, S::Dead}}) {
    RegisterModel bar0("bar0", 0x1000000);
    define_topology(bar0);
    bar0.poke(b.reg, b.value);
    NvTuringGrTopology topo;
    CHECK(nv_turing_gr_read_topology(chip(0x164), bar0, &topo) == b.status);
  }
  {
    RegisterModel bar0("bar0", 0x1000000);
    define_topology(bar0, 7);
    for (uint32_t gpc = 2; gpc < 7; ++gpc) bar0.define(0x502608 + 0x8000 * gpc).reset_value(0);   // empty GPCs: masks 0 add up
    NvTuringGrTopology topo;
    CHECK(nv_turing_gr_read_topology(chip(0x164), bar0, &topo) == S::BadTopology);   // 7 > TU104's 6
    CHECK(nv_turing_gr_read_topology(chip(0x172), bar0, &topo) == S::Ok);            // GA102 has 7
  }
  for (uint16_t gsp_only : {0x170, 0x192, 0x180, 0x1b2}) {
    RegisterModel bar0("bar0", 0x1000000);
    NvTuringGrTopology topo;
    CHECK(nv_turing_gr_read_topology(chip(gsp_only), bar0, &topo) == S::Unsupported);
    CHECK(bar0.accesses().empty());
  }
}

NvTuringGrTopology read_topology(uint16_t chipset) {
  RegisterModel bar0("bar0", 0x1000000);
  define_topology(bar0);
  NvTuringGrTopology topo;
  CHECK(nv_turing_gr_read_topology(chip(chipset), bar0, &topo) == S::Ok);
  return topo;
}

void init_fs() {
  const NvTuringGrTopology topo = read_topology(0x164);
  RegisterModel bar0("bar0", 0x1000000);
  CHECK(nv_turing_gr_init_fs(chip(0x164), bar0, topo) == S::Ok);
  // Step 1: dist words for ceil(7 / 4) = 2, then 16 gpcs words (gpc_max 6; every TPC below 4, so slot = GPC).
  CHECK(bar0.peek(0x405b60) == 0x11011000u && bar0.peek(0x405b64) == 0x00031202u);
  CHECK(bar0.writes_to(0x405b68).empty());
  CHECK(bar0.peek(0x405ba0) == 0x06040200u && bar0.peek(0x405ba4) == 0x00050301u);
  for (uint32_t i = 2; i < 16; ++i) CHECK(bar0.writes_to(0x405ba0 + 4 * i) == std::vector<uint64_t>{0});
  // Step 2.
  CHECK(bar0.peek(0x405b00) == 0x702u);
  // Step 3: GPC0's PES numbering is the TPC numbering; GPC1's TPC 0 is PES TPC 1, TPC 1 is 0, TPC 2 is 2.
  CHECK(bar0.writes_to(0x500c10) == std::vector<uint64_t>{0} && bar0.peek(0x500c14) == 2 && bar0.peek(0x500c18) == 4 && bar0.peek(0x500c1c) == 6);
  CHECK(bar0.peek(0x508c14) == 1 && bar0.peek(0x508c10) == 3 && bar0.peek(0x508c18) == 5);
  // Step 4: ppc_tpc_min 1: GPC0 skips {0} and {2} (0x05), GPC1 skips {0} of PPC1 (0x01).
  CHECK(bar0.peek(0x4064d0) == 0x0105u);
  for (uint32_t i = 1; i < 8; ++i) CHECK(bar0.writes_to(0x4064d0 + 4 * i) == std::vector<uint64_t>{0});
  // Step 5: 4 and 3 in the first word, to both tables.
  CHECK(bar0.peek(0x406028) == 0x34u && bar0.peek(0x405870) == 0x34u);
  CHECK(bar0.writes_to(0x40602c) == std::vector<uint64_t>{0} && bar0.writes_to(0x405874) == std::vector<uint64_t>{0});
  // Order: step 1 before step 2 before step 3 before 4 before 5.
  CHECK(bar0.wrote_in_order({{0x405b60, 0x11011000u}, {0x405b00, 0x702u}, {0x500c10, 0}, {0x4064d0, 0x0105u}, {0x406028, 0x34u}, {0x405870, 0x34u}}));
  // A topology that does not match itself.
  NvTuringGrTopology broken = topo;
  broken.sm_nr = 6;
  RegisterModel untouched("bar0", 0x1000000);
  CHECK(nv_turing_gr_init_fs(chip(0x164), untouched, broken) == S::BadTopology);
  broken = topo;
  broken.ppc_tpc_mask[1][1] = 0x1;   // TPC 2 of GPC1 in no PPC
  CHECK(nv_turing_gr_init_fs(chip(0x164), untouched, broken) == S::BadTopology);
  CHECK(nv_turing_gr_init_fs(chip(0x192), untouched, topo) == S::Unsupported);
  // Counts a caller made up that would index past the arrays: refused before any write, by init_fs, ZCULL and the whole sequence.
  {
    NvTuringGrTopology bad[6] = {topo, topo, topo, topo, topo, topo};
    bad[0].tpc_total = bad[0].sm_nr = 200;          // more SMs than the SM list holds
    bad[1].sm_gpc[3] = 7;                           // an SM on a GPC the topology does not have
    bad[2].sm_tpc[0] = 9;                           // an SM on a TPC past the GPC's count
    bad[3].ppc_nr = 9;                              // more PPCs than the arrays hold
    bad[4].tpc_nr[0] = 9;                           // more TPCs than the chip's maximum
    bad[5].ppc_tpc_nr[0][0] = 3;                    // a PPC count that is not its mask's
    for (const NvTuringGrTopology& b : bad) {
      CHECK(nv_turing_gr_init_fs(chip(0x164), untouched, b) == S::BadTopology);
      CHECK(nv_turing_gr_init_zcull(chip(0x164), untouched, b) == S::BadTopology);
    }
  }
  CHECK(untouched.write_count() == 0);
}

void zcull() {
  const NvTuringGrTopology topo = read_topology(0x164);
  RegisterModel bar0("bar0", 0x1000000);
  CHECK(nv_turing_gr_init_zcull(chip(0x164), bar0, topo) == S::Ok);
  // 36 tiles (6 x 6) in five words; tiles past 7 go to GPC 0. Banks: GPC0 0,1,2,3,4 at tiles 0,2,4,5,7(pad); GPC1 0,1,2 at 1,3,6.
  CHECK(bar0.peek(0x418980) == 0x42321100u);
  CHECK(bar0.peek(0x418984) == 0xcba98765u);
  CHECK(bar0.peek(0x418988) == 0x43210fedu);   // the 4-bit fields wrap
  CHECK(!bar0.writes_to(0x418990).empty() && bar0.writes_to(0x418994).empty());
  const uint32_t per_tpc = (0x800000u + 6) / 7;
  CHECK(bar0.peek(0x500914) == 0x104u && bar0.peek(0x508914) == 0x103u);
  CHECK(bar0.peek(0x500910) == 0x40007u && bar0.peek(0x508910) == 0x40007u);
  CHECK(bar0.peek(0x500918) == per_tpc && bar0.peek(0x508918) == per_tpc && bar0.peek(0x41bfd4) == per_tpc);
  // GA102: 7 x 6 = 42 tiles, six words.
  RegisterModel ga("bar0", 0x1000000);
  CHECK(nv_turing_gr_init_zcull(chip(0x172), ga, read_topology(0x172)) == S::Ok);
  CHECK(!ga.writes_to(0x418994).empty() && ga.writes_to(0x418998).empty());
}

void zbc() {
  {
    RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x17e338).reset_value(0xabcdef00u);
    bar0.define(0x418100).reset_value(0xffffffffu);
    NvTuringZbcColor one;
    one.format = 0x02;
    for (int w = 0; w < 4; ++w) one.ds[w] = 0x3f800000u, one.l2[w] = 0xffffffffu;
    CHECK(nv_turing_zbc_write_color(chip(0x164), bar0, 2, one) == S::Ok);
    // LTC: index in bits 3:0 (the rest kept), the four L2 words; GR: z = 1, the ds words, format in bits 13:7 of 0x418100.
    CHECK(bar0.peek(0x17e338) == 0xabcdef02u);
    CHECK(bar0.peek(0x17e33c) == 0xffffffffu && bar0.peek(0x17e348) == 0xffffffffu);
    CHECK(bar0.peek(0x418014) == 0x3f800000u && bar0.peek(0x418050) == 0x3f800000u && bar0.peek(0x41808c) == 0x3f800000u &&
          bar0.peek(0x4180c8) == 0x3f800000u);
    CHECK(bar0.peek(0x418100) == ((0xffffffffu & ~(0x7fu << 7)) | (2u << 7)));
    CHECK(bar0.wrote_in_order({{0x17e338, 0xabcdef02u}, {0x17e33c, 0xffffffffu}, {0x418014, 0x3f800000u}}));
    CHECK(bar0.writes_to(0x41bcb4).empty());
    // An unused entry: LTC words cleared, GR words not written, format 0.
    bar0.clear_log();
    CHECK(nv_turing_zbc_write_color(chip(0x164), bar0, 6, NvTuringZbcColor{}) == S::Ok);
    CHECK(bar0.writes_to(0x17e33c) == std::vector<uint64_t>{0} && bar0.writes_to(0x418024).empty());
    CHECK((bar0.peek(0x418104) >> 7 & 0x7f) == 0);
    // Depth 2 (z = 1) and stencil 5 (z = 4).
    bar0.clear_log();
    CHECK(nv_turing_zbc_write_depth(chip(0x164), bar0, 2, NvTuringZbcValue{1, 0x3f800000u, 0x3f800001u}) == S::Ok);
    CHECK(bar0.peek(0x17e34c) == 0x3f800001u && bar0.peek(0x418114) == 0x3f800000u && bar0.peek(0x41814c) == (1u << 7));
    CHECK(nv_turing_zbc_write_stencil(chip(0x164), bar0, 5, NvTuringZbcValue{1, 0x7f, 0x80}) == S::Ok);
    CHECK((bar0.peek(0x17e338) & 0xf) == 5 && bar0.peek(0x17e204) == 0x80 && bar0.peek(0x41816c) == 0x7f && bar0.peek(0x41819c) == 1);
    // Refusals write nothing.
    bar0.clear_log();
    CHECK(nv_turing_zbc_write_color(chip(0x164), bar0, 0, one) == S::BadArgument);
    CHECK(nv_turing_zbc_write_depth(chip(0x164), bar0, 16, NvTuringZbcValue{1, 0, 0}) == S::BadArgument);
    CHECK(nv_turing_zbc_write_stencil(chip(0x164), bar0, 3, NvTuringZbcValue{0x80, 0, 0}) == S::BadArgument);
    CHECK(nv_turing_zbc_write_color(chip(0x194), bar0, 1, one) == S::Unsupported);
    CHECK(bar0.writes().empty());
  }
  {
    // GA102: 5-bit LTC index, the colour through 0x41bcb4 and 0x41bcec..0x41bcf8 in L2 format, no format word.
    RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x17e338).reset_value(0xffffffe0u);
    bar0.define(0x41bcb4).reset_value(0x12345660u);
    NvTuringZbcColor c;
    c.format = 0x28;
    for (int w = 0; w < 4; ++w) c.ds[w] = 0x100u + w, c.l2[w] = 0x200u + w;
    CHECK(nv_turing_zbc_write_color(chip(0x172), bar0, 15, c) == S::Ok);
    CHECK(bar0.peek(0x17e338) == 0xffffffefu && bar0.peek(0x41bcb4) == 0x1234566fu);
    CHECK(bar0.peek(0x41bcec) == 0x200 && bar0.peek(0x41bcf0) == 0x201 && bar0.peek(0x41bcf4) == 0x202 && bar0.peek(0x41bcf8) == 0x203);
    CHECK(bar0.writes_to(0x418048).empty() && bar0.writes_to(0x41810c).empty());
    CHECK(bar0.wrote_in_order({{0x17e338, 0xffffffefu}, {0x41bcb4, 0x1234566fu}, {0x41bcec, 0x200}}));
    // Unused: zeros in the GR words.
    CHECK(nv_turing_zbc_write_color(chip(0x172), bar0, 3, NvTuringZbcColor{}) == S::Ok);
    CHECK(bar0.peek(0x41bcec) == 0 && bar0.peek(0x41bcf8) == 0);
    // Depth as Pascal.
    CHECK(nv_turing_zbc_write_depth(chip(0x172), bar0, 1, NvTuringZbcValue{1, 7, 8}) == S::Ok);
    CHECK(bar0.peek(0x418110) == 7 && bar0.peek(0x17e34c) == 8);
  }
  {
    // The defaults and the whole load.
    const NvTuringZbcTable table = nv_turing_zbc_defaults();
    CHECK(table.color[1].format == 1 && table.color[2].format == 2 && table.color[3].format == 4 && table.color[4].format == 4);
    CHECK(table.color[2].ds[3] == 0x3f800000u && table.color[2].l2[0] == 0xffffffffu && table.color[4].l2[2] == 0x3f800000u);
    CHECK(table.color[3].ds[0] == 0 && table.color[5].format == 0 && table.depth[1].format == 1 && table.depth[2].ds == 0x3f800000u);
    CHECK(table.stencil[1].format == 0);
    RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x4188a4).reset_value(0x00800001u);
    CHECK(nv_turing_zbc_load(chip(0x164), bar0, table) == S::Ok);
    CHECK(bar0.writes_to(0x17e338).size() == 45);
    CHECK(bar0.peek(0x4188a4) == 0x03800001u);
    CHECK(((bar0.peek(0x418100) >> 21) & 0x7f) == 4 && ((bar0.peek(0x418100) >> 7) & 0x7f) == 2);
    CHECK(bar0.peek(0x41801c) == 0x3f800000u && bar0.peek(0x418018) == 0 && bar0.peek(0x418014) == 0x3f800000u);
    const auto writes = bar0.writes();
    CHECK(!writes.empty() && writes.back().offset == 0x4188a4);
    NvTuringZbcTable bad = table;
    bad.depth[9].format = 0x80;
    RegisterModel untouched("bar0", 0x1000000);
    CHECK(nv_turing_zbc_load(chip(0x164), untouched, bad) == S::BadArgument);
    CHECK(untouched.writes().empty());
  }
}

// The registers the init reads, on top of the topology.
void define_init(RegisterModel& bar0) {
  define_topology(bar0);
  bar0.define(0x100c80).reset_value(0xffffffffu - 1);   // 0xfffffffe: the copy is masked with 0xf8001fff
  bar0.define(0x100cc4).reset_value(0x00050000u);
  bar0.define(0x100cc8).reset_value(0x00123450u);
  bar0.define(0x100ccc).reset_value(0x00123460u);
  bar0.define(0x100800).reset_value(0xa);
  bar0.define(0x100804).reset_value(0x33);
  bar0.define(0x400500).reset_value(0x00010001u);
  bar0.define(0x40060c).reset_value(0);
  bar0.define(0x002640).reset_value(0x00001000u);
  bar0.define(0x502c94).reset_value(0x00770000u);
}

using W = RegisterModel::Write;

bool wrote_nothing_to(const RegisterModel& bar0, std::initializer_list<uint32_t> regs) {
  for (uint32_t r : regs) {
    if (!bar0.writes_to(r).empty()) return false;
  }
  return true;
}

void init_turing() {
  DmaArena arena;
  NvTuringGrFirmware firmware(arena);
  const std::vector<uint8_t> nonctx = pairs({{0x404000, 0xa}, {0x404004, 0xb}});
  CHECK(firmware.load_turing(view(nonctx), ConstByteView(), ConstByteView(), ConstByteView(), ConstByteView()) == NvTuringFirmwareStatus::Ok);
  const NvTuringGrTopology topo = read_topology(0x164);
  const NvTuringZbcTable zbc = nv_turing_zbc_defaults();
  NvTuringGrInit init;
  init.firmware = &firmware;
  init.topology = &topo;
  init.zbc = &zbc;
  init.engine_status = 0x002640;
  RegisterModel bar0("bar0", 0x1000000);
  define_init(bar0);
  drivertest::FakeDriverTime time;
  CHECK(nv_turing_gr_init(chip(0x164), bar0, time, init) == S::Ok);
  CHECK(bar0.wrote_in_order({
      {0x400500, 0},
      {0x418880, 0xf8001ffeu}, {0x418890, 0}, {0x418894, 0}, {0x4188b4, 0x123450}, {0x4188b8, 0x123460}, {0x4188b0, 0x50000},
      {0x404000, 0xa}, {0x404004, 0xb},
      {0x503018, 1},
      {0x418980, 0x42321100u},
      {0x4188ac, 0xa}, {0x41833c, 0x33},
      {0x408850, 5}, {0x408958, 5},
      {0x4181d0, 0x53},
      {0x405b60, 0x11011000u}, {0x405b00, 0x702}, {0x405870, 0x34},
      {0x400500, 0x00010001u}, {0x400100, 0xffffffffu}, {0x40013c, 0xffffffffu}, {0x400124, 2},
      {0x409c24, 0x006e0003u},
      {0x405848, 0xc0000000u}, {0x40584c, 1},
      {0x404000, 0xc0000000u}, {0x404600, 0xc0000000u}, {0x408030, 0xc0000000u}, {0x406018, 0xc0000000u}, {0x404490, 0xc0000000u},
      {0x407020, 0x40000000u}, {0x405840, 0xc0000000u}, {0x405844, 0x00ffffffu}, {0x419cc0, 8},
      {0x503038, 0xc0000000u}, {0x503238, 0xc0000000u}, {0x50b038, 0xc0000000u}, {0x50b238, 0xc0000000u},
      {0x500420, 0xc0000000u}, {0x500900, 0xc0000000u}, {0x501028, 0xc0000000u}, {0x500824, 0xc0000000u},
      {0x504508, 0xffffffffu}, {0x50450c, 0xffffffffu}, {0x504224, 0xc0000000u}, {0x504084, 0xc0000000u}, {0x504430, 0x403f0000u},
      {0x504644, 0x00dffffeu}, {0x50464c, 0x105}, {0x504610, 1}, {0x50472c, 4}, {0x504610, 1}, {0x5047ac, 4},
      {0x502c90, 0xffffffffu}, {0x502c94, 0xffffffffu},
      {0x50d430, 0x403f0000u},   // GPC1 TPC2
      {0x410144, 0x40000000u}, {0x410070, 0x40000000u}, {0x410204, 0xffffffffu}, {0x410208, 0xffffffffu}, {0x411144, 0x40000000u},
      {0x400108, 0xffffffffu}, {0x400138, 0xffffffffu}, {0x400118, 0xffffffffu}, {0x400130, 0xffffffffu}, {0x40011c, 0xffffffffu},
      {0x400134, 0xffffffffu},
      {0x17e338, 1},
      {0x4188a4, 0x03000000u},
  }));
  CHECK(bar0.writes_to(0x504610).size() == 2 && bar0.writes_to(0x50d610).size() == 2);   // twice per TPC, GPC1 TPC2 too
  CHECK(bar0.writes_to(0x50de10).empty());                                               // GPC1 has no TPC 3
  CHECK(bar0.writes_to(0x503438).empty() && bar0.writes_to(0x411544).empty());          // PPC2 absent; 5 ROPs
  CHECK(wrote_nothing_to(bar0, {0x40a790, 0x41bcbc, 0x41bc38, 0x41ac94}));
  CHECK(bar0.writes().back().offset == 0x4188a4);
  // Refusals.
  RegisterModel untouched("bar0", 0x1000000);
  NvTuringGrInit missing = init;
  missing.zbc = nullptr;
  CHECK(nv_turing_gr_init(chip(0x164), untouched, time, missing) == S::BadArgument);
  NvTuringGrFirmware empty(arena);
  missing = init;
  missing.firmware = &empty;
  CHECK(nv_turing_gr_init(chip(0x164), untouched, time, missing) == S::BadArgument);
  NvTuringGrTopology wrong = *init.topology;
  wrong.sm_gpc[0] = 6;   // an SM on a GPC the topology does not have: refused before step 2 writes anything
  missing = init;
  missing.topology = &wrong;
  CHECK(nv_turing_gr_init(chip(0x164), untouched, time, missing) == S::BadTopology);
  CHECK(nv_turing_gr_init(chip(0x170), untouched, time, init) == S::Unsupported);
  CHECK(nv_turing_gr_init(chip(0x194), untouched, time, init) == S::Unsupported);
  CHECK(untouched.accesses().empty());
  RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  CHECK(nv_turing_gr_init(chip(0x164), dead, time, init) == S::Dead);
}

void init_ga102() {
  DmaArena arena;
  NvTuringGrFirmware firmware(arena);
  const std::vector<uint8_t> net = net_image();
  CHECK(firmware.load_net_image(view(net)) == NvTuringFirmwareStatus::Ok);
  const NvTuringGrTopology topo = read_topology(0x172);
  const NvTuringZbcTable zbc = nv_turing_zbc_defaults();
  NvTuringGrInit init;
  init.firmware = &firmware;
  init.topology = &topo;
  init.zbc = &zbc;
  RegisterModel bar0("bar0", 0x1000000);
  define_init(bar0);
  drivertest::FakeDriverTime time;
  CHECK(nv_turing_gr_init(chip(0x172), bar0, time, init) == S::Ok);
  CHECK(bar0.wrote_in_order({
      {0x418880, 0xf8001ffeu}, {0x418894, 0},
      {0x404000, 0x48}, {0x404004, 0x49}, {0x404008, 0x50}, {0x40400c, 0x51},
      {0x4181d0, 0x53},
      {0x409c24, 0x006e0003u}, {0x40a790, 0xc0000000u}, {0x405848, 0xc0000000u},
      {0x504430, 0x403f0000u},
      {0x41bcbc, 0x40000000u}, {0x41bc38, 0x40000000u}, {0x41ac94, 0xffffffffu},   // GPC0 0x2c94 was written by step 19 before it is copied
      {0x400108, 0xffffffffu}, {0x400130, 0xffffffffu},
      {0x41bcb4, 1},
      {0x4188a4, 0x03000000u},
  }));
  CHECK(wrote_nothing_to(bar0, {0x418890, 0x408850, 0x408958, 0x410144, 0x40011c, 0x400134}));
  CHECK(bar0.writes_to(0x41bcb4).size() == 15 && bar0.writes_to(0x418100).empty());
}

void idle() {
  {
    RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0x40060c).reset_value(1);
    const uint64_t start = time.now_us();
    time.at(30'000, [&] { bar0.poke(0x40060c, 0); });
    CHECK(nv_turing_gr_wait_idle(bar0, time, 0x002640) == S::Ok);
    CHECK(time.now_us() - start >= 30'000 && time.now_us() - start < 31'000);
    CHECK(bar0.read_count(0x400700) > 1);   // refreshed every poll
  }
  {
    // Busy bit clear but a context switch in progress (bit 15 of the engine status) for ever.
    RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    bar0.define(0x002648).reset_value(0x8000);
    const uint64_t start = time.now_us();
    CHECK(nv_turing_gr_wait_idle(bar0, time, 0x002648) == S::Timeout);
    CHECK(time.now_us() - start >= 2'000'000 && time.now_us() - start < 2'001'000);
    CHECK(nv_turing_gr_wait_idle(bar0, time, 0) == S::Ok);   // no engine status register: only 0x40060c
  }
  {
    // The init stops at the wait.
    DmaArena arena;
    NvTuringGrFirmware firmware(arena);
    CHECK(firmware.load_turing(ConstByteView(), ConstByteView(), ConstByteView(), ConstByteView(), ConstByteView()) == NvTuringFirmwareStatus::Ok);
    const NvTuringGrTopology topo = read_topology(0x166);
    const NvTuringZbcTable zbc = nv_turing_zbc_defaults();
    NvTuringGrInit init{&firmware, &topo, &zbc, 0x002640};
    RegisterModel bar0("bar0", 0x1000000);
    define_init(bar0);
    bar0.poke(0x40060c, 1);
    drivertest::FakeDriverTime time;
    CHECK(nv_turing_gr_init(chip(0x166), bar0, time, init) == S::Timeout);
    CHECK(bar0.writes_to(0x503018).empty());
  }
  {
    RegisterModel bar0("bar0", 0x1000000);
    bar0.set_dead(true);
    drivertest::FakeDriverTime time;
    CHECK(nv_turing_gr_wait_idle(bar0, time, 0x002640) == S::Dead);
  }
}

void ctxsw() {
  {
    RegisterModel bar0("bar0", 0x1000000);
    drivertest::FakeDriverTime time;
    CHECK(nv_turing_gr_ctxsw_reset(chip(0x164), bar0, time) == S::Ok);
    CHECK((bar0.writes_to(0x409614) == std::vector<uint64_t>{0x70, 0x770}));
    CHECK(bar0.read_count(0x409614) >= 2);   // the set-bits update and the read back
    CHECK(time.total_delay_us() >= 20 && time.delay_count() == 2);
    CHECK(bar0.writes_to(0x41a614).empty() && bar0.writes_to(0x41a610).empty());
  }
  {
    drivertest::EventLog log;
    RegisterModel bar0("bar0", 0x1000000, &log);
    drivertest::FakeDriverTime time(&log);
    CHECK(nv_turing_gr_ctxsw_reset(chip(0x174), bar0, time) == S::Ok);
    CHECK(bar0.wrote_exactly({{0x409614, 0x10}, {0x41a614, 0x20}, {0x409614, 0x110}, {0x41a614, 0xa20}, {0x41a610, 0}, {0x41a610, 1}}));
    CHECK(bar0.read_count(0x409614) == 1 && bar0.read_count(0x41a614) == 1);
    CHECK(time.total_delay_us() == 1020 && time.delay_count() == 3);
  }
  {
    RegisterModel bar0("bar0", 0x1000000);
    bar0.set_dead(true);
    drivertest::FakeDriverTime time;
    CHECK(nv_turing_gr_ctxsw_reset(chip(0x164), bar0, time) == S::Dead);
    CHECK(nv_turing_gr_ctxsw_reset(chip(0x172), bar0, time) == S::Dead);
    CHECK(nv_turing_gr_ctxsw_reset(chip(0x170), bar0, time) == S::Unsupported);
  }
}

void golden_and_vectors() {
  RegisterModel bar0("bar0", 0x1000000);
  bar0.define(0x419bd8).reset_value(0x00000755u);
  CHECK(nv_turing_gr_golden_prepare(chip(0x168), bar0) == S::Ok);
  CHECK(bar0.wrote_exactly({{0x419bd8, 0x55}}));
  CHECK(nv_turing_gr_golden_prepare(chip(0x1b2), bar0) == S::Unsupported);
  bar0.define(0x400154).reset_value(0xabc12345u);
  bar0.define(0x400160).reset_value(0x00000fffu);
  NvTuringGrVectors vectors;
  CHECK(nv_turing_gr_vectors(chip(0x177), bar0, &vectors) == S::Ok && vectors.stall == 0x345 && vectors.nonstall == 0xfff);
  CHECK(nv_turing_gr_vectors(chip(0x164), bar0, &vectors) == S::Unsupported);   // Turing: a PMC bit
  CHECK(nv_turing_gr_vectors(chip(0x170), bar0, &vectors) == S::Unsupported);
  RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  CHECK(nv_turing_gr_vectors(chip(0x172), dead, &vectors) == S::Dead);
  CHECK(nv_turing_gr_golden_prepare(chip(0x172), dead) == S::Dead);
  CHECK(nv_turing_gr_status_name(S::Timeout)[0] != '?' && nv_turing_gr_status_name(S::BadTopology)[0] != '?');
}

}  // namespace

int main() {
  tile_map();
  topology();
  init_fs();
  zcull();
  zbc();
  init_turing();
  init_ga102();
  idle();
  ctxsw();
  golden_and_vectors();
  return nvturingtest::report("NvTuringGrTest");
}
