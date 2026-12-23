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

// The AGX UAT (Agx.md 9.1): entry formats and the permission table, the three-level tables of both halves with an independent walker
// written from 9.1.1, out-of-memory rollback at every allocation, TLBI operand sequences, the handoff Dekker lock against a firmware
// thread, and the TTB slots.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxUat.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace hardware::agx::uat;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct RecordingTlb final : IAgxTlb {
  struct Op {
    char kind;   // 'A' all, 'S' asid, 'P' page, 'R' range, 'D' dsb
    uint64_t operand;
  };
  std::vector<Op> ops;
  void invalidate_all() override { ops.push_back({'A', 0}); }
  void invalidate_asid(uint64_t operand) override { ops.push_back({'S', operand}); }
  void invalidate_page(uint64_t operand) override { ops.push_back({'P', operand}); }
  void invalidate_range(uint64_t operand) override { ops.push_back({'R', operand}); }
  void sync() override { ops.push_back({'D', 0}); }
};

// A walker written from 9.1.1, independent of the driver's: what the GPU would translate `va` to, or ~0 for a fault.
uint64_t walk(uint64_t root_bus, uint64_t va, uint32_t oas, uint64_t* leaf = nullptr) {
  const uint64_t top = va >> 39;
  if (top != 0 && top != (~uint64_t{0} >> 39)) return ~uint64_t{0};
  const uint64_t mask = ((uint64_t{1} << oas) - 1) & ~uint64_t{0x3FFF};
  const uint64_t indices[3] = {(va >> 36) & 7, (va >> 25) & 0x7FF, (va >> 14) & 0x7FF};
  uint64_t table = root_bus;
  for (int level = 0; level < 3; ++level) {
    uint64_t entry;
    __builtin_memcpy(&entry, reinterpret_cast<const uint8_t*>(table) + indices[level] * 8, 8);
    if ((entry & 3) != 3) return ~uint64_t{0};
    if (level == 2) {
      if (leaf) *leaf = entry;
      return (entry & mask) | (va & 0x3FFF);
    }
    table = entry & mask;
  }
  return ~uint64_t{0};
}

void test_formats() {
  // The permission table of 9.1.1, row by row: firmware read/write, GPU read/write.
  const struct { uint32_t ap, uxn, pxn; bool fr, fw, gr, gw; } kRows[] = {
      {0, 0, 0, 0, 0, 0, 0}, {0, 0, 1, 1, 0, 1, 0}, {0, 1, 0, 0, 1, 0, 1}, {0, 1, 1, 1, 1, 1, 1},
      {1, 0, 0, 1, 0, 0, 0}, {1, 0, 1, 0, 0, 0, 0}, {1, 1, 0, 1, 1, 0, 0}, {1, 1, 1, 1, 1, 1, 0},
      {2, 0, 0, 0, 0, 1, 0}, {2, 0, 1, 0, 0, 0, 1}, {2, 1, 0, 0, 0, 1, 1}, {2, 1, 1, 0, 0, 0, 0},
  };
  for (const auto& r : kRows) {
    const Access a = access_of(r.ap, r.uxn, r.pxn);
    CHECK(a.firmware_read == r.fr && a.firmware_write == r.fw && a.gpu_read == r.gr && a.gpu_write == r.gw);
  }
  CHECK(!access_of(3, 1, 1).firmware_read && !access_of(3, 1, 1).gpu_read);
  // Each protection of the Asahi driver means what its name says.
  const struct { Protection p; bool fr, fw, gr, gw; uint32_t attr; } kProtections[] = {
      {Protection::FwMmioRw, 1, 1, 0, 0, kAttrDevice},        {Protection::FwMmioRo, 1, 0, 0, 0, kAttrDevice},
      {Protection::FwSharedRw, 1, 1, 0, 0, kAttrShared},      {Protection::FwSharedRo, 1, 0, 0, 0, kAttrShared},
      {Protection::FwPrivateRw, 1, 1, 0, 0, kAttrCached},     {Protection::GpuFwSharedRw, 1, 1, 1, 1, kAttrShared},
      {Protection::GpuFwPrivateRw, 1, 1, 1, 1, kAttrCached},  {Protection::GpuRoFwPrivateRw, 1, 1, 1, 0, kAttrCached},
      {Protection::GpuSharedRw, 0, 0, 1, 1, kAttrShared},     {Protection::GpuSharedRo, 0, 0, 1, 0, kAttrShared},
      {Protection::GpuSharedWo, 0, 0, 0, 1, kAttrShared},
  };
  for (const auto& r : kProtections) {
    const ProtectionBits bits = protection_bits(r.p);
    const Access a = access_of(bits.ap, bits.uxn, bits.pxn);
    CHECK(a.firmware_read == r.fr && a.firmware_write == r.fw && a.gpu_read == r.gr && a.gpu_write == r.gw && bits.attr == r.attr);
  }
  CHECK(firmware_cached(Protection::FwPrivateRw) && firmware_cached(Protection::GpuFwPrivateRw) && firmware_cached(Protection::GpuRoFwPrivateRw));
  CHECK(!firmware_cached(Protection::FwSharedRw) && !firmware_cached(Protection::FwMmioRw) && !firmware_cached(Protection::GpuSharedRw));

  // Entries bit by bit.
  CHECK(table_entry(0x8'1234'C000ull, 40) == 0x8'1234'C003ull);
  CHECK(table_entry(0x3F'FFFF'C000ull | (uint64_t{1} << 40), 40) == 0x3F'FFFF'C003ull);   // bits past the output size are dropped
  CHECK(table_entry(0x3FF'FFFF'C000ull, 42) == 0x3FF'FFFF'C003ull);
  const uint64_t fw = page_entry(0x1'2340'4000ull, Protection::FwPrivateRw, false, 40);
  CHECK(fw == (3 | (0u << 2) | (1u << 6) | (1u << 10) | 0x1'2340'4000ull | (uint64_t{1} << 54) | (uint64_t{1} << 55)));
  const uint64_t user = page_entry(0x4000, Protection::GpuSharedWo, true, 40);
  CHECK(user == (3 | (2u << 2) | (2u << 6) | (1u << 10) | (1u << 11) | 0x4000 | (uint64_t{1} << 53) | (uint64_t{1} << 55)));
  CHECK(page_entry(0x5FFF, Protection::FwMmioRw, false, 40) == (3 | (1u << 2) | (1u << 6) | (1u << 10) | 0x4000 | (uint64_t{1} << 54) | (uint64_t{1} << 55)));
  CHECK(entry_valid(3) && !entry_valid(1) && !entry_valid(2) && !entry_valid(0));
  CHECK(entry_address(fw, 40) == 0x1'2340'4000ull);
  CHECK(ttb(0x8'0000'0000ull, 5) == (0x8'0000'0001ull | (uint64_t{5} << 48)));

  // TLBI operands.
  CHECK(tlbi_asid_operand(7) == uint64_t{7} << 48);
  CHECK(tlbi_page_operand(3, 0xFFFF'FFA0'0000'C000ull) == ((uint64_t{3} << 48) | ((0xFFFF'FFA0'0000'C000ull >> 12) & 0xFFF'FFFF'FFFCull)));
  CHECK(tlbi_page_operand(0, 0x4000) == 4);
  CHECK(tlbi_range_operand(1, 0, 1, 0x8000) == ((uint64_t{1} << 48) | (uint64_t{2} << 46) | 2));
  CHECK(tlbi_range_operand(2, 3, 32, 0) == ((uint64_t{2} << 48) | (uint64_t{2} << 46) | (uint64_t{3} << 44) | (uint64_t{31} << 39)));
}

// Pages each recorded range or page operation covers, and its start page.
uint64_t covered(const RecordingTlb::Op& op, uint64_t* start) {
  if (op.kind == 'P') {
    *start = ((op.operand & 0xFFF'FFFF'FFFCull) >> 2) & ((uint64_t{1} << 37) - 1);   // compared in the 37 bits a range operand holds
    return 1;
  }
  const uint64_t scale = (op.operand >> 44) & 3, units = ((op.operand >> 39) & 31) + 1;
  *start = op.operand & ((uint64_t{1} << 37) - 1);
  return units << (5 * scale + 1);
}

void test_invalidation() {
  RecordingTlb tlb;
  uat_invalidate_range(tlb, 4, 0x10'0000'0000ull, 1);
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].kind == 'P' && tlb.ops[0].operand == tlbi_page_operand(4, 0x10'0000'0000ull) && tlb.ops[1].kind == 'D');

  // n = 2: scale 0, one unit of two pages. n = 64: half 32, bit length 6, scale 1, units 1 (64 pages).
  tlb.ops.clear();
  uat_invalidate_range(tlb, 1, 0x8000, 2);
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].operand == tlbi_range_operand(1, 0, 1, 0x8000));
  tlb.ops.clear();
  uat_invalidate_range(tlb, 1, 0, 64);
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].operand == tlbi_range_operand(1, 1, 1, 0));
  tlb.ops.clear();
  uat_invalidate_range(tlb, 1, 0, 63);   // half 32: scale 1, units 1
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].operand == tlbi_range_operand(1, 1, 1, 0));
  tlb.ops.clear();
  uat_invalidate_range(tlb, 1, 0, 62);   // half 31: bit length 5, scale 1
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].operand == tlbi_range_operand(1, 1, 1, 0));
  tlb.ops.clear();
  uat_invalidate_range(tlb, 1, 0, 18);   // half 9: scale 0, units 9
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].operand == tlbi_range_operand(1, 0, 9, 0));

  // Every count from 1 to 3000 and some huge ones: the operations cover the whole range from its start, consecutively, with at most
  // a few pages more, and every range operation fits the encoding.
  std::vector<uint64_t> counts;
  for (uint64_t n = 1; n <= 3000; ++n) counts.push_back(n);
  for (uint64_t n : {uint64_t{1} << 21, (uint64_t{1} << 21) + 1, (uint64_t{1} << 22) + 12345, uint64_t{1} << 25}) counts.push_back(n);
  const uint64_t base_va = 0xFFFF'FFA0'0000'0000ull;
  for (uint64_t n : counts) {
    tlb.ops.clear();
    uat_invalidate_range(tlb, 9, base_va, n);
    bool ok = !tlb.ops.empty() && tlb.ops.back().kind == 'D';
    uint64_t next = (base_va >> 14) & ((uint64_t{1} << 37) - 1), total = 0;
    for (size_t i = 0; i + 1 < tlb.ops.size(); ++i) {
      const auto& op = tlb.ops[i];
      ok &= (op.kind == 'P' || op.kind == 'R') && (op.operand >> 48) == 9;
      if (op.kind == 'R') ok &= ((op.operand >> 46) & 3) == 2;
      uint64_t start = 0;
      const uint64_t pages = covered(op, &start);
      ok &= start == (next & ((uint64_t{1} << 37) - 1));   // the operand's page number wraps in its 37 bits, as the address does
      next += pages;
      total += pages;
    }
    ok &= total >= n && total <= 3 * n + 2;   // the encoding rounds up to whole units: at most about three times the range
    if (!ok) printf("  range of %llu pages: wrong operations\n", static_cast<unsigned long long>(n));
    CHECK(ok);
  }
  tlb.ops.clear();
  uat_invalidate_context(tlb, 12);
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].kind == 'S' && tlb.ops[0].operand == uint64_t{12} << 48 && tlb.ops[1].kind == 'D');
}

void test_tables_lower() {
  DmaArena arena;
  AgxUatTables tables(arena, 40, false);
  CHECK(!tables.ready());
  CHECK(tables.map(0, 0x4000, 0x4000, Protection::GpuSharedRw, true) == Status::Invalid);   // no root yet
  CHECK(tables.allocate_root() == Status::Ok && tables.ready() && tables.allocate_root() == Status::Busy);
  const uint64_t root = tables.root_bus();
  CHECK((root & 0x3FFF) == 0);

  uint8_t* phys_block = static_cast<uint8_t*>(arena.allocate_device(4 * kPageBytes, kPageBytes));
  const uint64_t phys = driver::dma_bus_address(phys_block);
  CHECK(tables.map(0x15'0000'0000ull, phys, 4 * kPageBytes, Protection::GpuSharedRw, true) == Status::Ok);
  CHECK(tables.table_count() == 2);   // one second-level and one third-level table
  for (uint64_t page = 0; page < 4; ++page) {
    uint64_t leaf = 0;
    CHECK(walk(root, 0x15'0000'0000ull + page * kPageBytes + 0x123, 40, &leaf) == phys + page * kPageBytes + 0x123);
    CHECK(leaf == page_entry(phys + page * kPageBytes, Protection::GpuSharedRw, true, 40));
    CHECK(tables.translate(0x15'0000'0000ull + page * kPageBytes + 7).value_or(0) == phys + page * kPageBytes + 7);
  }
  CHECK(walk(root, 0x15'0001'0000ull, 40) == ~uint64_t{0} && !tables.translate(0x15'0001'0000ull).has_value());

  // Mapped already: Busy, and nothing changes (the overlap is in the last page).
  CHECK(tables.map(0x14'FFFF'4000ull, phys, 4 * kPageBytes, Protection::GpuSharedRo, true) == Status::Busy);
  CHECK(walk(root, 0x14'FFFF'4000ull, 40) == ~uint64_t{0} && walk(root, 0x14'FFFF'C000ull, 40) == ~uint64_t{0});
  // Bad arguments.
  CHECK(tables.map(0x15'0000'2000ull, phys, kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);     // unaligned va
  CHECK(tables.map(0x16'0000'0000ull, phys + 0x10, kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);   // unaligned pa
  CHECK(tables.map(0x16'0000'0000ull, phys, 0, Protection::GpuSharedRw, true) == Status::Invalid);
  CHECK(tables.map(0x16'0000'0000ull, phys, 0x3000, Protection::GpuSharedRw, true) == Status::Invalid);
  CHECK(tables.map(kHalfBytes - kPageBytes, phys, 2 * kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);   // runs out of the half
  CHECK(tables.map(kHalfBytes, phys, kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);
  CHECK(tables.map(0xFFFF'FFA0'0000'0000ull, phys, kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);   // the other half
  CHECK(tables.map(0x16'0000'0000ull, uint64_t{1} << 40, kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);   // past the OAS
  CHECK(tables.map(0x16'0000'0000ull, (uint64_t{1} << 40) - kPageBytes, 2 * kPageBytes, Protection::GpuSharedRw, true) == Status::Invalid);
  // The last page of the half, across table boundaries at both levels.
  CHECK(tables.map(kHalfBytes - kPageBytes, phys, kPageBytes, Protection::GpuSharedRo, true) == Status::Ok);
  CHECK(walk(root, kHalfBytes - 1, 40) == phys + 0x3FFF);
  CHECK(tables.map((uint64_t{1} << 36) - 2 * kPageBytes, phys, 4 * kPageBytes, Protection::GpuSharedRw, true) == Status::Ok);
  for (uint64_t page = 0; page < 4; ++page) CHECK(walk(root, (uint64_t{1} << 36) - 2 * kPageBytes + page * kPageBytes, 40) == phys + page * kPageBytes);

  // BIND_SINGLE_PAGE: one page repeated over the range.
  CHECK(tables.map(0x20'0000'0000ull, phys + kPageBytes, 8 * kPageBytes, Protection::GpuSharedRo, true, true) == Status::Ok);
  for (uint64_t page = 0; page < 8; ++page) CHECK(walk(root, 0x20'0000'0000ull + page * kPageBytes, 40) == phys + kPageBytes);
  // Repeat with a physical page at the very top of the output space is fine (only one page is used).
  CHECK(tables.map(0x21'0000'0000ull, (uint64_t{1} << 40) - kPageBytes, 4 * kPageBytes, Protection::GpuSharedRo, true, true) == Status::Ok);

  // protect: rewrites mapped pages only.
  CHECK(tables.protect(0x15'0000'0000ull, 8 * kPageBytes, Protection::FwSharedRw, false) == Status::Ok);
  uint64_t leaf = 0;
  CHECK(tables.entry_for(0x15'0000'0000ull + kPageBytes, &leaf) && leaf == page_entry(phys + kPageBytes, Protection::FwSharedRw, false, 40));
  CHECK(tables.entry_for(0x15'0000'0000ull + 5 * kPageBytes, &leaf) && leaf == 0);
  CHECK(!tables.entry_for(0x30'0000'0000ull, &leaf));

  // unmap: a range with holes and missing tables counts what it cleared.
  uint64_t cleared = 0;
  CHECK(tables.unmap(0x14'0000'0000ull, 0x2'0000'0000ull, &cleared) == Status::Ok && cleared == 4);
  CHECK(walk(root, 0x15'0000'0000ull, 40) == ~uint64_t{0});
  CHECK(tables.unmap(0x15'0000'0000ull, 4 * kPageBytes, &cleared) == Status::Ok && cleared == 0);
  CHECK(tables.unmap(0x15'0000'1000ull, kPageBytes, &cleared) == Status::Invalid);
  CHECK(tables.map(0x15'0000'0000ull, phys, 4 * kPageBytes, Protection::GpuSharedRw, true) == Status::Ok);   // free again

  const uint32_t table_count = tables.table_count();
  tables.shutdown();
  CHECK(!tables.ready() && tables.table_count() == 0);
  CHECK(arena.live_device_allocations() == 1);   // only the test's own block
  arena.deallocate(phys_block);
  (void)table_count;
}

void test_tables_upper_and_rollback() {
  DmaArena arena;
  // The firmware's upper table lives in a region the OS did not allocate: attach it and keep what Apple's firmware put there.
  uint8_t* region = static_cast<uint8_t*>(arena.allocate_device(kPageBytes, kPageBytes));
  const uint64_t region_bus = driver::dma_bus_address(region);
  __builtin_memset(region, 0, kPageBytes);
  const uint64_t apple_entry = table_entry(0x8'0000'0000ull, 40);
  __builtin_memcpy(region, &apple_entry, 8);
  {
    AgxUatTables tables(arena, 40, true);
    CHECK(tables.attach_root(ByteView(region, kPageBytes - 8), region_bus, false) == Status::Invalid);
    CHECK(tables.attach_root(ByteView(region, kPageBytes), region_bus + 0x10, false) == Status::Invalid);
    CHECK(tables.attach_root(ByteView(region, kPageBytes), region_bus, false) == Status::Ok);
    uint64_t kept = 0;
    __builtin_memcpy(&kept, region, 8);
    CHECK(kept == apple_entry);
    CHECK(tables.map(0x15'0000'0000ull, 0x4000, kPageBytes, Protection::FwPrivateRw, false) == Status::Invalid);   // lower half
    const uint64_t va = 0xFFFF'FFA0'0000'0000ull;   // the firmware's private heap
    CHECK(tables.map(va, 0x8'0000'0000ull, 3 * kPageBytes, Protection::FwPrivateRw, false) == Status::Ok);
    CHECK(walk(region_bus, va + kPageBytes + 5, 40) == 0x8'0000'4005ull);
    CHECK(tables.map(~uint64_t{0} - kPageBytes + 1, 0x8'0000'0000ull, kPageBytes, Protection::FwSharedRo, false) == Status::Ok);   // the top page
    CHECK(walk(region_bus, ~uint64_t{0}, 40) == 0x8'0000'3FFFull);
    CHECK(tables.map(~uint64_t{0} - kPageBytes + 1, 0x8'0000'0000ull, 2 * kPageBytes, Protection::FwSharedRo, false) == Status::Invalid);   // wraps
    CHECK(tables.map(kUpperHalfBase - kPageBytes, 0x8'0000'0000ull, kPageBytes, Protection::FwSharedRo, false) == Status::Invalid);
    tables.shutdown();
    CHECK(arena.live_device_allocations() == 1);   // the region itself stays: it is not the tables' to free
  }
  // Clearing a fresh context's table.
  {
    AgxUatTables tables(arena, 42, true);
    CHECK(tables.attach_root(ByteView(region, kPageBytes), region_bus, true) == Status::Ok);
    CHECK(walk(region_bus, 0xFFFF'FF80'0000'0000ull, 42) == ~uint64_t{0});
    uint64_t first = 1;
    __builtin_memcpy(&first, region, 8);
    CHECK(first == 0);
  }

  // Out of memory at every allocation of a map that needs new tables at both levels across two second-level tables: the call fails
  // with OutOfMemory and leaves nothing mapped.
  const uint64_t va = (uint64_t{1} << 36) - 3 * kPageBytes;   // crosses a first-level boundary
  for (uint32_t n = 0; n < 4; ++n) {
    AgxUatTables tables(arena, 40, false);
    CHECK(tables.allocate_root() == Status::Ok);
    arena.fail_after(n, true);
    const Status status = tables.map(va, 0x10'0000ull, 6 * kPageBytes, Protection::GpuSharedRw, true);
    arena.clear_failures();
    CHECK(status == Status::OutOfMemory);
    for (uint64_t page = 0; page < 6; ++page) CHECK(walk(tables.root_bus(), va + page * kPageBytes, 40) == ~uint64_t{0});
    CHECK(tables.map(va, 0x10'0000ull, 6 * kPageBytes, Protection::GpuSharedRw, true) == Status::Ok);   // and it works afterwards
    CHECK(tables.table_count() == 4);
  }
  // The heap allocation of the table list failing is out of memory too.
  {
    AgxUatTables tables(arena, 40, false);
    CHECK(tables.allocate_root() == Status::Ok);
    arena.fail_after(0, false);
    CHECK(tables.map(0, 0x4000, kPageBytes, Protection::GpuSharedRw, true) == Status::OutOfMemory);
    arena.clear_failures();
  }
  {
    AgxUatTables tables(arena, 40, false);
    arena.fail_after(0, true);
    CHECK(tables.allocate_root() == Status::OutOfMemory && !tables.ready());
    arena.clear_failures();
  }
  CHECK(arena.live_device_allocations() == 1);
  arena.deallocate(region);
}

struct HandoffRegion {
  DmaArena arena;
  uint8_t* bytes = static_cast<uint8_t*>(arena.allocate_device(0x4000, 0x4000));
  HandoffRegion() { __builtin_memset(bytes, 0xA5, 0x4000); }
  ~HandoffRegion() { arena.deallocate(bytes); }
  template <class T>
  T get(uint64_t offset) const {
    T value;
    __builtin_memcpy(&value, bytes + offset, sizeof(T));
    return value;
  }
  template <class T>
  void put(uint64_t offset, T value) {
    __atomic_store_n(reinterpret_cast<T*>(bytes + offset), value, __ATOMIC_SEQ_CST);
  }
};

void test_handoff() {
  {
    HandoffRegion region;
    AgxHandoff small(ByteView(region.bytes, 0x600));
    FakeDriverTime time;
    CHECK(!small.valid() && small.initialize(time) == Status::Invalid);
  }
  {
    // The firmware answers after 30 ms.
    HandoffRegion region;
    region.put<uint8_t>(0x11, 0);
    AgxHandoff handoff(ByteView(region.bytes, 0x4000));
    FakeDriverTime time;
    time.at(30'000, [&] { region.put<uint64_t>(0x8, AgxHandoff::kMagic); });
    CHECK(handoff.initialize(time) == Status::Ok);
    CHECK(region.get<uint64_t>(0) == AgxHandoff::kMagic && region.get<uint32_t>(0x18) == 0 && region.get<uint64_t>(0x640) == 0);
    for (uint32_t slot = 0; slot < 65; ++slot) {
      CHECK(region.get<uint64_t>(0x20 + slot * 24) == 0 && region.get<uint64_t>(0x28 + slot * 24) == 0 && region.get<uint64_t>(0x30 + slot * 24) == 0);
    }
    CHECK(region.get<uint8_t>(0x638) == 0xA5 && region.get<uint64_t>(0x648) == 0xA5A5A5A5A5A5A5A5ull);   // nothing past the structure
    CHECK(region.get<uint8_t>(0x10) == 0 && region.get<uint32_t>(0x14) == 1);   // unlocked, turn given to the firmware
    CHECK(time.total_delay_us() >= 30'000 && time.total_delay_us() < 50'000);
    handoff.set_flush(64, 0xFFFF'FFA0'0000'0000ull, 0x8000, 1);
    CHECK(handoff.flush_state(64) == 1 && region.get<uint64_t>(0x20 + 64 * 24 + 8) == 0xFFFF'FFA0'0000'0000ull && region.get<uint64_t>(0x20 + 64 * 24 + 16) == 0x8000);
    handoff.set_flush_state(64, 0);
    CHECK(handoff.flush_state(64) == 0);
    region.put<uint32_t>(0x18, 7);
    CHECK(handoff.cur_slot() == 7);
  }
  {
    // The firmware never comes up: EIO after 1000 ms, the lock released.
    HandoffRegion region;
    region.put<uint8_t>(0x11, 0);
    AgxHandoff handoff(ByteView(region.bytes, 0x4000));
    FakeDriverTime time;
    CHECK(handoff.initialize(time) == Status::Io);
    CHECK(time.total_delay_us() >= AgxHandoff::kReadyTimeoutUs && time.total_delay_us() <= AgxHandoff::kReadyTimeoutUs + AgxHandoff::kReadyPollUs);
    CHECK(region.get<uint8_t>(0x10) == 0);
  }
  {
    // The firmware holds its side and it is its turn: the OS steps back until the firmware's unlock passes the turn back.
    HandoffRegion region;
    region.put<uint8_t>(0x11, 1);
    region.put<uint32_t>(0x14, 1);
    AgxHandoff handoff(ByteView(region.bytes, 0x4000));
    FakeDriverTime time;
    bool ap_backed_off = false;
    time.at(500, [&] {
      ap_backed_off = region.get<uint8_t>(0x10) == 0;
      region.put<uint32_t>(0x14, 0);   // the firmware's unlock: turn = 0, lock_fw = 0
      region.put<uint8_t>(0x11, 0);
    });
    CHECK(handoff.lock(time) == Status::Ok && ap_backed_off && region.get<uint8_t>(0x10) == 1);
    handoff.unlock();
    CHECK(region.get<uint8_t>(0x10) == 0 && region.get<uint32_t>(0x14) == 1);
  }
  {
    // A firmware that never lets go: TimedOut, and the lock is not left taken.
    HandoffRegion region;
    region.put<uint8_t>(0x11, 1);
    region.put<uint32_t>(0x14, 0);
    AgxHandoff handoff(ByteView(region.bytes, 0x4000));
    FakeDriverTime time;
    CHECK(handoff.lock(time) == Status::TimedOut && region.get<uint8_t>(0x10) == 0);
    region.put<uint32_t>(0x14, 1);
    CHECK(handoff.lock(time) == Status::TimedOut && region.get<uint8_t>(0x10) == 0);
  }
}

// Dekker against a real second thread playing the firmware: mutual exclusion on a shared counter.
void test_handoff_threads() {
  HandoffRegion region;
  region.put<uint8_t>(0x10, 0);
  region.put<uint8_t>(0x11, 0);
  region.put<uint32_t>(0x14, 0);
  AgxHandoff handoff(ByteView(region.bytes, 0x4000));
  std::atomic<int> inside{0};
  std::atomic<bool> overlap{false};
  int counter = 0;
  constexpr int kRounds = 20000;
  struct RealTime final : driver::ITimeSource {
    uint64_t now = 0;
    uint64_t now_us() const override { return now; }
    void delay_us(uint64_t) override { std::this_thread::yield(); }   // the clock does not move: no timeout here
  } time;
  std::thread firmware([&] {
    uint8_t* lock_ap = region.bytes + 0x10;
    uint8_t* lock_fw = region.bytes + 0x11;
    uint32_t* turn = reinterpret_cast<uint32_t*>(region.bytes + 0x14);
    for (int i = 0; i < kRounds; ++i) {
      __atomic_store_n(lock_fw, uint8_t{1}, __ATOMIC_SEQ_CST);
      while (__atomic_load_n(lock_ap, __ATOMIC_SEQ_CST) != 0) {
        if (__atomic_load_n(turn, __ATOMIC_SEQ_CST) != 1) {
          __atomic_store_n(lock_fw, uint8_t{0}, __ATOMIC_SEQ_CST);
          while (__atomic_load_n(turn, __ATOMIC_SEQ_CST) != 1) std::this_thread::yield();
          __atomic_store_n(lock_fw, uint8_t{1}, __ATOMIC_SEQ_CST);
        }
      }
      if (inside.fetch_add(1) != 0) overlap = true;
      ++counter;
      inside.fetch_sub(1);
      __atomic_store_n(turn, 0u, __ATOMIC_SEQ_CST);
      __atomic_store_n(lock_fw, uint8_t{0}, __ATOMIC_RELEASE);
    }
  });
  for (int i = 0; i < kRounds; ++i) {
    if (handoff.lock(time) != Status::Ok) {
      overlap = true;
      break;
    }
    if (inside.fetch_add(1) != 0) overlap = true;
    ++counter;
    inside.fetch_sub(1);
    handoff.unlock();
  }
  firmware.join();
  CHECK(!overlap && counter == 2 * kRounds);
}

void test_ttbs() {
  HandoffRegion handoff_region;
  handoff_region.put<uint8_t>(0x11, 0);
  handoff_region.put<uint32_t>(0x18, 0);
  AgxHandoff handoff(ByteView(handoff_region.bytes, 0x4000));
  DmaArena arena;
  uint8_t* ttb_bytes = static_cast<uint8_t*>(arena.allocate_device(AgxTtbs::kBytes, 0x4000));
  __builtin_memset(ttb_bytes, 0xCC, AgxTtbs::kBytes);
  AgxTtbs ttbs(ByteView(ttb_bytes, AgxTtbs::kBytes));
  AgxTtbs small(ByteView(ttb_bytes, AgxTtbs::kBytes - 8));
  CHECK(ttbs.valid() && !small.valid());
  FakeDriverTime time;
  RecordingTlb tlb;

  ttbs.install_firmware_context(0x8'0000'4000ull, 0x9'0000'0000ull);
  CHECK(ttbs.ttb0(0) == 0x8'0000'4001ull && ttbs.ttb1(0) == 0x9'0000'0001ull);
  for (uint32_t c = 1; c < 64; ++c) CHECK(ttbs.ttb0(c) == 0 && ttbs.ttb1(c) == 0);

  CHECK(ttbs.bind(handoff, time, tlb, 5, 0x7'0000'0000ull, false, 0x9'0000'0000ull) == Status::Ok);
  CHECK(ttbs.ttb0(5) == (0x7'0000'0001ull | (uint64_t{5} << 48)) && ttbs.ttb1(5) == 0);
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].kind == 'S' && tlb.ops[0].operand == uint64_t{5} << 48 && tlb.ops[1].kind == 'D');
  CHECK(handoff_region.get<uint8_t>(0x10) == 0);   // the lock is released before the TLBI
  // G14X: user contexts see the firmware's upper half.
  CHECK(ttbs.bind(handoff, time, tlb, 6, 0x7'1000'0000ull, true, 0x9'0000'0000ull) == Status::Ok);
  CHECK(ttbs.ttb1(6) == (0x9'0000'0001ull | (uint64_t{6} << 48)));
  // The context the firmware is running cannot be rebound.
  handoff_region.put<uint32_t>(0x18, 5);
  tlb.ops.clear();
  CHECK(ttbs.bind(handoff, time, tlb, 5, 0x7'2000'0000ull, false, 0) == Status::Busy);
  CHECK(ttbs.ttb0(5) == (0x7'0000'0001ull | (uint64_t{5} << 48)) && tlb.ops.empty() && handoff_region.get<uint8_t>(0x10) == 0);
  CHECK(ttbs.bind(handoff, time, tlb, 0, 0x7'2000'0000ull, false, 0) == Status::Invalid);
  CHECK(ttbs.bind(handoff, time, tlb, 64, 0x7'2000'0000ull, false, 0) == Status::Invalid);
  // Unbind: only when the context still holds that VM.
  CHECK(ttbs.unbind(handoff, time, tlb, 6, 0x7'0000'0000ull) == Status::Ok && ttbs.ttb0(6) != 0 && tlb.ops.empty());
  CHECK(ttbs.unbind(handoff, time, tlb, 6, 0x7'1000'0000ull) == Status::Ok && ttbs.ttb0(6) == 0 && ttbs.ttb1(6) == 0);
  CHECK(tlb.ops.size() == 2 && tlb.ops[0].operand == uint64_t{6} << 48);
  // A firmware that keeps the lock: the bind fails and changes nothing.
  handoff_region.put<uint8_t>(0x11, 1);
  CHECK(ttbs.bind(handoff, time, tlb, 7, 0x7'3000'0000ull, false, 0) == Status::TimedOut && ttbs.ttb0(7) == 0);
  CHECK(ttbs.unbind(handoff, time, tlb, 5, 0x7'0000'0000ull) == Status::TimedOut && ttbs.ttb0(5) != 0);
  arena.deallocate(ttb_bytes);
}

}  // namespace

int main() {
  test_formats();
  test_invalidation();
  test_tables_lower();
  test_tables_upper_and_rollback();
  test_handoff();
  test_handoff_threads();
  test_ttbs();
  if (g_failed) {
    printf("AgxUatTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxUatTest: all passed\n");
  return 0;
}
