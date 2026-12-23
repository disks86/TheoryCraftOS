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

// PFIFO bring-up of the Maxwell/Pascal unit against sections 5.3, 5.8, 7.7 and 14.3 of docs/Hardware/Nvidia/MaxwellPascal.md: the channel
// count, the exact write order of 7.7 steps 1-6 (GM200+ PBDMA count, GM107's 0x000204 probe with the restore), the PTOP engine list of
// Maxwell and Pascal with the gp100-msi-intr.txt check, and the failures (no GR, no SEC2 on GP102+, collisions with fixed units, a
// truncated PTOP, a dead GPU and PRI errors, a misplaced USERD array), each leaving the PFIFO interrupt enable at 0.
#include <vector>
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"

using namespace hardware::nv_maxwell;
using nvmaxtest::chip;

namespace {

constexpr uint32_t kMore = 0x80000000u;
constexpr uint32_t data(uint32_t base, int fault = -1, uint32_t instance = 0) {
  return 1 | (instance << 26) | (base & 0x00fff000u) | (fault >= 0 ? (1u << 2) | (uint32_t(fault) << 3) : 0u);
}
constexpr uint32_t enumw(uint32_t id, uint32_t runlist, int intr, int reset) {
  return 2 | (1u << 5) | (id << 26) | (1u << 4) | (runlist << 21) | (intr >= 0 ? (1u << 3) | (uint32_t(intr) << 15) : 0u) |
         (reset >= 0 ? (1u << 2) | (uint32_t(reset) << 9) : 0u);
}
constexpr uint32_t typew(uint32_t type) { return 3 | (type << 2); }

void load_ptop(nvmaxtest::Bar0& bar0, const std::vector<uint32_t>& words) {
  for (uint32_t i = 0; i < 64; ++i) bar0.poke(0x022700 + 4 * i, i < words.size() ? words[i] : 0);
}

// A GM204-like PTOP: GR (runlist 0, intr 12, reset 12, fault 0), CE0, CE1, CE2 (Maxwell types 1-3), an MSPDEC record that is ignored.
std::vector<uint32_t> maxwell_ptop() {
  return {data(0, 0) | kMore,       enumw(0, 0, 12, 12) | kMore, typew(0x00),
          data(0, 0x15) | kMore,    enumw(1, 1, 5, 6) | kMore,   typew(0x01),
          data(0, 0x1b) | kMore,    enumw(2, 2, 6, 7) | kMore,   typew(0x02),
          data(0, 0x1c) | kMore,    enumw(3, 2, 7, 21 - 10) | kMore, typew(0x03),
          enumw(4, 3, -1, -1) | kMore, typew(0x08)};
}

// A GP104-like PTOP with the gp100-msi-intr.txt bits: GR 12, CE0 5, CE2 7 (type 0x13 with instances), SEC2 15 at 0x087000, NVDEC 17 at
// 0x084000, NVENC0 16, NVENC1 1.
std::vector<uint32_t> pascal_ptop(uint32_t ce0_intr = 5) {
  return {data(0, 0) | kMore,                   enumw(0, 0, 12, 12) | kMore, typew(0x00),
          data(0, 0x15, 0) | kMore,             enumw(1, 1, int(ce0_intr), 6) | kMore, typew(0x13),
          data(0, 0x1b, 2) | kMore,             enumw(2, 2, 7, 7) | kMore, typew(0x13),
          data(0x087000, 0x24) | kMore,         enumw(3, 3, 15, 22) | kMore, typew(0x0d),
          data(0x084000, 0x25, 0) | kMore,      enumw(4, 4, 17, 15) | kMore, typew(0x10),
          data(0x1c2000, 0x26, 0) | kMore,      enumw(5, 5, 16, 18) | kMore, typew(0x0e),
          data(0x1c3000, 0x27) | kMore,         enumw(6, 6, 1, 19) | kMore, typew(0x0f)};
}

NvMaxwellFifoSetup setup(uint64_t userd = 0x100000, uint64_t bar1 = 256u << 20) {
  NvMaxwellFifoSetup s;
  s.userd_bar1 = userd;
  s.bar1_bytes = bar1;
  s.ce_fused = 0x7;
  return s;
}

void test_channels() {
  nvmaxtest::Bar0 bar0;
  uint32_t n = 0;
  CHECK(nvmaxwell_fifo_channels(chip(0x117), bar0, &n) == NvMaxwellStatus::Ok);
  CHECK_EQ(n, 2048u);
  CHECK_EQ(bar0.read_count(0x002008), 0u);
  bar0.poke(0x002008, 4096);
  CHECK(nvmaxwell_fifo_channels(chip(0x124), bar0, &n) == NvMaxwellStatus::Ok);
  CHECK_EQ(n, 4096u);
  bar0.poke(0x002008, 4097);
  CHECK(nvmaxwell_fifo_channels(chip(0x124), bar0, &n) == NvMaxwellStatus::BadTopology);
  bar0.poke(0x002008, 0);
  CHECK(nvmaxwell_fifo_channels(chip(0x134), bar0, &n) == NvMaxwellStatus::BadTopology);
  bar0.poke(0x002008, 0xbadf1100);
  CHECK(nvmaxwell_fifo_channels(chip(0x134), bar0, &n) == NvMaxwellStatus::PrivError);
  bar0.set_dead(true);
  CHECK(nvmaxwell_fifo_channels(chip(0x134), bar0, &n) == NvMaxwellStatus::DeviceLost);
}

void test_init_gm204() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(0x002004, 0xffffff03);   // bits 7:0 = 3 PBDMAs
  bar0.poke(0x002008, 2048);
  for (uint32_t p = 0; p < 3; ++p) bar0.poke(0x002390 + 4 * p, 1u << p);
  load_ptop(bar0, maxwell_ptop());
  NvMaxwellFifoInfo fifo;
  CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), &fifo) == NvMaxwellStatus::Ok);
  std::vector<drivertest::RegisterModel::Write> expected = {{0x000204, 0x7}, {0x002a04, 0xbfffffff}};
  for (uint32_t p = 0; p < 3; ++p) {
    const uint32_t b = 0x040000 + 0x2000 * p;
    for (auto w : std::vector<drivertest::RegisterModel::Write>{{b + 0x13c, 0}, {b + 0x108, 0xffffffff}, {b + 0x10c, 0xfffffeff},
                                                                {b + 0x148, 0xffffffff}, {b + 0x14c, 0xffffffff}, {b + 0x12c, 0x000f4240}})
      expected.push_back(w);
  }
  expected.push_back({0x002254, 0x10000000u | (0x100000 >> 12)});
  expected.push_back({0x002100, 0xffffffff});
  expected.push_back({0x002140, 0x7fffffff});
  CHECK(bar0.wrote_exactly(expected));
  CHECK_EQ(fifo.pbdma_count, 3u);
  CHECK_EQ(fifo.pbdma_mask, 0x7u);
  CHECK_EQ(fifo.pbdma_runlists[2], 0x4u);
  CHECK_EQ(fifo.channels, 2048u);
  CHECK_EQ(fifo.engine_count, 4u);
  CHECK_EQ(fifo.ignored_records, 1u);
  const NvMaxwellEngine* gr = fifo.find(NvMaxwellEngineKind::Gr, 0);
  CHECK(gr && gr->runlist == 0 && gr->interrupt == 12 && gr->reset_mask() == 0x1000 && gr->has_fault_id && gr->fault_id == 0);
  const NvMaxwellEngine* ce2 = fifo.find(NvMaxwellEngineKind::Ce, 2);
  CHECK(ce2 && ce2->engine_id == 3 && ce2->runlist == 2 && ce2->interrupt == 7 && ce2->fault_id == 0x1c);
  CHECK_EQ(fifo.unexpected_interrupts, 0u);   // no expectation before Pascal
  CHECK_EQ(fifo.unfused_ce, 0u);
  CHECK_EQ(fifo.interrupt_bits().size(), 4u);
  CHECK_EQ(fifo.interrupt_bits()[1], 5u);
  // The fuses say CE2 is absent but PTOP lists it: kept, and reported.
  bar0.clear_log();
  NvMaxwellFifoSetup s = setup();
  s.ce_fused = 0x3;
  CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, s, &fifo) == NvMaxwellStatus::Ok);
  CHECK_EQ(fifo.unfused_ce, 0x4u);
}

void test_init_gm107_probe() {
  nvmaxtest::Bar0 bar0;
  // 0x000204 keeps only the bits of the PBDMAs that exist (two here).
  bar0.define(0x000204).on_write([&](uint64_t v) { bar0.poke(0x000204, v & 0x3); });
  load_ptop(bar0, maxwell_ptop());
  NvMaxwellFifoInfo fifo;
  CHECK(nvmaxwell_fifo_init(chip(0x117), bar0, setup(), &fifo) == NvMaxwellStatus::Ok);
  // Probe: all-ones, read back, restore the old value (0), then the mask.
  CHECK(bar0.wrote_in_order({{0x000204, 0xffffffff}, {0x000204, 0}, {0x000204, 0x3}, {0x002a04, 0xbfffffff}}));
  CHECK_EQ(fifo.pbdma_count, 2u);
  CHECK_EQ(fifo.channels, 2048u);
  CHECK_EQ(bar0.read_count(0x002004), 0u);
  CHECK_EQ(bar0.read_count(0x002008), 0u);
  CHECK_EQ(bar0.writes_to(0x040000 + 0x2000 * 2 + 0x108).size(), 0u);   // no third PBDMA
}

void test_init_pascal() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(0x002004, 4);
  bar0.poke(0x002008, 4096);
  load_ptop(bar0, pascal_ptop());
  NvMaxwellFifoInfo fifo;
  CHECK(nvmaxwell_fifo_init(chip(0x134), bar0, setup(0x200000), &fifo) == NvMaxwellStatus::Ok);
  CHECK_EQ(fifo.engine_count, 7u);
  CHECK_EQ(fifo.unexpected_interrupts, 0u);
  const NvMaxwellEngine* sec2 = fifo.find(NvMaxwellEngineKind::Sec2, 0);
  CHECK(sec2 && sec2->falcon_base == 0x087000 && sec2->interrupt == 15);
  const NvMaxwellEngine* ce2 = fifo.find(NvMaxwellEngineKind::Ce, 2);
  CHECK(ce2 && ce2->interrupt == 7);
  CHECK(fifo.find(NvMaxwellEngineKind::Ce, 1) == nullptr);
  const NvMaxwellEngine* nvenc1 = fifo.find(NvMaxwellEngineKind::Nvenc, 1);
  CHECK(nvenc1 && nvenc1->interrupt == 1 && nvenc1->falcon_base == 0x1c3000);
  CHECK(fifo.find(NvMaxwellEngineKind::Nvdec, 0)->falcon_base == 0x084000);
  CHECK_EQ(bar0.writes_to(0x002254).back(), 0x10000000u | (0x200000 >> 12));
  // CE0 at bit 6 instead of gp100-msi-intr.txt's 5: kept with PTOP's bit, reported.
  load_ptop(bar0, pascal_ptop(3));
  CHECK(nvmaxwell_fifo_init(chip(0x134), bar0, setup(), &fifo) == NvMaxwellStatus::Ok);
  CHECK_EQ(fifo.unexpected_interrupts, 0x2u);
  CHECK_EQ(fifo.find(NvMaxwellEngineKind::Ce, 0)->interrupt, 3u);
}

void expect_failure(uint16_t chipset, const std::vector<uint32_t>& ptop, NvMaxwellStatus want, int line) {
  nvmaxtest::Bar0 bar0;
  bar0.poke(0x002004, 2);
  bar0.poke(0x002008, 512);
  load_ptop(bar0, ptop);
  NvMaxwellFifoInfo fifo;
  const NvMaxwellStatus got = nvmaxwell_fifo_init(chip(chipset), bar0, setup(), &fifo);
  if (got != want) printf("  (case at line %d: %s)\n", line, nvmaxwell_status_name(got));
  CHECK(got == want);
  CHECK(!bar0.writes_to(0x002140).empty() && bar0.writes_to(0x002140).back() == 0);
  CHECK_EQ(fifo.engine_count, 0u);
}

void test_topology_failures() {
  const std::vector<uint32_t> m = maxwell_ptop();
  // No GR.
  expect_failure(0x124, {m.begin() + 3, m.end()}, NvMaxwellStatus::BadTopology, __LINE__);
  // GR without its fault ID.
  std::vector<uint32_t> v = m;
  v[0] = data(0) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // An engine on a fixed unit's interrupt bit (PFIFO, 8).
  v = m;
  v[4] = enumw(1, 1, 8, 6) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // Two engines on one interrupt bit, one reset bit, one engine number, one fault ID.
  v = m;
  v[4] = enumw(1, 1, 12, 6) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  v = m;
  v[4] = enumw(1, 1, 5, 12) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  v = m;
  v[4] = enumw(0, 1, 5, 6) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  v = m;
  v[3] = data(0, 0) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // A fault ID of a fixed fault unit (BAR1, 4).
  v = m;
  v[3] = data(0, 4) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // A copy engine without a runlist.
  v = m;
  v[4] = (enumw(1, 1, 5, 6) & ~(1u << 4)) | kMore;
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // The same engine twice.
  v = m;
  v.insert(v.end(), {data(0, 0x30) | kMore, enumw(9, 1, 3, 3) | kMore, typew(0x01)});
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // A chain that runs off the end of the table.
  v.assign(64, enumw(1, 1, 5, 6) | kMore);
  expect_failure(0x124, v, NvMaxwellStatus::BadTopology, __LINE__);
  // GP104 without SEC2, and with a SEC2 that has no falcon base.
  const std::vector<uint32_t> p = pascal_ptop();
  v.assign(p.begin(), p.begin() + 9);
  expect_failure(0x134, v, NvMaxwellStatus::BadTopology, __LINE__);
  v = p;
  v[9] = data(0, 0x24) | kMore;
  expect_failure(0x134, v, NvMaxwellStatus::BadTopology, __LINE__);
  // Pascal: the replayable fault bit 9 is a fixed unit; on Maxwell it is free.
  v = p;
  v[4] = enumw(1, 1, 9, 6) | kMore;
  expect_failure(0x134, v, NvMaxwellStatus::BadTopology, __LINE__);
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(0x002004, 2);
    bar0.poke(0x002008, 512);
    v = m;
    v[4] = enumw(1, 1, 9, 6) | kMore;
    load_ptop(bar0, v);
    NvMaxwellFifoInfo fifo;
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), &fifo) == NvMaxwellStatus::Ok);
  }
  // GP100 has no SEC2: the Pascal list without it is fine there.
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(0x002004, 2);
    bar0.poke(0x002008, 512);
    load_ptop(bar0, {p.begin(), p.begin() + 9});
    NvMaxwellFifoInfo fifo;
    CHECK(nvmaxwell_fifo_init(chip(0x130), bar0, setup(), &fifo) == NvMaxwellStatus::Ok);
    CHECK_EQ(fifo.engine_count, 3u);
  }
}

void test_register_failures() {
  NvMaxwellFifoInfo fifo;
  {
    nvmaxtest::Bar0 bar0;   // no PBDMA
    bar0.poke(0x002008, 512);
    load_ptop(bar0, maxwell_ptop());
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), &fifo) == NvMaxwellStatus::BadTopology);
    CHECK_EQ(bar0.writes_to(0x002140).back(), 0u);
  }
  {
    nvmaxtest::Bar0 bar0;   // the PBDMA count reads as a PRI error (whose low byte would pass for a count)
    bar0.poke(0x002004, 0xbadf1102);
    bar0.poke(0x002008, 512);
    load_ptop(bar0, maxwell_ptop());
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), &fifo) == NvMaxwellStatus::PrivError);
    CHECK_EQ(bar0.writes_to(0x002140).back(), 0u);
  }
  {
    nvmaxtest::Bar0 bar0;   // a PTOP word reads as a PRI error
    bar0.poke(0x002004, 2);
    bar0.poke(0x002008, 512);
    load_ptop(bar0, maxwell_ptop());
    bar0.poke(0x022700 + 4 * 20, 0xbadf5040);
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), &fifo) == NvMaxwellStatus::PrivError);
  }
  {
    nvmaxtest::Bar0 bar0;
    bar0.set_dead(true);
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), &fifo) == NvMaxwellStatus::DeviceLost);
    CHECK(bar0.writes().empty());   // the channel count read already shows it
  }
  {
    nvmaxtest::Bar0 bar0;
    bar0.poke(0x002004, 2);
    bar0.poke(0x002008, 4096);
    load_ptop(bar0, maxwell_ptop());
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(0x100800), &fifo) == NvMaxwellStatus::BadArgument);     // not 4 KiB aligned
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(0x100000, 0x100000 + 4096 * 0x200 - 0x1000), &fifo) ==
          NvMaxwellStatus::BadArgument);                                                                         // past BAR1
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(0x100000, 0x100000 + 4096 * 0x200), &fifo) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(uint64_t{1} << 40, ~uint64_t{0}), &fifo) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_fifo_init(chip(0x124), bar0, setup(), nullptr) == NvMaxwellStatus::BadArgument);
  }
}

}  // namespace

int main() {
  test_channels();
  test_init_gm204();
  test_init_gm107_probe();
  test_init_pascal();
  test_topology_failures();
  test_register_failures();
  return nvmaxtest::report("NvMaxwellFifoTest");
}
