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

// PGRAPH bring-up (docs/Hardware/Nvidia/NVE0Kepler.md 7.5, 7.7, 11.5, 11.8; GrContext.md, GrInit.md) against a BAR0 model: the idle
// wait in each of its outcomes, the ICMD port (data only when it changes, GO_IDLE, the busy wait, 0x400208 cleared on a timeout), the
// method injector encoding, the ZBC tables, the 23 init steps in order for each PGRAPH generation (BLCG only with clock gating, the
// FECS exception value for each firmware, the 0x419eb4 tweak), and the register part of the golden context with its failure paths.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrInit.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

void board(RegisterModel& bar0, std::vector<uint32_t> tpcs, uint32_t rops, uint32_t ppcs = 1) {
  bar0.poke(0x409604, (rops << 16) | static_cast<uint32_t>(tpcs.size()));
  for (uint32_t g = 0; g < tpcs.size(); ++g) {
    bar0.poke(0x500000 + g * 0x8000 + 0x2608, tpcs[g]);
    bar0.poke(0x500000 + g * 0x8000 + 0x0c30, ppcs == 2 ? 0x3 : (1u << tpcs[g]) - 1);
    if (ppcs == 2) bar0.poke(0x500000 + g * 0x8000 + 0x0c34, (1u << tpcs[g]) - 1 - 0x3);
  }
  bar0.poke(0x000200, 0xffffffff);   // PMC_ENABLE: PGRAPH on, so the idle wait looks at the busy bits
}

// The index of the first write of (offset, value) at or after `from`; the number of writes when there is none.
uint64_t find(const RegisterModel& m, uint64_t offset, uint64_t value, uint64_t from = 0) {
  const auto all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return all.size();
}
// The values written to `offset` at or after write index `from`.
std::vector<uint64_t> writes_from(const RegisterModel& m, uint64_t offset, uint64_t from) {
  std::vector<uint64_t> out;
  const auto all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset) out.push_back(all[i].value);
  return out;
}
// The number of register writes a list of packs makes.
uint64_t pack_writes(ArrayView<const NvKeplerMmioPack> packs) {
  uint64_t n = 0;
  for (const NvKeplerMmioPack& pack : packs)
    for (const NvKeplerMmioRow& row : pack.rows) n += row.count;
  return n;
}

NvKeplerGrTopology topology(RegisterModel& bar0, const NvKeplerChip& chip) {
  NvKeplerGrTopology t;
  CHECK(nvk_gr_topology(bar0, chip, &t) == NvKeplerStatus::Ok);
  return t;
}

void wait_idle() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x000200, 0x1000);
    CHECK(nvk_gr_wait_idle(bar0, time) == NvKeplerStatus::Ok && time.total_delay_us() == 0);
    CHECK(bar0.read_count(0x400700) == 1 && bar0.read_count(0x40060c) == 1 && bar0.read_count(0x002640) == 1);
  }
  {
    // PGRAPH off: done whatever the busy bits say.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x40060c, 1);
    CHECK(nvk_gr_wait_idle(bar0, time) == NvKeplerStatus::Ok && bar0.read_count(0x40060c) == 0);
  }
  {
    // Busy for 500 us.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x000200, 0x1000);
    bar0.poke(0x40060c, 1);
    time.at(500, [&] { bar0.poke(0x40060c, 0); });
    CHECK(nvk_gr_wait_idle(bar0, time) == NvKeplerStatus::Ok && time.total_delay_us() >= 500 && time.total_delay_us() < 600);
  }
  {
    // A context switch that never ends, on the engine index given.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x000200, 0x1000);
    bar0.poke(0x002650, 0x8000);
    CHECK(nvk_gr_wait_idle(bar0, time, 2) == NvKeplerStatus::Timeout && time.total_delay_us() >= 2'000'000);
    CHECK(nvk_gr_wait_idle(bar0, time, 0) == NvKeplerStatus::Ok);
    bar0.set_dead(true);
    CHECK(nvk_gr_wait_idle(bar0, time) == NvKeplerStatus::DeviceLost);
  }
}

constexpr NvKeplerMmioRow kIcmdRows[] = {{0x1000, 2, 1, 0xa}, {0x2000, 1, 1, 0xa}, {0x1e100, 1, 1, 0xb}};
constexpr NvKeplerMmioPack kIcmd[] = {{"test/icmd", kIcmdRows}};

void icmd() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x000200, 0x1000);
    CHECK(nvk_gr_icmd_load(bar0, time, kIcmd) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x400208, 0x80000000}, {0x400204, 0xa}, {0x400200, 0x1000}, {0x400200, 0x1001}, {0x400200, 0x2000},
                              {0x400204, 0xb}, {0x400200, 0x1e100}, {0x400208, 0}}));
    CHECK(bar0.read_count(0x40060c) == 1);   // the idle wait ran for the GO_IDLE bundle only
    CHECK(bar0.read_count(0x400700) == 5);   // four busy waits plus the idle wait's status read
  }
  {
    // ICMD never goes idle: a timeout, and the port is closed again.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x400700, 0x4);
    CHECK(nvk_gr_icmd_load(bar0, time, kIcmd) == NvKeplerStatus::Timeout);
    CHECK(bar0.writes_to(0x400200).size() == 1 && bar0.writes_to(0x400208).back() == 0);
    CHECK(time.total_delay_us() >= 2'000'000);
  }
  {
    // GO_IDLE that never idles.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x000200, 0x1000);
    bar0.poke(0x40060c, 1);
    CHECK(nvk_gr_icmd_load(bar0, time, kIcmd) == NvKeplerStatus::Timeout);
    CHECK(bar0.writes_to(0x400200).size() == 4 && bar0.writes_to(0x400208).back() == 0);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.set_dead(true);
    CHECK(nvk_gr_icmd_load(bar0, time, kIcmd) == NvKeplerStatus::DeviceLost);
  }
}

constexpr NvKeplerMmioRow kMthdRows[] = {{0x0400, 2, 4, 0x5}, {0x0800, 1, 4, 0x5}, {0x0c00, 1, 4, 0x6}};
constexpr NvKeplerMmioRow kMthdRows2[] = {{0x0200, 1, 4, 0x6}};
constexpr NvKeplerMethodPack kMthd[] = {{"test/a097", 0xa097, kMthdRows}, {"test/902d", 0x902d, kMthdRows2}};

void mthd() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  nvk_gr_mthd_load(bar0, kMthd);
  CHECK(bar0.wrote_exactly({{0x40448c, 5}, {0x404488, 0x8100a097}, {0x404488, 0x8101a097}, {0x404488, 0x8200a097}, {0x40448c, 6},
                            {0x404488, 0x8300a097}, {0x404488, 0x8080902d}}));
}

void zbc() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    CHECK(nvk_gr_zbc_init(bar0) == NvKeplerStatus::Ok);
    // Colour 1: format 1, no DS words written? It is non-zero, so the four zero words are written.
    CHECK(bar0.wrote_in_order({{0x405804, 0}, {0x405810, 0}, {0x405814, 1}, {0x405820, 1}, {0x405824, 4}, {0x17ea44, 1}, {0x17ea54, 0}}));
    // Colour 2: unorm one, the DS and L2 words differ.
    CHECK(bar0.wrote_in_order({{0x405804, 0x3f800000}, {0x405810, 0x3f800000}, {0x405814, 2}, {0x405820, 2}, {0x405824, 4},
                               {0x17ea44, 2}, {0x17ea48, 0xffffffff}, {0x17ea54, 0xffffffff}}));
    CHECK(bar0.wrote_in_order({{0x405814, 4}, {0x405820, 3}, {0x405804, 0x3f800000}, {0x405814, 4}, {0x405820, 4}, {0x17ea48, 0x3f800000}}));
    // Depth 2 = 1.0, format 1; depth 3 format 0.
    CHECK(bar0.wrote_in_order({{0x405818, 0x3f800000}, {0x40581c, 1}, {0x405820, 2}, {0x405824, 5}, {0x17ea44, 2}, {0x17ea58, 0x3f800000},
                               {0x405818, 0}, {0x40581c, 0}, {0x405820, 3}, {0x405824, 5}}));
    // Fifteen of each; entries 5..15 have format 0 and no DS words: 4 entries x 4 words only.
    uint32_t colour = 0, depth = 0;
    for (const uint64_t v : bar0.writes_to(0x405824)) colour += v == 4, depth += v == 5;
    CHECK(colour == 15 && depth == 15);
    CHECK(bar0.writes_to(0x405804).size() == 4);
    CHECK(bar0.writes_to(0x405814).back() == 0 && bar0.writes_to(0x405820).back() == 15);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    const uint32_t four[4] = {1, 2, 3, 4};
    CHECK(nvk_gr_zbc_color(bar0, 0, 1, four, four) == NvKeplerStatus::BadArgument);
    CHECK(nvk_gr_zbc_color(bar0, 16, 1, four, four) == NvKeplerStatus::BadArgument);
    CHECK(nvk_gr_zbc_color(bar0, 1, 1, ArrayView<const uint32_t>(four, 3), four) == NvKeplerStatus::BadArgument);
    CHECK(nvk_gr_zbc_depth(bar0, 0, 1, 0) == NvKeplerStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
}

NvKeplerGrInitConfig config() {
  NvKeplerGrInitConfig c;
  c.mmu_write_scratch = 0x12345600;
  c.mmu_read_scratch = 0x12345700;
  return c;
}

void init_gk104() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  board(bar0, {2, 2, 2, 2}, 4);
  const NvKeplerChip chip = nvktest::chip(0x0e4);
  const NvKeplerGrTopology t = topology(bar0, chip);
  bar0.poke(0x400500, 0xffffffff);
  bar0.poke(0x100c80, 0x00001001);
  bar0.poke(0x100800, 0x0000000e);
  bar0.poke(0x120074, 0x00000004);
  bar0.poke(0x408850, 0xfffffff0);
  bar0.poke(0x408958, 0x00000003);
  const uint64_t from = bar0.writes().size();
  CHECK(nvk_gr_init(bar0, time, chip, t, config()) == NvKeplerStatus::Ok);
  // Steps 1 and 2.
  CHECK(bar0.wrote_in_order({{0x400500, 0xfffefffe}, {0x418880, 1}, {0x4188a4, 0x03000000}, {0x418888, 0}, {0x41888c, 0}, {0x418890, 0},
                             {0x418894, 0}, {0x4188b4, 0x123456}, {0x4188b8, 0x123457}}));
  // Step 3: the first and last rows of the GK104 list, after step 2; no BLCG without clock gating.
  CHECK(bar0.wrote_in_order({{0x4188b8, 0x123457}, {0x400080, 0x003083c2}}));
  CHECK(bar0.writes_to(0x4041f0).empty());
  // Steps 6 to 10.
  // (The mmio list writes 0x408850 and 0x408958 itself; step 9 changes only bits 3:0 of what it left.)
  const uint64_t step3 = from + 9, step6 = step3 + pack_writes(chip.packs.init);
  CHECK(bar0.writes()[step6].offset == 0x503018 && bar0.writes()[step6].value == 1);
  CHECK((bar0.peek(0x408850) & 0xf) == 4 && (bar0.peek(0x408958) & 0xf) == 4);
  CHECK(bar0.wrote_in_order({{0x503018, 1}, {0x41bfd4, 0x100000}, {0x4188ac, 0xe}, {0x408850, bar0.peek(0x408850)},
                             {0x408958, bar0.peek(0x408958)}, {0x400500, 0x00010001}, {0x400100, 0xffffffff}, {0x40013c, 0xffffffff},
                             {0x400124, 2}}));
  // Step 11 (GK104, NVIDIA firmware), 12 to 15.
  CHECK(bar0.wrote_in_order({{0x409ffc, 0}, {0x409c14, 0x3e3e}, {0x409c24, 0x000f0001}, {0x404000, 0xc0000000}, {0x404600, 0xc0000000},
                             {0x408030, 0xc0000000}, {0x406018, 0xc0000000}, {0x404490, 0xc0000000}, {0x407020, 0x40000000},
                             {0x405840, 0xc0000000}, {0x405844, 0x00ffffff}, {0x419cc0, 0x8}, {0x50448c, 0xc0000000},
                             {0x504c8c, 0xc0000000}, {0x51cc8c, 0xc0000000}}));
  // Step 16: GK104 sets bit 12.
  const uint64_t step15 = find(bar0, 0x419cc0, bar0.peek(0x419cc0), step6);
  CHECK((bar0.peek(0x419cc0) & 0x8) != 0 && writes_from(bar0, 0x419cc0, step6).size() == 1);
  CHECK(writes_from(bar0, 0x419eb4, step15).size() == 1 && (bar0.peek(0x419eb4) & 0x1000) != 0);
  // Steps 17 to 22.
  CHECK(bar0.wrote_in_order({{0x419eb4, bar0.peek(0x419eb4)}, {0x503038, 0xc0000000}, {0x51b038, 0xc0000000}, {0x500420, 0xc0000000},
                             {0x500900, 0xc0000000}, {0x501028, 0xc0000000}, {0x500824, 0xc0000000}, {0x504508, 0xffffffff},
                             {0x50450c, 0xffffffff}, {0x504224, 0xc0000000}, {0x504084, 0xc0000000}, {0x504644, 0x001ffffe},
                             {0x50464c, 0x0000000f}, {0x504d08, 0xffffffff}, {0x502c90, 0xffffffff}, {0x502c94, 0xffffffff},
                             {0x410144, 0x40000000}, {0x410070, 0x40000000}, {0x410204, 0xffffffff}, {0x410208, 0xffffffff},
                             {0x410e08, 0xffffffff}, {0x400108, 0xffffffff}, {0x400138, 0xffffffff}, {0x400118, 0xffffffff},
                             {0x400130, 0xffffffff}, {0x40011c, 0xffffffff}, {0x400134, 0xffffffff}, {0x400054, 0x34ce3464},
                             {0x405814, 1}, {0x405824, 5}}));
  // Step 23 is last: the final write is the depth trigger of entry 15's L2 side.
  CHECK(bar0.writes().back().offset == 0x17ea58);
  CHECK(bar0.violations().empty());
}

void init_variants() {
  {
    // Clock gating: the BLCG list right after the idle wait, before the VSC write.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2, 2, 2, 2}, 4);
    const NvKeplerChip chip = nvktest::chip(0x0e4);
    NvKeplerGrInitConfig c = config();
    c.clock_gating = true;
    c.nvidia_firmware = false;
    CHECK(nvk_gr_init(bar0, time, chip, topology(bar0, chip), c) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_in_order({{0x4041f0, 0x00004046}, {0x503018, 1}}));
    CHECK(bar0.peek(0x409c24) == 0x000f0001);   // GK104: the same with nouveau's firmware
  }
  {
    // GK110: two PPCs, the bit 12-15 pulse, 0x409c24 by firmware, no 0x409ffc.
    for (const bool nvidia : {true, false}) {
      RegisterModel bar0("bar0", nvktest::kBar0Bytes);
      FakeDriverTime time;
      board(bar0, {3, 3, 3, 3, 3}, 6, 2);
      const NvKeplerChip chip = nvktest::chip(0x0f0);
      NvKeplerGrInitConfig c = config();
      c.nvidia_firmware = nvidia;
      c.clock_gating = true;
      CHECK(nvk_gr_init(bar0, time, chip, topology(bar0, chip), c) == NvKeplerStatus::Ok);
      // The list leaves 0x419eb4 with some value b; the pulse sets bits 12, 13, 14, 15 in turn, then clears them in the same order.
      const uint64_t step15 = find(bar0, 0x419cc0, bar0.peek(0x419cc0));
      const std::vector<uint64_t> eb4 = writes_from(bar0, 0x419eb4, step15);
      const uint64_t b = eb4.empty() ? 0 : eb4.back();
      CHECK((b & 0xf000) == 0);
      CHECK(eb4 == (std::vector<uint64_t>{b | 0x1000, b | 0x3000, b | 0x7000, b | 0xf000, b | 0xe000, b | 0xc000, b | 0x8000, b}));
      CHECK(bar0.peek(0x409c24) == (nvidia ? 0x000e0000u : 0x000e0001u));
      CHECK(bar0.writes_to(0x409ffc).empty() && bar0.writes_to(0x409c14).empty());
      CHECK(bar0.writes_to(0x503238).size() == 1 && bar0.writes_to(0x523238).size() == 1);   // PPC 1 of GPCs 0 and 4
      CHECK(!bar0.writes_to(0x4041f0).empty());
    }
  }
  {
    // GK208: 0x419eb4 left alone; no PGRAPH BLCG list even with clock gating.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2}, 1);
    const NvKeplerChip chip = nvktest::chip(0x108);
    NvKeplerGrInitConfig c = config();
    c.clock_gating = true;
    CHECK(nvk_gr_init(bar0, time, chip, topology(bar0, chip), c) == NvKeplerStatus::Ok);
    CHECK(writes_from(bar0, 0x419eb4, find(bar0, 0x419cc0, bar0.peek(0x419cc0))).empty() && bar0.writes_to(0x4041f0).empty());
  }
}

void init_failures() {
  const NvKeplerChip chip = nvktest::chip(0x0e4);
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2, 2, 2, 2}, 4);
    const NvKeplerGrTopology t = topology(bar0, chip);
    NvKeplerGrInitConfig c = config();
    c.mmu_read_scratch += 0x10;
    CHECK(nvk_gr_init(bar0, time, chip, t, c) == NvKeplerStatus::BadArgument);
    c = config();
    c.mmu_write_scratch = uint64_t{1} << 40;
    CHECK(nvk_gr_init(bar0, time, chip, t, c) == NvKeplerStatus::BadArgument);
    CHECK(nvk_gr_init(bar0, time, chip, NvKeplerGrTopology{}, config()) == NvKeplerStatus::BadArgument);
    CHECK(bar0.writes().empty());
  }
  {
    // PGRAPH never idles after the mmio list: Timeout, FIFO access stays off, nothing after step 4 written.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2, 2, 2, 2}, 4);
    bar0.poke(0x400500, 0x00010001);
    bar0.poke(0x40060c, 1);
    CHECK(nvk_gr_init(bar0, time, chip, topology(bar0, chip), config()) == NvKeplerStatus::Timeout);
    CHECK(bar0.peek(0x400500) == 0 && bar0.writes_to(0x503018).empty() && bar0.writes_to(0x4188ac).empty());
  }
}

void golden_prepare() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x409614, 0x3);
    bar0.define(0x404170).on_write([&](uint64_t v) { bar0.poke(0x404170, v & ~0x10ull); });   // the power switch completes at once
    CHECK(nvk_gr_golden_prepare(bar0, time) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x404170, 0x12}, {0x409614, 0x70}, {0x409614, 0x770}, {0x404170, 0x10}, {0x40802c, 1}}));
    CHECK(time.total_delay_us() == 20);   // the two 10 us waits of the reset
    CHECK(bar0.read_count(0x409614) == 2); // the read-modify-write and the read back
  }
  {
    // Bit 4 never clears after the power-on request.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.define(0x404170).read_only(0x10).reset_value(0x10);
    CHECK(nvk_gr_golden_prepare(bar0, time) == NvKeplerStatus::Timeout);
    CHECK(bar0.writes_to(0x409614).empty() && bar0.writes_to(0x40802c).empty());
    bar0.set_dead(true);
    CHECK(nvk_gr_golden_prepare(bar0, time) == NvKeplerStatus::DeviceLost);
  }
  {
    // ... or after the switch back to automatic.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.define(0x404170).on_write([&](uint64_t v) {
      if (v == 0x12) bar0.poke(0x404170, 0x02);   // the forced power-on completes; the switch to automatic never does
    });
    CHECK(nvk_gr_golden_prepare(bar0, time) == NvKeplerStatus::Timeout);
    CHECK(bar0.writes_to(0x409614).size() == 2 && bar0.writes_to(0x40802c).empty());
  }
}

NvKeplerGrBuffers golden_buffers() {
  NvKeplerGrBuffers b;
  b.pagepool_va = 0x100000;
  b.bundle_va = 0x200000;
  b.attrib_va = 0x300000;
  return b;
}

void golden_state() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {3, 3, 3, 3, 3}, 6, 2);
    const NvKeplerChip chip = nvktest::chip(0x0f0);
    const NvKeplerGrTopology t = topology(bar0, chip);
    const uint64_t from = bar0.writes().size();
    // What the lists leave in 0x404154 is what is saved and restored.
    bar0.define(0x404154).on_write([](uint64_t) {});
    CHECK(nvk_gr_golden_state(bar0, time, chip, t, golden_buffers()) == NvKeplerStatus::Ok);
    const auto all = bar0.writes();
    CHECK(all[from].offset == 0x000260 && all[from].value == 0);
    const NvKeplerGrPacks& p = chip.packs;
    const uint64_t lists = pack_writes(p.hub) + pack_writes(p.gpc_0) + pack_writes(p.zcull) + pack_writes(p.gpc_1) +
                           pack_writes(p.tpc) + pack_writes(p.ppc);
    const uint64_t saved = from + 1 + lists;
    const std::vector<uint64_t> by_lists = writes_from(bar0, 0x404154, from);
    const uint64_t kept = by_lists.size() > 2 ? by_lists[by_lists.size() - 3] : 0;   // the lists' last value
    CHECK(all[saved].offset == 0x404154 && all[saved].value == 0);
    CHECK(all[saved + 1].offset == 0x40800c && all[saved + 1].value == 0x1000);
    CHECK(writes_from(bar0, 0x404154, saved) == (std::vector<uint64_t>{0, kept}));
    // The extra bits, each set on what was there.
    CHECK((bar0.peek(0x418c6c) & 1) && (bar0.peek(0x41980c) & 0x10) && (bar0.peek(0x41be08) & 0x4) && (bar0.peek(0x4064c0) & 0x80000000u) &&
          (bar0.peek(0x405800) & 0x08000000u) && (bar0.peek(0x419c00) & 0x8));
    // Floorsweeping, ICMD (port opened and closed), restore, the methods, MC_UNK260, 0x419eb0.
    const uint64_t fs = find(bar0, 0x405b00, 0xf05, saved);
    const uint64_t icmd_open = find(bar0, 0x400208, 0x80000000, fs);
    const uint64_t icmd_close = find(bar0, 0x400208, 0, icmd_open);
    const uint64_t restore = find(bar0, 0x404154, kept, icmd_close);
    const uint64_t mc = find(bar0, 0x000260, 1, restore);
    CHECK(fs < icmd_open && icmd_open < icmd_close && icmd_close < restore && restore < mc && mc < all.size());
    const std::vector<uint64_t> methods = writes_from(bar0, 0x404488, restore);
    CHECK(!methods.empty() && (methods.front() & 0x8000ffff) == 0x8000a197 && (methods.back() & 0xffff) == 0x902d);
    CHECK(writes_from(bar0, 0x404488, from).size() == methods.size());
    CHECK(writes_from(bar0, 0x419eb0, mc).size() == 1 && (bar0.peek(0x419eb0) & 0x1000));
    CHECK(bar0.violations().empty());
  }
  {
    // GK208: no MC_UNK260 and no 0x419eb0 tweak.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2}, 1);
    const NvKeplerChip chip = nvktest::chip(0x108);
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_gr_golden_state(bar0, time, chip, topology(bar0, chip), golden_buffers()) == NvKeplerStatus::Ok);
    CHECK(bar0.writes_to(0x000260).empty());
    CHECK(writes_from(bar0, 0x419eb0, find(bar0, 0x400208, 0, find(bar0, 0x400208, 0x80000000, from))).empty());
  }
  {
    // Not idle after the lists: nothing saved, MC_UNK260 back to 1.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2, 2, 2, 2}, 4);
    const NvKeplerChip chip = nvktest::chip(0x0e4);
    const NvKeplerGrTopology t = topology(bar0, chip);
    bar0.poke(0x40060c, 1);
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_gr_golden_state(bar0, time, chip, t, golden_buffers()) == NvKeplerStatus::Timeout);
    const auto all = bar0.writes();
    CHECK(all.back().offset == 0x000260 && all.back().value == 1 && bar0.writes_to(0x000260).size() == 2);
    const NvKeplerGrPacks& p = chip.packs;
    const uint64_t lists = pack_writes(p.hub) + pack_writes(p.gpc_0) + pack_writes(p.zcull) + pack_writes(p.gpc_1) +
                           pack_writes(p.tpc) + pack_writes(p.ppc);
    CHECK(all.size() == from + 1 + lists + 1);   // MC_UNK260 = 0, the lists, MC_UNK260 = 1: nothing else
  }
  {
    // Bad buffer address: 0x404154 restored, MC_UNK260 back to 1, no floorsweeping, no ICMD, no methods.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2, 2, 2, 2}, 4);
    const NvKeplerChip chip = nvktest::chip(0x0e4);
    bar0.define(0x404154).on_write([](uint64_t) {});
    NvKeplerGrBuffers b = golden_buffers();
    b.attrib_va = 0x300100;
    const uint64_t from = bar0.writes().size();
    CHECK(nvk_gr_golden_state(bar0, time, chip, topology(bar0, chip), b) == NvKeplerStatus::BadArgument);
    const auto all = bar0.writes();
    CHECK(all.back().offset == 0x000260 && all.back().value == 1);
    CHECK(all[all.size() - 2].offset == 0x404154 && all[all.size() - 3].offset == 0x404154 && all[all.size() - 3].value == 0);
    const NvKeplerGrPacks& p = chip.packs;
    const uint64_t saved = from + 1 + pack_writes(p.hub) + pack_writes(p.gpc_0) + pack_writes(p.zcull) + pack_writes(p.gpc_1) +
                           pack_writes(p.tpc) + pack_writes(p.ppc);
    CHECK(all[saved].offset == 0x404154 && all[saved].value == 0);
    CHECK(writes_from(bar0, 0x405b00, saved).empty() && writes_from(bar0, 0x400208, saved).empty() && bar0.writes_to(0x404488).empty());
  }
  {
    // ICMD stuck: the port closed, 0x404154 restored, no methods, MC_UNK260 back to 1.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    board(bar0, {2, 2, 2, 2}, 4);
    const NvKeplerChip chip = nvktest::chip(0x0e4);
    bar0.define(0x400200).on_write([&](uint64_t) { bar0.poke(0x400700, 0x4); });
    CHECK(nvk_gr_golden_state(bar0, time, chip, topology(bar0, chip), golden_buffers()) == NvKeplerStatus::Timeout);
    const auto all = bar0.writes();
    CHECK(all.back().offset == 0x000260 && all.back().value == 1);
    CHECK(all[all.size() - 2].offset == 0x404154 && all[all.size() - 3].offset == 0x400208 && all[all.size() - 3].value == 0);
    CHECK(bar0.writes_to(0x400200).size() == 1 && bar0.writes_to(0x404488).empty());
  }
}

}  // namespace

int main() {
  wait_idle();
  icmd();
  mthd();
  zbc();
  init_gk104();
  init_variants();
  init_failures();
  golden_prepare();
  golden_state();
  return nvktest::report("NvKeplerGrInitTest");
}
