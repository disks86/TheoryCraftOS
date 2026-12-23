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

// The AGX memory managers above the UAT tables (Agx.md 9.1.5, 9.1.6, 10.10, 17.3): the chunked heaps with 0x80 granularity and deferred
// frees, the firmware address space (context 0) with its five kernel heaps, RTKit and timestamp windows, MMIO window guard pages and the
// buffer-manager control page, and user VMs with the reserved page, the per-VM heaps and every VM_BIND rule. Translations are checked
// with a walker written from 9.1.1, independent of the driver's; allocation failure is injected at every index; several threads allocate
// from the firmware heaps at once.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxFirmwareSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxVm.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace hardware::agx::uat;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kOas = 42;

struct RecordingTlb final : IAgxTlb {
  struct Op {
    char kind;
    uint64_t operand;
  };
  std::mutex mutex;
  std::vector<Op> ops;
  void add(char kind, uint64_t operand) {
    std::lock_guard<std::mutex> guard(mutex);
    ops.push_back({kind, operand});
  }
  void invalidate_all() override { add('A', 0); }
  void invalidate_asid(uint64_t operand) override { add('S', operand); }
  void invalidate_page(uint64_t operand) override { add('P', operand); }
  void invalidate_range(uint64_t operand) override { add('R', operand); }
  void sync() override { add('D', 0); }
  size_t count(char kind) {
    std::lock_guard<std::mutex> guard(mutex);
    size_t n = 0;
    for (const Op& op : ops) n += op.kind == kind;
    return n;
  }
  bool any_asid(uint32_t asid) {   // a page or range invalidation for this ASID
    std::lock_guard<std::mutex> guard(mutex);
    for (const Op& op : ops)
      if ((op.kind == 'P' || op.kind == 'R') && (op.operand >> 48) == asid) return true;
    return false;
  }
};

// A walker written from 9.1.1: the physical address `va` translates to through the table at `root_bus`, or ~0 for a fault.
uint64_t walk(uint64_t root_bus, uint64_t va, uint64_t* leaf = nullptr) {
  const uint64_t mask = ((uint64_t{1} << kOas) - 1) & ~uint64_t{0x3FFF};
  const uint64_t indices[3] = {(va >> 36) & 7, (va >> 25) & 0x7FF, (va >> 14) & 0x7FF};
  uint64_t table = root_bus;
  for (int level = 0; level < 3; ++level) {
    uint64_t entry;
    memcpy(&entry, reinterpret_cast<const uint8_t*>(table) + indices[level] * 8, 8);
    if ((entry & 3) != 3) return ~uint64_t{0};
    if (level == 2) {
      if (leaf) *leaf = entry;
      return (entry & mask) | (va & 0x3FFF);
    }
    table = entry & mask;
  }
  return ~uint64_t{0};
}
// AP, UXN, PXN and attribute of a leaf.
struct Leaf {
  uint32_t ap, uxn, pxn, attr;
  bool ng;
};
Leaf decode(uint64_t entry) {
  return {uint32_t((entry >> 6) & 3), uint32_t((entry >> 54) & 1), uint32_t((entry >> 53) & 1), uint32_t((entry >> 2) & 7), ((entry >> 11) & 1) != 0};
}

// A mapper over one half's tables that records what it was asked to do.
struct TablesMapper final : IAgxMapper {
  AgxUatTables& tables;
  bool user;
  int maps = 0, unmaps = 0;
  bool fail_next_map = false;
  TablesMapper(AgxUatTables& t, bool u) : tables(t), user(u) {}
  Status map(uint64_t va, uint64_t physical, uint64_t bytes, Protection protection, bool repeat) override {
    if (fail_next_map) {
      fail_next_map = false;
      return Status::OutOfMemory;
    }
    ++maps;
    return tables.map(va, physical, bytes, protection, user, repeat);
  }
  Status unmap(uint64_t va, uint64_t bytes) override {
    ++unmaps;
    return tables.unmap(va, bytes);
  }
};

// 32 KiB alignment (the tiler heap's blocks, 10.13): inside a chunk and across growth from a chunk end that is only 16 KiB aligned.
void test_heap_large_alignment() {
  DmaArena arena;
  AgxUatTables tables(arena, kOas, true);
  CHECK(tables.allocate_root() == Status::Ok);
  TablesMapper mapper(tables, false);
  const uint64_t base = 0xffffffa800004000ull;   // 16 KiB but not 32 KiB aligned
  AgxHeap heap(arena, mapper, {base, 0x400000, 0x4000, Protection::GpuSharedRw, false});
  CHECK(heap.valid());
  AgxAllocation a, b, c;
  CHECK(heap.allocate(0x80, 0x80, &a) == Status::Ok && a.gpu == base);
  CHECK(heap.allocate(0x20000, 0x8000, &b) == Status::Ok && (b.gpu & 0x7fff) == 0 && b.gpu > a.gpu && b.cpu.size() == 0x20000);
  CHECK(heap.allocate(0x20000, 0x8000, &c) == Status::Ok && (c.gpu & 0x7fff) == 0 && c.gpu >= b.gpu + 0x20000);
  for (const AgxAllocation* x : {&b, &c}) {
    uint64_t leaf = 0;
    CHECK(walk(tables.root_bus(), x->gpu, &leaf) == driver::dma_bus_address(x->cpu.data()));
    CHECK(walk(tables.root_bus(), x->gpu + 0x1ffff, &leaf) == driver::dma_bus_address(x->cpu.data()) + 0x1ffff);
  }
  CHECK(heap.free(b.gpu) == Status::Ok && heap.free(c.gpu) == Status::Ok && heap.free(a.gpu) == Status::Ok);
  // The hole before an aligned chunk counts against the range.
  AgxHeap small(arena, mapper, {0xffffffa900000000ull, 0x8000, 0x4000, Protection::GpuSharedRw, false});
  CHECK(small.allocate(0x80, 0x80, &a) == Status::Ok);
  CHECK(small.allocate(0x4000, 0x8000, &b) == Status::OutOfMemory);   // the next 32 KiB boundary leaves no room
  CHECK(small.allocate(0x4000, 0x4000, &b) == Status::Ok);
}

void test_heap() {
  DmaArena arena;
  AgxUatTables tables(arena, kOas, true);
  CHECK(tables.allocate_root() == Status::Ok);
  TablesMapper mapper(tables, false);
  const uint64_t base = 0xffffffa800000000ull;
  {
    AgxHeap bad(arena, mapper, {base + 0x80, 0x100000, 0x40000, Protection::FwSharedRw, false});
    CHECK(!bad.valid());
    AgxAllocation a;
    CHECK(bad.allocate(0x80, 0x80, &a) == Status::Invalid);
    AgxHeap bad_chunk(arena, mapper, {base, 0x100000, 0x1000, Protection::FwSharedRw, false});
    CHECK(!bad_chunk.valid());
  }
  AgxHeap heap(arena, mapper, {base, 0x100000, 0x40000, Protection::FwSharedRw, false});
  CHECK(heap.valid());
  AgxAllocation a, b, c;
  CHECK(heap.allocate(0, 0x80, &a) == Status::Invalid);
  CHECK(heap.allocate(0x10, 0x40, &a) == Status::Invalid);      // alignment below the granule
  CHECK(heap.allocate(0x10, 0x10000, &a) == Status::Invalid);   // above the 32 KiB tiler page
  CHECK(heap.allocate(0x10, 0x180, &a) == Status::Invalid);     // not a power of two
  CHECK(heap.allocate(0x200000, 0x80, &a) == Status::Invalid);  // larger than the range
  CHECK(heap.chunk_count() == 0);

  CHECK(heap.allocate(1, 0x80, &a) == Status::Ok);
  CHECK(a.gpu == base && a.cpu.size() == 0x80);
  CHECK(heap.chunk_count() == 1 && heap.mapped_bytes() == 0x40000 && mapper.maps == 1);
  CHECK(heap.allocate(0x81, 0x80, &b) == Status::Ok);
  CHECK(b.gpu == base + 0x80 && b.cpu.size() == 0x100);         // 0x80 granularity
  CHECK(heap.allocate(0x10, 0x1000, &c) == Status::Ok);
  CHECK(c.gpu == base + 0x1000);
  // The CPU view and the GPU mapping are the same memory.
  for (const AgxAllocation* x : {&a, &b, &c}) {
    uint64_t leaf = 0;
    CHECK(walk(tables.root_bus(), x->gpu, &leaf) == driver::dma_bus_address(x->cpu.data()));
    const Leaf l = decode(leaf);
    CHECK(l.ap == 1 && l.uxn == 1 && l.pxn == 0 && l.attr == kAttrShared && !l.ng);
  }
  CHECK(heap.cpu_view(b.gpu, 0x100).data() == b.cpu.data());
  CHECK(heap.cpu_view(base + 0x40000 - 0x80, 0x100).empty());   // runs past the chunk
  CHECK(heap.cpu_view(base + 0x40000, 0x80).empty());           // not mapped
  // Pieces are zeroed when handed out, also when reused.
  b.cpu.fill(0xAB);
  CHECK(heap.free(b.gpu) == Status::Ok);
  CHECK(heap.free(b.gpu) == Status::Invalid);                   // twice
  CHECK(heap.free(base + 0x10) == Status::Invalid);             // not a piece's start
  CHECK(heap.free(base + 0x800000) == Status::Invalid);         // outside every chunk
  AgxAllocation d;
  CHECK(heap.allocate(0x100, 0x80, &d) == Status::Ok && d.gpu == b.gpu);
  bool zero = true;
  for (uint8_t byte : d.cpu) zero &= byte == 0;
  CHECK(zero);

  // A piece larger than the chunk gets a chunk of its own, never straddling two.
  AgxAllocation big;
  CHECK(heap.allocate(0x50000, 0x80, &big) == Status::Ok);
  CHECK(big.gpu == base + 0x40000 && heap.chunk_count() == 2 && heap.mapped_bytes() == 0x40000 + 0x50000);
  CHECK(walk(tables.root_bus(), big.gpu + 0x4FF80) == driver::dma_bus_address(big.cpu.data()) + 0x4FF80);
  // Fill the first chunk: the piece that no longer fits goes to a fresh chunk, not across the boundary.
  AgxAllocation filler;
  CHECK(heap.allocate(0x40000 - 0x2000, 0x80, &filler) == Status::Ok);
  CHECK(filler.gpu == base + 0x1080);   // first fit, after the piece at 0x1000
  AgxAllocation next;
  CHECK(heap.allocate(0x3000, 0x80, &next) == Status::Ok);
  CHECK(next.gpu == base + 0x90000 && heap.chunk_count() == 3);
  // The range runs out.
  AgxAllocation none;
  CHECK(heap.allocate(0x80000, 0x80, &none) == Status::OutOfMemory && !none.valid());
  CHECK(heap.live_pieces() == 6);

  // A mapping failure while growing leaves nothing behind.
  const uint64_t live = arena.live_device_allocations();
  mapper.fail_next_map = true;
  CHECK(heap.allocate(0x40000, 0x80, &none) == Status::OutOfMemory);
  CHECK(arena.live_device_allocations() == live && heap.chunk_count() == 3);

  heap.shutdown();
  CHECK(heap.chunk_count() == 0 && heap.mapped_bytes() == 0);
  CHECK(walk(tables.root_bus(), base) == ~uint64_t{0});
  CHECK(arena.live_device_allocations() == tables.table_count() + 1);   // only the tables are left
}

void test_heap_deferred() {
  DmaArena arena;
  AgxUatTables tables(arena, kOas, true);
  CHECK(tables.allocate_root() == Status::Ok);
  TablesMapper mapper(tables, false);
  const uint64_t base = 0xffffffa000000000ull;
  AgxHeap heap(arena, mapper, {base, 0x4000000, 0x40000, Protection::FwPrivateRw, true});
  AgxAllocation a, b;
  CHECK(heap.allocate(0x80, 0x80, &a) == Status::Ok);
  CHECK(heap.free(a.gpu) == Status::Ok);
  CHECK(heap.free(a.gpu) == Status::Invalid);   // already waiting for the flush
  CHECK(heap.pending_pieces() == 1 && heap.pending_bytes() == 0x80 && heap.live_pieces() == 0);
  // Not reusable until the firmware's object cache was flushed.
  CHECK(heap.allocate(0x80, 0x80, &b) == Status::Ok && b.gpu != a.gpu);
  CHECK(!heap.flush_wanted());
  // 2048 objects are the limit; one more asks for the flush.
  std::vector<uint64_t> pieces;
  for (int i = 0; i < 2048; ++i) {
    AgxAllocation p;
    CHECK(heap.allocate(0x80, 0x80, &p) == Status::Ok);
    pieces.push_back(p.gpu);
  }
  for (size_t i = 0; i < 2047; ++i) CHECK(heap.free(pieces[i]) == Status::Ok);
  CHECK(heap.pending_pieces() == 2048 && !heap.flush_wanted());
  CHECK(heap.free(pieces[2047]) == Status::Ok);
  CHECK(heap.flush_wanted());
  heap.release_pending();
  CHECK(heap.pending_pieces() == 0 && !heap.flush_wanted());
  AgxAllocation c;
  CHECK(heap.allocate(0x80, 0x80, &c) == Status::Ok && c.gpu == a.gpu);   // the first freed piece is reused now
  // 16 MiB of freed bytes is the other limit.
  AgxAllocation large1, large2;
  CHECK(heap.allocate(8 << 20, 0x80, &large1) == Status::Ok);
  CHECK(heap.allocate((8 << 20) + 0x80, 0x80, &large2) == Status::Ok);
  CHECK(heap.free(large1.gpu) == Status::Ok && !heap.flush_wanted());
  CHECK(heap.free(large2.gpu) == Status::Ok && heap.flush_wanted());
}

struct FirmwareSetup {
  DmaArena arena{128ull << 20};
  RecordingTlb tlb;
  driver::DmaBuffer pagetables;
  FirmwareSetup() {
    if (!pagetables.allocate(arena, 0x8000, kPageBytes)) abort();
  }
};

void test_firmware_space() {
  FirmwareSetup s;
  // Entries Apple's boot firmware left in the upper table: the first two stay, the rest are cleared.
  ByteView root = s.pagetables.view().first(kPageBytes);
  for (uint64_t i = 0; i < 8; ++i) {
    const uint64_t junk = 0x1234000ull * (i + 1) | 3;
    memcpy(root.data() + i * 8, &junk, 8);
  }
  AgxFirmwareSpace space(s.arena, s.tlb, kOas);
  CHECK(space.initialize(s.pagetables.view().first(0x2000), s.pagetables.bus()) == Status::Invalid);
  CHECK(space.initialize(s.pagetables.view(), s.pagetables.bus()) == Status::Ok);
  CHECK(space.initialize(s.pagetables.view(), s.pagetables.bus()) == Status::Busy);
  uint64_t entry;
  memcpy(&entry, root.data(), 8);
  CHECK(entry == (0x1234000ull | 3));
  memcpy(&entry, root.data() + 8, 8);
  CHECK(entry == (0x2468000ull | 3));
  for (uint64_t i = 2; i < 8; ++i) {
    memcpy(&entry, root.data() + i * 8, 8);
    CHECK(entry == 0);
  }
  CHECK(space.upper_root() == s.pagetables.bus());

  // Context 0 is installed after a full invalidation.
  driver::DmaBuffer ttbs_memory;
  CHECK(ttbs_memory.allocate(s.arena, AgxTtbs::kBytes, kPageBytes));
  AgxTtbs ttbs(ttbs_memory.view());
  space.install(ttbs);
  CHECK(s.tlb.ops.size() == 2 && s.tlb.ops[0].kind == 'A' && s.tlb.ops[1].kind == 'D');
  CHECK(ttbs.ttb0(0) == (space.lower_root() | 1) && ttbs.ttb1(0) == (s.pagetables.bus() | 1));

  // The five heaps, each in its range with its protection.
  struct Expect {
    AgxKernelHeap heap;
    uint64_t base;
    uint32_t ap, uxn, pxn, attr;
  };
  const Expect kExpect[] = {
      {AgxKernelHeap::Private, fwspace::kPrivateBase, 1, 1, 0, kAttrCached},
      {AgxKernelHeap::GpuReadOnly, fwspace::kGpuReadOnlyBase, 1, 1, 1, kAttrCached},
      {AgxKernelHeap::Shared, fwspace::kSharedBase, 1, 1, 0, kAttrShared},
      {AgxKernelHeap::SharedReadOnly, fwspace::kSharedReadOnlyBase, 1, 0, 0, kAttrShared},
      {AgxKernelHeap::Gpu, fwspace::kGpuBase, 0, 1, 1, kAttrShared},
  };
  for (const Expect& e : kExpect) {
    AgxAllocation a;
    CHECK(space.allocate(e.heap, 0x100, 0x80, &a) == Status::Ok);
    CHECK(a.gpu == e.base);
    uint64_t leaf = 0;
    CHECK(walk(space.upper_root(), a.gpu, &leaf) == driver::dma_bus_address(a.cpu.data()));
    const Leaf l = decode(leaf);
    CHECK(l.ap == e.ap && l.uxn == e.uxn && l.pxn == e.pxn && l.attr == e.attr && !l.ng && (leaf & kGpuAccess) && (leaf & kAccessFlag));
    CHECK(space.cpu_view(e.heap, a.gpu, 0x100).data() == a.cpu.data());
    CHECK(space.heap(e.heap).mapped_bytes() == fwspace::kKernelChunkBytes);
    CHECK(space.free(e.heap, a.gpu) == Status::Ok);
  }
  CHECK(s.tlb.any_asid(0));
  AgxAllocation unused;
  CHECK(space.allocate(AgxKernelHeap::Count, 0x80, 0x80, &unused) == Status::Invalid);
  CHECK(space.heap(AgxKernelHeap::Private).pending_pieces() == 1);   // private frees wait for the object-cache flush
  CHECK(space.heap(AgxKernelHeap::Shared).pending_pieces() == 0);
  CHECK(!space.object_cache_flush_wanted());
  space.object_cache_flushed();
  CHECK(space.heap(AgxKernelHeap::Private).pending_pieces() == 0);

  // RTKit buffers and timestamps in their windows.
  driver::DmaBuffer rtkit;
  CHECK(rtkit.allocate(s.arena, 0x8000, kPageBytes));
  uint64_t va = 0;
  CHECK(space.map_rtkit_buffer(rtkit.bus(), 0x1000, &va) == Status::Invalid);
  CHECK(space.map_rtkit_buffer(rtkit.bus(), 0x8000, &va) == Status::Ok);
  CHECK(va == fwspace::kRtkitBase && walk(space.upper_root(), va + 0x4010) == rtkit.bus() + 0x4010);
  uint64_t leaf = 0;
  (void)walk(space.upper_root(), va, &leaf);
  CHECK(decode(leaf).ap == 1 && decode(leaf).uxn == 1 && decode(leaf).attr == kAttrShared);
  CHECK(space.unmap_rtkit_buffer(va + 0x8000) == Status::Invalid);
  CHECK(space.unmap_rtkit_buffer(va) == Status::Ok);
  CHECK(walk(space.upper_root(), va) == ~uint64_t{0});

  driver::DmaBuffer pages[3];
  for (auto& p : pages) CHECK(p.allocate(s.arena, kPageBytes, kPageBytes));
  const uint64_t list[3] = {pages[2].bus(), pages[0].bus(), pages[1].bus()};
  CHECK(space.map_timestamps(ArrayView<const uint64_t>(list, 3), &va) == Status::Ok);
  CHECK(va == fwspace::kTimestampBase);
  for (int i = 0; i < 3; ++i) CHECK(walk(space.upper_root(), va + i * kPageBytes + 8) == list[i] + 8);
  const uint64_t odd[1] = {pages[0].bus() + 0x100};
  uint64_t va2 = 0;
  CHECK(space.map_timestamps(ArrayView<const uint64_t>(odd, 1), &va2) == Status::Invalid);
  CHECK(space.map_timestamps(ArrayView<const uint64_t>(), &va2) == Status::Invalid);
  CHECK(space.unmap_timestamps(va) == Status::Ok);
  CHECK(walk(space.upper_root(), va) == ~uint64_t{0});

  // MMIO windows: rounded out to pages, the sub-page offset kept, device memory, a guard page between mappings.
  uint64_t mmio1 = 0, mmio2 = 0;
  CHECK(space.map_mmio(0x204d61000ull, 0x1000, true, &mmio1) == Status::Ok);
  CHECK(mmio1 == fwspace::kMmioBase + 0x1000);
  CHECK(walk(space.upper_root(), mmio1, &leaf) == 0x204d61000ull);
  CHECK(decode(leaf).attr == kAttrDevice && decode(leaf).ap == 1 && decode(leaf).uxn == 1);
  CHECK(space.map_mmio(0x23b738000ull, 0x8000, false, &mmio2) == Status::Ok);
  CHECK(mmio2 == fwspace::kMmioBase + 2 * kPageBytes);   // one page mapped, one guard page
  CHECK(walk(space.upper_root(), fwspace::kMmioBase + kPageBytes) == ~uint64_t{0});
  (void)walk(space.upper_root(), mmio2, &leaf);
  CHECK(decode(leaf).attr == kAttrDevice && decode(leaf).uxn == 0);
  // A range that straddles a page boundary takes two pages.
  uint64_t mmio3 = 0;
  CHECK(space.map_mmio(0x200003ff0ull, 0x20, true, &mmio3) == Status::Ok);
  CHECK(mmio3 == fwspace::kMmioBase + 5 * kPageBytes + 0x3ff0);
  CHECK(walk(space.upper_root(), mmio3 + 0x10) == 0x200004000ull);
  CHECK(space.map_mmio(0x1000, 0, true, &mmio3) == Status::Invalid);
  CHECK(space.map_mmio(~uint64_t{0} - 0x10, 0x100, true, &mmio3) == Status::Invalid);

  // The buffer-manager control page, mapped twice.
  CHECK(space.map_buffer_manager_control() == Status::Ok);
  CHECK(space.map_buffer_manager_control() == Status::Busy);
  uint64_t lower_leaf = 0, upper_leaf = 0;
  CHECK(walk(space.lower_root(), fwspace::kBufferManagerLower, &lower_leaf) == space.buffer_manager_control_bus());
  CHECK(walk(space.upper_root(), fwspace::kBufferManagerUpper, &upper_leaf) == space.buffer_manager_control_bus());
  CHECK(decode(lower_leaf).ap == 2 && decode(lower_leaf).uxn == 1 && decode(lower_leaf).pxn == 0);   // GPU shared RW
  CHECK(decode(upper_leaf).ap == 1 && decode(upper_leaf).uxn == 1 && decode(upper_leaf).pxn == 0);   // FW shared RW

  space.shutdown();
  for (uint64_t i = 2; i < 8; ++i) {
    memcpy(&entry, root.data() + i * 8, 8);
    CHECK(entry == 0);
  }
  CHECK(s.arena.live_device_allocations() == 1 + 1 + 1 + 3);   // pagetables, ttbs, rtkit, timestamp pages
}

// Allocation failure at every index of the bring-up of both kinds of address space.
void test_out_of_memory() {
  for (uint32_t n = 0;; ++n) {
    FirmwareSetup s;
    const uint64_t device = s.arena.live_device_allocations(), heap = s.arena.live_heap_allocations();
    bool done = false;
    {
      AgxFirmwareSpace space(s.arena, s.tlb, kOas);
      s.arena.fail_after(n);
      Status status = space.initialize(s.pagetables.view(), s.pagetables.bus());
      AgxAllocation a;
      if (status == Status::Ok) status = space.allocate(AgxKernelHeap::Shared, 0x100, 0x80, &a);
      if (status == Status::Ok) status = space.map_buffer_manager_control();
      s.arena.clear_failures();
      CHECK(status == Status::Ok || status == Status::OutOfMemory);
      done = status == Status::Ok;
    }
    CHECK(s.arena.live_device_allocations() == device && s.arena.live_heap_allocations() == heap);
    if (done) break;
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  for (uint32_t n = 0;; ++n) {
    DmaArena arena;
    RecordingTlb tlb;
    bool done = false;
    {
      AgxVm vm(arena, tlb, kOas, 1);
      arena.fail_after(n);
      Status status = vm.create(0x4000000000ull, 0x4020000000ull);
      AgxAllocation a;
      if (status == Status::Ok) status = vm.allocate(AgxVmHeap::FirmwarePrivate, 0x100, 0x80, &a);
      arena.clear_failures();
      CHECK(status == Status::Ok || status == Status::OutOfMemory);
      done = status == Status::Ok;
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
    if (done) break;
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

void test_vm() {
  DmaArena arena;
  RecordingTlb tlb;
  AgxVm vm(arena, tlb, kOas, 7);
  // VM_CREATE's rules.
  CHECK(vm.create(0x4000000000ull + 0x100, 0x4020000000ull) == Status::Invalid);       // unaligned
  CHECK(vm.create(0x4000000000ull, 0x401FFFC000ull) == Status::Invalid);               // shorter than vm_kernel_min_size
  CHECK(vm.create(0, 0x20000000) == Status::Invalid);                                  // below the window
  CHECK(vm.create(vm::kWindowEnd - 0x20000000 + 0x4000, vm::kWindowEnd + 0x4000) == Status::Invalid);   // past it
  CHECK(!vm.ready());
  const uint64_t kernel_start = 0x7f00004000ull, kernel_end = 0x7f20004000ull + 0x4000;   // 16 KiB but not 32 KiB aligned
  CHECK(vm.create(kernel_start, kernel_end) == Status::Ok);
  CHECK(vm.create(kernel_start, kernel_end) == Status::Busy);
  // The reserved page: zeroed, GPU read-write, a user mapping.
  uint64_t leaf = 0;
  CHECK(walk(vm.root(), vm::kReservedPage, &leaf) != ~uint64_t{0});
  CHECK(decode(leaf).ap == 2 && decode(leaf).uxn == 1 && decode(leaf).pxn == 0 && decode(leaf).ng && decode(leaf).attr == kAttrShared);
  // The heaps: aligned inwards to 32 KiB, halves.
  const uint64_t start = 0x7f00008000ull, end = 0x7f20008000ull;
  CHECK(vm.heap(AgxVmHeap::GpuShared)->config().base == start);
  CHECK(vm.heap(AgxVmHeap::GpuShared)->config().bytes == (end - start) / 2);
  CHECK(vm.heap(AgxVmHeap::FirmwarePrivate)->config().base == start + (end - start) / 2);
  AgxAllocation g, f;
  CHECK(vm.allocate(AgxVmHeap::GpuShared, 0x100, 0x80, &g) == Status::Ok && g.gpu == start);
  CHECK(vm.heap(AgxVmHeap::GpuShared)->mapped_bytes() == vm::kGpuHeapChunk);
  CHECK(vm.allocate(AgxVmHeap::FirmwarePrivate, 0x100, 0x80, &f) == Status::Ok && f.gpu == start + (end - start) / 2);
  CHECK(vm.heap(AgxVmHeap::FirmwarePrivate)->mapped_bytes() == vm::kFirmwareHeapChunk);
  (void)walk(vm.root(), g.gpu, &leaf);
  CHECK(decode(leaf).ap == 2 && decode(leaf).uxn == 1 && decode(leaf).ng);
  (void)walk(vm.root(), f.gpu, &leaf);
  CHECK(decode(leaf).ap == 0 && decode(leaf).uxn == 1 && decode(leaf).pxn == 1 && decode(leaf).attr == kAttrCached && decode(leaf).ng);
  CHECK(vm.free(AgxVmHeap::GpuShared, g.gpu) == Status::Ok);
  // Unbound: no invalidation was needed.
  CHECK(tlb.ops.empty());

  // An object of four pages, two of them contiguous.
  driver::DmaBuffer run, single1, single2;
  CHECK(run.allocate(arena, 2 * kPageBytes, kPageBytes) && single1.allocate(arena, kPageBytes, kPageBytes) && single2.allocate(arena, kPageBytes, kPageBytes));
  const uint64_t object[4] = {run.bus(), run.bus() + kPageBytes, single1.bus(), single2.bus()};
  const ArrayView<const uint64_t> pages(object, 4);
  using namespace vm;
  const uint64_t addr = 0x1000000000ull;
  // Every EINVAL rule of 17.3.
  CHECK(vm.bind(pages, 1u << 4 | kBindRead, 0, kPageBytes, addr) == Status::Invalid);           // unknown flag
  CHECK(vm.bind(pages, kBindRead, 0x100, kPageBytes, addr) == Status::Invalid);                 // offset
  CHECK(vm.bind(pages, kBindRead, 0, 0x100, addr) == Status::Invalid);                          // range
  CHECK(vm.bind(pages, kBindRead, 0, kPageBytes, addr + 0x100) == Status::Invalid);             // address
  CHECK(vm.bind(pages, kBindRead, 0, 0, addr) == Status::Invalid);                              // empty
  CHECK(vm.bind(pages, kBindRead, 0, 2 * kPageBytes, ~uint64_t{0} - kPageBytes + 1) == Status::Invalid);   // addr + range overflows
  CHECK(vm.bind(pages, kBindRead, ~uint64_t{0} - kPageBytes + 1, 2 * kPageBytes, addr) == Status::Invalid); // offset + range overflows
  CHECK(vm.bind(pages, kBindRead, 0, 5 * kPageBytes, addr) == Status::Invalid);                 // beyond the object
  CHECK(vm.bind(pages, kBindRead | kBindSinglePage, 4 * kPageBytes, kPageBytes, addr) == Status::Invalid);   // the page beyond it
  CHECK(vm.bind(pages, kBindRead, 0, kPageBytes, 0) == Status::Invalid);                        // below the window
  CHECK(vm.bind(pages, kBindRead, 0, kPageBytes, vm::kReservedPage) == Status::Invalid);        // past it
  CHECK(vm.bind(pages, kBindRead, 0, kPageBytes, kernel_end - kPageBytes) == Status::Invalid);  // overlaps the kernel range
  CHECK(vm.bind(pages, kBindRead, 0, 2 * kPageBytes, kernel_start - kPageBytes) == Status::Invalid);
  CHECK(vm.bind(pages, 0, 0, kPageBytes, addr) == Status::Invalid);                             // neither READ nor WRITE
  CHECK(vm.bind(pages, kBindUnbind, 0, kPageBytes, kernel_start) == Status::Invalid);           // nor may an unbind touch it
  CHECK(walk(vm.root(), addr) == ~uint64_t{0});

  // READ | WRITE, READ, WRITE.
  CHECK(vm.bind(pages, kBindRead | kBindWrite, 0, 4 * kPageBytes, addr) == Status::Ok);
  for (int i = 0; i < 4; ++i) {
    CHECK(walk(vm.root(), addr + i * kPageBytes + 0x20, &leaf) == object[i] + 0x20);
    CHECK(decode(leaf).ap == 2 && decode(leaf).uxn == 1 && decode(leaf).pxn == 0 && decode(leaf).ng);
  }
  CHECK(vm.bind(pages, kBindRead, kPageBytes, kPageBytes, addr + 0x100000) == Status::Ok);
  (void)walk(vm.root(), addr + 0x100000, &leaf);
  CHECK((leaf & 0x3FFFFFFC000ull) == object[1] && decode(leaf).ap == 2 && decode(leaf).uxn == 0 && decode(leaf).pxn == 0);
  CHECK(vm.bind(pages, kBindWrite, 2 * kPageBytes, kPageBytes, addr + 0x200000) == Status::Ok);
  (void)walk(vm.root(), addr + 0x200000, &leaf);
  CHECK(decode(leaf).ap == 2 && decode(leaf).uxn == 0 && decode(leaf).pxn == 1);
  // A bind over a mapped range replaces it.
  CHECK(vm.bind(pages, kBindRead, 3 * kPageBytes, kPageBytes, addr) == Status::Ok);
  CHECK(walk(vm.root(), addr) == object[3]);
  CHECK(walk(vm.root(), addr + kPageBytes) == object[1]);
  // SINGLE_PAGE: one page over the whole range.
  CHECK(vm.bind(pages, kBindRead | kBindSinglePage, 2 * kPageBytes, 64 * kPageBytes, addr + 0x400000) == Status::Ok);
  for (int i = 0; i < 64; i += 9) CHECK(walk(vm.root(), addr + 0x400000 + i * kPageBytes) == object[2]);
  // UNBIND ignores the handle and offset; holes are fine.
  CHECK(vm.bind(ArrayView<const uint64_t>(), kBindUnbind, 0x123, 0x1000000, addr) == Status::Ok);
  CHECK(walk(vm.root(), addr) == ~uint64_t{0} && walk(vm.root(), addr + 0x400000) == ~uint64_t{0});
  CHECK(tlb.ops.empty());

  // Bound to context 9: every change is invalidated for ASID 9.
  vm.set_context(9);
  CHECK(vm.bind(pages, kBindRead, 0, 2 * kPageBytes, addr) == Status::Ok);
  CHECK(tlb.any_asid(9));
  CHECK(vm.destroy() == Status::Busy);
  vm.set_context(0);
  CHECK(vm.destroy() == Status::Ok);
  CHECK(!vm.ready());
  CHECK(arena.live_device_allocations() == 3);   // only the test's object pages
}

// Several threads allocating and freeing from the firmware heaps at once.
void test_threads() {
  FirmwareSetup s;
  AgxFirmwareSpace space(s.arena, s.tlb, kOas);
  CHECK(space.initialize(s.pagetables.view(), s.pagetables.bus()) == Status::Ok);
  std::atomic<int> errors{0};
  std::mutex seen_lock;
  std::set<uint64_t> seen;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      std::vector<AgxAllocation> mine;
      for (int i = 0; i < 400; ++i) {
        AgxAllocation a;
        const AgxKernelHeap heap = (t & 1) ? AgxKernelHeap::Shared : AgxKernelHeap::Gpu;
        if (space.allocate(heap, 0x80 * (1 + i % 7), 0x80, &a) != Status::Ok) {
          ++errors;
          continue;
        }
        a.cpu.fill(static_cast<uint8_t>(t));
        mine.push_back(a);
        if (i % 3 == 0) {
          const AgxAllocation back = mine.front();
          mine.erase(mine.begin());
          for (uint8_t byte : back.cpu)
            if (byte != t) ++errors;
          if (space.free(heap, back.gpu) != Status::Ok) ++errors;
        }
      }
      std::lock_guard<std::mutex> guard(seen_lock);
      for (const AgxAllocation& a : mine)
        if (!seen.insert(a.gpu).second) ++errors;   // nobody else holds the same piece
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(errors.load() == 0);
}

}  // namespace

int main() {
  test_heap();
  test_heap_large_alignment();
  test_heap_deferred();
  test_firmware_space();
  test_out_of_memory();
  test_vm();
  test_threads();
  if (g_failed) {
    printf("AgxMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxMemoryTest: all passed\n");
  return 0;
}
