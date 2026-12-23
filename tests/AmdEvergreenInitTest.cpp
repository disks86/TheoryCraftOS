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

// Golden registers (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.3 and the GoldenRegisters companion) and the HDP surface
// registers (7.4) against a register model.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenInit.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_evergreen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

void rule() {
  drivertest::RegisterModel mmio("mmio", 0x40000);
  mmio.poke(0x100, 0xFFFFFFFF);
  mmio.poke(0x104, 0x12345678);
  mmio.poke(0x108, 0xAAAAAAAA);
  const tables::GoldenEntry table[] = {
      {0x100, 0xFFFFFFFF, 0x00000001},   // full mask: a plain write, no read
      {0x104, 0x0000FF00, 0x00004200},   // masked: clear, OR
      {0x108, 0x000000F0, 0x00000F0F},   // the value is ORed whole, also outside the mask (the companion's rule)
      {0x10A, 0xFFFFFFFF, 1},            // misaligned: skipped
      {0x40000, 0xFFFFFFFF, 1},          // outside the aperture: skipped
  };
  CHECK(apply_golden_table(mmio, ArrayView<const tables::GoldenEntry>(table)) == 2);
  CHECK(mmio.peek(0x100) == 1 && mmio.read_count(0x100) == 0);
  CHECK(mmio.peek(0x104) == 0x12344278);
  CHECK(mmio.peek(0x108) == 0xAAAAAF0F);
  CHECK(mmio.wrote_exactly({{0x100, 1}, {0x104, 0x12344278}, {0x108, 0xAAAAAF0F}}));
}

void per_chip() {
  // Every chip applies its tables in order: the last write to each register is the last entry for it.
  for (const tables::DeviceRow& row : tables::kDevices) {
    const AmdEvergreenChip c = chip(row.device);
    drivertest::RegisterModel mmio("mmio", 0x40000);
    CHECK(apply_golden_registers(mmio, c) == 0);
    const AmdEvergreenChip::GoldenTables t = c.golden_tables();
    uint64_t entries = 0;
    for (uint32_t i = 0; i < t.count; ++i) entries += t.table[i].size();
    CHECK(mmio.write_count() == entries);
  }
  // Cedar: cedar_golden_registers, then evergreen_golden_registers2, then cedar_mgcg_init.
  drivertest::RegisterModel mmio("mmio", 0x40000);
  CHECK(apply_golden_registers(mmio, chip(0x68E8)) == 0);
  const auto writes = mmio.writes();
  const uint64_t a = ArrayView<const tables::GoldenEntry>(tables::kCedarGoldenRegisters).size();
  const uint64_t b = ArrayView<const tables::GoldenEntry>(tables::kEvergreenGoldenRegisters2).size();
  CHECK(writes.size() > a + b);
  if (writes.size() > a + b) {
    CHECK(writes[0].offset == tables::kCedarGoldenRegisters[0].offset);
    CHECK(writes[a].offset == tables::kEvergreenGoldenRegisters2[0].offset);
    CHECK(writes[a + b].offset == tables::kCedarMgcgInit[0].offset);
  }
  // A table value from the companion: evergreen_golden_registers starts 0x3f90/0xffff0000/0xff000000.
  CHECK(tables::kEvergreenGoldenRegisters[0].offset == 0x3F90 && tables::kEvergreenGoldenRegisters[0].mask == 0xFFFF0000 &&
        tables::kEvergreenGoldenRegisters[0].value == 0xFF000000);
}

void hdp() {
  drivertest::RegisterModel mmio("mmio", 0x40000);
  for (uint32_t r = 0x2C00; r < 0x3000; r += 4) mmio.poke(r, 0xFFFFFFFF);
  clear_hdp_surfaces(mmio);
  CHECK(mmio.write_count() == 32 * 5);
  for (uint32_t set = 0; set < 32; ++set)
    for (uint32_t r = 0; r < 5; ++r) CHECK(mmio.peek(0x2C14 + set * 0x18 + r * 4) == 0);
  CHECK(mmio.peek(0x2C14 + 5 * 4) == 0xFFFFFFFF);   // the sixth dword of a set is not a surface register
  CHECK(mmio.peek(0x2C10) == 0xFFFFFFFF);
  CHECK(mmio.peek(0x2C14 + 32 * 0x18) == 0xFFFFFFFF);
}

}  // namespace

int main() {
  rule();
  per_chip();
  hdp();
  if (g_failed) {
    printf("AmdEvergreenInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenInitTest: all passed\n");
  return 0;
}
