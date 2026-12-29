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

// Section 9 "Aliasing PPGTT" of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: the unit's own PPGTT (aliasing and per-process) for the three
// chips, walked the way the hardware walks it (the directory from the GGTT slots, the table from the PDE, the page from the PTE), the
// scratch table, the procedure for directory changes (entries, read back, flush) through the real MemoryAndSubmission GGTT, the global and
// per-engine enable values of section 7 step 8, every allocation failure, and several threads mapping into one space at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Ppgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = 1ull << 20;

Gen7Variant variant(uint16_t device, bool edram = false) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  v.edram = edram;
  return v;
}

const Gen7Variant kIvb = variant(0x0162), kByt = variant(0x0f31), kHsw = variant(0x0416), kHswE = variant(0x0d22, true);

// Fake slots: a GGTT entry array of 2^16 slots with a log of each write call, and a failure switch.
struct FakeSlots final : IIntelGen7DirectorySlots {
  std::vector<uint32_t> ggtt = std::vector<uint32_t>(1u << 16, 0x55);
  std::vector<std::pair<uint64_t, uint32_t>> writes;   // (first slot, count)
  uint64_t next = 16 * 7;                              // first free slot (a multiple of 16)
  bool full = false;
  MemStatus fail_write = MemStatus::Ok;
  uint32_t allocated = 0, released = 0;
  MemStatus allocate_directory(uint64_t* first) override {
    if (full || next + 512 > ggtt.size()) return MemStatus::NoSpace;
    *first = next;
    next += 512;
    ++allocated;
    return MemStatus::Ok;
  }
  MemStatus write_directory(uint64_t first, ArrayView<const uint32_t> entries) override {
    if (fail_write != MemStatus::Ok) return fail_write;
    writes.push_back({first, static_cast<uint32_t>(entries.size())});
    uint64_t i = first;
    for (uint32_t e : entries) ggtt[i++] = e;
    return MemStatus::Ok;
  }
  void release_directory(uint64_t) override { ++released; }
};

// The hardware's walk (section 9): directory entry from the GGTT slots, page table from its 40-bit address, the PTE.
bool walk(const Gen7Variant& v, const FakeSlots& slots, uint64_t first_slot, uint64_t address, uint32_t* pte_out) {
  const uint32_t pde = slots.ggtt[first_slot + ((address >> 22) & 511)];
  if ((pde & 1u) == 0) return false;
  if ((pde & 0xFFEu & ~0xFF0u) != 0) return false;   // a PDE carries only the valid bit among the control bits
  const uint64_t table = (uint64_t{pde & 0xFF0u} << 28) | (pde & 0xFFFFF000u);
  const uint32_t* entries = reinterpret_cast<const uint32_t*>(table);
  *pte_out = entries[(address >> 12) & 1023];
  (void)v;
  return true;
}

uint32_t expected_pte(const Gen7Variant& v, uint64_t physical, Gen7Usage usage, bool ro) {
  uint32_t e = 0xdeadbeef;
  return encode_pte(v, physical, usage, ro, true, &e) == MemStatus::Ok ? e : 0xdeadbeef;
}

void test_scratch(const Gen7Variant& v) {
  drivertest::DmaArena arena{8 * MiB};
  IntelGen7PpgttScratch scratch;
  CHECK(scratch.initialize(v, arena) == MemStatus::Ok);
  const Gen7Pte s = decode_pte(v, scratch.pte());
  CHECK(s.valid && s.address == scratch.page());
  CHECK(s.writable == !v.byt());   // read-only on Bay Trail (section 9 "Scratch")
  CHECK(s.cache == (v.ivb() ? kIvbUncached : 0u));
  const uint32_t* table = reinterpret_cast<const uint32_t*>(scratch.table());
  for (uint32_t i = 0; i < kPpgttTableEntries; ++i) CHECK(table[i] == scratch.pte());
  // The PDE: (table & 0xfffff000) | ((table >> 28) & 0xff0) | 1 on every chip.
  const uint64_t t = scratch.table();
  CHECK(scratch.pde() == static_cast<uint32_t>((t & 0xFFFFF000u) | ((t >> 28) & 0xFF0u) | 1u));
  CHECK(arena.live_device_allocations() == 2);
  scratch.release();
  CHECK(arena.live_device_allocations() == 0);
  // Out of memory at each allocation: nothing kept.
  for (uint32_t n = 0; n < 2; ++n) {
    arena.fail_after(n, true);
    CHECK(scratch.initialize(v, arena) == MemStatus::OutOfMemory);
    CHECK(arena.live_device_allocations() == 0 && !scratch.ready());
    arena.clear_failures();
  }
}

void test_space(const Gen7Variant& v) {
  drivertest::DmaArena arena{16 * MiB};
  IntelGen7PpgttScratch scratch;
  CHECK(scratch.initialize(v, arena) == MemStatus::Ok);
  FakeSlots slots;
  IntelGen7Ppgtt a(v, arena, slots, scratch), b(v, arena, slots, scratch);
  CHECK(a.map(0, 0x10000, 4096, {}) == MemStatus::NotReady);
  CHECK(a.initialize() == MemStatus::Ok && b.initialize() == MemStatus::Ok);
  CHECK(a.initialize() == MemStatus::Busy);
  CHECK(a.first_slot() % 16 == 0 && b.first_slot() % 16 == 0 && a.first_slot() != b.first_slot());
  CHECK(a.pp_dir() == static_cast<uint32_t>((a.first_slot() * 4) << 10));
  // Every directory entry on the scratch table, written in one call.
  for (uint32_t i = 0; i < 512; ++i) CHECK(slots.ggtt[a.first_slot() + i] == scratch.pde());
  CHECK(slots.writes.size() == 2 && slots.writes[0].second == 512);

  // A mapping of three pages crossing a directory boundary (4 MiB).
  void* memory = arena.allocate_dma(3 * 4096, 4096);
  const uint64_t bus = reinterpret_cast<uint64_t>(memory);
  const uint64_t address = 0x400000 - 4096;
  const uint64_t gen0 = a.generation();
  slots.writes.clear();
  CHECK(a.map(address, bus, 3 * 4096, {Gen7Usage::Shared, false}) == MemStatus::Ok);
  CHECK(a.generation() > gen0);
  CHECK(slots.writes.size() == 1 && slots.writes[0].first == a.first_slot() && slots.writes[0].second == 2);   // PDEs 0 and 1 only
  for (uint32_t i = 0; i < 3; ++i) {
    uint32_t e = 0;
    CHECK(walk(v, slots, a.first_slot(), address + i * 4096, &e));
    CHECK(e == expected_pte(v, bus + i * 4096, Gen7Usage::Shared, false));
    CHECK(a.translate(address + i * 4096).value_or(0) == bus + i * 4096);
    uint32_t viaentry = 0;
    CHECK(a.entry(address + i * 4096, &viaentry) && viaentry == e);
  }
  if (v.hsw()) {
    uint32_t e = 0;
    CHECK(walk(v, slots, a.first_slot(), address, &e));
    CHECK(decode_pte(v, e).cache < 8);   // section 9: PPGTT entries keep cache values below 8 (eDRAM parts too)
  }
  // The neighbour on the same table maps scratch; b is untouched.
  uint32_t e = 0;
  CHECK(walk(v, slots, a.first_slot(), address - 4096, &e) && e == scratch.pte());
  CHECK(walk(v, slots, b.first_slot(), address, &e) && e == scratch.pte());
  CHECK(!b.translate(address).has_value());
  CHECK(a.page_tables() == 2);
  // Mapped twice: refused, nothing changed.
  CHECK(a.map(address + 4096, bus, 4096, {}) == MemStatus::Busy);
  // Unmap: back to scratch, the generation moves, the tables stay (no directory write).
  const uint64_t gen1 = a.generation();
  slots.writes.clear();
  CHECK(a.unmap(address, 2 * 4096) == MemStatus::Ok);
  CHECK(a.generation() > gen1 && slots.writes.empty());
  CHECK(walk(v, slots, a.first_slot(), address, &e) && e == scratch.pte());
  CHECK(walk(v, slots, a.first_slot(), address + 2 * 4096, &e) && e == expected_pte(v, bus + 2 * 4096, Gen7Usage::Shared, false));
  // Read-only: Bay Trail's writable bit; the other chips have none.
  if (v.byt()) {
    CHECK(a.map(0x7fff0000, bus, 4096, {Gen7Usage::Uncached, true}) == MemStatus::Ok);
    CHECK(walk(v, slots, a.first_slot(), 0x7fff0000, &e) && !decode_pte(v, e).writable);
  } else {
    CHECK(a.map(0x7fff0000, bus, 4096, {Gen7Usage::Uncached, true}) == MemStatus::BadArgument);
  }
  // Ranges against section 9: page alignment, the 2 GiB space, the PTE's address bits (Haswell 39, else 40).
  CHECK(a.map(0x1001, bus, 4096, {}) == MemStatus::BadArgument);
  CHECK(a.map(0x1000, bus + 8, 4096, {}) == MemStatus::BadArgument);
  CHECK(a.map(0x1000, bus, 0, {}) == MemStatus::BadArgument);
  CHECK(a.map(0x80000000ull - 4096, bus, 2 * 4096, {}) == MemStatus::BadArgument);
  const uint64_t wide = 1ull << pte_address_bits(v);
  CHECK(a.map(0x1000, wide, 4096, {}) == MemStatus::BadArgument);
  CHECK(a.map(0x1000, wide - 4096, 2 * 4096, {}) == MemStatus::BadArgument);
  CHECK(a.map(0x1000, (1ull << 38), 4096, {}) == MemStatus::Ok);   // below 512 GiB: fine on every chip
  CHECK(a.map(0x1000, bus, 4096, {Gen7Usage::Count, false}) == MemStatus::BadArgument);
  CHECK(a.unmap(0x1001, 4096) == MemStatus::BadArgument && a.unmap(0x7ffff000, 2 * 4096) == MemStatus::BadArgument);

  // Shutdown gives the slots back and frees every table.
  a.shutdown();
  b.shutdown();
  CHECK(slots.released == 2);
  arena.deallocate(memory);
  scratch.release();
  CHECK(arena.live_device_allocations() == 0);
}

void test_failures(const Gen7Variant& v) {
  drivertest::DmaArena arena{16 * MiB};
  IntelGen7PpgttScratch scratch;
  FakeSlots slots;
  {
    IntelGen7Ppgtt p(v, arena, slots, scratch);
    CHECK(p.initialize() == MemStatus::NotReady);   // no scratch yet
  }
  CHECK(scratch.initialize(v, arena) == MemStatus::Ok);
  const uint64_t base_device = arena.live_device_allocations(), base_heap = arena.live_heap_allocations();
  // initialize() failing at every allocation.
  for (uint32_t n = 0;; ++n) {
    IntelGen7Ppgtt p(v, arena, slots, scratch);
    arena.fail_after(n);
    const MemStatus st = p.initialize();
    arena.clear_failures();
    if (st == MemStatus::Ok) break;
    CHECK(st == MemStatus::OutOfMemory);
    CHECK(slots.allocated == slots.released);
    CHECK(n < 16);
    if (n >= 16) break;
  }
  CHECK(arena.live_device_allocations() == base_device && arena.live_heap_allocations() == base_heap);
  // No GGTT room, and a failing directory write: nothing held.
  {
    IntelGen7Ppgtt p(v, arena, slots, scratch);
    slots.full = true;
    CHECK(p.initialize() == MemStatus::NoSpace);
    slots.full = false;
    slots.fail_write = MemStatus::Timeout;
    CHECK(p.initialize() == MemStatus::Timeout && !p.ready());
    slots.fail_write = MemStatus::Ok;
    CHECK(slots.allocated == slots.released);
  }
  CHECK(arena.live_device_allocations() == base_device && arena.live_heap_allocations() == base_heap);
  // map() failing at every allocation: the range stays unmapped.
  IntelGen7Ppgtt p(v, arena, slots, scratch);
  CHECK(p.initialize() == MemStatus::Ok);
  void* memory = arena.allocate_dma(4096, 4096);
  const uint64_t bus = reinterpret_cast<uint64_t>(memory);
  for (uint32_t n = 0;; ++n) {
    arena.fail_after(n);
    const MemStatus st = p.map(0x12345000, bus, 4096, {});
    arena.clear_failures();
    if (st == MemStatus::Ok) break;
    CHECK(st == MemStatus::OutOfMemory && !p.translate(0x12345000).has_value());
    if (n >= 8) break;
  }
  CHECK(p.translate(0x12345000).value_or(0) == bus);
  // A directory write that fails during map(): the mapping is taken out again.
  slots.fail_write = MemStatus::NoWake;
  CHECK(p.map(0x40000000, bus, 4096, {}) == MemStatus::NoWake);
  CHECK(!p.translate(0x40000000).has_value());
  slots.fail_write = MemStatus::Ok;
  arena.deallocate(memory);
}

// Through the real MemoryAndSubmission GGTT: the slots are a 64 KiB-aligned GGTT allocation and the PDEs go through BAR 0's GTT window,
// the last read back, then GFX_FLSH_CNTL_GEN6.
struct Window final : hardware::driver::IRegisterSpace {
  explicit Window(uint64_t entries) : e(entries, 0) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    ++reads;
    if (bytes != 4 || offset / 4 >= e.size()) return ~uint64_t{0};
    last_read = offset / 4;
    return e[offset / 4];
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes == 4 && offset / 4 < e.size()) e[offset / 4] = static_cast<uint32_t>(value);
  }
  uint64_t length() const override { return e.size() * 4; }
  std::vector<uint32_t> e;
  uint64_t reads = 0, last_read = 0;
};

void test_ggtt_slots(const Gen7Variant& v) {
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  gt.follow_forcewake(true);
  drivertest::DmaArena arena{16 * MiB};
  im::IntelMemForcewake fw(gt.regs, time, {mem_device(v)});
  im::IntelMemUncore uncore(gt.regs, time, fw, mem_device(v));
  im::IntelMemTlb tlb(uncore);
  constexpr uint64_t kEntries = 256 * 1024;
  Window window(kEntries);
  im::IntelMemGgtt ggtt(window, uncore, tlb, arena);
  void* page = arena.allocate_dma(4096, 4096);
  im::GgttConfig config;
  config.entries = kEntries;
  config.mappable_bytes = 256 * MiB;
  config.scratch_bus = reinterpret_cast<uint64_t>(page);
  CHECK(ggtt.initialize(config) == MemStatus::Ok);
  IntelGen7GgttDirectorySlots slots(ggtt);
  IntelGen7PpgttScratch scratch;
  CHECK(scratch.initialize(v, arena) == MemStatus::Ok);
  IntelGen7Ppgtt p(v, arena, slots, scratch);
  const size_t flushes = gt.regs.writes_to(0x101008).size();
  CHECK(p.initialize() == MemStatus::Ok);
  CHECK(p.first_slot() % 16 == 0);
  for (uint32_t i = 0; i < 512; ++i) CHECK(window.e[p.first_slot() + i] == scratch.pde() && ggtt.entry(p.first_slot() + i) == scratch.pde());
  CHECK(window.last_read == p.first_slot() + 511);                       // the last one written is read back
  CHECK(gt.regs.writes_to(0x101008).size() == flushes + 1);              // then the flush
  void* memory = arena.allocate_dma(4096, 4096);
  CHECK(p.map(0x40000000, reinterpret_cast<uint64_t>(memory), 4096, {}) == MemStatus::Ok);
  const uint64_t slot = p.first_slot() + (0x40000000u >> 22);
  CHECK(window.e[slot] != scratch.pde() && (window.e[slot] & 1u) && window.last_read == slot);
  CHECK(gt.regs.writes_to(0x101008).size() == flushes + 2);
  // The GGTT keeps the directory in its shadow: a resume restore writes it again.
  window.e[slot] = 0;
  CHECK(ggtt.restore() == MemStatus::Ok && window.e[slot] == ggtt.entry(slot) && window.e[slot] != 0);
  p.shutdown();
  CHECK(window.e[slot] == ggtt.scratch_entry());   // the released range goes back to the GGTT scratch
  arena.deallocate(memory);
  arena.deallocate(page);
}

// Section 7 step 8 and the per-engine enable of section 9, applied to the register model.
void test_enable_values(const Gen7Variant& v) {
  drivertest::FakeIntelGen7Gt gt;
  gt.plain(0x14090, 0x4);           // a firmware bit that survives
  gt.plain(0x4090, 0x10 | 0x40);    // bit 4 set by firmware, bit 6 (Haswell clock gating)
  gt.masked(kRenderBase + 0x29c);
  IntelGen7RawMmio mmio(gt.regs);
  CHECK(apply(mmio, ppgtt_global_ops(v)) == MemStatus::Ok);
  CHECK(gt.regs.peek(0x14090) == (0x4u | 0x300u));
  CHECK(gt.regs.peek(0x4090) == (v.hsw() ? 0x58u : 0x48u));
  CHECK(apply(mmio, ppgtt_engine_ops(kRenderBase, 0x00700000u)) == MemStatus::Ok);
  CHECK(gt.regs.wrote_in_order({{kRenderBase + 0x220, 0xFFFFFFFFu}, {kRenderBase + 0x228, 0x00700000u}, {kRenderBase + 0x29c, 0x02000200u}}));
  CHECK((gt.regs.peek(kRenderBase + 0x29c) & 0x200u) != 0);
}

// Several threads map and unmap their own ranges of one space; the walk always finds what each thread mapped.
void test_threads(const Gen7Variant& v) {
  drivertest::DmaArena arena{64 * MiB};
  IntelGen7PpgttScratch scratch;
  CHECK(scratch.initialize(v, arena) == MemStatus::Ok);
  FakeSlots slots;
  IntelGen7Ppgtt p(v, arena, slots, scratch);
  CHECK(p.initialize() == MemStatus::Ok);
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 6; ++t) {
    threads.emplace_back([&, t] {
      void* memory = arena.allocate_dma(4096, 4096);
      const uint64_t bus = reinterpret_cast<uint64_t>(memory);
      for (uint32_t i = 0; i < 200; ++i) {
        const uint64_t address = (uint64_t{t} << 26) + (uint64_t{i % 16} << 22) + 0x3000;   // each thread inside its own 64 MiB
        if (p.map(address, bus, 4096, {}) != MemStatus::Ok) ++bad;
        if (p.translate(address).value_or(0) != bus) ++bad;
        if (p.unmap(address, 4096) != MemStatus::Ok) ++bad;
      }
      arena.deallocate(memory);
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(bad.load() == 0);
}

}  // namespace

int main() {
  for (const Gen7Variant& v : {kIvb, kByt, kHsw, kHswE}) {
    test_scratch(v);
    test_space(v);
    test_failures(v);
    test_ggtt_slots(v);
    test_enable_values(v);
  }
  test_threads(kHsw);
  if (g_failed) {
    printf("IntelGen7PpgttTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7PpgttTest: all passed\n");
  return 0;
}
