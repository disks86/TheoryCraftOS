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

// The SMC SRAM window (docs/Hardware/AMD/EvergreenNorthernIslands.md 8.5, 6.1) and the read-register whitelist (6.4), with several
// threads on one window.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdEvergreenSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWindows.hpp"

using namespace hardware::amd_evergreen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

void single_words() {
  drivertest::RegisterModel mmio("mmio", 0x10000);
  drivertest::FakeAmdEvergreenSmc smc(mmio, 0x8000);
  AmdEvergreenSmcSram sram(mmio, 0x8000);
  CHECK(sram.write(0x100, 0x12345678));
  uint32_t value = 0;
  CHECK(sram.read(0x100, &value) && value == 0x12345678);
  CHECK(smc.word(0x100) == 0x12345678);
  // Every access writes the address with AUTO_INC_DIS before the data.
  CHECK(mmio.wrote_in_order({{0x200, 0x10100}, {0x204, 0x12345678}, {0x200, 0x10100}}));
  CHECK(sram.write(0x7FFC, 1));
  // Refused: misaligned, at the limit, past it, wrapping.
  mmio.clear_log();
  CHECK(!sram.write(0x102, 1));
  CHECK(!sram.write(0x8000, 1));
  CHECK(!sram.read(0x8000, &value));
  CHECK(!sram.write(0xFFFFFFFC, 1));
  CHECK(mmio.write_count() == 0);
  CHECK(smc.bad_accesses() == 0);
}

void clearing() {
  drivertest::RegisterModel mmio("mmio", 0x10000);
  drivertest::FakeAmdEvergreenSmc smc(mmio, 0xC000);
  AmdEvergreenSmcSram sram(mmio, 0xC000);
  for (uint32_t a = 0; a < 0xC000; a += 0x400) smc.set_word(a, 0xDEADBEEF);
  sram.clear();
  bool all_zero = true;
  for (uint32_t a = 0; a < 0xC000; a += 4) all_zero &= smc.word(a) == 0;
  CHECK(all_zero);
  CHECK(smc.data_writes() == 0xC000 / 4);
  CHECK(mmio.writes_to(0x200).size() == 0xC000 / 4);
  CHECK(smc.bad_accesses() == 0);
}

void big_endian_copy() {
  drivertest::RegisterModel mmio("mmio", 0x10000);
  drivertest::FakeAmdEvergreenSmc smc(mmio, 0x8000);
  AmdEvergreenSmcSram sram(mmio, 0x8000);
  const uint8_t image[] = {0x01, 0x02, 0x03, 0x04, 0xA0, 0xB0, 0xC0, 0xD0, 0x11, 0x22, 0x33};
  smc.set_word(0x108, 0x99887766);
  CHECK(sram.copy_big_endian(0x100, ConstByteView(image)));
  CHECK(smc.word(0x100) == 0x01020304);
  CHECK(smc.word(0x104) == 0xA0B0C0D0);
  CHECK(smc.word(0x108) == 0x11223366);   // the partial dword keeps the SRAM's low byte
  // One and two trailing bytes.
  smc.set_word(0x200, 0xFFFFFFFF);
  const uint8_t one[] = {0x5A};
  CHECK(sram.copy_big_endian(0x200, ConstByteView(one)));
  CHECK(smc.word(0x200) == 0x5AFFFFFF);
  smc.set_word(0x204, 0);
  const uint8_t two[] = {0x12, 0x34};
  CHECK(sram.copy_big_endian(0x204, ConstByteView(two)));
  CHECK(smc.word(0x204) == 0x12340000);
  // An empty copy writes nothing.
  mmio.clear_log();
  CHECK(sram.copy_big_endian(0x300, ConstByteView()));
  CHECK(mmio.write_count() == 0);
  // A copy that would cross the limit is refused before anything is written.
  uint8_t big[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  smc.set_word(0x7FF8, 0);
  CHECK(!sram.copy_big_endian(0x7FF8, ConstByteView(big)));
  CHECK(mmio.write_count() == 0 && smc.word(0x7FF8) == 0);
  CHECK(sram.copy_big_endian(0x7FF0, ConstByteView(big)));
  CHECK(smc.word(0x7FFC) == 0x0D0E0F10);
  CHECK(!sram.copy_big_endian(0x101, ConstByteView(one)));
  CHECK(smc.bad_accesses() == 0);
}

void threads() {
  // Four threads each fill their own quarter word by word and read it back: with the address and data of one access under one lock,
  // no thread's data lands at another's address.
  drivertest::RegisterModel mmio("mmio", 0x10000);
  drivertest::FakeAmdEvergreenSmc smc(mmio, 0x8000);
  AmdEvergreenSmcSram sram(mmio, 0x8000);
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < 4; ++t) {
    workers.emplace_back([&sram, t] {
      const uint32_t base = t * 0x2000;
      for (uint32_t a = 0; a < 0x2000; a += 4) CHECK(sram.write(base + a, (t << 28) | a));
      for (uint32_t a = 0; a < 0x2000; a += 4) {
        uint32_t v = 0;
        CHECK(sram.read(base + a, &v) && v == ((t << 28) | a));
      }
    });
  }
  for (std::thread& w : workers) w.join();
  bool ok = true;
  for (uint32_t a = 0; a < 0x8000; a += 4) ok &= smc.word(a) == (((a / 0x2000) << 28) | (a % 0x2000));
  CHECK(ok);
  CHECK(smc.bad_accesses() == 0);
}

void whitelist() {
  const AmdEvergreenChip barts = chip(0x6738), cayman = chip(0x6718);
  for (const uint32_t reg : {0x8010u, 0x8014u, 0x8018u, 0x0E50u, 0x0EC4u, 0xD034u, 0xF6BCu}) {
    CHECK(read_register_allowed(barts, reg));
    CHECK(read_register_allowed(cayman, reg));
  }
  CHECK(read_register_allowed(cayman, 0xD834));
  CHECK(!read_register_allowed(barts, 0xD834));
  CHECK(!read_register_allowed(barts, 0x8000));
  CHECK(!read_register_allowed(cayman, 0x8011));
  CHECK(!read_register_allowed(cayman, 0));
}

}  // namespace

int main() {
  single_words();
  clearing();
  big_endian_copy();
  threads();
  whitelist();
  if (g_failed) {
    printf("AmdEvergreenWindowsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenWindowsTest: all passed\n");
  return 0;
}
