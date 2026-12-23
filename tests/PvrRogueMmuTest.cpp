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

// The PowerVR Rogue GPU MMU and firmware memory (PowerVrRogue/PvrRogueMmu): entry encodings of section 9, an address space walked by an independent
// three-level walker written here from the document (PC 32-bit entries, PD and PT 64-bit), the MMUCACHE flags each change needs, every failure of map
// (range, already mapped, memory running out at every allocation), the heaps, the firmware heap layout and firmware addresses of section 6, and the
// MIPS firmware page table.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueMmu.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The walker of a test: what the GPU's MMU does with the tables (section 9), reading host memory directly (the arena's addresses are host pointers).
uint32_t read32(uint64_t address) {
  uint32_t v;
  memcpy(&v, reinterpret_cast<const void*>(address), 4);
  return v;
}
uint64_t read64(uint64_t address) {
  uint64_t v;
  memcpy(&v, reinterpret_cast<const void*>(address), 8);
  return v;
}
// The physical address of a GPU virtual address, or ~0 if a level is invalid.
uint64_t walk(uint64_t catalogue, uint64_t va, uint64_t* pte = nullptr) {
  const uint32_t pce = read32(catalogue + ((va >> 30) & 0x3FF) * 4);
  if ((pce & 1) == 0 || (pce & 2) != 0) return ~uint64_t{0};
  const uint64_t pd = uint64_t(pce >> 4) << 12;   // bits 31:4 = PD address bits 39:12
  const uint64_t pde = read64(pd + ((va >> 21) & 0x1FF) * 8);
  if ((pde & 1) == 0 || ((pde >> 1) & 7) != 0) return ~uint64_t{0};   // valid, 4 KiB pages
  const uint64_t pt = pde & 0xFF'FFFF'F000ull;
  const uint64_t leaf = read64(pt + ((va >> 12) & 0x1FF) * 8);
  if (pte) *pte = leaf;
  if ((leaf & 1) == 0) return ~uint64_t{0};
  return (leaf & 0xFF'FFFF'F000ull) | (va & 0xFFF);
}

void test_entries() {
  CHECK(pc_entry(0x12'3456'7000ull) == ((0x1234567u << 4) | 1));
  CHECK(pc_entry_directory(pc_entry(0xFF'FFFF'F000ull)) == 0xFF'FFFF'F000ull);
  CHECK(pd_entry(0x8'0000'1000ull) == (0x8'0000'1000ull | 1));
  CHECK(pd_entry(0x1000, PageSize::Size64K) == (0x1000 | (2 << 1) | 1));
  CHECK(pt_entry(0xAB'CDEF'1000ull, kPteSlcBypass | kPtePmMetaProtect) == (0xAB'CDEF'1000ull | (1ull << 3) | (1ull << 62) | 1));
  CHECK(pt_entry(0x1234, ~uint64_t{0}) == (0x1000 | kPteCallerFlags | 1));   // only the caller flags; PM source, pending and VP bits stay 0
  CHECK(kMmuCacheTlb == 0x18 && kMmuCacheInterrupt == 0x4000000);

  CHECK(heap_of(0x80'0000'0000, 4096).value_or(HeapId::Count) == HeapId::General);
  CHECK(heap_of(0x80'0000'0000 + (128ull << 30) - 4096, 4096).value_or(HeapId::Count) == HeapId::General);
  CHECK(!heap_of(0x80'0000'0000 + (128ull << 30) - 4096, 8192).has_value());   // runs past the heap
  CHECK(heap_of(0xDA'0000'0000, 4096).value_or(HeapId::Count) == HeapId::PdsCodeData);
  CHECK(heap_of(0xDB'F000'0000, 4096).value_or(HeapId::Count) == HeapId::Rgnhdr);
  CHECK(heap_of(0xE0'0000'0000, 4096).value_or(HeapId::Count) == HeapId::UscCode);
  CHECK(heap_of(0xE4'0000'0000, 4096).value_or(HeapId::Count) == HeapId::TransferFrag);
  CHECK(heap_of(0xF2'0000'0000, 2 << 20).value_or(HeapId::Count) == HeapId::VisTest);
  CHECK(!heap_of(kFirmwareHeapBase, 4096).has_value());
  CHECK(!heap_of(0, 4096).has_value());
}

void test_address_space() {
  drivertest::DmaArena arena;
  const uint64_t start_device = arena.live_device_allocations();
  {
    PvrRogueAddressSpace space(arena);
    CHECK(space.map(0x80'0000'0000, 0x1000, 4096, 0) == PvrRogueAddressSpace::Result::NotReady);
    CHECK(space.initialize(false));
    CHECK(space.ready() && (space.catalogue_physical() & 0xFFF) == 0);
    hardware::driver::DmaBuffer backing;
    CHECK(backing.allocate(arena, 64 * 4096));
    const uint64_t phys = backing.bus();

    // Three pages straddling a 2 MiB boundary: one directory, two page tables.
    const uint64_t va = 0x80'0000'0000ull + (2 << 20) - 4096;
    CHECK(space.map(va, phys, 3 * 4096, kPteSlcBypass) == PvrRogueAddressSpace::Result::Done);
    CHECK(space.table_count() == 3);
    CHECK(space.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt | kMmuCachePd | kMmuCachePc));
    CHECK(space.take_flush_flags() == 0);
    for (int i = 0; i < 3; ++i) {
      uint64_t leaf = 0;
      CHECK(walk(space.catalogue_physical(), va + 4096ull * i + 0x123, &leaf) == phys + 4096ull * i + 0x123);
      CHECK(leaf == (phys + 4096ull * i) + kPteSlcBypass + 1);
      CHECK(space.translate(va + 4096ull * i + 8).value_or(0) == phys + 4096ull * i + 8);
    }
    CHECK(walk(space.catalogue_physical(), va - 4096) == ~uint64_t{0});
    CHECK(!space.translate(va - 4096).has_value());

    // A page next to them in an existing table: only the PT level changed.
    CHECK(space.map(va + 3 * 4096, phys + 3 * 4096, 4096, kPtePmMetaProtect) == PvrRogueAddressSpace::Result::Done);
    CHECK(space.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt));
    CHECK(space.entry(va + 3 * 4096) == (phys + 3 * 4096 + kPtePmMetaProtect + 1));
    // A new 2 MiB region in the same 1 GiB: PD as well.
    CHECK(space.map(0x80'0040'0000ull, phys, 4096, 0) == PvrRogueAddressSpace::Result::Done);
    CHECK(space.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt | kMmuCachePd));
    // Another 1 GiB: PC too; the last page of the address space works.
    CHECK(space.map(kGpuAddressLimit - 4096, phys, 4096, 0) == PvrRogueAddressSpace::Result::Done);
    CHECK(space.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt | kMmuCachePd | kMmuCachePc));
    CHECK(walk(space.catalogue_physical(), kGpuAddressLimit - 1) == phys + 0xFFF);

    // Failures change nothing.
    CHECK(space.map(va + 4096, phys, 4096, 0) == PvrRogueAddressSpace::Result::AlreadyMapped);
    CHECK(space.map(va - 4096, phys, 2 * 4096, 0) == PvrRogueAddressSpace::Result::AlreadyMapped);
    CHECK(!space.translate(va - 4096).has_value());
    CHECK(space.map(va + 1, phys, 4096, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.map(va - 8192, phys + 1, 4096, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.map(va - 8192, phys, 0, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.map(va - 8192, phys, 100, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.map(kGpuAddressLimit, phys, 4096, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.map(kGpuAddressLimit - 4096, phys, 8192, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.map(0x90'0000'0000ull, kGpuAddressLimit, 4096, 0) == PvrRogueAddressSpace::Result::BadRange);
    CHECK(space.take_flush_flags() == 0);

    // Unmap: whole pages only, all of them mapped.
    CHECK(!space.unmap(va - 4096, 2 * 4096));
    CHECK(space.translate(va).has_value());
    CHECK(!space.unmap(va, 100));
    CHECK(space.unmap(va, 2 * 4096));
    CHECK(!space.translate(va).has_value() && !space.translate(va + 4096).has_value() && space.translate(va + 2 * 4096).has_value());
    CHECK(walk(space.catalogue_physical(), va) == ~uint64_t{0});
    CHECK(space.take_flush_flags() == (kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt));
    CHECK(space.map(va, phys + 8 * 4096, 4096, 0) == PvrRogueAddressSpace::Result::Done);   // the emptied slot can be used again
    CHECK(space.translate(va).value_or(0) == phys + 8 * 4096);
    space.shutdown();
    CHECK(!space.ready() && space.map(va, phys, 4096, 0) == PvrRogueAddressSpace::Result::NotReady);
  }
  CHECK(arena.live_device_allocations() == start_device);

  // Memory running out at every allocation of a map that needs two directories and two page tables: nothing stays mapped, nothing leaks.
  const uint64_t start_heap = arena.live_heap_allocations();
  for (uint32_t n = 0;; ++n) {
    PvrRogueAddressSpace space(arena);
    if (!space.initialize(true)) {
      arena.clear_failures();
      continue;
    }
    hardware::driver::DmaBuffer backing;
    CHECK(backing.allocate(arena, 4 * 4096));
    const uint64_t va = 0x80'4000'0000ull - 2 * 4096;   // the last two pages of one GiB and the first two of the next
    arena.fail_after(n);
    const PvrRogueAddressSpace::Result result = space.map(va, backing.bus(), 4 * 4096, 0);
    arena.clear_failures();
    if (result == PvrRogueAddressSpace::Result::Done) {
      CHECK(n >= 4);
      for (int i = 0; i < 4; ++i) CHECK(walk(space.catalogue_physical(), va + 4096ull * i) == backing.bus() + 4096ull * i);
      break;
    }
    CHECK(result == PvrRogueAddressSpace::Result::OutOfMemory);
    for (int i = 0; i < 4; ++i) CHECK(!space.translate(va + 4096ull * i).has_value());
    // The same call succeeds once memory is back.
    CHECK(space.map(va, backing.bus(), 4 * 4096, 0) == PvrRogueAddressSpace::Result::Done);
    if (n > 64) break;
  }
  CHECK(arena.live_device_allocations() == start_device && arena.live_heap_allocations() == start_heap);
  // initialize() itself out of memory.
  {
    PvrRogueAddressSpace space(arena);
    arena.fail_after(0);
    CHECK(!space.initialize(false) && !space.ready());
    arena.clear_failures();
  }
}

void test_firmware_heap() {
  FirmwareHeapLayout meta, riscv, mips;
  CHECK(firmware_heap_layout(FirmwareProcessor::Meta, &meta) && meta.size == 32u << 20 && meta.log2_size == 25 && meta.reserved == 0);
  CHECK(meta.config_area == (32u << 20) - 192 * 1024 && meta.general_end == meta.config_area);
  CHECK(firmware_heap_layout(FirmwareProcessor::RiscV, &riscv) && riscv.size == 32u << 20);
  CHECK(firmware_heap_layout(FirmwareProcessor::Mips, &mips) && mips.size == 16u << 20 && mips.log2_size == 24 && mips.reserved == 1u << 20);
  CHECK(mips.config_area == (16u << 20) - 192 * 1024 && mips.general_end == (15u << 20));
  FirmwareHeapLayout none;
  CHECK(!firmware_heap_layout(FirmwareProcessor::None, &none));

  CHECK(firmware_address(meta, 0x1000, true) == 0x10001000u);
  CHECK(firmware_address(meta, 0x1000, false) == 0xF0001000u);
  CHECK(firmware_address(riscv, 0x1000, false) == 0xD0001000u);
  CHECK(firmware_address(riscv, 0x1000, true) == 0x60001000u);
  CHECK(firmware_address(mips, 0x1000, false) == 0xC0001000u && firmware_address(mips, 0x1000, true) == 0xC0001000u);
  CHECK(firmware_address(mips, (16u << 20) + 0x2000, false) == 0xC0002000u);   // masked with the heap size
  CHECK(firmware_address(none, 0x1000, false) == 0);
  CHECK(firmware_gpu_address(0x1000) == 0xE1'C000'1000ull);
}

void test_mips_page_table() {
  CHECK(mips_entry(0x8'1234'5000ull, true, 36) == ((((0x8'1234'5000ull >> 12) << 6) & 0x3FFFFFC0u) | (1u << 3) | 7));
  CHECK(mips_entry(0x8'1234'5000ull, false, 36) == ((((0x8'1234'5000ull >> 12) << 6) & 0x3FFFFFC0u) | (2u << 3) | 7));
  CHECK(mips_entry(0x1234'5000ull, true, 32) == ((((0x1234'5000ull >> 12) << 6) & 0x03FFFFC0u) | (3u << 3) | 7));

  drivertest::DmaArena arena;
  PvrRogueMipsPageTable table;
  CHECK(!table.map(0xC0001000u, 0x1000, 4096, false));   // not initialized
  CHECK(table.initialize(arena, 24, 36));
  CHECK(table.page_count() == 4 && table.page_physical(3) != 0 && table.page_physical(4) == 0);
  CHECK(table.map(0xC0003000u, 0x8'1234'5000ull, 2 * 4096, true));
  CHECK(table.entry(0xC0003000u) == mips_entry(0x8'1234'5000ull, true, 36) && table.entry(0xC0004000u) == mips_entry(0x8'1234'6000ull, true, 36));
  // Entry index = (address & heap mask) >> 12: page 1, index 0 for heap offset 4 MiB; the walker reads it straight from the second page.
  CHECK(table.map(0xC0400000u, 0x9'0000'0000ull, 4096, false));
  CHECK(read32(table.page_physical(1)) == mips_entry(0x9'0000'0000ull, false, 36));
  CHECK(read32(table.page_physical(0) + 3 * 4) == mips_entry(0x8'1234'5000ull, true, 36));
  CHECK(!table.map(0xC0005000u, 0, 4096, false));                       // physical page 0 is refused
  CHECK(!table.map(0xC0005000u, 0x10'0000'0000ull, 4096, false));       // beyond a 36-bit bus
  CHECK(!table.map(0xC0005001u, 0x1000, 4096, false));
  CHECK(!table.map(0xC0FFF000u, 0x1000, 2 * 4096, false));              // past the end of the heap
  CHECK(table.unmap(0xC0003000u, 4096) && table.entry(0xC0003000u) == 0 && table.entry(0xC0004000u) != 0);
  CHECK(!table.unmap(0xC0003000u, 0));
  table.shutdown();
  CHECK(table.page_count() == 0 && arena.live_device_allocations() == 0);
  // A 32-bit bus: tables below 4 GiB, PFN mask 0x03FFFFC0.
  CHECK(table.initialize(arena, 24, 32));
  CHECK(!table.map(0xC0001000u, 0x1'0000'0000ull, 4096, true));
  CHECK(table.map(0xC0001000u, 0xFFFF'F000ull, 4096, true) && table.entry(0xC0001000u) == mips_entry(0xFFFF'F000ull, true, 32));
  // Allocation failure at each of the four pages: nothing kept.
  for (uint32_t n = 0; n < 4; ++n) {
    PvrRogueMipsPageTable failing;
    arena.fail_after(n, true);
    CHECK(!failing.initialize(arena, 24, 36) && failing.page_count() == 0);
    arena.clear_failures();
  }
  CHECK(!table.initialize(arena, 30, 36) && !table.initialize(arena, 11, 36));
  table.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_entries();
  test_address_space();
  test_firmware_heap();
  test_mips_page_table();
  if (g_failed) {
    printf("PvrRogueMmuTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueMmuTest: all passed\n");
  return 0;
}
