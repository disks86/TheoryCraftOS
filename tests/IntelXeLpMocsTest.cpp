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

// The MOCS tables of docs/Hardware/Intel/Gen12XeLP.md section 9.5 and their programming, against the GT model.
#include <stdio.h>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMocs.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

static void test_tables() {
  // Tiger Lake / Rocket Lake: index 1 is PTE (0x0 / 0x10) and every unlisted index takes it.
  const XeLpMocsTable tgl = mocs_table(MocsTableKind::TigerLake);
  CHECK(tgl.global[1] == 0x0 && tgl.l3[1] == 0x10 && tgl.global[0] == 0x0 && tgl.l3[0] == 0x10);
  CHECK(tgl.global[30] == 0x0 && tgl.l3[30] == 0x10);
  CHECK(tgl.global[2] == 0x37 && tgl.l3[2] == 0x30 && tgl.global[3] == 0x5 && tgl.l3[3] == 0x10);
  CHECK(tgl.global[18] == 0x60037 && tgl.global[23] == 0x7b7 && tgl.global[48] == 0x37 && tgl.l3[61] == 0x30);
  CHECK(tgl.uncached == 3 && tgl.unused == 1);
  // Alder Lake / Raptor Lake: index 1 (and the unused ones) as index 2.
  const XeLpMocsTable adl = mocs_table(MocsTableKind::Gen12);
  CHECK(adl.global[1] == 0x37 && adl.l3[1] == 0x30 && adl.global[0] == 0x37 && adl.global[40] == 0x37 && adl.l3[40] == 0x30);
  CHECK(adl.global[16] == 0x4005 && adl.l3[17] == 0x30 && adl.uncached == 3 && adl.unused == 2);
  // DG1: global values all 0, unused as index 5, uncached index 1.
  const XeLpMocsTable dg1 = mocs_table(MocsTableKind::Dg1);
  for (uint32_t i = 0; i < 64; ++i) CHECK(dg1.global[i] == 0);
  CHECK(dg1.l3[1] == 0x10 && dg1.l3[5] == 0x30 && dg1.l3[6] == 0x33 && dg1.l3[7] == 0x37 && dg1.l3[8] == 0x3f);
  CHECK(dg1.l3[0] == 0x30 && dg1.l3[2] == 0x30 && dg1.l3[47] == 0x30 && dg1.l3[49] == 0x10 && dg1.l3[63] == 0x10);
  CHECK(dg1.uncached == 1 && dg1.unused == 5);
  // LNCFCMOCS packing: entry 2i in bits 15:0, 2i + 1 in 31:16.
  CHECK(tgl.l3_register(1) == (0x30u | (0x10u << 16)));   // indices 2 (0x30, low half) and 3 (0x10, high half)
  CHECK(tgl.l3_register(32) == 0);
  // Usage indices.
  CHECK(mocs_usage(MocsTableKind::Gen12).displayable == 61 && mocs_usage(MocsTableKind::Gen12).data_port == 48);
  CHECK(mocs_usage(MocsTableKind::Dg1).uncached == 1);
}

static void test_program() {
  drivertest::FakeIntelXeLpGt gt(Platform::TigerLake);
  const XeLpMocsTable t = mocs_table(MocsTableKind::TigerLake);
  CHECK(program_mocs(gt.rig.uncore, t) == MemStatus::Ok);
  // Exactly the 64 global writes in order, then the 32 LNCFCMOCS writes in order.
  std::vector<drivertest::RegisterModel::Write> want;
  for (uint32_t i = 0; i < 64; ++i) want.push_back({0x4000u + 4 * i, t.global[i]});
  for (uint32_t i = 0; i < 32; ++i) want.push_back({0xb020u + 4 * i, t.l3_register(i)});
  std::vector<drivertest::RegisterModel::Write> got;
  for (const auto& w : gt.regs.writes())
    if ((w.offset >= 0x4000 && w.offset < 0x4100) || (w.offset >= 0xb020 && w.offset < 0xb0a0)) got.push_back(w);
  CHECK(got.size() == want.size());
  for (size_t i = 0; i < got.size() && i < want.size(); ++i) CHECK(got[i].offset == want[i].offset && got[i].value == want[i].value);
  CHECK(verify_mocs(gt.rig.uncore, t) == MemStatus::Ok);
  // A register that did not take its value.
  gt.regs.poke(0x4000 + 4 * 7, 0x1);
  uint32_t bad = 0;
  CHECK(verify_mocs(gt.rig.uncore, t, &bad) == MemStatus::Invalid && bad == 0x401c);
  gt.regs.poke(0x4000 + 4 * 7, t.global[7]);
  gt.regs.poke(0xb020 + 4 * 31, 0);
  CHECK(verify_mocs(gt.rig.uncore, t, &bad) == MemStatus::Invalid && bad == 0xb09c);
  CHECK(gt.regs.violations().empty());
  // A dead device.
  gt.regs.set_dead(true);
  CHECK(verify_mocs(gt.rig.uncore, t) != MemStatus::Ok);
}

int main() {
  test_tables();
  test_program();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpMocsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpMocsTest: all passed\n");
  return 0;
}
