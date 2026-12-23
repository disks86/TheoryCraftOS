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

// Host test of the golden-register tables (docs/Hardware/AMD/SouthernSeaIslands.md section 7.2 and the GoldenRegisters companion): the
// order of the tables per chip, the mask rule (full mask writes; any other mask is read-modify-write that keeps the other bits), the
// writes landing in table order, the GRBM_GFX_INDEX broadcast at the end, and the MC I/O and RLC list lookups.
#include <stdio.h>
#include <string.h>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_order() {
  struct Expected {
    Chip chip;
    const char* first;
    const char* last;
    uint32_t count;
  };
  const Expected expected[] = {
      {Chip::Tahiti, "tahiti_golden_registers", "tahiti_golden_registers2", 4},
      {Chip::Pitcairn, "pitcairn_golden_registers", "pitcairn_mgcg_cgcg_init", 3},
      {Chip::CapeVerde, "verde_golden_registers", "verde_pg_init", 4},
      {Chip::Oland, "oland_golden_registers", "oland_mgcg_cgcg_init", 3},
      {Chip::Hainan, "hainan_golden_registers", "hainan_mgcg_cgcg_init", 3},
      {Chip::Bonaire, "bonaire_mgcg_cgcg_init", "bonaire_golden_spm_registers", 4},
      {Chip::Kabini, "kalindi_mgcg_cgcg_init", "kalindi_golden_spm_registers", 4},
      {Chip::Mullins, "kalindi_mgcg_cgcg_init", "kalindi_golden_spm_registers", 4},
      {Chip::Kaveri, "spectre_mgcg_cgcg_init", "spectre_golden_spm_registers", 4},
      {Chip::Hawaii, "hawaii_mgcg_cgcg_init", "hawaii_golden_spm_registers", 4},
  };
  for (const Expected& e : expected) {
    const GoldenSet set = golden_set(e.chip);
    CHECK_EQ(set.count, e.count);
    if (set.count == 0) continue;
    CHECK(strcmp(set.tables[0].name, e.first) == 0);
    CHECK(strcmp(set.tables[set.count - 1].name, e.last) == 0);
    for (uint32_t i = 0; i < set.count; ++i) CHECK(!set.tables[i].entries.empty());
  }
  CHECK(strcmp(golden_set(Chip::Mullins).tables[1].name, "godavari_golden_registers") == 0);
  CHECK(strcmp(golden_set(Chip::Hainan).tables[1].name, "hainan_golden_registers2") == 0);
  CHECK_EQ(golden_set(Chip::Count).count, 0);
}

void test_mask_rule() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  gpu.bar.poke(0x9A10, 0xFFFF0001);
  gpu.bar.poke(0x9830, 0x12345678);
  const GoldenEntry entries[] = {
      {0x9A10, 0x00010000, 0x00018208},   // only bit 16 changes: value & mask
      {0x9830, 0xFFFFFFFF, 0x00000000},   // written as is
      {0x9834, 0xF00FFFFF, 0x00000400},
  };
  gpu.bar.poke(0x9834, 0xFFFFFFFF);
  gpu.bar.clear_log();
  apply_golden_table(access, ArrayView<const GoldenEntry>(entries, 3));
  CHECK_EQ(gpu.bar.peek(0x9A10), 0xFFFF0001);   // bit 16 was already set
  CHECK_EQ(gpu.bar.peek(0x9830), 0);
  CHECK_EQ(gpu.bar.peek(0x9834), 0x0FF00400);
  CHECK_EQ(gpu.bar.read_count(0x9830), 0);      // a full mask is not read
  CHECK_EQ(gpu.bar.read_count(0x9A10), 1);
  CHECK(gpu.bar.wrote_exactly({{0x9A10, 0xFFFF0001}, {0x9830, 0}, {0x9834, 0x0FF00400}}));
}

// Applying a whole chip: every entry of every table is written in order, and the result of the last entry for each register is what stays.
void test_apply_chip(Chip chip, Gen gen) {
  FakeAmdSiGpu gpu(gen);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time);
  apply_golden_registers(access, chip);
  const GoldenSet set = golden_set(chip);
  std::vector<drivertest::RegisterModel::Write> wanted;
  const uint32_t grbm = access.grbm_gfx_index_offset();
  wanted.push_back({grbm, 0xE0000000});
  uint64_t total = 0;
  for (uint32_t t = 0; t < set.count; ++t) {
    for (const GoldenEntry& e : set.tables[t].entries) {
      const bool far = e.offset + 4ull > FakeAmdSiGpu::kWindow;
      if (e.mask == 0xFFFFFFFFu && !far) wanted.push_back({e.offset, e.value});
      // Beyond the window (godavari_golden_registers has 0x98302, as the Linux table does) an entry goes through MM_INDEX: the read costs
      // an index write, the write an index and a data write.
      total += far ? (e.mask == 0xFFFFFFFFu ? 2 : 3) : 1;
    }
  }
  wanted.push_back({grbm, 0xE0000000});
  CHECK(gpu.bar.wrote_in_order(wanted));
  CHECK_EQ(gpu.bar.write_count(), total + 2);
  CHECK_EQ(gpu.bar.peek(grbm), 0xE0000000);
  CHECK(gpu.bar.violations().empty());
}

void test_lookups() {
  CHECK_EQ(mc_io_table(Chip::Tahiti).size(), 36);
  CHECK_EQ(mc_io_table(Chip::Hainan).size(), 36);
  CHECK_EQ(mc_io_table(Chip::Bonaire).size(), 36);
  CHECK_EQ(mc_io_table(Chip::Hawaii).size(), 22);   // the companion's hawaii_io_mc_regs has 22 pairs
  CHECK(mc_io_table(Chip::Kaveri).empty());
  CHECK(mc_io_table(Chip::Kabini).empty());
  CHECK(!rlc_save_restore_list(Chip::CapeVerde).empty());
  CHECK(!rlc_save_restore_list(Chip::Kaveri).empty());
  CHECK_EQ(rlc_save_restore_list(Chip::Kabini).size(), rlc_save_restore_list(Chip::Mullins).size());
  CHECK(rlc_save_restore_list(Chip::Tahiti).empty());
  CHECK(rlc_save_restore_list(Chip::Bonaire).empty());
  CHECK_EQ(rlc_save_restore_list(Chip::CapeVerde)[0], 0x8000263D);
}

}  // namespace

int main() {
  test_order();
  test_mask_rule();
  test_apply_chip(Chip::Tahiti, Gen::Gfx6);
  test_apply_chip(Chip::CapeVerde, Gen::Gfx6);
  test_apply_chip(Chip::Hainan, Gen::Gfx6);
  test_apply_chip(Chip::Bonaire, Gen::Gfx7);
  test_apply_chip(Chip::Kaveri, Gen::Gfx7);
  test_apply_chip(Chip::Mullins, Gen::Gfx7);
  test_apply_chip(Chip::Hawaii, Gen::Gfx7);
  test_lookups();
  if (g_failed) {
    printf("AmdSiGoldenTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiGoldenTest: all passed\n");
  return 0;
}
