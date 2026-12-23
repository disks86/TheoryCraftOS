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

// PGRAPH unit counts and floorsweeping (docs/Hardware/Nvidia/NVE0Kepler.md 7.5, 7.6, 11.2, 11.3, 11.6): the counts read from a BAR0
// model, the row offset table and its prime search, the tile map and SM numbering worked by hand for a full GK104 and an uneven
// two-GPC part, the zcull and floorsweep registers with their arithmetic done by hand, the PBDMA probe, the 11.2/11.3 buffer registers
// straight and through a channel mmio list, and the refusals.
#include <vector>
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrTopology.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;

namespace {

// A GPU with the given TPC counts and one PPC per GPC holding every TPC (or the masks given).
void board(RegisterModel& bar0, std::vector<uint32_t> tpcs, uint32_t rops, std::vector<std::vector<uint32_t>> masks = {}) {
  bar0.poke(0x409604, (rops << 16) | static_cast<uint32_t>(tpcs.size()));
  for (uint32_t g = 0; g < tpcs.size(); ++g) {
    bar0.poke(0x500000 + g * 0x8000 + 0x2608, tpcs[g]);
    if (masks.empty()) {
      bar0.poke(0x500000 + g * 0x8000 + 0x0c30, (1u << tpcs[g]) - 1);
    } else {
      for (uint32_t p = 0; p < masks[g].size(); ++p) bar0.poke(0x500000 + g * 0x8000 + 0x0c30 + p * 4, masks[g][p]);
    }
  }
}

void row_offsets() {
  const uint8_t wanted[16] = {0, 1, 1, 2, 3, 1, 5, 1, 3, 5, 6, 7, 5, 2, 5, 6};
  for (uint32_t n = 0; n < 16; ++n) CHECK(nvk_gr_row_offset(n) == wanted[n]);
  CHECK(nvk_gr_row_offset(30) == 7);    // 3 and 5 divide 30
  CHECK(nvk_gr_row_offset(16) == 3);
  CHECK(nvk_gr_row_offset(21) == 5);
}

void gk104_full() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  board(bar0, {2, 2, 2, 2}, 4);
  const NvKeplerChip chip = nvktest::chip(0x0e4);
  NvKeplerGrTopology t;
  CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::Ok);
  CHECK(t.gpcs == 4 && t.rops == 4 && t.tpc_total == 8 && t.tpc_max == 2 && t.ppcs_per_gpc == 1);
  CHECK(t.ppc_mask[3][0] == 3 && t.ppc_tpcs[3][0] == 2);
  CHECK(t.row_offset == 3);
  // denom 8, frac 8, err 4, 6, 8, 10: every GPC gets a tile on every pass.
  const uint8_t tiles[8] = {0, 1, 2, 3, 0, 1, 2, 3};
  for (uint32_t i = 0; i < 8; ++i) CHECK(t.tile[i] == tiles[i]);
  for (uint32_t i = 8; i < 32; ++i) CHECK(t.tile[i] == 0);
  CHECK(t.sm_count == 8 && t.sm[0].gpc == 0 && t.sm[0].tpc == 0 && t.sm[3].gpc == 3 && t.sm[4].gpc == 0 && t.sm[4].tpc == 1);
  CHECK(bar0.writes().empty());
}

// Two GPCs with 1 and 2 TPCs: worked by hand in the comments.
NvKeplerGrTopology uneven(RegisterModel& bar0) {
  board(bar0, {1, 2}, 2);
  NvKeplerGrTopology t;
  CHECK(nvk_gr_topology(bar0, nvktest::chip(0x0e4), &t) == NvKeplerStatus::Ok);
  return t;
}

void uneven_tiles() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  const NvKeplerGrTopology t = uneven(bar0);
  // Sorted: GPC 1 (2 TPCs), GPC 0. mul 1, denom 4; frac 4, 2; err 2, 2. Pass 1: GPC 1, GPC 0; pass 2: GPC 1.
  CHECK(t.tpc_total == 3 && t.row_offset == 2);
  CHECK(t.tile[0] == 1 && t.tile[1] == 0 && t.tile[2] == 1);
  // SM IDs, TPC outer: (0,0), (1,0), (1,1).
  CHECK(t.sm_count == 3 && t.sm[0].gpc == 0 && t.sm[1].gpc == 1 && t.sm[1].tpc == 0 && t.sm[2].gpc == 1 && t.sm[2].tpc == 1);
}

void zcull() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  const NvKeplerGrTopology t = uneven(bar0);
  nvk_gr_zcull_init(bar0, t);
  // Tiles 1, 0, 1: the running count of the third tile (GPC 1's second) is 1, at bits 11:8.
  CHECK(bar0.wrote_exactly({{0x418980, 0x100}, {0x418984, 0}, {0x418988, 0}, {0x41898c, 0},
                            {0x500914, 0x201}, {0x500910, 0x40003}, {0x500918, 0x2aaaab},
                            {0x508914, 0x202}, {0x508910, 0x40003}, {0x508918, 0x2aaaab},
                            {0x41bfd4, 0x2aaaab}}));
}

void floorsweep() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    const NvKeplerGrTopology t = uneven(bar0);
    bar0.poke(0x419f78, 0xffffffff);
    nvk_gr_floorsweep(bar0, nvktest::chip(0x0e4), t);
    // Step 1, SM 2 is TPC 1 of GPC 1.
    CHECK(bar0.wrote_in_order({{0x50ce98, 2}, {0x50cce8, 2}, {0x508c14, 2}, {0x50c888, 2}, {0x508c08, 2}, {0x508c8c, 2}}));
    // Step 2.
    CHECK(bar0.peek(0x405870) == 0x21 && bar0.peek(0x406028) == 0x21);
    // Step 3: data[0] = 1 | 0 << 5 | 1 << 10; ntpcv 3 -> 24 after 3 shifts; 32 % 24 = 8.
    CHECK(bar0.peek(0x418bb8) == 0x302 && bar0.peek(0x418b08) == 0x401 && bar0.peek(0x418b0c) == 0);
    CHECK(bar0.peek(0x41bfd0) == 0x08780302);
    CHECK(bar0.peek(0x41bfe4) == 0x11044110);   // 64, 128, ... 2048 mod 24 = 16, 8, 16, 8, 16, 8 in 5-bit fields
    CHECK(bar0.peek(0x41bf00) == 0x401 && bar0.peek(0x4078bc) == 0x302 && bar0.peek(0x40780c) == 0x401);
    // Step 4: row 0 (atarget 1): GPC 0's PPC to alpha, then GPC 1's to beta. Row 31 (atarget 2, btarget 1): the other way round.
    CHECK(bar0.peek(0x406800) == 0x1 && bar0.peek(0x406c00) == 0x300);
    CHECK(bar0.peek(0x406800 + 31 * 0x20) == 0x300 && bar0.peek(0x406c00 + 31 * 0x20) == 0x1);
    // Steps 5 to 7.
    CHECK(bar0.writes_to(0x4064d0).size() == 1 && bar0.writes_to(0x4064ec).size() == 1 && bar0.peek(0x4064ec) == 0);
    CHECK(bar0.peek(0x405b00) == 0x302);
    CHECK(bar0.peek(0x419f78) == 0xfffffff6);   // GK104 clears bits 0 and 3
    CHECK(bar0.violations().empty());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    const NvKeplerGrTopology t = uneven(bar0);
    bar0.poke(0x419f78, 0xffffffff);
    nvk_gr_floorsweep(bar0, nvktest::chip(0x0f0), t);
    CHECK(bar0.peek(0x419f78) == 0xfffffff7);   // GK110 and later clear bit 3
  }
  {
    // GK110: 5 GPCs, 2 PPCs each; alpha/beta words for GPCs 4..7 go to +4.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, {3, 3, 3, 3, 3}, 6, {{0x3, 0x4}, {0x3, 0x4}, {0x3, 0x4}, {0x3, 0x4}, {0x3, 0x4}});
    NvKeplerGrTopology t;
    CHECK(nvk_gr_topology(bar0, nvktest::chip(0x0f0), &t) == NvKeplerStatus::Ok);
    CHECK(t.tpc_total == 15 && t.row_offset == 6 && t.ppc_tpcs[2][1] == 1);
    nvk_gr_floorsweep(bar0, nvktest::chip(0x0f0), t);
    CHECK(bar0.writes_to(0x406804).size() == 1 && bar0.writes_to(0x406c04).size() == 1);
    // Every row splits the 15 TPCs: alpha and beta never overlap and together cover every TPC.
    for (uint32_t row = 0; row < 32; ++row) {
      const uint64_t a = bar0.peek(0x406800 + row * 0x20) | (bar0.peek(0x406804 + row * 0x20) << 32);
      const uint64_t b = bar0.peek(0x406c00 + row * 0x20) | (bar0.peek(0x406c04 + row * 0x20) << 32);
      CHECK((a & b) == 0 && (a | b) == 0x0707070707ull);
    }
    CHECK(bar0.peek(0x405870) == 0x33333 && bar0.peek(0x405b00) == 0xf05);
  }
}

void refusals() {
  const NvKeplerChip chip = nvktest::chip(0x0e4);
  NvKeplerGrTopology t;
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // no GPC
    board(bar0, {0, 0}, 2);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // no TPC
    board(bar0, {9}, 2);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // above the limit
    board(bar0, {2}, 2, {{0x7}});
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // a PPC naming a TPC the GPC does not have
    board(bar0, {2}, 9);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // too many ROPs
    bar0.poke(0x409604, 9);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // too many GPCs
    board(bar0, {8, 8, 8, 8}, 2);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::BadState);   // 32 TPCs: the ROP mapping needs fewer
    CHECK(nvk_gr_topology(bar0, chip, nullptr) == NvKeplerStatus::BadArgument);
    bar0.set_dead(true);
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::DeviceLost);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    board(bar0, {2, 2}, 2);
    bar0.define(0x508c30).on_read([](uint64_t) { return 0xffffffffull; });   // GPC 1 falls off mid-read
    CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::DeviceLost);
  }
  NvKeplerGrTopology bad;
  CHECK(!nvk_gr_tile_map(&bad));
  CHECK(!nvk_gr_tile_map(nullptr));
}

void pbdmas() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x000204).reset_value(0x1).read_only(0xfffffff8);   // three PBDMAs exist
    const Optional<NvKeplerPbdmas> p = nvk_pbdma_probe(bar0);
    CHECK(p.has_value() && p.value().mask == 0x7 && p.value().count == 3);
    CHECK(bar0.wrote_exactly({{0x000204, 0xffffffff}, {0x000204, 0x1}}));   // the old value restored
    CHECK(bar0.peek(0x000204) == 0x1);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.define(0x000204).read_only();
    CHECK(!nvk_pbdma_probe(bar0).has_value());   // none
    bar0.set_dead(true);
    CHECK(!nvk_pbdma_probe(bar0).has_value());
  }
}

void buffers() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  const NvKeplerGrTopology t = uneven(bar0);
  bar0.poke(0x17e91c, 0x11111111);
  bar0.poke(0x17e920, 0x22222222);
  CHECK(nvk_attrib_cb_bytes(3) == 0x20u * (0x324 + 0x7ff) * 3);
  NvKeplerGrBuffers b;
  b.pagepool_va = 0x1'0000'0100;
  b.bundle_va = 0x2'0000'0000;
  b.attrib_va = 0x3'0000'1000;
  const std::vector<RegisterModel::Write> wanted = {
      {0x40800c, 0x01000001}, {0x408010, 0x80000000}, {0x419004, 0x01000001}, {0x419008, 0}, {0x4064cc, 0x80000000},
      {0x408004, 0x02000000}, {0x408008, 0x80000030}, {0x418808, 0x02000000}, {0x41880c, 0x80000030}, {0x4064c8, 0x01800600},
      {0x418810, 0x80300001}, {0x419848, 0x10300001},
      {0x405830, 0x02180648}, {0x4064c4, 0x0192ffff},
      {0x5030c0, 0x12180000}, {0x5030e4, 0x0648096c}, {0x50b0c0, 0x14300324}, {0x50b0e4, 0x0c90116b},
      {0x17e91c, 0x11111111}, {0x17e920, 0x22222222}};
  {
    const uint64_t from = bar0.writes().size();
    NvKeplerDirectWriter direct(bar0);
    CHECK(nvk_gr_write_buffers(direct, bar0, nvktest::chip(0x0e4), t, b) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly(wanted, from));
    if (!bar0.wrote_exactly(wanted, from)) nvktest::dump_from(bar0, from);
  }
  {
    // The same pairs in a channel's mmio list, nothing written to the registers.
    uint8_t storage[kNvKeplerMmioListBytes] = {};
    NvKeplerMmioList list{ByteView(storage, sizeof(storage))};
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_gr_write_buffers(list, bar0, nvktest::chip(0x0e4), t, b) == NvKeplerStatus::Ok);
    CHECK(bar0.writes().size() == from);
    CHECK(list.pairs() == wanted.size() && !list.overflowed());
    for (uint32_t i = 0; i < wanted.size(); ++i) {
      uint32_t address = 0, value = 0;
      CHECK(list.pair(i, &address, &value) && address == wanted[i].offset && value == wanted[i].value);
    }
    CHECK(storage[0] == 0x0c && storage[1] == 0x80 && storage[2] == 0x40 && storage[4] == 0x01);   // little-endian words
    uint32_t a, v;
    CHECK(!list.pair(static_cast<uint32_t>(wanted.size()), &a, &v));
  }
  {
    // GK208: GPM FIFO depth 0xc2 below 0x3000 / 0x20, token limit 0x200.
    uint8_t storage[kNvKeplerMmioListBytes] = {};
    NvKeplerMmioList list{ByteView(storage, sizeof(storage))};
    CHECK(nvk_gr_write_buffers(list, bar0, nvktest::chip(0x108), t, b) == NvKeplerStatus::Ok);
    uint32_t a = 0, v = 0;
    CHECK(list.pair(9, &a, &v) && a == 0x4064c8 && v == 0x00c20200);
  }
  {
    // A list too small: the pairs that fit, then overflow remembered.
    uint8_t storage[8 * 3] = {};
    NvKeplerMmioList list{ByteView(storage, sizeof(storage))};
    CHECK(nvk_gr_write_buffers(list, bar0, nvktest::chip(0x0e4), t, b) == NvKeplerStatus::Ok);
    CHECK(list.pairs() == 3 && list.overflowed());
  }
  {
    NvKeplerDirectWriter direct(bar0);
    const uint64_t from = bar0.writes().size();
    NvKeplerGrBuffers bad = b;
    bad.pagepool_va += 0x80;
    CHECK(nvk_gr_write_buffers(direct, bar0, nvktest::chip(0x0e4), t, bad) == NvKeplerStatus::BadArgument);
    bad = b;
    bad.attrib_va += 0x100;
    CHECK(nvk_gr_write_buffers(direct, bar0, nvktest::chip(0x0e4), t, bad) == NvKeplerStatus::BadArgument);
    bad = b;
    bad.bundle_va = uint64_t{1} << 40;
    CHECK(nvk_gr_write_buffers(direct, bar0, nvktest::chip(0x0e4), t, bad) == NvKeplerStatus::BadArgument);
    bad = b;
    bad.bundle_bytes = 0x3010;
    CHECK(nvk_gr_write_buffers(direct, bar0, nvktest::chip(0x0e4), t, bad) == NvKeplerStatus::BadArgument);
    bad.bundle_bytes = 0x80000;
    CHECK(nvk_gr_write_buffers(direct, bar0, nvktest::chip(0x0e4), t, bad) == NvKeplerStatus::BadArgument);
    CHECK(bar0.writes().size() == from);
  }
}

}  // namespace

int main() {
  row_offsets();
  gk104_full();
  uneven_tiles();
  zcull();
  floorsweep();
  refusals();
  pbdmas();
  buffers();
  return nvktest::report("NvKeplerGrTopologyTest");
}
