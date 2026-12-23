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

// Host test of the generated GFX9 register and golden tables (docs/Hardware/AMD/Vega.KernelRegisters.md, Vega.GoldenRegisters.md) and
// of golden application (Vega.md 6.5): spot checks of generated registers and fields against the companions, the addresses each golden
// entry resolves to on every chip (SDMA engines through their own bases), the AND/OR rule, the four RLC-path registers on a virtual
// function, the order of the tables per chip, and the companion's Aldebaran row whose IP column disagrees with its register name.
#include <stdio.h>
#include <string.h>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

const golden::Table* table(const char* name) {
  for (const golden::Table& t : golden::kTables) {
    if (strcmp(t.name, name) == 0) return &t;
  }
  return nullptr;
}

const golden::Entry* entry(const char* table_name, const char* reg_name) {
  const golden::Table* t = table(table_name);
  if (!t) return nullptr;
  for (const golden::Entry& e : t->entries()) {
    if (strcmp(e.name, reg_name) == 0) return &e;
  }
  return nullptr;
}

void test_generated_registers() {
  CHECK(gcr::kGrbmGfxIndex.segment == 1 && gcr::kGrbmGfxIndex.offset == 0x2200);
  CHECK(gcr::kRlcSafeMode.segment == 1 && gcr::kRlcSafeMode.offset == 0x4C05);
  CHECK(gcr::kCpMeCntl.segment == 0 && gcr::kCpMeCntl.offset == 0x1B6);
  CHECK(gcr::kCpMecCntl.segment == 0 && gcr::kCpMecCntl.offset == 0x08D);
  CHECK(gcr::kGrbmSoftReset.offset == 0x008);
  CHECK(gcr::kGbAddrConfig_NumShaderEngines.shift == 19 && gcr::kGbAddrConfig_NumShaderEngines.bits == 2);
  CHECK(gcr::kGbAddrConfig_NumRbPerSe.shift == 26);
  CHECK_EQ(gcr::kGrbmCntl_ReadTimeout.mask(), 0xFF);
  CHECK_EQ(gcr::kGrbmCntl_ReportLastRderr.mask(), 0x80000000u);
  CHECK_EQ(gcr::kRlcCaptureGpuClockCount.offset, 0x4C26);
  CHECK_EQ(reg::gc::kRegisterCount + reg::sdma::kRegisterCount + reg::mmhub941::kRegisterCount + reg::athub::kRegisterCount +
               reg::osssys42::kRegisterCount + reg::smuio::kRegisterCount + reg::pwr::kRegisterCount + reg::mp::kRegisterCount +
               reg::df::kRegisterCount,
           686);
  CHECK(reg::pwr::kPwrMiscCntlStatus.offset == 0x183 && reg::pwr::kPwrMiscCntlStatus_PwrGfxoffStatus.shift == 1);
  CHECK(reg::osssys42::kIhRbCntl.offset == 0x80);
  CHECK(reg::osssys42::kIhRbCntl_RbSize.shift == 1 && reg::osssys42::kIhRbCntl_RbSize.bits == 5);
}

void test_generated_golden() {
  CHECK_EQ(golden::kTableCount, 28);
  CHECK_EQ(golden::kEntryCount, 340);
  const golden::Entry* e = entry("gc_9_0", "DB_DEBUG2");
  CHECK(e && e->block == golden::Block::Gc && e->segment == 0 && e->index == 0x060D);
  CHECK(e && e->and_mask == 0xF00FFFFFu && e->or_value == 0x400 && !e->rlc_path);
  e = entry("gc_9_0", "PA_SC_BINNER_EVENT_CNTL_3");
  CHECK(e && e->rlc_path);
  e = entry("gc_9_0", "SH_MEM_CONFIG");
  CHECK(e && e->rlc_path && e->index == gcr::kShMemConfig.offset);
  e = entry("gc_9_x_common", "GRBM_CAM_DATA");
  CHECK(e && e->segment == 1 && e->index == 0x3E814 / 4 - 0xA000 && e->or_value == 0x2544C382u);
  e = entry("sdma_vg10", "SDMA1_GB_ADDR_CONFIG");
  CHECK(e && e->block == golden::Block::Sdma && e->instance == 1);
  e = entry("sdma_arct", "SDMA7_UTCL1_TIMEOUT");
  CHECK(e && e->instance == 7 && e->index == reg::sdma::kSdma0Utcl1Timeout.offset);
  // The companion's row "SDMA3 | SDMA2_UTCL1_TIMEOUT": the register name decides (engine 2).
  const golden::Table* alde = table("sdma_aldebaran");
  CHECK(alde != nullptr);
  uint32_t engine2_timeouts = 0;
  if (alde) {
    for (const golden::Entry& row : alde->entries()) {
      if (strcmp(row.name, "SDMA2_UTCL1_TIMEOUT") == 0) {
        ++engine2_timeouts;
        CHECK_EQ(row.instance, 2);
      }
    }
  }
  CHECK_EQ(engine2_timeouts, 1);
  e = entry("mmhub_1_0_0", "DAGB1_WRCLI2");
  CHECK(e && e->block == golden::Block::Mmhub && e->index == 0x682B8 / 4 - 0x1A000);
  e = entry("athub_1_0_0", "RPB_ARB_CNTL2");
  CHECK(e && e->block == golden::Block::Athub && e->index == 0x033CC / 4 - 0x0C20 && e->and_mask == 0x00FF00FFu);
  // Every table golden_order names exists.
  const Chip chips[] = {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kRaven, Chip::kPicasso, Chip::kRaven2,
                        Chip::kRenoir, Chip::kGreenSardine, Chip::kArcturus, Chip::kAldebaran};
  for (Chip chip : chips) {
    for (GoldenStep step : {GoldenStep::kGc, GoldenStep::kSdma, GoldenStep::kMmhubAthub}) {
      for (uint32_t die = 0; die < 2; ++die) {
        const GoldenOrder o = golden_order(chip, step, die, false);
        for (uint32_t i = 0; i < o.count; ++i) CHECK(table(o.tables[i]) != nullptr);
      }
    }
  }
}

void test_apply_rule() {
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
  AmdGfx9Gc gc(mmio, Chip::kVega10, bases(Chip::kVega10));
  const golden::Entry entries[] = {
      {golden::Block::Gc, 0, 0, 0x060D, 0xF00FFFFFu, 0x00000400u, false, "DB_DEBUG2"},
      {golden::Block::Gc, 0, 0, 0x060E, 0x0000000Fu, 0xFFFFFFF5u, false, "MASKED"},
      {golden::Block::Gc, 0, 1, 0x3204, 0xFFFFFFFFu, 0x000001FFu, false, "FULL"},
  };
  gpu.bar.poke(gc_byte(gcr::kDbDebug2), 0x0FF00123u);
  gpu.bar.poke(4 * (0x2000 + 0x060E), 0xABCD0000u);
  gpu.bar.poke(4 * (0xA000 + 0x3204), 0x12345678u);
  uint32_t skipped = 99;
  CHECK(gc.apply_golden(ArrayView<const golden::Entry>(entries, 3), &skipped) == GcStatus::kOk);
  CHECK_EQ(skipped, 0);
  CHECK_EQ(gpu.bar.peek(gc_byte(gcr::kDbDebug2)), 0x0FF00400u);
  CHECK_EQ(gpu.bar.peek(4 * (0x2000 + 0x060E)), 0xABCD0005u);    // OR bits outside the mask dropped
  CHECK_EQ(gpu.bar.peek(4 * (0xA000 + 0x3204)), 0x000001FFu);
  CHECK_EQ(gpu.bar.read_count(4 * (0xA000 + 0x3204)), 0);          // a full-mask entry is written without a read
}

void test_apply_tables() {
  // Vega 10: GC tables, SDMA tables (engine 1 at 0x1460), MMHUB/ATHUB.
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9Gc gc(mmio, Chip::kVega10, bases(Chip::kVega10));
    CHECK(gc.apply_golden_step(GoldenStep::kGc, 0) == GcStatus::kOk);
    CHECK_EQ(gpu.bar.peek(4 * (0xA000 + (0x3E814 / 4 - 0xA000))), 0x2544C382u);
    CHECK(gc.apply_golden_step(GoldenStep::kSdma, 0) == GcStatus::kOk);
    const golden::Entry* e = entry("sdma_vg10", "SDMA1_GB_ADDR_CONFIG");
    CHECK(e != nullptr);
    if (e) CHECK_EQ(gpu.bar.peek(4ull * (0x1460 + e->index)), e->or_value & e->and_mask);
    CHECK(gc.apply_golden_step(GoldenStep::kMmhubAthub, 0) == GcStatus::kOk);
    CHECK_EQ(gpu.bar.peek(0x033C8), 0x00000800u);
    CHECK_EQ(gpu.bar.peek(0x682B8), 0xFE5FE0FAu & 7);
  }
  // Arcturus: eight engines, 2-7 at 0x1E000 + 0x400 n.
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9Gc gc(mmio, Chip::kArcturus, bases(Chip::kArcturus));
    uint32_t skipped = 99;
    CHECK(gc.apply_golden(table("sdma_arct")->entries(), &skipped) == GcStatus::kOk);
    CHECK_EQ(skipped, 0);
    const uint32_t timeout = reg::sdma::kSdma0Utcl1Timeout.offset;
    CHECK_EQ(gpu.bar.peek(4ull * (0x1260 + timeout)), 0x00010001u);
    CHECK_EQ(gpu.bar.peek(4ull * (0x1860 + timeout)), 0x00010001u);
    CHECK_EQ(gpu.bar.peek(4ull * (0x1E000 + timeout)), 0x00010001u);
    CHECK_EQ(gpu.bar.peek(4ull * (0x1F400 + timeout)), 0x00010001u);
    // The companion's MMIO column repeats 0x0629C (SDMA1_UTCL1_TIMEOUT) for engines 2 to 7; only that register is written there.
    CHECK_EQ(gpu.bar.writes_to(0x0629C).size(), 1);
  }
  // Aldebaran: five engines; an Arcturus table applied here skips engines 5-7 rather than writing nowhere.
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9Gc gc(mmio, Chip::kAldebaran, bases(Chip::kAldebaran));
    CHECK(gc.apply_golden_step(GoldenStep::kSdma, 0) == GcStatus::kOk);
    CHECK_EQ(gpu.bar.peek(4ull * (0x1E800 + reg::sdma::kSdma0Utcl1Timeout.offset)), 0x00010001u);
    uint32_t skipped = 0;
    CHECK(gc.apply_golden(table("sdma_arct")->entries(), &skipped) == GcStatus::kOk);
    CHECK_EQ(skipped, 12);   // three engines x four rows
    CHECK(gc.apply_golden_step(GoldenStep::kGc, 1) == GcStatus::kOk);
    CHECK(gc.apply_golden_step(GoldenStep::kMmhubAthub, 0) == GcStatus::kOk);
  }
}

void test_virtual_function_golden() {
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
  const Bases b = bases(Chip::kVega10);
  hardware::amd_core::RlcgRegisters regs;
  CHECK(hardware::amd_core::rlcg_registers(hardware::amd_core::IpVersion{9, 0, 1, 0, 0}, ArrayView<const uint32_t>(b.gc, 2), &regs));
  const uint64_t scratch1 = 4ull * regs.scratch1;
  gpu.bar.define(4ull * regs.spare_int).on_write([&gpu, scratch1](uint64_t) { gpu.bar.poke(scratch1, gpu.bar.peek(scratch1) & ~0xFFFFFull); });
  hardware::amd_core::AmdCoreRlcg rlcg(mmio, regs);
  AmdGfx9Gc gc(mmio, Chip::kVega10, b, &rlcg);
  // A VF skips the GC golden tables (7.5 step 2) ...
  CHECK(gc.apply_golden_step(GoldenStep::kGc, 0) == GcStatus::kOk);
  CHECK_EQ(gpu.bar.writes_to(4ull * regs.spare_int).size(), 0);
  // ... but when one is applied, the RLC-path registers go through SCRATCH_REG0/1 and the others are plain MMIO.
  CHECK(gc.apply_golden(table("gc_9_0")->entries()) == GcStatus::kOk);
  uint32_t sh_mem = 0;
  CHECK(gc.gc_word(gcr::kShMemConfig, &sh_mem));
  CHECK(gpu.bar.wrote_in_order({{scratch1, sh_mem | 0x80000000u}}));
  CHECK_EQ(gpu.bar.writes_to(4ull * sh_mem).size(), 0);
  CHECK_EQ(gpu.bar.writes_to(4ull * regs.spare_int).size(), 3);   // gc_9_0 has PA_SC_BINNER_EVENT_CNTL_3, PA_SC_ENHANCE, SH_MEM_CONFIG
  CHECK_EQ(gpu.bar.peek(gc_byte(gcr::kDbDebug2)), 0x400u);
  // An RLC that refuses stops the table.
  gpu.bar.define(4ull * regs.spare_int).on_write([&gpu, scratch1](uint64_t) { gpu.bar.poke(scratch1, 0x02000000u); });
  CHECK(gc.apply_golden(table("gc_9_0")->entries()) == GcStatus::kRlcRefused);
}

}  // namespace

int main() {
  test_generated_registers();
  test_generated_golden();
  test_apply_rule();
  test_apply_tables();
  test_virtual_function_golden();
  if (g_failed) {
    printf("AmdGfx9GoldenTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9GoldenTest: all passed\n");
  return 0;
}
