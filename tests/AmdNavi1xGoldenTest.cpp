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

// Host test of the Navi 1x golden registers (Navi1x.md 7.4) against a register model: the generated tables (sizes, safe-mode rows), the
// plan of every chip (with the Navi 12 virtual-function SDMA table), the plain write and the read-modify-write of a row, every row of
// every table landing with the value 7.4 gives, safe mode around the four named registers (and its time-out), the RLC-guarded path of a
// virtual function and its refusal, and the SPM tables' GRBM_GFX_INDEX handling.
#include <stdio.h>
#include <string.h>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGolden.hpp"

using namespace hardware::amd_navi1x;
using golden::TableId;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool is_safe_mode_register(uint32_t mmio) {
  return mmio == reg::gc::kPaScEnhance || mmio == reg::gc::kPaScEnhance1 || mmio == reg::gc::kShMemConfig;   // PA_SC_BINNER_EVENT_CNTL_3 is in no Navi 1x table
}

void test_tables() {
  CHECK(golden::kTableCount == 16);
  CHECK(strcmp(golden::kTables[static_cast<uint8_t>(TableId::kGc101)].name, "gc_10_1") == 0);
  CHECK(golden_rows(TableId::kGc101).size() == 40);
  CHECK(golden_rows(TableId::kGc100Nv10).size() == 0 && golden_rows(TableId::kGc101Nv14).size() == 0 &&
        golden_rows(TableId::kGc1012Nv12).size() == 0);
  CHECK(golden_spm_rows(TableId::kGcRlcSpm100Nv10).size() == 266);
  CHECK(golden_spm_rows(TableId::kGcRlcSpm101Nv14).size() == 158);
  CHECK(golden_rows(TableId::kGcRlcSpm100Nv10).size() == 0);   // an SPM table has no register rows
  CHECK(golden_spm_rows(TableId::kGc101).size() == 0);
  CHECK(golden_rows(TableId::kSdmaNv10).size() == 2 && golden_rows(TableId::kSdmaCyanSkillfish).size() == 28);
  // Exactly the four registers of 7.4 are flagged, wherever they appear.
  for (const golden::Entry& entry : golden::kEntries) CHECK(entry.safe_mode == is_safe_mode_register(entry.mmio));
}

void test_plans() {
  GoldenPlan p = golden_plan(Chip::kNavi10, false);
  CHECK(p.graphics_count == 2 && p.graphics[0] == TableId::kGc101 && p.graphics[1] == TableId::kGc100Nv10);
  CHECK(p.has_spm && p.spm == TableId::kGcRlcSpm100Nv10 && p.sdma_count == 2 && p.sdma[0] == TableId::kSdma5 && p.sdma[1] == TableId::kSdmaNv10);
  p = golden_plan(Chip::kNavi14, false);
  CHECK(p.graphics[0] == TableId::kGc1011 && p.spm == TableId::kGcRlcSpm101Nv14 && p.sdma[1] == TableId::kSdmaNv14);
  p = golden_plan(Chip::kNavi12, false);
  CHECK(p.graphics[0] == TableId::kGc1012 && p.sdma[0] == TableId::kSdma5 && p.sdma[1] == TableId::kSdmaNv12);
  p = golden_plan(Chip::kNavi12, true);
  CHECK(p.sdma[0] == TableId::kSdma5Sriov);
  p = golden_plan(Chip::kCyanSkillfish, false);
  CHECK(p.graphics_count == 1 && p.graphics[0] == TableId::kGc100CyanSkillfish && !p.has_spm && p.sdma_count == 1 &&
        p.sdma[0] == TableId::kSdmaCyanSkillfish);
}

void test_rows() {
  FakeAmdNavi1xDevice d;
  // A plain write does not read.
  CHECK(apply_golden_entry(d.gc, {0x1000, 0xFFFFFFFFu, 0x12345678u, false}) == GoldenStatus::kOk);
  CHECK(d.bar.read_count(0x1000) == 0 && d.bar.peek(0x1000) == 0x12345678u);
  // A masked row keeps the other bits and ORs only value & mask.
  d.bar.poke(0x1004, 0xFFFF0000u);
  CHECK(apply_golden_entry(d.gc, {0x1004, 0x0000FF00u, 0x0000ABCDu, false}) == GoldenStatus::kOk);
  CHECK(d.bar.peek(0x1004) == 0xFFFFAB00u);
}

// Applies every table to a model whose registers start with a pattern, and checks each register against a reference walk of the rows.
void test_every_table() {
  for (uint8_t t = 0; t < golden::kTableCount; ++t) {
    const TableId table = static_cast<TableId>(t);
    if (golden::kTables[t].spm) continue;
    FakeAmdNavi1xDevice d;
    std::map<uint32_t, uint32_t> expected;
    for (const golden::Entry& entry : golden_rows(table)) {
      const uint32_t start = 0xA5A5A5A5u ^ entry.mmio;
      if (expected.find(entry.mmio) == expected.end()) {
        d.bar.poke(entry.mmio, start);
        expected[entry.mmio] = start;
      }
      uint32_t& value = expected[entry.mmio];
      value = entry.mask == 0xFFFFFFFFu ? entry.value : (value & ~entry.mask) | (entry.value & entry.mask);
    }
    CHECK(apply_golden_table(d.gc, table) == GoldenStatus::kOk);
    for (const auto& [mmio, value] : expected) {
      if (d.bar.peek(mmio) != value) printf("  table %s register 0x%05X\n", golden::kTables[t].name, mmio);
      CHECK(d.bar.peek(mmio) == value);
    }
    CHECK(d.bar.violations().empty());
  }
}

void test_safe_mode_rows() {
  // Gating on: each PA_SC_ENHANCE row is wrapped in enter/exit.
  FakeAmdNavi1xDevice d;
  d.gc.set_gating_enabled(true);
  CHECK(apply_graphics_golden(d.gc, Chip::kNavi10, false) == GoldenStatus::kOk);
  CHECK(d.bar.wrote_in_order({{reg::gc::kRlcSafeMode, 3}, {reg::gc::kPaScEnhance, 0x08000009u}, {reg::gc::kRlcSafeMode, 1}}));
  uint32_t safe_rows = 0;
  for (const golden::Entry& entry : golden_rows(TableId::kGc101)) safe_rows += entry.safe_mode;
  CHECK(d.safe_mode_writes == 2 * safe_rows && safe_rows == 2);
  // The RLC hangs: every row is still written, the status says so.
  FakeAmdNavi1xDevice h;
  h.gc.set_gating_enabled(true);
  h.rlc_hangs = true;
  CHECK(apply_graphics_golden(h.gc, Chip::kNavi10, false) == GoldenStatus::kSafeModeTimeout);
  CHECK((h.bar.peek(reg::gc::kPaScEnhance) & 0x3FFFFFFFu) == 0x08000009u);
  const golden::Entry& last = golden_rows(TableId::kGc101)[39];
  CHECK(h.bar.writes_to(last.mmio).size() >= 1);
}

void test_virtual_function() {
  hardware::amd_core::RlcgRegisters regs;
  regs.scratch0 = 0x100, regs.scratch1 = 0x101, regs.scratch2 = 0x102, regs.scratch3 = 0x103;
  regs.grbm_gfx_index = reg::gc::kGrbmGfxIndex / 4, regs.grbm_gfx_cntl = reg::gc::kGrbmGfxCntl / 4, regs.spare_int = 0x104;
  {  // Safe-mode rows go through SCRATCH_REG0/1, the others directly.
    FakeAmdNavi1xDevice d;
    std::vector<uint32_t> guarded;
    d.bar.define(0x101 * 4).on_write([&](uint64_t v) {
      guarded.push_back(static_cast<uint32_t>(v) & 0xFFFFF);
      d.bar.poke(0x101 * 4, 0);
    });
    hardware::amd_core::AmdCoreRlcg rlcg(d.mmio, regs);
    AmdNavi1xGc vf(d.mmio, &rlcg);
    CHECK(apply_graphics_golden(vf, Chip::kNavi12, false) == GoldenStatus::kOk);
    CHECK(guarded.size() == 2 && guarded[0] == reg::gc::kPaScEnhance / 4 && guarded[1] == reg::gc::kPaScEnhance1 / 4);
    CHECK(d.bar.writes_to(reg::gc::kPaScEnhance).empty());
  }
  {  // A refused guarded write stops the table.
    FakeAmdNavi1xDevice d;
    d.bar.define(0x101 * 4).on_write([&](uint64_t) { d.bar.poke(0x101 * 4, 0x01000000u); });
    hardware::amd_core::AmdCoreRlcg rlcg(d.mmio, regs);
    AmdNavi1xGc vf(d.mmio, &rlcg);
    CHECK(apply_golden_table(vf, TableId::kGc1012) == GoldenStatus::kGuardedWriteFailed);
    const golden::Entry& last = golden_rows(TableId::kGc1012)[41];
    CHECK(!last.safe_mode && d.bar.writes_to(last.mmio).empty());
  }
}

void test_spm() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kGrbmGfxIndex, 0xE0000000u);
  apply_spm_table(d.gc, TableId::kGcRlcSpm100Nv10);
  const auto rows = golden_spm_rows(TableId::kGcRlcSpm100Nv10);
  // The first writes: clear the broadcast bits, then (index, address, index, data) for the first GLB pair.
  const auto writes = d.bar.writes();
  CHECK(writes.size() > 5 && writes[0].offset == reg::gc::kGrbmGfxIndex && writes[0].value == 0);
  CHECK(writes[2].offset == golden::kSpmGlbAddress && writes[2].value == rows[0].address);
  CHECK(writes[4].offset == golden::kSpmGlbData && writes[4].value == rows[0].data);
  // The SE pair of SE 1 selects it before both of its writes.
  CHECK(rows[2].target == golden::SpmTarget::kSePair && rows[2].gfx_index == 0x010000);
  CHECK(d.bar.wrote_in_order({{reg::gc::kGrbmGfxIndex, 0x010000}, {golden::kSpmSeAddress, rows[2].address},
                              {reg::gc::kGrbmGfxIndex, 0x010000}, {golden::kSpmSeData, rows[2].data}}));
  // Ends in broadcast, and every write count matches the table: 4 per pair, 2 per masked row, 2 more.
  uint64_t expected = 2;
  for (const golden::SpmEntry& row : rows) expected += row.target == golden::SpmTarget::kMasked ? 2 : 4;
  CHECK(d.bar.write_count() == expected);
  CHECK(writes.back().offset == reg::gc::kGrbmGfxIndex && writes.back().value == 0xE0000000u);
  // A masked row: RLC_SPM_GLOBALS_SAMPLE_SKEW low byte.
  FakeAmdNavi1xDevice m;
  m.bar.poke(0x37230, 0xFFFFFF00u);
  apply_spm_table(m.gc, TableId::kGcRlcSpm100Nv10);
  bool found = false;
  for (const golden::SpmEntry& row : rows) {
    if (row.target == golden::SpmTarget::kMasked && row.mmio == 0x37230) {
      found = true;
      CHECK(m.bar.peek(0x37230) == ((0xFFFFFF00u & ~row.address) | (row.data & row.address)));
    }
  }
  CHECK(found);
  // with_spm false skips it; Cyan Skillfish has none.
  FakeAmdNavi1xDevice s;
  CHECK(apply_graphics_golden(s.gc, Chip::kNavi14, false) == GoldenStatus::kOk);
  CHECK(s.bar.writes_to(golden::kSpmGlbAddress).empty());
  CHECK(apply_graphics_golden(s.gc, Chip::kNavi14, true) == GoldenStatus::kOk);
  CHECK(!s.bar.writes_to(golden::kSpmGlbAddress).empty());
}

void test_sdma() {
  FakeAmdNavi1xDevice d;
  CHECK(apply_sdma_golden(d.gc, Chip::kNavi12) == GoldenStatus::kOk);
  const golden::Entry& first = golden_rows(TableId::kSdma5)[0];
  const golden::Entry& own = golden_rows(TableId::kSdmaNv12)[0];
  CHECK(!d.bar.writes_to(first.mmio).empty() && !d.bar.writes_to(own.mmio).empty());
}

}  // namespace

int main() {
  test_tables();
  test_plans();
  test_rows();
  test_every_table();
  test_safe_mode_rows();
  test_virtual_function();
  test_spm();
  test_sdma();
  if (g_failed != 0) {
    printf("AmdNavi1xGoldenTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xGoldenTest: all passed\n");
  return 0;
}
