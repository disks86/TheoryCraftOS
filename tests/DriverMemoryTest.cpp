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

// Host test of the driver units' device memory: tests/DmaArena.hpp (the allocator the units' tests use), driver::DmaBuffer and the cache helpers
// (Driver/DmaMemory.hpp), and driver::PageTableBuilder with four table formats written here: a Rockchip-like two-level table of 32-bit entries, an
// LPAE-like four-level table of 64-bit entries with block mappings, a flat one-level table whose empty entries are not zero, and a big-endian table.
//
//   g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src tests/DriverMemoryTest.cpp tests/KernelStubs.cpp src/Hardware/Driver/PageTableBuilder.cpp
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"

using namespace hardware;
using namespace hardware::driver;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Result = PageTableBuilder::Result;

bool poisoned(const void* p) {
#if defined(__SANITIZE_ADDRESS__)
  return __asan_address_is_poisoned(p) != 0;
#else
  (void)p;
  return true;   // (no sanitizer: nothing to ask)
#endif
}
bool usable(const void* p) {
#if defined(__SANITIZE_ADDRESS__)
  return __asan_address_is_poisoned(p) == 0;
#else
  (void)p;
  return true;
#endif
}

void test_arena() {
  DmaArena arena(8ull << 20);
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0 && arena.live_device_bytes() == 0);
  // Device memory lies below 4 GiB, aligned as asked, usable from end to end, and poisoned around and after.
  uint8_t* a = static_cast<uint8_t*>(arena.allocate_dma(4096, 4096));
  uint8_t* b = static_cast<uint8_t*>(arena.allocate_device(100, 64));
  uint8_t* c = static_cast<uint8_t*>(arena.allocate_device(65536, 65536));
  CHECK(a && b && c && a != b);
  if (!a || !b || !c) return;
  CHECK(reinterpret_cast<uint64_t>(a) + 4096 <= 0x100000000ull && reinterpret_cast<uint64_t>(c) + 65536 <= 0x100000000ull);
  CHECK((reinterpret_cast<uint64_t>(a) & 4095) == 0 && (reinterpret_cast<uint64_t>(b) & 63) == 0 && (reinterpret_cast<uint64_t>(c) & 65535) == 0);
  memset(a, 0xAA, 4096);
  memset(b, 0xBB, 100);
  memset(c, 0xCC, 65536);
  CHECK(a[0] == 0xAA && a[4095] == 0xAA && b[99] == 0xBB && c[65535] == 0xCC);
  CHECK(usable(a) && usable(a + 4095) && poisoned(a - 1) && poisoned(a + 4096) && poisoned(b + 128) && poisoned(c - 1));
  CHECK(arena.is_device_memory(a) && arena.is_device_memory(c + 65535) && !arena.is_device_memory(&arena));
  CHECK(arena.live_device_allocations() == 3 && arena.live_device_bytes() == 4096 + 100 + 65536);

  // device_range_ok: what a device model asks before it touches "physical" memory.
  const uint64_t pa = reinterpret_cast<uint64_t>(a), pb = reinterpret_cast<uint64_t>(b);
  CHECK(arena.device_range_ok(pa, 4096) && arena.device_range_ok(pa + 4095, 1) && arena.device_range_ok(pa + 100, 0) && arena.device_range_ok(pb, 100));
  CHECK(!arena.device_range_ok(pa, 4097) && !arena.device_range_ok(pa + 4096, 1) && !arena.device_range_ok(pa - 1, 2) && !arena.device_range_ok(pb + 50, 51));
  CHECK(!arena.device_range_ok(0, 1) && !arena.device_range_ok(pa + 1, ~uint64_t{0}) && !arena.device_range_ok(~uint64_t{0}, 1));

  // Freed device memory is poisoned again, no longer a valid range, and an allocation of the same size gets the same address.
  arena.deallocate(b);
  CHECK(poisoned(b) && !arena.device_range_ok(pb, 1) && arena.live_device_allocations() == 2);
  uint8_t* b2 = static_cast<uint8_t*>(arena.allocate_device(100, 64));
  CHECK(b2 == b && usable(b2) && arena.device_range_ok(pb, 100));
  arena.deallocate(nullptr);

  // Ordinary memory comes from the heap and is counted apart.
  void* h = arena.allocate(40);
  void* h2 = arena.allocate_aligned(100, 4096);
  CHECK(h && h2 && !arena.is_device_memory(h) && (reinterpret_cast<uint64_t>(h2) & 4095) == 0 && arena.live_heap_allocations() == 2 && arena.live_device_allocations() == 3);
  CHECK(arena.allocate(0) == nullptr && arena.allocate_device(0, 64) == nullptr);

  // fail_after(n): n more succeed, then all fail, until clear_failures().
  arena.fail_after(2);
  void* f1 = arena.allocate(8);
  void* f2 = arena.allocate_device(64, 64);
  CHECK(f1 && f2 && !arena.allocate(8) && !arena.allocate_device(64, 64) && !arena.allocate_dma(64, 64) && !arena.allocate_aligned(8, 64));
  arena.clear_failures();
  void* f3 = arena.allocate(8);
  CHECK(f3 != nullptr);
  // Device memory only: the heap keeps working.
  arena.fail_after(0, true);
  void* f4 = arena.allocate(8);
  CHECK(f4 && !arena.allocate_device(64, 64) && !arena.allocate_dma(64, 64));
  arena.clear_failures();

  // More than is left: null, not a crash.
  CHECK(arena.allocate_device(16ull << 20, 4096) == nullptr && arena.allocate_device(~uint64_t{0} - 5000, 4096) == nullptr);

  for (void* p : {static_cast<void*>(a), static_cast<void*>(b2), static_cast<void*>(c), h, h2, f1, f2, f3, f4}) arena.deallocate(p);
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0 && arena.live_device_bytes() == 0);
}

void test_dma_buffer() {
  DmaArena arena(8ull << 20);
  {
    DmaBuffer buffer;
    CHECK(!buffer.valid() && buffer.size() == 0 && buffer.view().empty());
    buffer.release();          // (nothing to release)
    buffer.clean();            // (an empty view: nothing happens)
    buffer.invalidate();
    // The size is rounded up to the alignment; the memory is zeroed, device memory, and its bus address is its address.
    CHECK(buffer.allocate(arena, 100, 4096));
    CHECK(buffer.valid() && buffer.size() == 4096 && (buffer.bus() & 4095) == 0 && buffer.bus() == dma_bus_address(buffer.view().data()) && buffer.bus() < 0x100000000ull);
    CHECK(arena.is_device_memory(buffer.view().data()) && dma_pointer(buffer.bus()) == buffer.view().data() && arena.live_device_allocations() == 1);
    bool zero = true;
    for (const uint8_t byte : buffer.view()) zero &= byte == 0;
    CHECK(zero);
    buffer.view().fill(0xEE);
    buffer.clean();
    buffer.invalidate();
    dma_clean(buffer.view().subview(3, 70));
    dma_invalidate(buffer.view().subview(4000, 96));
    CHECK(buffer.view()[0] == 0xEE && buffer.view()[4095] == 0xEE);   // (cache maintenance changes no data)

    // Allocating again gives the old block back first; memory that held data comes back zeroed.
    const uint64_t old = buffer.bus();
    CHECK(buffer.allocate(arena, 4096, 4096) && buffer.bus() == old && arena.live_device_allocations() == 1);
    zero = true;
    for (const uint8_t byte : buffer.view()) zero &= byte == 0;
    CHECK(zero);

    // Moves: the source is left empty and nothing is freed twice.
    DmaBuffer moved(static_cast<DmaBuffer&&>(buffer));
    CHECK(!buffer.valid() && buffer.size() == 0 && moved.valid() && moved.bus() == old && arena.live_device_allocations() == 1);
    DmaBuffer other;
    CHECK(other.allocate(arena, 64, 64, DmaZone::Below4G) && arena.live_device_allocations() == 2);
    other = static_cast<DmaBuffer&&>(moved);                       // (the block `other` held is given back)
    CHECK(!moved.valid() && other.bus() == old && arena.live_device_allocations() == 1);
    DmaBuffer& same = other;
    other = static_cast<DmaBuffer&&>(same);                        // (onto itself: kept)
    CHECK(other.valid() && other.bus() == old);
    other.release();
    other.release();
    CHECK(!other.valid() && arena.live_device_allocations() == 0);

    // Alignment below a cache line is raised to one; odd sizes are rounded to it.
    CHECK(other.allocate(arena, 1, 1) && other.size() == kCacheLineBytes && (other.bus() & (kCacheLineBytes - 1)) == 0);
    CHECK(other.allocate(arena, 65, 64) && other.size() == 128);
    CHECK(other.allocate(arena, 8192, 4096, DmaZone::Below4G) && other.size() == 8192);
    CHECK(other.allocate(arena, 3 * 65536 + 1, 65536) && other.size() == 4 * 65536 && (other.bus() & 65535) == 0);

    // What cannot be allocated: nothing, an alignment that is no power of two, sizes that overflow when rounded, more than there is; the buffer is empty after.
    CHECK(!other.allocate(arena, 0) && !other.valid() && arena.live_device_allocations() == 0);
    CHECK(!other.allocate(arena, 100, 4097) && !other.allocate(arena, 100, 96) && !other.valid());
    CHECK(!other.allocate(arena, ~uint64_t{0}) && !other.allocate(arena, ~uint64_t{0} - 4094, 4096) && !other.allocate(arena, ~uint64_t{0} - 62, 64));
    CHECK(!other.allocate(arena, 1ull << 40) && !other.valid());
    arena.fail_after(0);
    CHECK(!other.allocate(arena, 4096) && !other.valid());
    arena.clear_failures();
    CHECK(other.allocate(arena, 4096) && other.valid());
  }
  // The destructor gave the last one back.
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// --- Table formats. Each records what the builder says it wrote: `shadow` holds the last reported contents of every reported byte, so comparing it with
// the memory proves that no entry changed without the unit being told.

struct Recorder {
  mutable std::map<uint64_t, uint8_t> shadow;
  mutable uint64_t fresh_calls = 0, entry_calls = 0, entry_bytes = 0;
  void record(ConstByteView entries, bool fresh) const {
    fresh ? ++fresh_calls : ++entry_calls;
    if (!fresh) entry_bytes += entries.size();
    for (uint64_t i = 0; i < entries.size(); ++i) shadow[dma_bus_address(entries.data()) + i] = entries[i];
  }
  // True if every byte ever reported still holds what was last reported.
  bool consistent() const {
    for (const auto& [address, byte] : shadow)
      if (*dma_pointer(address) != byte) return false;
    return true;
  }
};

// Two levels of 1024 32-bit entries over 4 KiB pages (the shape of the Rockchip IOMMU): bit 0 valid, bits 1..11 flags, the rest the address.
struct TwoLevel32 final : IPageTableFormat, Recorder {
  uint64_t table_entry(uint64_t table, uint32_t) const override { return (table & 0xFFFFF000u) | 1; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override { return (physical & 0xFFFFF000u) | (flags & 0xFFE) | 1; }
  bool present(uint64_t entry, uint32_t) const override { return entry & 1; }
  bool is_block(uint64_t, uint32_t) const override { return false; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & 0xFFFFF000u; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & 0xFFFFF000u; }
  void entries_written(ConstByteView entries, bool fresh) const override { record(entries, fresh); }
  static PageTableShape shape(bool big_endian = false) {
    PageTableShape s;
    s.levels = 2;
    s.index_bits[0] = s.index_bits[1] = 10;
    s.page_shift = 12;
    s.entry_bytes = 4;
    s.big_endian = big_endian;
    return s;
  }
};

// 64-bit entries, `bits` per level: bit 0 valid, bit 1 "table" above the last level (clear: a block) and set on pages, flags in bits 2..11 and 52..63.
struct Lpae final : IPageTableFormat, Recorder {
  uint32_t levels;
  explicit Lpae(uint32_t level_count) : levels(level_count) {}
  static constexpr uint64_t kAddress = 0x000FFFFFFFFFF000ull, kFlags = 0xFFF0000000000FFCull;
  uint64_t table_entry(uint64_t table, uint32_t) const override { return (table & kAddress) | 3; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override { return (physical & kAddress) | (flags & kFlags) | (level + 1 == levels ? 3 : 1); }
  bool present(uint64_t entry, uint32_t) const override { return entry & 1; }
  bool is_block(uint64_t entry, uint32_t level) const override { return level + 1 < levels && (entry & 2) == 0; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & kAddress; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & kAddress; }
  void entries_written(ConstByteView entries, bool fresh) const override { record(entries, fresh); }
  static PageTableShape shape(uint8_t level_count = 4, uint8_t bits = 9) {
    PageTableShape s;
    s.levels = level_count;
    for (uint32_t i = 0; i < level_count; ++i) s.index_bits[i] = bits;
    s.page_shift = 12;
    s.entry_bytes = 8;
    return s;
  }
};

// One level of 65536 32-bit entries: the page frame number in bits 0..27, bit 28 valid, bit 29 writeable. An empty entry points at a scratch frame.
struct Flat final : IPageTableFormat, Recorder {
  static constexpr uint64_t kEmpty = 0x0000DEAD;
  uint64_t table_entry(uint64_t, uint32_t) const override { return 0; }   // (never asked for: there is no second level)
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override { return ((physical >> 12) & 0x0FFFFFFF) | (1u << 28) | ((flags & 1) << 29); }
  bool present(uint64_t entry, uint32_t) const override { return (entry >> 28) & 1; }
  bool is_block(uint64_t, uint32_t) const override { return false; }
  uint64_t table_address(uint64_t, uint32_t) const override { return 0; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return (entry & 0x0FFFFFFF) << 12; }
  uint64_t empty_entry(uint32_t) const override { return kEmpty; }
  void entries_written(ConstByteView entries, bool fresh) const override { record(entries, fresh); }
  static PageTableShape shape() {
    PageTableShape s;
    s.levels = 1;
    s.index_bits[0] = 16;
    s.page_shift = 12;
    s.entry_bytes = 4;
    return s;
  }
};

bool unmapped(const PageTableBuilder& tables, uint64_t address, uint64_t bytes, uint64_t step = 4096) {
  for (uint64_t offset = 0; offset < bytes; offset += step)
    if (tables.translate(address + offset).has_value()) return false;
  return true;
}
bool mapped(const PageTableBuilder& tables, uint64_t address, uint64_t physical, uint64_t bytes, uint64_t step = 4096) {
  for (uint64_t offset = 0; offset < bytes; offset += step) {
    const Optional<uint64_t> got = tables.translate(address + offset + 0x123 % step);
    if (!got.has_value() || *got != physical + offset + 0x123 % step) return false;
  }
  return true;
}

void test_shapes() {
  PageTableShape s = TwoLevel32::shape();
  CHECK(s.valid() && s.address_bits() == 32 && s.span_shift(0) == 22 && s.span_shift(1) == 12 && s.table_bytes(0) == 4096 && s.table_bytes(1) == 4096);
  s = Lpae::shape();
  CHECK(s.valid() && s.address_bits() == 48 && s.span_shift(0) == 39 && s.span_shift(2) == 21 && s.span_shift(3) == 12 && s.table_bytes(3) == 4096);
  s = Flat::shape();
  CHECK(s.valid() && s.address_bits() == 28 && s.span_shift(0) == 12 && s.table_bytes(0) == 262144);
  s = Lpae::shape(4, 13);
  CHECK(s.valid() && s.address_bits() == 64);

  // Shapes the builder refuses, and a builder that was never set up.
  DmaArena arena;
  TwoLevel32 format;
  PageTableBuilder tables(arena, format);
  CHECK(!tables.ready() && tables.root() == 0 && tables.table_count() == 0);
  CHECK(tables.map(0, 0, 4096, 0) == Result::NotReady && !tables.unmap(0, 4096) && !tables.translate(0).has_value());
  uint64_t entry = 5;
  uint32_t level = 5;
  CHECK(!tables.entry_for(0, &entry, &level) && entry == 0 && level == 0);
  PageTableShape bad = TwoLevel32::shape();
  bad.levels = 0;
  CHECK(!bad.valid() && !tables.initialize(bad));
  bad.levels = PageTableShape::kMaxLevels + 1;
  CHECK(!bad.valid() && !tables.initialize(bad));
  bad = TwoLevel32::shape();
  bad.entry_bytes = 2;
  CHECK(!bad.valid() && !tables.initialize(bad));
  bad.entry_bytes = 16;
  CHECK(!bad.valid());
  bad = TwoLevel32::shape();
  bad.index_bits[1] = 0;
  CHECK(!bad.valid() && !tables.initialize(bad));
  bad.index_bits[1] = 21;
  CHECK(!bad.valid() && !tables.initialize(bad));
  bad = Lpae::shape(4, 13);
  bad.page_shift = 13;                       // 65 address bits
  CHECK(!bad.valid() && !tables.initialize(bad));
  bad = TwoLevel32::shape();
  bad.page_shift = 9;
  CHECK(!bad.valid());
  bad.page_shift = 31;
  CHECK(!bad.valid());
  CHECK(!tables.ready() && arena.live_device_allocations() == 0);
  // No memory for the root.
  arena.fail_after(0, true);
  CHECK(!tables.initialize(TwoLevel32::shape()) && !tables.ready());
  arena.clear_failures();
  arena.fail_after(0);                       // (not even for the list of tables)
  CHECK(!tables.initialize(TwoLevel32::shape()) && !tables.ready() && arena.live_device_allocations() == 0);
  arena.clear_failures();
  // Setting up twice starts again with one empty root.
  CHECK(tables.initialize(TwoLevel32::shape()) && tables.map(0x400000, 0x1000, 4096, 0) == Result::Done && tables.table_count() == 2);
  CHECK(tables.initialize(TwoLevel32::shape()) && tables.table_count() == 1 && arena.live_device_allocations() == 1 && unmapped(tables, 0x400000, 4096));
  tables.shutdown();
  tables.shutdown();
  CHECK(!tables.ready() && tables.root() == 0 && arena.live_device_allocations() == 0);
}

void test_two_level(bool big_endian) {
  DmaArena arena;
  {
    TwoLevel32 format;
    PageTableBuilder tables(arena, format);
    CHECK(tables.initialize(TwoLevel32::shape(big_endian), true));
    CHECK(tables.ready() && tables.root() != 0 && tables.root() < 0x100000000ull && (tables.root() & 4095) == 0 && tables.table_count() == 1);
    CHECK(tables.shape().levels == 2 && format.fresh_calls == 1 && format.entry_calls == 0 && arena.device_range_ok(tables.root(), 4096));
    CHECK(unmapped(tables, 0, 1ull << 32, 1ull << 20));

    // Three pages that cross from one second-level table into the next.
    const uint64_t va = 0x003FE000, pa = 0x12340000;
    CHECK(tables.map(va, pa, 3 * 4096, 0x6) == Result::Done);
    CHECK(tables.table_count() == 3 && format.fresh_calls == 3 && format.entry_calls == 2 + 3 && format.entry_bytes == 5 * 4);
    CHECK(mapped(tables, va, pa, 3 * 4096) && unmapped(tables, va - 4096, 4096) && unmapped(tables, va + 3 * 4096, 4096));
    CHECK(*tables.translate(va + 0xFFF) == pa + 0xFFF && *tables.translate(va + 0x2ABC) == pa + 0x2ABC);
    uint64_t entry = 0;
    uint32_t level = 9;
    CHECK(tables.entry_for(va, &entry, &level) && level == 1 && entry == (pa | 0x6 | 1));
    CHECK(tables.entry_for(va + 0x2000, &entry, &level) && level == 1 && entry == ((pa + 0x2000) | 0x6 | 1));
    CHECK(tables.entry_for(0x80000000, &entry, &level) && level == 0 && entry == 0);                 // (no table there: the root's empty entry)
    CHECK(tables.entry_for(va - 4096, &entry, &level) && level == 1 && entry == 0);                  // (a table, an empty slot)
    // The stored bytes: the root's entry 0 points at a table, in the byte order of the shape.
    const uint8_t* root = dma_pointer(tables.root());
    CHECK(tables.entry_for(va, &entry, &level));
    const uint32_t dte = big_endian ? (uint32_t{root[0]} << 24 | uint32_t{root[1]} << 16 | uint32_t{root[2]} << 8 | root[3])
                                    : (uint32_t{root[3]} << 24 | uint32_t{root[2]} << 16 | uint32_t{root[1]} << 8 | root[0]);
    CHECK((dte & 1) == 1 && (dte & 0xFFE) == 0 && arena.device_range_ok(dte & 0xFFFFF000u, 4096));
    const uint8_t* pte = dma_pointer(dte & 0xFFFFF000u) + 0x3FE * 4;
    const uint32_t wanted = static_cast<uint32_t>(pa | 0x6 | 1);
    CHECK(pte[big_endian ? 0 : 3] == static_cast<uint8_t>(wanted >> 24) && pte[big_endian ? 3 : 0] == static_cast<uint8_t>(wanted));
    CHECK(format.consistent());

    // Mapping over any of it changes nothing, wherever the overlap is.
    const uint64_t calls = format.entry_calls;
    CHECK(tables.map(va, 0x55550000, 4096, 0) == Result::AlreadyMapped);
    CHECK(tables.map(va - 2 * 4096, 0x55550000, 3 * 4096, 0) == Result::AlreadyMapped && unmapped(tables, va - 2 * 4096, 2 * 4096));
    CHECK(tables.map(va + 2 * 4096, 0x55550000, 16 * 4096, 0) == Result::AlreadyMapped && unmapped(tables, va + 3 * 4096, 15 * 4096));
    CHECK(mapped(tables, va, pa, 3 * 4096) && format.entry_calls == calls && tables.table_count() == 3 && format.consistent());

    // Ranges that cannot be: unaligned address, physical address or size; empty; beyond 32 bits; a level there is none of.
    CHECK(tables.map(0x1001, 0x2000, 4096, 0) == Result::BadRange && tables.map(0x1000, 0x2001, 4096, 0) == Result::BadRange && tables.map(0x1000, 0x2000, 4095, 0) == Result::BadRange);
    CHECK(tables.map(0x1000, 0x2000, 0, 0) == Result::BadRange && tables.map(0x100000000ull, 0x2000, 4096, 0) == Result::BadRange);
    CHECK(tables.map(0xFFFFF000, 0x2000, 8192, 0) == Result::BadRange && tables.map(0x1000, 0x2000, 1ull << 32, 0) == Result::BadRange);
    CHECK(tables.map(0x1000, 0x2000, 4096, 0, 2) == Result::BadRange && tables.map(~uint64_t{0} - 4095, 0x2000, 4096, 0) == Result::BadRange);
    CHECK(tables.map(0x1000, 0x2000, ~uint64_t{0} - 4095, 0) == Result::BadRange);
    CHECK(!tables.unmap(0x1001, 4096) && !tables.unmap(0x1000, 0) && !tables.unmap(0x1000, 100) && !tables.unmap(0xFFFFF000, 8192) && !tables.unmap(0x100000000ull, 4096));
    CHECK(!tables.translate(0x100000000ull).has_value() && !tables.translate(~uint64_t{0}).has_value());
    CHECK(format.entry_calls == calls && format.consistent());
    // The very last page of the space, and the whole space as one range to unmap.
    CHECK(tables.map(0xFFFFF000, 0x7000, 4096, 0) == Result::Done && *tables.translate(0xFFFFFFFF) == 0x7FFF);

    // Unmap: the middle page, then a range that is mostly holes and missing tables.
    CHECK(tables.unmap(va + 4096, 4096) && unmapped(tables, va + 4096, 4096) && mapped(tables, va, pa, 4096) && mapped(tables, va + 8192, pa + 8192, 4096));
    CHECK(tables.entry_for(va + 4096, &entry, &level) && level == 1 && entry == 0);
    const uint64_t before = format.entry_calls;
    CHECK(tables.unmap(0, 1ull << 32) && unmapped(tables, 0, 1ull << 32, 1ull << 20) && unmapped(tables, va, 3 * 4096) && unmapped(tables, 0xFFFFF000, 4096));
    CHECK(format.entry_calls == before + 3);                    // (exactly the three pages that were left)
    CHECK(tables.unmap(va, 3 * 4096) && format.entry_calls == before + 3);   // (nothing mapped: fine, nothing written)
    // Emptied tables are kept and used again.
    const uint32_t count = tables.table_count();
    CHECK(count == 4 && tables.map(va, pa, 3 * 4096, 0) == Result::Done && tables.table_count() == count && mapped(tables, va, pa, 3 * 4096));
    CHECK(format.consistent());

    // A big mapping: 3 MiB + 4 KiB from the middle of a table.
    CHECK(tables.map(0x40080000, 0x80000000, 0x301000, 0x2) == Result::Done && mapped(tables, 0x40080000, 0x80000000, 0x301000));
    CHECK(tables.unmap(0x40100000, 0x100000) && mapped(tables, 0x40080000, 0x80000000, 0x80000) && unmapped(tables, 0x40100000, 0x100000) &&
          mapped(tables, 0x40200000, 0x80180000, 0x181000));
    CHECK(format.consistent());
    tables.shutdown();
    CHECK(arena.live_device_allocations() == 0 && !tables.ready());
  }
  CHECK(arena.live_heap_allocations() == 0);
}

void test_lpae() {
  DmaArena arena;
  {
    Lpae format(4);
    PageTableBuilder tables(arena, format);
    CHECK(tables.initialize(Lpae::shape()));
    const uint64_t kPage = 4096, k2M = 1ull << 21, k1G = 1ull << 30;
    // Pages need a table at each of the three levels below the root.
    const uint64_t va = 0x0000123456789000ull, pa = 0x0000ABCDE0000000ull;
    CHECK(tables.map(va, pa, 2 * kPage, 0x8000000000000040ull) == Result::Done && tables.table_count() == 4 && mapped(tables, va, pa, 2 * kPage));
    uint64_t entry = 0;
    uint32_t level = 0;
    CHECK(tables.entry_for(va, &entry, &level) && level == 3 && entry == (pa | 0x8000000000000040ull | 3));
    CHECK(format.fresh_calls == 4 && format.entry_calls == 3 + 2 && format.entry_bytes == 5 * 8);

    // Blocks: 2 MiB at level 2, 1 GiB at level 1.
    const uint64_t bva = 0x0000200000000000ull;
    CHECK(tables.map(bva, 0x40000000, 3 * k2M, 0x4, 2) == Result::Done && mapped(tables, bva, 0x40000000, 3 * k2M, 0x10000));
    CHECK(tables.entry_for(bva + k2M + 0x5000, &entry, &level) && level == 2 && entry == ((0x40000000 + k2M) | 0x4 | 1));
    CHECK(*tables.translate(bva + 3 * k2M - 1) == 0x40000000 + 3 * k2M - 1 && unmapped(tables, bva + 3 * k2M, kPage));
    CHECK(tables.map(bva + (1ull << 39), 0x100000000ull, 2 * k1G, 0, 1) == Result::Done && mapped(tables, bva + (1ull << 39), 0x100000000ull, 2 * k1G, 1ull << 24));
    CHECK(tables.entry_for(bva + (1ull << 39) + k1G, &entry, &level) && level == 1 && entry == ((0x100000000ull + k1G) | 1));
    // Blocks must be aligned to their own size, address and physical address and length.
    CHECK(tables.map(bva + 8 * k2M + kPage, 0x40000000, k2M, 0, 2) == Result::BadRange && tables.map(bva + 8 * k2M, 0x40001000, k2M, 0, 2) == Result::BadRange);
    CHECK(tables.map(bva + 8 * k2M, 0x40000000, k2M + kPage, 0, 2) == Result::BadRange && tables.map(bva, 0, k1G, 0, 4) == Result::BadRange);
    CHECK(tables.map(1ull << 48, 0, kPage, 0) == Result::BadRange && tables.map((1ull << 48) - kPage, 0, 2 * kPage, 0) == Result::BadRange);
    CHECK(format.consistent());

    // Nothing maps over a block: not pages inside it, not a bigger block around it, not the same block again; and no block goes where pages (or their
    // table, even emptied) are.
    const uint64_t calls = format.entry_calls;
    const uint32_t count = tables.table_count();
    CHECK(tables.map(bva + k2M + 0x3000, 0x9000, kPage, 0) == Result::AlreadyMapped && tables.map(bva, 0x40000000, k2M, 0, 2) == Result::AlreadyMapped);
    CHECK(tables.map(bva, 0x80000000, k1G, 0, 1) == Result::AlreadyMapped);
    CHECK(tables.map(va & ~(k2M - 1), 0x40000000, k2M, 0, 2) == Result::AlreadyMapped && tables.map(va & ~(k1G - 1), 0x40000000, k1G, 0, 1) == Result::AlreadyMapped);
    CHECK(tables.map(bva + 4 * k2M, 0, 4 * k2M, 0, 2) == Result::Done && tables.map(bva + 2 * k2M, 0, 4 * k2M, 0, 2) == Result::AlreadyMapped);   // (the end overlaps)
    CHECK(tables.unmap(bva + 4 * k2M, 4 * k2M));
    CHECK(format.entry_calls == calls + 8 && tables.table_count() == count && mapped(tables, va, pa, 2 * kPage) && mapped(tables, bva, 0x40000000, 3 * k2M, 0x10000));
    CHECK(tables.unmap(va, 2 * kPage) && unmapped(tables, va, 2 * kPage));
    CHECK(tables.map(va & ~(k2M - 1), 0x40000000, k2M, 0, 2) == Result::AlreadyMapped);   // (the emptied page table still sits in the slot)
    CHECK(tables.map(va, pa, 2 * kPage, 0) == Result::Done);

    // Unmap must not cut a block: nothing changes, not even the pages before it in the same range.
    const uint64_t pva = bva - 4 * kPage;
    CHECK(tables.map(pva, 0x70000000, 4 * kPage, 0) == Result::Done);
    const uint64_t before = format.entry_calls;
    CHECK(!tables.unmap(pva, 4 * kPage + k2M / 2) && !tables.unmap(bva + kPage, kPage) && !tables.unmap(bva + kPage, k2M) && !tables.unmap(bva + k2M / 2, k2M / 2));
    CHECK(!tables.unmap(bva + (1ull << 39) + k2M, k2M) && !tables.unmap(bva + (1ull << 39), k1G - kPage));
    CHECK(format.entry_calls == before && mapped(tables, pva, 0x70000000, 4 * kPage) && mapped(tables, bva, 0x40000000, 3 * k2M, 0x10000) && format.consistent());
    // Whole blocks go, with pages before and holes after; the other blocks stay.
    CHECK(tables.unmap(pva, 4 * kPage + 2 * k2M) && unmapped(tables, pva, 4 * kPage) && unmapped(tables, bva, 2 * k2M, 0x10000) && mapped(tables, bva + 2 * k2M, 0x40000000 + 2 * k2M, k2M, 0x10000));
    CHECK(format.entry_calls == before + 4 + 2);
    CHECK(tables.unmap(bva + 2 * k2M, 6 * k2M) && unmapped(tables, bva, 8 * k2M, 0x10000));
    CHECK(tables.unmap(bva + (1ull << 39) + k1G, k1G) && mapped(tables, bva + (1ull << 39), 0x100000000ull, k1G, 1ull << 24) && unmapped(tables, bva + (1ull << 39) + k1G, k1G, 1ull << 24));
    // Where a block was, pages can go now (the slot is empty again), and the whole space can be unmapped in one call.
    CHECK(tables.map(bva + kPage, 0x5000, kPage, 0) == Result::Done && *tables.translate(bva + kPage + 7) == 0x5007);
    CHECK(tables.unmap(0, 1ull << 48) && unmapped(tables, va, 2 * kPage) && unmapped(tables, bva, 8 * k2M, 0x10000) && unmapped(tables, bva + (1ull << 39), 2 * k1G, 1ull << 24));
    CHECK(format.consistent());
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);

  // A space of all 64 address bits (4 levels of 13 bits): the top page, and ranges that would wrap.
  {
    Lpae format(4);
    PageTableBuilder tables(arena, format);
    CHECK(tables.initialize(Lpae::shape(4, 13)) && tables.shape().address_bits() == 64);
    const uint64_t top = ~uint64_t{0} - 4095;
    CHECK(tables.map(top, 0x9000, 4096, 0) == Result::Done && *tables.translate(~uint64_t{0}) == 0x9FFF && *tables.translate(top) == 0x9000);
    CHECK(tables.map(top - 4096, 0xA000, 4096, 0) == Result::Done && tables.map(top - 4096, 0xA000, 8192, 0) == Result::AlreadyMapped);
    CHECK(tables.map(top, 0x9000, 8192, 0) == Result::BadRange && tables.map(top - 4096, 0x9000, 3 * 4096, 0) == Result::BadRange && tables.map(8192, 0, ~uint64_t{0} - 4095, 0) == Result::BadRange);
    CHECK(!tables.unmap(top, 8192) && !tables.unmap(8192, ~uint64_t{0} - 4095));
    CHECK(tables.map(0, 0xB000, 4096, 0) == Result::Done && *tables.translate(0) == 0xB000);
    CHECK(tables.unmap(top - 4096, 8192) && unmapped(tables, top - 4096, 8192) && *tables.translate(0xFFF) == 0xBFFF);
    // From address 0 to the last page in one call (the largest range a caller can name).
    CHECK(tables.map(top, 0x9000, 4096, 0) == Result::Done && tables.unmap(0, ~uint64_t{0} - 4095) && unmapped(tables, 0, 4096) && mapped(tables, top, 0x9000, 4096));
    CHECK(format.consistent());
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_flat() {
  DmaArena arena;
  {
    Flat format;
    PageTableBuilder tables(arena, format);
    CHECK(tables.initialize(Flat::shape()) && tables.table_count() == 1 && (tables.root() & 4095) == 0 && arena.live_device_bytes() == 262144);
    // Every entry starts as the format's empty entry, which is not present.
    uint64_t entry = 0;
    uint32_t level = 7;
    CHECK(tables.entry_for(0x5000, &entry, &level) && level == 0 && entry == Flat::kEmpty && tables.entry_for(0xFFFF000, &entry, &level) && entry == Flat::kEmpty);
    CHECK(unmapped(tables, 0, 1ull << 28, 1ull << 16));
    CHECK(tables.map(0x10000, 0x2345000, 16 * 4096, 1) == Result::Done && tables.table_count() == 1 && format.entry_calls == 16 && mapped(tables, 0x10000, 0x2345000, 16 * 4096));
    CHECK(tables.entry_for(0x11000, &entry, &level) && level == 0 && entry == (0x2346 | (1u << 28) | (1u << 29)));
    CHECK(tables.map(0x1F000, 0, 8192, 0) == Result::AlreadyMapped && tables.map(1ull << 28, 0, 4096, 0) == Result::BadRange && tables.map(0, 0, 4096, 0, 1) == Result::BadRange);
    CHECK(tables.map(0xFFFF000, 0xFFFFF000, 4096, 0) == Result::Done && *tables.translate(0xFFFFFFF) == 0xFFFFFFFF);
    // Unmapped entries go back to the empty entry, and the whole table can be walked in one call.
    CHECK(tables.unmap(0x12000, 4 * 4096) && tables.entry_for(0x13000, &entry, &level) && entry == Flat::kEmpty && unmapped(tables, 0x12000, 4 * 4096));
    CHECK(mapped(tables, 0x10000, 0x2345000, 2 * 4096) && mapped(tables, 0x16000, 0x234B000, 10 * 4096));
    CHECK(tables.unmap(0, 1ull << 28) && unmapped(tables, 0, 1ull << 28, 4096) && format.entry_calls == 17 + 4 + 13 && format.consistent());
    // No memory is needed to map once the table exists.
    arena.fail_after(0);
    CHECK(tables.map(0x10000, 0x2345000, 16 * 4096, 0) == Result::Done);
    arena.clear_failures();
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// Out of memory at every allocation a mapping makes: the call fails, leaves nothing of itself mapped, tells the unit about every entry it touched, and the
// same call works once there is memory again; nothing leaks.
template <class Format>
void oom_sweep(Format& format_template, const PageTableShape& shape, uint64_t va, uint64_t pa, uint64_t bytes, uint32_t leaf_level, uint64_t step, const char* what) {
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 200; ++n) {
    DmaArena arena;
    bool done = false;
    {
      Format format = format_template;
      PageTableBuilder tables(arena, format);
      CHECK(tables.initialize(shape));
      // Something mapped before, which must survive the failure.
      CHECK(tables.map(va - 2 * step, 0x60000000, step, 0, leaf_level) == Result::Done);
      arena.fail_after(n);
      const Result result = tables.map(va, pa, bytes, 0, leaf_level);
      arena.clear_failures();
      if (result == Result::Done) {
        done = true;
        CHECK(mapped(tables, va, pa, bytes, step));
      } else {
        ++failures;
        CHECK(result == Result::OutOfMemory);
        CHECK(unmapped(tables, va, bytes, step) && mapped(tables, va - 2 * step, 0x60000000, step, step) && format.consistent());
        CHECK(tables.map(va, pa, bytes, 0, leaf_level) == Result::Done && mapped(tables, va, pa, bytes, step) && format.consistent());
        CHECK(tables.unmap(va, bytes) && unmapped(tables, va, bytes, step));
      }
      tables.shutdown();
      CHECK(arena.live_device_allocations() == 0);
    }
    if (arena.live_heap_allocations() != 0 || arena.live_device_allocations() != 0) {
      printf("FAILED: %s leaks with the allocation %u failing\n", what, n);
      ++g_failed;
    }
    if (done) {
      if (failures == 0) {
        printf("FAILED: %s never ran out of memory\n", what);
        ++g_failed;
      }
      return;
    }
  }
  printf("FAILED: %s never succeeded\n", what);
  ++g_failed;
}

void test_out_of_memory() {
  TwoLevel32 two;
  // Crosses three second-level tables.
  oom_sweep(two, TwoLevel32::shape(), 0x007FD000, 0x10000000, 0x400000 + 6 * 4096, 1, 4096, "two-level pages");
  Lpae lpae(4);
  // Pages in a part of the space where the three lower levels are all missing, crossing into a second last-level table.
  oom_sweep(lpae, Lpae::shape(), 0x00007F00001FE000ull, 0x30000000, 4 * 4096, 3, 4096, "four-level pages");
  // Blocks crossing into a second level-2 table.
  oom_sweep(lpae, Lpae::shape(), 0x00005000BFC00000ull, 0x40000000, 4ull << 21, 2, 1ull << 21, "four-level blocks");
}

}  // namespace

int main() {
  test_arena();
  test_dma_buffer();
  test_shapes();
  test_two_level(false);
  test_two_level(true);
  test_lpae();
  test_flat();
  test_out_of_memory();
  if (g_failed) {
    printf("DriverMemoryTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("DriverMemoryTest: all passed\n");
  return 0;
}
