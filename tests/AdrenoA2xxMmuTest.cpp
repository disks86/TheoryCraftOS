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

// Host test of the A2xx MH MMU (docs/Hardware/Qualcomm/AdrenoA2xx.md 5, 7 steps 6-10, 9): the window and table sizes, the entry format, the
// MH_MMU_CONFIG value, page-fault decoding, map and unmap with every refused range (nothing changes on failure), the invalidate after every
// change, the allocator over the window, out-of-memory paths, and four threads mapping and unmapping at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxMmu.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct CountingInvalidate final : IMmuInvalidate {
  std::atomic<uint32_t> count{0};
  void invalidate_tlb() override { ++count; }
};

void test_constants() {
  CHECK_EQ(kMmuVaRange, 0x01000FFFu);
  CHECK_EQ(kVaEnd - 1, 0x10FEFFFFu);
  CHECK_EQ(kPageEntries, 65520);
  CHECK_EQ(kTableAllocationBytes, 262080 + 32);
  CHECK_EQ(mmu_config(ClientBehaviour::TranslateRange), 0x01555551u);
  CHECK_EQ(mmu_config(ClientBehaviour::TranslateFault), 0x02AAAAA1u);
  CHECK_EQ(mmu_config(ClientBehaviour::Never), 1u);
  CHECK_EQ(page_entry(0x12345678u, Access::ReadWrite), 0x12345003u);
  CHECK_EQ(page_entry(0x12345000u, Access::Read), 0x12345002u);
  CHECK_EQ(page_entry(0x12345000u, Access::Write), 0x12345001u);
  CHECK(!entry_valid(0x12345000u) && entry_valid(1) && entry_valid(2));
  CHECK_EQ(page_index(0x01000000u), 0);
  CHECK_EQ(page_index(0x10FEF000u), 65519);
  CHECK(!in_window(0x00FFFFFFu) && in_window(0x01000000u) && in_window(0x10FEFFFFu) && !in_window(0x10FF0000u));
  const PageFault fault = decode_page_fault(0x01234F72u);
  CHECK_EQ(fault.address, 0x01234000u);
  CHECK(fault.write);
  CHECK_EQ(fault.axi_id, 7);
  CHECK(!decode_page_fault(0x01234000u).write);
}

void test_table(DmaArena& arena) {
  AdrenoA2xxPageTable table;
  CHECK(table.map(kVaBase, 0x1000, kPageBytes, Access::ReadWrite) == MapStatus::NotReady);
  CHECK(table.initialize(arena));
  CHECK(table.ready());
  CHECK_EQ(table.base() % kPageBytes, 0);
  CHECK_EQ(table.tran_error(), table.base() + 262080u);
  CHECK_EQ(table.tran_error() % 32, 0);
  for (uint32_t a = kVaBase; a < kVaEnd; a += 0x100000) CHECK_EQ(table.entry(a), 0);   // zeroed
  // Map three pages.
  CHECK(table.map(0x01002000u, 0x80000000u, 3 * kPageBytes, Access::ReadWrite) == MapStatus::Done);
  CHECK_EQ(table.mapped_pages(), 3);
  CHECK_EQ(table.entry(0x01002000u), 0x80000003u);
  CHECK_EQ(table.entry(0x01003FFFu), 0x80001003u);
  CHECK_EQ(table.entry(0x01004000u), 0x80002003u);
  CHECK_EQ(table.entry(0x01005000u), 0);
  CHECK_EQ(*table.translate(0x01003ABCu), 0x80001ABCu);
  CHECK(!table.translate(0x01005000u));
  CHECK(!table.translate(0x00FFF000u));
  // The table entry bytes are little-endian at index * 4.
  // Refused ranges change nothing.
  CHECK(table.map(0x01003000u, 0x90000000u, kPageBytes, Access::Read) == MapStatus::AlreadyMapped);
  CHECK(table.map(0x01000000u, 0x90000000u, 6 * kPageBytes, Access::Read) == MapStatus::AlreadyMapped);
  CHECK_EQ(table.entry(0x01000000u), 0);   // the first pages were not written before the overlap was found
  CHECK(table.map(0x01000001u, 0x90000000u, kPageBytes, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x01000000u, 0x90000001u, kPageBytes, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x01000000u, 0x90000000u, 100, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x01000000u, 0x90000000u, 0, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x00FFF000u, 0x90000000u, kPageBytes, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x10FEF000u, 0x90000000u, 2 * kPageBytes, Access::Read) == MapStatus::BadRange);   // runs past the window
  CHECK(table.map(0x10FEF000u, 0x100000000ull, kPageBytes, Access::Read) == MapStatus::BadRange);    // physical above 4 GiB
  CHECK(table.map(0x10FEF000u, 0xFFFFF000ull, 2 * kPageBytes, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x01000000u, 0, ~uint64_t{0} & ~uint64_t{0xFFF}, Access::Read) == MapStatus::BadRange);
  CHECK(table.map(0x10FEF000u, 0xFFFFF000ull, kPageBytes, Access::Read) == MapStatus::Done);   // the last page of both
  CHECK_EQ(table.entry(0x10FEF000u), 0xFFFFF002u);
  CHECK_EQ(table.mapped_pages(), 4);
  // Unmap.
  CHECK(table.unmap(0x01002000u, 4 * kPageBytes) == MapStatus::NotMapped);
  CHECK_EQ(table.entry(0x01002000u), 0x80000003u);
  CHECK(table.unmap(0x01002000u, 3 * kPageBytes) == MapStatus::Done);
  CHECK_EQ(table.entry(0x01002000u), 0);
  CHECK(table.unmap(0x01002000u, kPageBytes) == MapStatus::NotMapped);
  CHECK(table.unmap(0x01002001u, kPageBytes) == MapStatus::BadRange);
  CHECK(table.unmap(0x10FEF000u, kPageBytes) == MapStatus::Done);
  CHECK_EQ(table.mapped_pages(), 0);
  table.shutdown();
  CHECK(!table.ready());
  CHECK_EQ(table.entry(0x01002000u), 0);
  // Out of memory.
  arena.fail_after(0);
  CHECK(!table.initialize(arena));
  arena.clear_failures();
}

void test_address_space(DmaArena& arena) {
  CountingInvalidate invalidate;
  AdrenoA2xxAddressSpace space;
  uint32_t address = 0;
  CHECK(space.map(0x80000000u, kPageBytes, Access::ReadWrite, &address) == MapStatus::NotReady);
  CHECK(space.initialize(arena, &invalidate));
  CHECK(space.map(0x80000000u, 100, Access::ReadWrite, &address) == MapStatus::Done);   // rounded up to a page
  CHECK_EQ(address, kVaBase);
  CHECK_EQ(invalidate.count.load(), 1);
  uint32_t second = 0;
  CHECK(space.map(0x80100000u, 3 * kPageBytes, Access::Read, &second) == MapStatus::Done);
  CHECK_EQ(second, kVaBase + kPageBytes);
  CHECK_EQ(*space.translate(second + 0x2010), 0x80102010u);
  CHECK_EQ(invalidate.count.load(), 2);
  // Failures do not invalidate and give the address back.
  uint32_t bad = 0;
  CHECK(space.map(0x80000001u, kPageBytes, Access::Read, &bad) == MapStatus::BadRange);
  CHECK(space.map(0x80000000u, 0, Access::Read, &bad) == MapStatus::BadRange);
  CHECK(space.map(0x80000000u, uint64_t{kVaBytes} + 1, Access::Read, &bad) == MapStatus::BadRange);
  CHECK_EQ(invalidate.count.load(), 2);
  CHECK(space.unmap(second + kPageBytes) == MapStatus::NotMapped);   // not the start of an allocation
  CHECK(space.unmap(0x00100000u) == MapStatus::NotMapped);
  CHECK(space.unmap(second) == MapStatus::Done);
  CHECK_EQ(invalidate.count.load(), 3);
  CHECK(!space.translate(second));
  CHECK(space.unmap(second) == MapStatus::NotMapped);
  // The freed range is reused.
  uint32_t again = 0;
  CHECK(space.map(0x80200000u, kPageBytes, Access::Read, &again) == MapStatus::Done);
  CHECK_EQ(again, second);
  // The whole window minus what is used, then no space.
  uint32_t big = 0;
  CHECK(space.map(0x0u, kVaBytes, Access::Read, &big) == MapStatus::NoSpace);   // two pages are in use
  CHECK(space.unmap(address) == MapStatus::Done);
  CHECK(space.unmap(again) == MapStatus::Done);
  CHECK(space.map(0x0u, kVaBytes, Access::Read, &big) == MapStatus::Done);
  CHECK_EQ(big, kVaBase);
  uint32_t none = 0;
  CHECK(space.map(0x0u, kPageBytes, Access::Read, &none) == MapStatus::NoSpace);
  CHECK(space.unmap(big) == MapStatus::Done);
  CHECK_EQ(space.table().mapped_pages(), 0);
  space.shutdown();
  CHECK(!space.ready());
  CHECK(space.unmap(big) == MapStatus::NotReady);
  // Out of memory: the Space object or the table.
  arena.fail_after(0);
  CHECK(!space.initialize(arena, &invalidate));
  arena.clear_failures();
  arena.fail_after(1);
  CHECK(!space.initialize(arena, &invalidate));
  arena.clear_failures();
  CHECK(!space.ready());
}

void test_threads(DmaArena& arena) {
  CountingInvalidate invalidate;
  AdrenoA2xxAddressSpace space;
  CHECK(space.initialize(arena, &invalidate));
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 300; ++i) {
        const uint64_t physical = 0x40000000ull + (uint64_t{t} << 24) + uint64_t{i} * kPageBytes * 4;
        uint32_t address = 0;
        if (space.map(physical, kPageBytes * (1 + i % 4), Access::ReadWrite, &address) != MapStatus::Done) {
          ++failures;
          continue;
        }
        const Optional<uint64_t> back = space.translate(address + 8);
        if (!back || *back != physical + 8) ++failures;
        if (space.unmap(address) != MapStatus::Done) ++failures;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(invalidate.count.load(), 4 * 300 * 2);
  CHECK_EQ(space.table().mapped_pages(), 0);
  space.shutdown();
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_constants();
  test_table(arena);
  test_address_space(arena);
  test_threads(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA2xxMmuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxMmuTest: all passed\n");
  return 0;
}
