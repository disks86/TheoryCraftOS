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

// PGRAPH topology, floor-sweeping, init sequence and ZBC (NvFermiGrTopology, NvFermiGrInit, NvFermiZbc) against register models, with
// the values of NVC0Fermi.md sections 7.6, 11.3, 11.4 and 11.8. The 4/4/4/3 (GTX 480-like, 15 TPC) numbers were worked out by hand from
// the algorithms of 11.4; the other shapes are checked for the properties the algorithms guarantee.
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiZbc.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

// A GF100 with GPCs of 4, 4, 4 and 3 TPCs and 6 ROPs.
void define_gf100_15(RegisterModel& bar0) {
  bar0.poke(0x409604, 0x00060004);
  for (uint32_t g = 0; g < 4; ++g) bar0.poke(nvf_gpc_unit(g, 0x2608), g == 3 ? 3 : 4);
  bar0.poke(0x022430, 4);
  bar0.poke(0x022434, 4);
}

uint32_t value_written(RegisterModel& bar0, uint32_t offset) {
  const auto values = bar0.writes_to(offset);
  return values.empty() ? 0xdeadbeefu : static_cast<uint32_t>(values.back());
}

void topology_gf100() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  RegisterModel bar0("bar0", kBar0);
  define_gf100_15(bar0);
  bar0.poke(nvf_gpc_unit(1, 0x2608), 0xffffffe4);   // the bits above 4:0 are dropped
  NvFermiGrTopology t;
  CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::Ok);
  CHECK(t.gpc_nr == 4 && t.rop_nr == 6 && t.tpc_total == 15 && t.tpc_max == 4);
  CHECK(t.tpc_nr[0] == 4 && t.tpc_nr[1] == 4 && t.tpc_nr[2] == 4 && t.tpc_nr[3] == 3);
  CHECK(t.graph_units() == (4ull | 15ull << 8 | 6ull << 32));
  // SM numbering: TPC outer, GPC inner.
  CHECK(t.sm_count == 15);
  CHECK(t.sm[0].gpc == 0 && t.sm[0].tpc == 0 && t.sm[3].gpc == 3 && t.sm[3].tpc == 0);
  CHECK(t.sm[4].gpc == 0 && t.sm[4].tpc == 1 && t.sm[14].gpc == 2 && t.sm[14].tpc == 3);
  CHECK(t.row_offset == 6);
  const uint8_t tiles[15] = {0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2};
  for (uint32_t i = 0; i < 15; ++i) CHECK(t.tile[i] == tiles[i]);
  for (uint32_t i = 15; i < 32; ++i) CHECK(t.tile[i] == kNvfUnusedTile);
  CHECK(t.ppc_tpc_mask[0] == 0);   // only GF117 reads them
  CHECK(bar0.read_count(nvf_gpc_unit(0, 0x0c30)) == 0);

  const NvFermiRopTileWords rt = nvf_gr_rop_tile_words(t);
  CHECK(rt.data[0] == 0x02018820u);
  CHECK(rt.data[5] == 0x000000e7u);
  CHECK(rt.data2[0] == 0x023e0000u);
  CHECK(rt.data2[1] == 0x10414104u);

  const NvFermiAlphaBeta ab0 = nvf_gr_alpha_beta(t, 0);
  CHECK(ab0.alpha == 0x00000001u && ab0.beta == 0x070f0f0eu);
  const NvFermiAlphaBeta ab31 = nvf_gr_alpha_beta(t, 31);
  CHECK(ab31.alpha == 0x07070f0fu && ab31.beta == 0x00080000u);

  const NvFermiZcullWords z = nvf_gr_zcull_words(t);
  CHECK(z.magic == 0x88889u);
  CHECK(z.bank[0] == 0x11110000u && z.bank[1] == 0x03332222u && z.bank[2] == 0 && z.bank[3] == 0);

  // The floor-sweeping writes.
  bar0.clear_log();
  CHECK(nvf_gr_floor_sweep(chip, t, bar0) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_in_order({{nvf_tpc_unit(0, 0, 0x698), 0}, {nvf_tpc_unit(0, 0, 0x4e8), 0}, {nvf_gpc_unit(0, 0x0c10), 0},
                             {nvf_tpc_unit(0, 0, 0x088), 0}, {nvf_tpc_unit(1, 0, 0x698), 1}}));
  CHECK(value_written(bar0, nvf_tpc_unit(2, 3, 0x698)) == 14);
  CHECK(value_written(bar0, nvf_gpc_unit(2, 0x0c10 + 3 * 4)) == 14);
  CHECK(value_written(bar0, nvf_gpc_unit(3, 0x0c08)) == 3 && value_written(bar0, nvf_gpc_unit(3, 0x0c8c)) == 3);
  CHECK(bar0.writes_to(nvf_tpc_unit(3, 3, 0x698)).empty());   // no fourth TPC in GPC 3
  CHECK(value_written(bar0, 0x405870) == 0x3444u && value_written(bar0, 0x406028) == 0x3444u);
  CHECK(value_written(bar0, 0x405874) == 0 && value_written(bar0, 0x40602c) == 0);
  CHECK(value_written(bar0, 0x4060a8) == 0x03020100u && value_written(bar0, 0x4060b4) == 0x1f020100u);
  CHECK(bar0.writes_to(0x4060b8).empty());
  CHECK(value_written(bar0, 0x418bb8) == 0x0f06u);
  CHECK(value_written(bar0, 0x418b08) == 0x02018820u && value_written(bar0, 0x418b1c) == 0xe7u);
  CHECK(value_written(bar0, 0x419bd0) == (0x0f06u | 0x023e0000u) && value_written(bar0, 0x419be4) == 0x10414104u);
  CHECK(value_written(bar0, 0x419b00) == 0x02018820u && value_written(bar0, 0x4078bc) == 0x0f06u);
  CHECK(value_written(bar0, 0x40780c) == 0x02018820u);
  CHECK(bar0.writes_to(0x41bfd0).empty());
  CHECK(value_written(bar0, 0x406800) == 1u && value_written(bar0, 0x406c00) == 0x070f0f0eu);
  CHECK(value_written(bar0, 0x406800 + 31 * 0x20) == 0x07070f0fu && value_written(bar0, 0x406c00 + 31 * 0x20) == 0x00080000u);
  CHECK(bar0.writes_to(0x17e91c).empty());   // 0x121c74 is not 1
  CHECK(bar0.writes_to(0x4064d0).empty());

  // With one ROP station the L2 eviction field is set.
  bar0.poke(0x121c74, 1);
  bar0.poke(0x17e91c, 0xffffffffu);
  CHECK(nvf_gr_floor_sweep(chip, t, bar0) == NvFermiStatus::Ok);
  CHECK(value_written(bar0, 0x17e91c) == 0xffe9ffffu);

  bar0.clear_log();
  nvf_gr_write_zcull(chip, t, bar0);
  CHECK(bar0.wrote_in_order({{0x418980, 0x11110000u}, {0x418984, 0x03332222u}, {0x418988, 0}, {0x41898c, 0}}));
  CHECK(value_written(bar0, nvf_gpc_unit(3, 0x0914)) == 0x0603u && value_written(bar0, nvf_gpc_unit(3, 0x0910)) == 0x0004000fu);
  CHECK(value_written(bar0, nvf_gpc_unit(0, 0x0918)) == 0x88889u && value_written(bar0, 0x419bd4) == 0x88889u);
}

void topology_failures() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  NvFermiGrTopology t;
  {
    RegisterModel dead("bar0", kBar0);
    dead.set_dead(true);
    CHECK(nvf_gr_read_topology(chip, dead, &t) == NvFermiStatus::NoDevice);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    define_gf100_15(bar0);
    bar0.poke(0x409604, 0x00060000);   // no GPC
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::DeviceError);
    bar0.poke(0x409604, 0x00060005);   // more GPCs than the die has
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::DeviceError);
    bar0.poke(0x409604, 0x00000004);   // no ROP
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::DeviceError);
    bar0.poke(0x409604, 0x00070004);   // more ROPs than the die has
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::DeviceError);
    bar0.poke(0x409604, 0x00060004);
    bar0.poke(nvf_gpc_unit(2, 0x2608), 5);   // more TPCs than the die has
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::DeviceError);
    for (uint32_t g = 0; g < 4; ++g) bar0.poke(nvf_gpc_unit(g, 0x2608), 0);   // no TPC at all
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::DeviceError);
  }
  {
    // Floor-sweeping refuses fuse counts that do not cover the SMs, or that leave the address scheme, before writing anything.
    RegisterModel bar0("bar0", kBar0);
    define_gf100_15(bar0);
    CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::Ok);
    bar0.clear_log();
    bar0.poke(0x022434, 3);
    CHECK(nvf_gr_floor_sweep(chip, t, bar0) == NvFermiStatus::DeviceError);
    bar0.poke(0x022430, 33);
    bar0.poke(0x022434, 4);
    CHECK(nvf_gr_floor_sweep(chip, t, bar0) == NvFermiStatus::DeviceError);
    bar0.poke(0x022430, 4);
    bar0.poke(0x022434, 9);
    CHECK(nvf_gr_floor_sweep(chip, t, bar0) == NvFermiStatus::DeviceError);
    CHECK(bar0.writes().empty());
    RegisterModel dead("bar0", kBar0);
    dead.set_dead(true);
    CHECK(nvf_gr_floor_sweep(chip, t, dead) == NvFermiStatus::NoDevice);
  }
  NvFermiGrTopology bad;
  bad.gpc_nr = 5;
  CHECK(!nvf_gr_compute_layout(&bad));
  bad.gpc_nr = 2;
  bad.tpc_nr[0] = 5;
  CHECK(!nvf_gr_compute_layout(&bad));
  bad.tpc_nr[0] = 0;
  CHECK(!nvf_gr_compute_layout(&bad));
}

void row_offsets_and_alpha() {
  const uint8_t explicit_rows[][2] = {{15, 6}, {14, 5}, {13, 2}, {11, 7}, {10, 6}, {7, 1}, {5, 1}, {3, 2}, {2, 1}, {1, 1}};
  for (const auto& r : explicit_rows) CHECK(nvf_gr_row_offset(r[0]) == r[1]);
  // The prime rule: the smallest odd prime that does not divide the total.
  CHECK(nvf_gr_row_offset(4) == 3 && nvf_gr_row_offset(6) == 5 && nvf_gr_row_offset(8) == 3 && nvf_gr_row_offset(9) == 5);
  CHECK(nvf_gr_row_offset(12) == 5 && nvf_gr_row_offset(16) == 3 && nvf_gr_row_offset(0) == 0);
  // The table and the fallback.
  CHECK(nvf_gr_alpha_target(4, 0) == 1 && nvf_gr_alpha_target(4, 8) == 2 && nvf_gr_alpha_target(4, 31) == 3);
  CHECK(nvf_gr_alpha_target(16, 31) == 15 && nvf_gr_alpha_target(7, 4) == 2);
  CHECK(nvf_gr_alpha_target(6, 0) == 1 && nvf_gr_alpha_target(6, 31) == 5 && nvf_gr_alpha_target(12, 16) == 6);
  CHECK(nvf_gr_alpha_target(4, 32) == 0);
}

// Every shape of 1-4 GPCs with 0-4 TPCs: each GPC gets exactly its TPC count of tiles, the SMs are numbered once each, and alpha plus
// beta cover every TPC without overlap.
void layout_properties() {
  uint32_t shapes = 0;
  for (uint32_t gpcs = 1; gpcs <= 4; ++gpcs) {
    for (uint32_t code = 0; code < (1u << (3 * gpcs)); ++code) {
      NvFermiGrTopology t;
      t.gpc_nr = static_cast<uint8_t>(gpcs);
      bool ok = true;
      for (uint32_t g = 0; g < gpcs; ++g) {
        t.tpc_nr[g] = static_cast<uint8_t>((code >> (3 * g)) & 7);
        ok &= t.tpc_nr[g] <= 4;
      }
      if (!ok) continue;
      uint32_t total = 0;
      for (uint32_t g = 0; g < gpcs; ++g) total += t.tpc_nr[g];
      if (total == 0) {
        CHECK(!nvf_gr_compute_layout(&t));
        continue;
      }
      ++shapes;
      CHECK(nvf_gr_compute_layout(&t));
      CHECK(t.tpc_total == total && t.sm_count == total);
      uint32_t per_gpc[4] = {};
      for (uint32_t i = 0; i < total; ++i) {
        CHECK(t.tile[i] < gpcs);
        if (t.tile[i] < 4) ++per_gpc[t.tile[i]];
      }
      for (uint32_t i = total; i < 32; ++i) CHECK(t.tile[i] == kNvfUnusedTile);
      uint32_t seen[4] = {};
      for (uint32_t s = 0; s < t.sm_count; ++s) seen[t.sm[s].gpc] |= 1u << t.sm[s].tpc;
      for (uint32_t g = 0; g < gpcs; ++g) {
        CHECK(per_gpc[g] == t.tpc_nr[g]);
        CHECK(seen[g] == (1u << t.tpc_nr[g]) - 1u);
      }
      for (uint8_t e = 0; e < 32; ++e) {
        const NvFermiAlphaBeta ab = nvf_gr_alpha_beta(t, e);
        CHECK((ab.alpha & ab.beta) == 0);
        uint32_t all = 0;
        for (uint32_t g = 0; g < gpcs; ++g) all |= ((1u << t.tpc_nr[g]) - 1u) << (g * 8);
        CHECK((ab.alpha | ab.beta) == all);
        CHECK(static_cast<uint32_t>(__builtin_popcount(ab.alpha)) == (nvf_gr_alpha_target(t.tpc_total, e) < total ? nvf_gr_alpha_target(t.tpc_total, e) : total));
      }
      const NvFermiZcullWords z = nvf_gr_zcull_words(t);
      CHECK(z.magic * total >= 0x800000u && (z.magic - 1) * total < 0x800000u);
    }
  }
  CHECK(shapes > 600);
}

void topology_gf117() {
  const NvFermiChip chip = nvfermitest::chip(0xd7);
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x409604, 0x00010001);
  bar0.poke(nvf_gpc_unit(0, 0x2608), 2);
  bar0.poke(nvf_gpc_unit(0, 0x0c30), 0x3);
  bar0.poke(0x022430, 1);
  bar0.poke(0x022434, 2);
  NvFermiGrTopology t;
  CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::Ok);
  CHECK(t.tpc_total == 2 && t.ppc_tpc_mask[0] == 0x3 && t.row_offset == 1);
  CHECK(t.tile[0] == 0 && t.tile[1] == 0 && t.tile[2] == kNvfUnusedTile);
  bar0.clear_log();
  CHECK(nvf_gr_floor_sweep(chip, t, bar0) == NvFermiStatus::Ok);
  CHECK(bar0.writes_to(0x419bd0).empty() && bar0.writes_to(0x419be4).empty() && bar0.writes_to(0x419b00).empty());
  // ntpcv = 2 << 3 = 16, shift 3; 32 % 16 = 0.
  CHECK(value_written(bar0, 0x41bfd0) == (0x0201u | 16u << 16 | 3u << 21));
  CHECK(value_written(bar0, 0x41bf00) == nvf_gr_rop_tile_words(t).data[0] && bar0.writes_to(0x41bfe4).size() == 1);
  CHECK(value_written(bar0, 0x4060a8) == 0x1f1f0000u);   // SMs 0 and 1 in GPC 0; SMs 2 and 3 do not exist
  CHECK(bar0.writes_to(0x4060ac).empty());
  for (uint32_t i = 0; i < 8; ++i) CHECK(bar0.writes_to(0x4064d0 + i * 4).size() == 1 && value_written(bar0, 0x4064d0 + i * 4) == 0);
  bar0.clear_log();
  nvf_gr_write_zcull(chip, t, bar0);
  CHECK(value_written(bar0, 0x41bfd4) == 0x400000u && bar0.writes_to(0x419bd4).empty());
}

void idle_and_lists() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.poke(0x000200, 0xffffffffu);
  CHECK(nvf_gr_idle_now(bar0));
  CHECK(bar0.read_count(0x400700) == 1);
  bar0.poke(0x40060c, 1);
  CHECK(!nvf_gr_idle_now(bar0));
  bar0.poke(0x40060c, 0);
  bar0.poke(0x002640, (1u << 28) | (1u << 14));   // busy with a context switch pending
  CHECK(!nvf_gr_idle_now(bar0));
  bar0.poke(0x002640, (1u << 14));                // pending bit but not busy
  CHECK(nvf_gr_idle_now(bar0));
  bar0.poke(0x002640, (1u << 28) | (1u << 12));
  CHECK(!nvf_gr_idle_now(bar0));
  CHECK(nvf_gr_wait_idle(bar0, time) == NvFermiStatus::Timeout);
  CHECK(time.now_us() >= kNvfWaitUs);
  bar0.poke(0x000200, 0xffffefffu);               // PGRAPH disabled: idle whatever the rest says
  CHECK(nvf_gr_wait_idle(bar0, time) == NvFermiStatus::Ok);

  constexpr hardware::nv_fermi::tables::Row rows[] = {{0x1000, 2, 1, 5}, {0xe100, 1, 1, 5}, {0x2000, 1, 1, 7}};
  const hardware::nv_fermi::tables::List icmd{"test.icmd", rows, 4};
  RegisterModel gr("bar0", kBar0);
  gr.poke(0x000200, 0xffffffffu);
  CHECK(nvf_gr_upload_icmd(gr, time, icmd) == NvFermiStatus::Ok);
  CHECK(gr.wrote_exactly({{0x400208, 0x80000000u}, {0x400204, 5}, {0x400200, 0x1000}, {0x400200, 0x1001}, {0x400200, 0xe100},
                          {0x400204, 7}, {0x400200, 0x2000}, {0x400208, 0}}));
  CHECK(gr.read_count(0x40060c) == 1);   // the idle wait after the 0xe100 bundle only
  gr.clear_log();
  gr.poke(0x400700, 0x4);                // a bundle that never drains
  CHECK(nvf_gr_upload_icmd(gr, time, icmd) == NvFermiStatus::Timeout);
  CHECK(gr.wrote_exactly({{0x400208, 0x80000000u}, {0x400204, 5}, {0x400200, 0x1000}, {0x400208, 0}}));
  gr.poke(0x400700, 0);
  gr.clear_log();
  gr.poke(0x40060c, 1);                  // the 0xe100 idle wait fails
  CHECK(nvf_gr_upload_icmd(gr, time, icmd) == NvFermiStatus::Timeout);
  CHECK(gr.writes_to(0x400200).size() == 3 && value_written(gr, 0x400208) == 0);
  gr.poke(0x40060c, 0);

  // A real chip's icmd list drains completely.
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  gr.clear_log();
  CHECK(nvf_gr_upload_icmd(gr, time, *chip.lists->icmd) == NvFermiStatus::Ok);
  CHECK(gr.writes_to(0x400200).size() == chip.lists->icmd->writes);

  constexpr hardware::nv_fermi::tables::Row mrows[] = {{0x0100, 2, 4, 1}, {0x0200, 1, 4, 1}, {0x0300, 1, 4, 2}};
  const hardware::nv_fermi::tables::List mlist{"test.mthd", mrows, 4};
  const hardware::nv_fermi::tables::ClassList classes[] = {{0x9097, &mlist}, {0x902d, &mlist}};
  gr.clear_log();
  nvf_gr_upload_mthd(gr, classes);
  CHECK(gr.wrote_exactly({{0x40448c, 1}, {0x404488, 0x80409097u}, {0x404488, 0x80419097u}, {0x404488, 0x80809097u},
                          {0x40448c, 2}, {0x404488, 0x80c09097u},
                          {0x40448c, 1}, {0x404488, 0x8040902du}, {0x404488, 0x8041902du}, {0x404488, 0x8080902du},
                          {0x40448c, 2}, {0x404488, 0x80c0902du}}));

  // The list writer.
  gr.clear_log();
  constexpr hardware::nv_fermi::tables::Row irows[] = {{0x418000, 3, 4, 5}, {0x419000, 1, 4, 7}, {0x41a000, 2, 0x800, 9}};
  const hardware::nv_fermi::tables::List init{"test.init", irows, 6};
  nvf_gr_write_list(gr, init);
  CHECK(gr.wrote_exactly({{0x418000, 5}, {0x418004, 5}, {0x418008, 5}, {0x419000, 7}, {0x41a000, 9}, {0x41a800, 9}}));
  CHECK(gr.violations().empty());
}

void chip_extras() {
  const uint16_t chips[] = {0xc0, 0xc1, 0xd7, 0xd9};
  for (uint16_t c : chips) {
    const NvFermiChip chip = nvfermitest::chip(c);
    RegisterModel bar0("bar0", kBar0);
    nvf_gr_chip_extras(chip, bar0);
    if (c == 0xc0) {
      CHECK(bar0.writes().empty());
      continue;
    }
    CHECK(value_written(bar0, 0x418c6c) == 1 && value_written(bar0, 0x41980c) == 0x10 && value_written(bar0, 0x4064c0) == 0x80000000u);
    CHECK(value_written(bar0, 0x405800) == 0x08000000u && value_written(bar0, 0x419c00) == 8);
    if (c == 0xd7) {
      CHECK(value_written(bar0, 0x41be08) == 4 && bar0.writes_to(0x419814).empty());
    } else {
      CHECK(value_written(bar0, 0x419814) == 4 && bar0.writes_to(0x41be08).empty());
    }
  }
}

void init_sequence() {
  const NvFermiChip chip = nvfermitest::chip(0xc1);   // GF108: the 0x405a14 write
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.poke(0x000200, 0xffffffffu);
  bar0.poke(0x409604, 0x00010001);
  bar0.poke(nvf_gpc_unit(0, 0x2608), 2);
  bar0.poke(0x100c80, 0x00001001);
  bar0.poke(0x100800, 0x00000012);
  bar0.poke(0x400500, 0x00010001);
  NvFermiGrTopology t;
  CHECK(nvf_gr_read_topology(chip, bar0, &t) == NvFermiStatus::Ok);
  NvFermiZbc zbc;
  zbc.set_defaults();
  NvFermiGrInitParams params;
  params.mmu_wr = 0x12340000;
  params.mmu_rd = 0x12360000;
  bar0.clear_log();
  CHECK(nvf_gr_init_hw(chip, t, zbc, params, bar0, time) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_in_order({{0x400500, 0}, {0x418880, 1}, {0x4188a4, 0x03000000u}, {0x418888, 0}, {0x418894, 0}, {0x41888c, 0},
                             {0x418890, 0}, {0x4188b4, 0x123400u}, {0x4188b8, 0x123600u}, {0x405a14, 0x80000000u},
                             {nvf_tpc_unit(0, 0, 0x05c), 1}, {0x418980, 0x10}, {0x4188ac, 0x12}, {0x400500, 0x00010001u},
                             {0x400100, 0xffffffffu}, {0x40013c, 0xffffffffu}, {0x400124, 2}, {0x409c24, 0x000e0001u},
                             {0x404000, 0xc0000000u}, {0x404600, 0xc0000000u}, {0x408030, 0xc0000000u}, {0x40601c, 0xc0000000u},
                             {0x406018, 0xc0000000u}, {0x404490, 0xc0000000u}, {0x405840, 0xc0000000u}, {0x405844, 0x00ffffffu},
                             {0x419cc0, 8}, {nvf_tpc_unit(0, 0, 0x48c), 0xc0000000u}, {nvf_tpc_unit(0, 1, 0x48c), 0xc0000000u},
                             {0x419eb4, 0x1000}, {nvf_gpc_unit(0, 0x0420), 0xc0000000u}, {nvf_gpc_unit(0, 0x0900), 0xc0000000u},
                             {nvf_gpc_unit(0, 0x1028), 0xc0000000u}, {nvf_gpc_unit(0, 0x0824), 0xc0000000u},
                             {nvf_tpc_unit(0, 0, 0x508), 0xffffffffu}, {nvf_tpc_unit(0, 0, 0x50c), 0xffffffffu},
                             {nvf_tpc_unit(0, 0, 0x224), 0xc0000000u}, {nvf_tpc_unit(0, 0, 0x084), 0xc0000000u},
                             {nvf_tpc_unit(0, 0, 0x644), 0x001ffffeu}, {nvf_tpc_unit(0, 0, 0x64c), 0x0000000fu},
                             {nvf_gpc_unit(0, 0x2c90), 0xffffffffu}, {nvf_gpc_unit(0, 0x2c94), 0xffffffffu},
                             {nvf_rop_unit(0, 0x144), 0x40000000u}, {nvf_rop_unit(0, 0x070), 0x40000000u},
                             {nvf_rop_unit(0, 0x204), 0xffffffffu}, {nvf_rop_unit(0, 0x208), 0xffffffffu},
                             {0x400108, 0xffffffffu}, {0x400138, 0xffffffffu}, {0x400118, 0xffffffffu}, {0x400130, 0xffffffffu},
                             {0x40011c, 0xffffffffu}, {0x400134, 0xffffffffu}, {0x400054, 0x34ce3464u},
                             {0x405814, 1}, {0x405820, 1}, {0x405824, 4}}));
  CHECK(bar0.writes_to(nvf_tpc_unit(0, 2, 0x48c)).empty() && bar0.writes_to(nvf_rop_unit(1, 0x144)).empty());
  // Every init-list write of the chip happened (the lists may write a register more than once, so count them all).
  const size_t before_lists = 9;
  size_t list_writes = 0;
  for (const hardware::nv_fermi::tables::List* list : chip.lists->init) list_writes += list->writes;
  CHECK(list_writes == chip.lists->init_writes);
  CHECK(bar0.writes().size() > before_lists + list_writes);
  // The ZBC defaults: four colours and two depths.
  CHECK(bar0.writes_to(0x405824).size() == 6);
  CHECK(bar0.violations().empty());

  // NVIDIA's firmware: FECS-up without bit 0; GF100: no 0x405a14.
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  RegisterModel b2("bar0", kBar0);
  b2.poke(0x000200, 0xffffffffu);
  define_gf100_15(b2);
  CHECK(nvf_gr_read_topology(gf100, b2, &t) == NvFermiStatus::Ok);
  params.firmware = NvFermiCtxFirmware::Nvidia;
  b2.clear_log();
  CHECK(nvf_gr_init_hw(gf100, t, zbc, params, b2, time) == NvFermiStatus::Ok);
  CHECK(value_written(b2, 0x409c24) == 0x000e0000u && b2.writes_to(0x405a14).empty());
  CHECK(b2.writes_to(nvf_rop_unit(5, 0x208)).size() == 1 && b2.writes_to(nvf_tpc_unit(3, 2, 0x644)).size() == 1);
  CHECK(b2.writes_to(nvf_tpc_unit(3, 3, 0x644)).empty());

  // Failures: PGRAPH never idles after the lists (front end stays off), bad debug buffers, no lists.
  b2.poke(0x40060c, 1);
  b2.clear_log();
  CHECK(nvf_gr_init_hw(gf100, t, zbc, params, b2, time) == NvFermiStatus::Timeout);
  CHECK(b2.writes_to(0x400500).size() == 1 && b2.writes_to(0x409c24).empty());
  b2.clear_log();
  params.mmu_wr = 0x12340800;
  CHECK(nvf_gr_init_hw(gf100, t, zbc, params, b2, time) == NvFermiStatus::BadArgument);
  params.mmu_wr = uint64_t{1} << 40;
  CHECK(nvf_gr_init_hw(gf100, t, zbc, params, b2, time) == NvFermiStatus::BadArgument);
  params.mmu_wr = 0x1000;
  NvFermiChip no_lists = gf100;
  no_lists.lists = nullptr;
  CHECK(nvf_gr_init_hw(no_lists, t, zbc, params, b2, time) == NvFermiStatus::BadArgument);
  CHECK(b2.writes().empty());
}

void zbc() {
  NvFermiZbc table;
  table.set_defaults();
  CHECK(table.color(1).format == 1 && table.color(2).format == 2 && table.color(3).format == 4 && table.color(4).format == 4);
  CHECK(table.color(2).ds[3] == 0x3f800000u && table.color(2).l2[0] == 0xffffffffu && table.color(4).l2[2] == 0x3f800000u);
  CHECK(table.color(3).ds[0] == 0 && table.color(5).format == 0 && table.color(0).format == 0);
  CHECK(table.depth(1).format == 1 && table.depth(1).ds == 0 && table.depth(2).ds == 0x3f800000u && table.depth(3).format == 0);

  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x17ea44, 0xfffffff0u);
  NvFermiZbc::write_color(bar0, 2, table.color(2));
  CHECK(bar0.wrote_exactly({{0x405804, 0x3f800000u}, {0x405808, 0x3f800000u}, {0x40580c, 0x3f800000u}, {0x405810, 0x3f800000u},
                            {0x405814, 2}, {0x405820, 2}, {0x405824, 4}, {0x17ea44, 0xfffffff2u}, {0x17ea48, 0xffffffffu},
                            {0x17ea4c, 0xffffffffu}, {0x17ea50, 0xffffffffu}, {0x17ea54, 0xffffffffu}}));
  bar0.clear_log();
  NvFermiZbc::write_depth(bar0, 2, table.depth(2));
  CHECK(bar0.wrote_exactly({{0x405818, 0x3f800000u}, {0x40581c, 1}, {0x405820, 2}, {0x405824, 5}, {0x17ea44, 0xfffffff2u},
                            {0x17ea58, 0x3f800000u}}));

  // Adding: the same value comes back, a new one takes the first free slot.
  uint8_t index = 0;
  const uint32_t one[4] = {0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u};
  const uint32_t ones[4] = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};
  CHECK(table.add_color(2, one, ones, &index) == NvFermiStatus::Ok && index == 2);
  const uint32_t red[4] = {0xff0000ffu, 0, 0, 0};
  CHECK(table.add_color(0x18, red, red, &index) == NvFermiStatus::Ok && index == 5);
  CHECK(table.add_color(0x18, red, red, &index) == NvFermiStatus::Ok && index == 5);
  CHECK(table.add_color(0x18, red, one, &index) == NvFermiStatus::BadArgument);   // same clear, another L2 value
  CHECK(table.add_color(0x03, red, red, &index) == NvFermiStatus::BadArgument);   // not a ZBC format
  CHECK(table.add_color(0x41, red, red, &index) == NvFermiStatus::BadArgument);
  CHECK(table.add_color(0x00, red, red, &index) == NvFermiStatus::BadArgument);
  CHECK(nvf_zbc_color_format_valid(0x40) && nvf_zbc_color_format_valid(0x16) && !nvf_zbc_color_format_valid(0xff));
  for (uint32_t i = 6; i < 16; ++i) {
    const uint32_t v[4] = {i, 0, 0, 0};
    CHECK(table.add_color(0x28, v, v, &index) == NvFermiStatus::Ok && index == i);
  }
  const uint32_t extra[4] = {99, 0, 0, 0};
  CHECK(table.add_color(0x28, extra, extra, &index) == NvFermiStatus::NoSpace);
  CHECK(table.add_depth(1, 0x3f000000u, 0x3f000000u, &index) == NvFermiStatus::Ok && index == 3);
  CHECK(table.add_depth(1, 0x3f800000u, 0x3f800000u, &index) == NvFermiStatus::Ok && index == 2);
  CHECK(table.add_depth(1, 0x3f800000u, 0, &index) == NvFermiStatus::BadArgument);
  CHECK(table.add_depth(2, 0, 0, &index) == NvFermiStatus::BadArgument);
  for (uint32_t i = 4; i < 16; ++i) CHECK(table.add_depth(1, 0x100 + i, 0, &index) == NvFermiStatus::Ok && index == i);
  CHECK(table.add_depth(1, 0x999, 0, &index) == NvFermiStatus::NoSpace);
  // The full table is written: 15 colours and 15 depths, slot 0 never.
  bar0.clear_log();
  table.write_all(bar0);
  CHECK(bar0.writes_to(0x405824).size() == 30);
  for (uint64_t v : bar0.writes_to(0x405820)) CHECK(v >= 1 && v <= 15);
}

}  // namespace

int main() {
  topology_gf100();
  topology_failures();
  row_offsets_and_alpha();
  layout_properties();
  topology_gf117();
  idle_and_lists();
  chip_extras();
  init_sequence();
  zbc();
  return nvfermitest::report("NvFermiGrTest");
}
