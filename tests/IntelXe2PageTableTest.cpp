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
// Per-process page tables (Xe2Xe3.md 9.3), the page-reclaim list and its pool (9.4.1), the cached page-table choice (9.4.2) and the
// access-counter descriptor (9.4.3). The tables the driver builds are read back by the walker model of
// tests/FakeIntelXe2PageWalker.hpp, written from the document; entry values are worked out here from the bit table of 9.3.
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelXe2PageWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2AccessCounter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageReclaim.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageTable.hpp"

using namespace hardware::intel_xe2;
using drivertest::DmaArena;
using drivertest::Xe2Walk;
using drivertest::xe2_walk;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kKiB = 1024, kMiB = 1024 * kKiB, kGiB = 1024 * kMiB;
constexpr uint64_t kPhys = 0x4000000000ull;   // 256 GiB: memory the walker never reads (only the tables are read)

Xe2PtOptions options(bool scratch = true) {
  Xe2PtOptions o;
  o.scratch = scratch;
  o.table_pat_index = 3;   // uncached (9.5)
  o.null_pat_index = 0;
  return o;
}

Xe2PteFlags flags(uint8_t pat = 0, bool device = false) {
  Xe2PteFlags f;
  f.pat_index = pat;
  f.device_memory = device;
  return f;
}

void test_encoders() {
  // Level 0, PAT 5 (bits 0 and 2): bits 3 and 7; local memory bit 11.
  CHECK(pte_leaf(0x123456789000ull, 0, flags(5, true)) == (0x123456789000ull | 0x1 | 0x2 | 0x8 | 0x80 | 0x800));
  // PAT 31 at level 0: bits 3, 4, 7, 62, 61; at level 1: bit 12 instead of 7, plus the huge bit 7.
  CHECK(pte_leaf(0x1000, 0, flags(31)) == (0x1000ull | 0x3 | 0x18 | 0x80 | (1ull << 62) | (1ull << 61)));
  CHECK(pte_leaf(0x40000000ull, 1, flags(31)) == (0x40000000ull | 0x3 | 0x18 | 0x1000 | 0x80 | (1ull << 62) | (1ull << 61)));
  CHECK(pte_leaf(0x40000000ull, 2, flags(4)) == (0x40000000ull | 0x3 | 0x1000 | 0x80));
  // The address is masked to the page size; read-only, atomics.
  Xe2PteFlags ro = flags(0);
  ro.writable = false;
  ro.atomic = true;
  CHECK(pte_leaf(0x40123000ull, 1, ro) == (0x40000000ull | 0x1 | 0x400 | 0x80));
  CHECK(pte_leaf(0xFFFF000000000FFFull, 0, flags(0)) == (0x0000000000000003ull | 0x000F000000000000ull));
  // Table entries: PAT bits 0 and 1 only, bit 6 for a compact table.
  CHECK(pte_table(0x7000, 3, false) == 0x701B && pte_table(0x7000, 31, true) == 0x705B);
  // Null entries.
  CHECK(pte_null(0, 0) == 0x203 && pte_null(1, 0) == 0x283 && pte_null(2, 4) == 0x1283);
  // Decoders.
  for (uint32_t pat = 0; pat < 32; ++pat) {
    for (uint32_t level = 0; level < 3; ++level) CHECK(pte_pat_index(pte_leaf(1ull << 30, level, flags(static_cast<uint8_t>(pat))), level) == pat);
  }
  CHECK(pte_address(pte_leaf(0x40200000ull, 1, flags()), 1) == 0x40200000ull && pte_address(0x7FFFFF, 0) == 0x7FF000);
}

void test_initialize() {
  DmaArena arena;
  {
    IntelXe2PageTable pt(arena);
    Xe2PteFlags f;
    CHECK(pt.map(0, kPhys, 4096, f) == PtStatus::NotReady && pt.unmap(0, 4096) == PtStatus::NotReady);
    CHECK(pt.initialize(options()) == PtStatus::Ok);
    CHECK(pt.table_count() == 3 && arena.live_device_allocations() == 3);
    // Unmapped addresses reach a null entry through the scratch tables.
    Xe2Walk w = xe2_walk(arena, pt.root(), 0x123456789000ull);
    CHECK(w.kind == Xe2Walk::Null && w.level == 2 && w.page_bytes == kGiB);
    CHECK(pt.empty_entry(0) == 0x203 && pt.empty_entry(1) == 0x283 && pt.empty_entry(2) == 0x283);
    CHECK((pt.empty_entry(3) & 0x1F) == 0x1B && (pt.empty_entry(4) & 0x1F) == 0x1B);
    CHECK(!pt.translate(0x1000).has_value() && !pt.lookup(0x1000).mapped && pt.lookup(0x1000).null);
    // Again: the old tables are given back.
    CHECK(pt.initialize(options(false)) == PtStatus::Ok);
    CHECK(pt.table_count() == 1 && arena.live_device_allocations() == 1);
    w = xe2_walk(arena, pt.root(), 0x1000);
    CHECK(w.kind == Xe2Walk::Fault && w.level == 4);
    Xe2PtOptions bad = options();
    bad.va_bits = 39;
    CHECK(pt.initialize(bad) == PtStatus::BadRange && !pt.ready());
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  // Memory running out at every allocation of initialize().
  for (uint32_t n = 0;; ++n) {
    IntelXe2PageTable pt(arena);
    arena.fail_after(n);
    const PtStatus status = pt.initialize(options());
    arena.clear_failures();
    if (status == PtStatus::Ok) {
      CHECK(n >= 4);
      break;
    }
    CHECK(status == PtStatus::OutOfMemory && !pt.ready() && arena.live_device_allocations() == 0);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_page_sizes() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  CHECK(pt.initialize(options()) == PtStatus::Ok);
  // A 4 KiB page: four new tables (levels 3 to 0).
  CHECK(pt.map(0x10000000, kPhys + 0x5000, 4096, flags(2)) == PtStatus::Ok);
  CHECK(pt.table_count() == 7);
  Xe2Walk w = xe2_walk(arena, pt.root(), 0x10000123);
  CHECK(w.kind == Xe2Walk::Page && w.level == 0 && w.physical == kPhys + 0x5123 && w.entry == pte_leaf(kPhys + 0x5000, 0, flags(2)));
  CHECK(pt.translate(0x10000123).value() == kPhys + 0x5123);
  // The neighbours stay null (the new level-0 table was filled with null entries).
  CHECK(xe2_walk(arena, pt.root(), 0x10001000).kind == Xe2Walk::Null && !pt.lookup(0x10001000).mapped);
  // 2 MiB: a level-1 leaf.
  CHECK(pt.map(0x40000000, kPhys + 2 * kMiB, 2 * kMiB, flags()) == PtStatus::Ok);
  w = xe2_walk(arena, pt.root(), 0x40000000 + 0x12345);
  CHECK(w.kind == Xe2Walk::Page && w.level == 1 && w.page_bytes == 2 * kMiB && w.physical == kPhys + 2 * kMiB + 0x12345);
  // 1 GiB: a level-2 leaf; with 2 MiB as the largest, 512 level-1 leaves.
  CHECK(pt.map(0x80000000, kPhys + kGiB, kGiB, flags()) == PtStatus::Ok);
  w = xe2_walk(arena, pt.root(), 0x80000000 + 0x3456789);
  CHECK(w.kind == Xe2Walk::Page && w.level == 2 && w.physical == kPhys + kGiB + 0x3456789);
  CHECK(pt.map(0x100000000ull, kPhys + 2 * kGiB, kGiB, flags(), Xe2PageSize::Size2M) == PtStatus::Ok);
  w = xe2_walk(arena, pt.root(), 0x100000000ull + kGiB - 1);
  CHECK(w.kind == Xe2Walk::Page && w.level == 1 && w.physical == kPhys + 3 * kGiB - 1);
  // Mixed: 4 KiB head, 2 MiB middle, 4 KiB tail, with memory aligned like the addresses.
  CHECK(pt.map(0x200000000ull - 8192, kPhys + 8 * kGiB - 8192, 2 * kMiB + 16384, flags()) == PtStatus::Ok);
  CHECK(xe2_walk(arena, pt.root(), 0x200000000ull - 4096).level == 0);
  CHECK(xe2_walk(arena, pt.root(), 0x200000000ull).level == 1);
  w = xe2_walk(arena, pt.root(), 0x200000000ull + 2 * kMiB + 4096);
  CHECK(w.level == 0 && w.physical == kPhys + 8 * kGiB + 2 * kMiB + 4096);
  // Memory not aligned like the address: no huge page.
  CHECK(pt.map(0x300000000ull, kPhys + 0x1000, 2 * kMiB, flags()) == PtStatus::Ok);
  CHECK(xe2_walk(arena, pt.root(), 0x300000000ull).level == 0 && xe2_walk(arena, pt.root(), 0x300000000ull + 2 * kMiB - 1).physical == kPhys + 0x1000 + 2 * kMiB - 1);
  CHECK(arena.live_device_allocations() == pt.table_count());
}

void test_64k() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  CHECK(pt.initialize(options()) == PtStatus::Ok);
  // System memory: 64 KiB groups in a normal table (bit 8 on all sixteen entries of a group).
  CHECK(pt.map(0x10000000, kPhys + 0x30000, 128 * kKiB, flags(), Xe2PageSize::Size64K) == PtStatus::Ok);
  for (uint64_t off = 0; off < 128 * kKiB; off += 4096) {
    const Xe2Walk w = xe2_walk(arena, pt.root(), 0x10000000 + off);
    CHECK(w.kind == Xe2Walk::Page && w.level == 0 && !w.compact && (w.entry & pte::kGroup64K) != 0 && w.physical == kPhys + 0x30000 + off);
  }
  // A group only where the 64 KiB block lies wholly in the mapping and the memory is aligned.
  CHECK(pt.map(0x20000000 - 4096, kPhys + 0x100000 - 4096, 64 * kKiB + 8192, flags()) == PtStatus::Ok);
  CHECK((xe2_walk(arena, pt.root(), 0x20000000 - 4096).entry & pte::kGroup64K) == 0);
  CHECK((xe2_walk(arena, pt.root(), 0x20000000).entry & pte::kGroup64K) != 0);
  CHECK((xe2_walk(arena, pt.root(), 0x20000000 + 64 * kKiB).entry & pte::kGroup64K) == 0);
  CHECK(pt.map(0x30000000, kPhys + 0x1000, 64 * kKiB, flags()) == PtStatus::Ok);   // memory misaligned
  CHECK((xe2_walk(arena, pt.root(), 0x30000000).entry & pte::kGroup64K) == 0);
  CHECK(pt.map(0x31000000, kPhys, 64 * kKiB, flags(), Xe2PageSize::Size4K) == PtStatus::Ok);   // 4 KiB only
  CHECK((xe2_walk(arena, pt.root(), 0x31000000).entry & pte::kGroup64K) == 0);
  // Local memory over a whole 2 MiB range with 64 KiB pages: a compact table.
  const uint64_t tables = pt.table_count();
  CHECK(pt.map(0x40000000, kPhys + 0x10000, 2 * kMiB, flags(1, true), Xe2PageSize::Size64K) == PtStatus::Ok);
  CHECK(pt.table_count() == tables + 2);   // a level-1 table and the compact table
  Xe2Walk w = xe2_walk(arena, pt.root(), 0x40000000 + 0x23456);
  CHECK(w.kind == Xe2Walk::Page && w.compact && w.page_bytes == 64 * kKiB && w.physical == kPhys + 0x10000 + 0x23456);
  CHECK(w.entry == pte_leaf(kPhys + 0x30000, 0, flags(1, true)));
  w = xe2_walk(arena, pt.root(), 0x40000000 + 2 * kMiB - 1);
  CHECK(w.compact && w.physical == kPhys + 0x10000 + 2 * kMiB - 1);
  const Xe2PtLookup l = pt.lookup(0x40000000 + 0x23456);
  CHECK(l.mapped && l.compact && !l.null && pt.translate(0x40000000 + 0x23456).value() == kPhys + 0x33456);
  // Local memory 2 MiB-aligned with huge pages allowed: the 2 MiB leaf is preferred.
  CHECK(pt.map(0x40200000, kPhys + 4 * kMiB, 2 * kMiB, flags(1, true)) == PtStatus::Ok);
  CHECK(xe2_walk(arena, pt.root(), 0x40200000).level == 1);
  // Local memory not covering a whole 2 MiB range: groups in a normal table.
  CHECK(pt.map(0x40400000, kPhys + 8 * kMiB, 64 * kKiB, flags(1, true)) == PtStatus::Ok);
  w = xe2_walk(arena, pt.root(), 0x40400000);
  CHECK(!w.compact && (w.entry & pte::kGroup64K) != 0 && (w.entry & pte::kDevice) != 0);

  // Where local memory must be mapped in 64 KiB units, anything else is refused before a table is touched.
  IntelXe2PageTable strict(arena);
  Xe2PtOptions o = options();
  o.require_64k_device = true;
  CHECK(strict.initialize(o) == PtStatus::Ok);
  CHECK(strict.map(0x10000000, kPhys, 4096, flags(0, true)) == PtStatus::BadAlignment);
  CHECK(strict.map(0x10000000, kPhys + 4096, 64 * kKiB, flags(0, true)) == PtStatus::BadAlignment);
  CHECK(strict.map(0x10001000, kPhys, 64 * kKiB, flags(0, true)) == PtStatus::BadAlignment);
  CHECK(strict.map(0x10000000, kPhys, 64 * kKiB, flags(0, true), Xe2PageSize::Size4K) == PtStatus::BadAlignment);
  CHECK(strict.table_count() == 3);
  CHECK(strict.map(0x10000000, kPhys, 64 * kKiB, flags(0, true)) == PtStatus::Ok);
  CHECK(strict.map(0x20000000, kPhys, 4096, flags(0, false)) == PtStatus::Ok);   // system memory is not affected
}

void test_errors_and_unmap() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  CHECK(pt.initialize(options()) == PtStatus::Ok);
  CHECK(pt.map(0x1000, kPhys, 0, flags()) == PtStatus::BadRange);
  CHECK(pt.map(0x1800, kPhys, 4096, flags()) == PtStatus::BadAlignment);
  CHECK(pt.map(0x1000, kPhys + 0x800, 4096, flags()) == PtStatus::BadAlignment);
  CHECK(pt.map(0x1000, kPhys, 0x1800, flags()) == PtStatus::BadAlignment);
  CHECK(pt.map(1ull << 48, kPhys, 4096, flags()) == PtStatus::BadRange);
  CHECK(pt.map((1ull << 48) - 4096, kPhys, 8192, flags()) == PtStatus::BadRange);
  CHECK(pt.map(0x1000, 1ull << 52, 4096, flags()) == PtStatus::BadRange);
  CHECK(pt.map(0x1000, (1ull << 52) - 4096, 8192, flags()) == PtStatus::BadRange);
  Xe2PteFlags bad_pat = flags();
  bad_pat.pat_index = 32;
  CHECK(pt.map(0x1000, kPhys, 4096, bad_pat) == PtStatus::BadAlignment);
  CHECK(pt.unmap(0x1000, 0) == PtStatus::BadRange && pt.unmap(0x1001, 4096) == PtStatus::BadAlignment);
  CHECK(pt.table_count() == 3);
  // Overlaps are refused and change nothing.
  CHECK(pt.map(0x200000, kPhys, 2 * kMiB, flags()) == PtStatus::Ok);
  CHECK(pt.map(0x3FF000, kPhys, 8192, flags()) == PtStatus::AlreadyMapped);
  CHECK(xe2_walk(arena, pt.root(), 0x400000).kind == Xe2Walk::Null);
  CHECK(pt.map(0x500000, kPhys, 4096, flags()) == PtStatus::Ok);
  CHECK(pt.map(0x500000, kPhys, 4096, flags()) == PtStatus::AlreadyMapped);
  CHECK(pt.map(0x400000, kPhys, 2 * kMiB, flags()) == PtStatus::AlreadyMapped);
  CHECK(xe2_walk(arena, pt.root(), 0x400000).kind == Xe2Walk::Null);
  CHECK(pt.map(0x501000, kPhys + 4096, 4096, flags()) == PtStatus::Ok);   // the neighbour in the same table is free
  // Cutting a huge page, a 64 KiB group or a compact table is refused.
  CHECK(pt.unmap(0x200000, 4096) == PtStatus::WouldSplit);
  CHECK(pt.unmap(0x3FF000, 8192) == PtStatus::WouldSplit);
  CHECK(pt.map(0x1000000, kPhys, 64 * kKiB, flags()) == PtStatus::Ok);
  CHECK(pt.unmap(0x1008000, 4096) == PtStatus::WouldSplit);
  CHECK(pt.map(0x2000000, kPhys, 2 * kMiB, flags(0, true), Xe2PageSize::Size64K) == PtStatus::Ok);
  CHECK(pt.unmap(0x2000000, 64 * kKiB) == PtStatus::WouldSplit);
  CHECK(xe2_walk(arena, pt.root(), 0x200000).kind == Xe2Walk::Page && xe2_walk(arena, pt.root(), 0x2000000).compact);
  // Unmapping a hole is fine; whole pieces go, and emptied tables are freed at once.
  CHECK(pt.unmap(0x10000000, 4096) == PtStatus::Ok);
  CHECK(pt.unmap(0x200000, 2 * kMiB) == PtStatus::Ok && xe2_walk(arena, pt.root(), 0x200000).kind == Xe2Walk::Null);
  CHECK(pt.unmap(0x500000, 4096) == PtStatus::Ok && xe2_walk(arena, pt.root(), 0x501000).kind == Xe2Walk::Page);
  CHECK(pt.unmap(0x0, 64 * kMiB) == PtStatus::Ok);
  CHECK(pt.table_count() == 3 && arena.live_device_allocations() == 3);
  CHECK(xe2_walk(arena, pt.root(), 0x2000000).kind == Xe2Walk::Null && xe2_walk(arena, pt.root(), 0x1000000).kind == Xe2Walk::Null);
  // Without scratch, unmapped entries are 0 again.
  IntelXe2PageTable bare(arena);
  CHECK(bare.initialize(options(false)) == PtStatus::Ok);
  CHECK(bare.map(0x5000, kPhys, 4096, flags()) == PtStatus::Ok);
  CHECK(xe2_walk(arena, bare.root(), 0x6000).kind == Xe2Walk::Fault && xe2_walk(arena, bare.root(), 0x6000).level == 0);
  CHECK(bare.unmap(0x5000, 4096) == PtStatus::Ok && bare.table_count() == 1);
  CHECK(xe2_walk(arena, bare.root(), 0x5000).kind == Xe2Walk::Fault && xe2_walk(arena, bare.root(), 0x5000).level == 4);
}

void test_null_and_wide() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  CHECK(pt.initialize(options(false)) == PtStatus::Ok);
  // A null mapping: present to the walker, with no backing; huge where aligned.
  CHECK(pt.map_null(0x1FF000, 2 * kMiB + 8192) == PtStatus::Ok);
  CHECK(xe2_walk(arena, pt.root(), 0x1FF000).kind == Xe2Walk::Null && xe2_walk(arena, pt.root(), 0x1FF000).level == 0);
  CHECK(xe2_walk(arena, pt.root(), 0x200000).kind == Xe2Walk::Null && xe2_walk(arena, pt.root(), 0x200000).level == 1);
  CHECK(pt.lookup(0x200000).mapped && pt.lookup(0x200000).null && !pt.translate(0x200000).has_value());
  CHECK(pt.map(0x300000, kPhys, 4096, flags()) == PtStatus::AlreadyMapped);   // the null mapping is a mapping
  CHECK(xe2_walk(arena, pt.root(), 0x1FE000).kind == Xe2Walk::Fault);
  CHECK(pt.unmap(0x1FF000, 2 * kMiB + 8192) == PtStatus::Ok && pt.table_count() == 1);
  // 57 address bits: the whole root is used.
  IntelXe2PageTable wide(arena);
  Xe2PtOptions o = options();
  o.va_bits = 57;
  CHECK(wide.initialize(o) == PtStatus::Ok);
  CHECK(wide.map(0x1230000000000000ull >> 4, kPhys, 4096, flags()) == PtStatus::Ok);
  CHECK(xe2_walk(arena, wide.root(), 0x0123000000000000ull).physical == kPhys);
  CHECK(wide.map(1ull << 57, kPhys, 4096, flags()) == PtStatus::BadRange);
  CHECK(pt.map(1ull << 50, kPhys, 4096, flags()) == PtStatus::BadRange);
}

void test_out_of_memory() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  CHECK(pt.initialize(options()) == PtStatus::Ok);
  CHECK(pt.map(0x7000000000ull, kPhys, 4096, flags()) == PtStatus::Ok);   // something that must survive
  const uint64_t device = arena.live_device_allocations(), heap = arena.live_heap_allocations();
  // A range over two 512 GiB, two 1 GiB and three 2 MiB slots, with a compact table: every allocation index fails once.
  uint32_t n = 0;
  for (;; ++n) {
    arena.fail_after(n);
    const PtStatus status = pt.map((1ull << 39) - 4 * kMiB, kPhys, 8 * kMiB, flags(0, true), Xe2PageSize::Size64K);
    arena.clear_failures();
    if (status == PtStatus::Ok) break;
    CHECK(status == PtStatus::OutOfMemory);
    CHECK(arena.live_device_allocations() == device && arena.live_heap_allocations() == heap);
    CHECK(xe2_walk(arena, pt.root(), (1ull << 39) - 4 * kMiB).kind == Xe2Walk::Null);
    CHECK(xe2_walk(arena, pt.root(), (1ull << 39) + 4 * kMiB - 4096).kind == Xe2Walk::Null);
    CHECK(xe2_walk(arena, pt.root(), 0x7000000000ull).physical == kPhys);
    if (n > 100) break;
  }
  CHECK(n > 6 && n < 100);
  CHECK(xe2_walk(arena, pt.root(), (1ull << 39) - 4 * kMiB).compact && xe2_walk(arena, pt.root(), (1ull << 39) + 4 * kMiB - 1).compact);
  CHECK(pt.unmap((1ull << 39) - 4 * kMiB, 8 * kMiB) == PtStatus::Ok);
  CHECK(arena.live_device_allocations() == device && arena.live_heap_allocations() == heap);
}

// --- 9.4.1

void test_reclaim_list() {
  CHECK(reclaim_entry(0x123456789000ull, kReclaimCode4K) == 0x123456789001ull);
  CHECK(reclaim_entry(0x123456789000ull, kReclaimCode64K) == 0x123456780009ull);
  CHECK(reclaim_entry(0x123456789000ull, kReclaimCode2M) == 0x123456600013ull);
  CHECK(reclaim_entry(0xFFF0000000001FFFull, kReclaimCode4K) == 0x0000000000001001ull);
  Xe2PageReclaimList list;
  CHECK(list.valid() && list.count() == 0 && list.bytes() == 8);
  list.add(0x5000, kReclaimCode4K);
  list.add(0x30000, kReclaimCode64K);
  list.add(0x400000, kReclaimCode2M);
  CHECK(list.count() == 3 && list.bytes() == 32);
  uint8_t buffer[40];
  for (uint8_t& b : buffer) b = 0xAA;
  CHECK(list.write_to(ByteView(buffer, sizeof(buffer))));
  CHECK(buffer[0] == 0x01 && buffer[1] == 0x50 && buffer[8] == 0x09 && buffer[10] == 0x03 && buffer[16] == 0x13 && buffer[18] == 0x40);
  for (uint32_t i = 24; i < 32; ++i) CHECK(buffer[i] == 0);   // the terminator
  CHECK(buffer[32] == 0xAA);
  CHECK(!list.write_to(ByteView(buffer, 31)));
  list.add(0, 30);   // a 1 GiB page
  CHECK(!list.valid() && list.reason() == ReclaimAbandon::UnsupportedSize && !list.write_to(ByteView(buffer, sizeof(buffer))));
  list.add(0x1000, 0);
  CHECK(list.count() == 3);
  list.clear();
  for (uint32_t i = 0; i < kReclaimMaxEntries; ++i) list.add(uint64_t{i} << 12, 0);
  CHECK(list.valid() && list.count() == 511 && list.bytes() == 4096);
  list.add(0, 0);
  CHECK(!list.valid() && list.reason() == ReclaimAbandon::Full);
  CHECK(reclaim_abandon_name(ReclaimAbandon::Full) != nullptr);
  // 9.4.1 step 2: the transient-display entries of the 20.04 table are 6, 11 and 15 (L3 policy 1).
  const uint32_t mask = transient_display_pat_mask(2004);
  CHECK((mask & ((1u << 6) | (1u << 11) | (1u << 15))) == ((1u << 6) | (1u << 11) | (1u << 15)));
  CHECK((mask & 0x7) == 0 && transient_display_pat_mask(1270) == 0);
}

void test_reclaim_walk() {
  DmaArena arena;
  IntelXe2PageTable pt(arena);
  Xe2PtOptions o = options();
  o.reclaim_skip_pat_mask = 1u << 6;
  CHECK(pt.initialize(o) == PtStatus::Ok);
  CHECK(pt.map(0x10000000, kPhys + 0x5000, 8192, flags()) == PtStatus::Ok);                          // two 4 KiB
  CHECK(pt.map(0x10010000, kPhys + 0x20000, 128 * kKiB, flags()) == PtStatus::Ok);                  // two 64 KiB groups
  CHECK(pt.map(0x10200000, kPhys + 2 * kMiB, 2 * kMiB, flags()) == PtStatus::Ok);                   // one 2 MiB
  CHECK(pt.map(0x10400000, kPhys + 0x10000, 2 * kMiB, flags(0, true), Xe2PageSize::Size64K) == PtStatus::Ok);   // compact: 32
  CHECK(pt.map_null(0x10600000, 64 * kKiB) == PtStatus::Ok);                                        // null: skipped
  CHECK(pt.map(0x10700000, kPhys + 0x700000, 4096, flags(6)) == PtStatus::Ok);                      // transient display: skipped
  Xe2PageReclaimList list;
  CHECK(pt.unmap(0x10000000, 8 * kMiB, &list) == PtStatus::Ok);
  CHECK(list.valid() && list.count() == 2 + 2 + 1 + 32);
  const ArrayView<const uint64_t> e = list.entries();
  CHECK(e[0] == reclaim_entry(kPhys + 0x5000, 0) && e[1] == reclaim_entry(kPhys + 0x6000, 0));
  CHECK(e[2] == reclaim_entry(kPhys + 0x20000, 4) && e[3] == reclaim_entry(kPhys + 0x30000, 4));
  CHECK(e[4] == reclaim_entry(kPhys + 2 * kMiB, 9));
  for (uint32_t j = 0; j < 32; ++j) CHECK(e[5 + j] == reclaim_entry(kPhys + 0x10000 + uint64_t{j} * 64 * kKiB, 4));
  CHECK(pt.table_count() == 3);
  // A 1 GiB page cannot be listed; more than 511 pages abandon the list. The pages are unmapped either way.
  CHECK(pt.map(0x40000000, kPhys, kGiB, flags()) == PtStatus::Ok);
  list.clear();
  CHECK(pt.unmap(0x40000000, kGiB, &list) == PtStatus::Ok && !list.valid() && list.reason() == ReclaimAbandon::UnsupportedSize);
  CHECK(pt.map(0x80000000, kPhys, 512 * 4096, flags(), Xe2PageSize::Size4K) == PtStatus::Ok);
  list.clear();
  CHECK(pt.unmap(0x80000000, 512 * 4096, &list) == PtStatus::Ok && list.reason() == ReclaimAbandon::Full);
  CHECK(xe2_walk(arena, pt.root(), 0x80000000).kind == Xe2Walk::Null && pt.table_count() == 3);
}

void test_reclaim_pool() {
  DmaArena arena;
  Xe2ReclaimPool pool;
  CHECK(!pool.allocate().has_value() && !pool.ready());
  arena.fail_after(0);
  CHECK(!pool.initialize(arena));
  arena.clear_failures();
  CHECK(pool.initialize(arena) && pool.ready() && arena.live_device_allocations() == 1);
  pool.set_gpu_base(0x80000000);
  std::vector<uint32_t> slots;
  for (uint32_t i = 0; i < Xe2ReclaimPool::kSlots; ++i) {
    const Optional<uint32_t> s = pool.allocate();
    CHECK(s.has_value());
    if (s.has_value()) slots.push_back(s.value());
  }
  CHECK(!pool.allocate().has_value() && pool.in_use() == 256);
  CHECK(pool.slot_gpu_address(3) == 0x80003000 && pool.slot_bus(1) == pool.slot_bus(0) + 4096);
  pool.release(17);
  const Optional<uint32_t> again = pool.allocate();
  CHECK(again.has_value() && again.value() == 17);
  for (uint32_t s : slots) pool.release(s);
  pool.release(999);
  CHECK(pool.in_use() == 0);
  // Fill: entries and the terminator at the slot.
  Xe2PageReclaimList list;
  list.add(0x7000, 0);
  CHECK(pool.fill(5, list));
  const ByteView v = pool.slot_view(5);
  CHECK(v[0] == 0x01 && v[1] == 0x70 && v[8] == 0 && v[15] == 0);
  list.abandon(ReclaimAbandon::UnlistedTable);
  CHECK(!pool.fill(5, list) && !pool.fill(256, Xe2PageReclaimList{}));
  // Threads: every slot handed out once at a time.
  std::vector<std::thread> threads;
  uint32_t owners[Xe2ReclaimPool::kSlots] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 2000; ++i) {
        const Optional<uint32_t> s = pool.allocate();
        if (!s.has_value()) continue;
        CHECK(__atomic_fetch_add(&owners[s.value()], 1u, __ATOMIC_RELAXED) == 0);
        __atomic_fetch_sub(&owners[s.value()], 1u, __ATOMIC_RELAXED);
        pool.release(s.value());
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(pool.in_use() == 0);
  pool.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

// --- 9.4.3

void test_access_counter() {
  // Trigger, vector 0x80000006 (bits 1, 2, 31), engine compute (5) instance 2, ASID 0x12345, VF 3, 2 MiB, base 0x1234_5660_0000.
  const uint32_t d[4] = {(0x80000006u << 1) & 0xFFFFFFFEu, 0x1u | (2u << 3) | (5u << 9) | (0x12345u << 12), 3u | (1u << 8) | 0x56600000u,
                         0x1234u};
  Xe2AccessCounter c;
  CHECK(decode_access_counter(ArrayView<const uint32_t>(d, 4), &c) == AccessCounterDecode::Ok);
  CHECK(c.type == AccessCounterType::Trigger && c.sub_regions == 0x80000006u && c.engine_instance == 2 && c.engine_class == 5);
  CHECK(c.asid == 0x12345 && c.vf == 3 && c.granularity == 1 && c.region_bytes == 2 * kMiB && c.sub_region_bytes() == 64 * kKiB);
  CHECK(c.region_base == 0x123456600000ull);
  uint64_t first = 0;
  CHECK(c.first_counted(&first) && first == 0x123456600000ull + 64 * kKiB);
  CHECK(access_counter_region_bytes(0) == 128 * kKiB && access_counter_region_bytes(3) == 64 * kMiB && access_counter_region_bytes(4) == 0);
  // Notify type; an empty vector has no first sub-region.
  uint32_t n[4] = {1u, 0, 0, 0};
  CHECK(decode_access_counter(ArrayView<const uint32_t>(n, 4), &c) == AccessCounterDecode::Ok && c.type == AccessCounterType::Notify);
  CHECK(!c.first_counted(&first) && c.region_bytes == 128 * kKiB);
  // Every truncation, every bit flip.
  for (uint32_t len = 0; len < 4; ++len) CHECK(decode_access_counter(ArrayView<const uint32_t>(d, len), &c) == AccessCounterDecode::Truncated);
  for (uint32_t w = 0; w < 4; ++w) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t f[4] = {d[0], d[1], d[2], d[3]};
      f[w] ^= 1u << bit;
      Xe2AccessCounter out;
      const AccessCounterDecode r = decode_access_counter(ArrayView<const uint32_t>(f, 4), &out);
      if (w == 2 && bit == 10) {
        CHECK(r == AccessCounterDecode::BadGranularity);   // code 1 becomes 5
      } else {
        CHECK(r == AccessCounterDecode::Ok);
        if (r == AccessCounterDecode::Ok && out.region_bytes != 0) (void)out.first_counted(&first);
      }
    }
  }
  CHECK(access_counter_decode_name(AccessCounterDecode::Truncated) != nullptr);
}

}  // namespace

int main() {
  test_encoders();
  test_initialize();
  test_page_sizes();
  test_64k();
  test_errors_and_unmap();
  test_null_and_wide();
  test_out_of_memory();
  test_reclaim_list();
  test_reclaim_walk();
  test_reclaim_pool();
  test_access_counter();
  if (g_failed) {
    printf("IntelXe2PageTableTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2PageTableTest: all passed\n");
  return 0;
}
