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

// Finding IOMMUs in the ACPI tables and turning their translation off (Hardware/Iommu/DmaRemapping): the blocks of IVRS and DMAR, one unit described
// several times, a full list, every truncation and bit flip of both tables; then both kinds of unit in plain memory that stands in for registers.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include <vector>
#include "Hardware/Iommu/DmaRemapping.hpp"

using namespace hardware;
using Kind = DmaRemappingUnit::Kind;

void bounds_violation(const char* what, uint64_t index, uint64_t size) {
  fprintf(stderr, "BOUNDS VIOLATION: %s (index %llu, size %llu)\n", what, (unsigned long long)index, (unsigned long long)size);
  abort();
}

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put(Bytes& b, uint64_t value, int size) {
  for (int i = 0; i < size; ++i) b.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

void amd_block(Bytes& b, uint8_t type, uint16_t length, uint64_t base) {
  put(b, type, 1); put(b, 0xB0, 1); put(b, length, 2); put(b, 0x0002, 2); put(b, 0x40, 2); put(b, base, 8);
  for (int i = 16; i < length; ++i) b.push_back(0xAA);
}
void intel_block(Bytes& b, uint16_t type, uint16_t length, uint64_t base) {
  put(b, type, 2); put(b, length, 2); put(b, 1, 4); put(b, base, 8);
  for (int i = 16; i < length; ++i) b.push_back(0xAA);
}

void test_tables() {
  Bytes ivrs(48), dmar(48);
  amd_block(ivrs, 0x10, 32, 0xFD200000);
  amd_block(ivrs, 0x11, 40, 0xFD200000);   // the same unit again
  amd_block(ivrs, 0x20, 32, 0x12345000);   // a memory definition: not a unit
  amd_block(ivrs, 0x40, 48, 0x2'FD300000ull);
  intel_block(dmar, 1, 24, 0x77000000);    // reserved memory: not a unit
  intel_block(dmar, 0, 24, 0xFED90000);
  intel_block(dmar, 0, 16, 0);             // no address
  DmaRemappingUnit units[4];
  CHECK(find_dma_remapping_units(view(ivrs), view(dmar), units) == 3);
  CHECK(units[0].kind == Kind::AmdVi && units[0].base == 0xFD200000);
  CHECK(units[1].kind == Kind::AmdVi && units[1].base == 0x2'FD300000ull);
  CHECK(units[2].kind == Kind::VtD && units[2].base == 0xFED90000);
  CHECK(find_dma_remapping_units(view(ivrs), view(dmar), ArrayView<DmaRemappingUnit>(units, 1)) == 1);
  CHECK(find_dma_remapping_units(ConstByteView(), ConstByteView(), units) == 0);

  Bytes loop(48);
  put(loop, 0x10, 1); put(loop, 0, 1); put(loop, 0, 2);   // a length of 0 must not be walked for ever
  CHECK(find_dma_remapping_units(view(loop), view(loop), units) == 0);

  for (const Bytes* table : {&ivrs, &dmar}) {
    for (size_t n = 0; n <= table->size(); ++n) {
      const Bytes cut(table->begin(), table->begin() + static_cast<long>(n));
      CHECK(find_dma_remapping_units(view(cut), ConstByteView(), units) <= 4 && find_dma_remapping_units(ConstByteView(), view(cut), units) <= 4);
    }
    for (size_t bit = 0; bit < table->size() * 8; ++bit) {
      Bytes flipped = *table;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(find_dma_remapping_units(view(flipped), ConstByteView(), units) <= 4 && find_dma_remapping_units(ConstByteView(), view(flipped), units) <= 4);
    }
  }
}

struct Registers {
  alignas(8) uint32_t words[kDmaRemappingRegisterBytes / 4] = {};
  MmioRegion region() { return MmioRegion(reinterpret_cast<uint64_t>(words), sizeof(words)); }
  uint32_t load(uint32_t offset) { return __atomic_load_n(&words[offset / 4], __ATOMIC_SEQ_CST); }
  void store(uint32_t offset, uint32_t value) { __atomic_store_n(&words[offset / 4], value, __ATOMIC_SEQ_CST); }
};

void test_amd() {
  static Registers r;
  r.store(0x18, 0x1004);   // the command buffer and the event log run, translation does not
  CHECK(turn_off_dma_remapping(Kind::AmdVi, r.region()) == DmaRemappingOutcome::WasOff && r.load(0x18) == 0x1004);
  CHECK(!dma_remapping_on(Kind::AmdVi, r.region()));
  r.store(0x18, 0x1005);
  CHECK(dma_remapping_on(Kind::AmdVi, r.region()));
  CHECK(turn_off_dma_remapping(Kind::AmdVi, r.region()) == DmaRemappingOutcome::TurnedOff && r.load(0x18) == 0x1004);
}

void test_intel() {
  static Registers r;
  r.store(0x1C, 1u << 30);
  CHECK(!dma_remapping_on(Kind::VtD, r.region()));
  r.store(0x64, 1u << 31);
  CHECK(dma_remapping_on(Kind::VtD, r.region()));
  r.store(0x64, 0);
  CHECK(turn_off_dma_remapping(Kind::VtD, r.region()) == DmaRemappingOutcome::WasOff && r.load(0x18) == 0);
  // Translation, the root table pointer (a one-shot bit) and queued invalidation on: the command keeps the last only. Nothing answers here: stuck.
  r.store(0x1C, (1u << 31) | (1u << 30) | (1u << 26));
  CHECK(turn_off_dma_remapping(Kind::VtD, r.region()) == DmaRemappingOutcome::Stuck && r.load(0x18) == (1u << 26));
  // With a unit that answers.
  r.store(0x18, 0xFFFFFFFF);
  r.store(0x64, (1u << 31) | 1u);
  std::atomic<bool> end{false};
  std::thread unit([&] {
    while (!end) {
      if (!(r.load(0x18) & (1u << 31))) r.store(0x1C, r.load(0x18));
      if (!(r.load(0x64) & (1u << 31))) r.store(0x64, 0);
      std::this_thread::yield();
    }
  });
  const DmaRemappingOutcome outcome = turn_off_dma_remapping(Kind::VtD, r.region());
  end = true;
  unit.join();
  CHECK(outcome == DmaRemappingOutcome::TurnedOff && !(r.load(0x1C) & (1u << 31)) && r.load(0x64) == 0);
}

}  // namespace

int main() {
  test_tables();
  test_amd();
  test_intel();
  printf(g_failed ? "DmaRemappingTest: %d FAILED\n" : "DmaRemappingTest: passed\n", g_failed);
  return g_failed != 0;
}
