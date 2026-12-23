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

// Tiler heaps (docs/Hardware/Arm/MaliValhallCsf.md 10.10) in a user VM over DmaArena memory: the chunk encoding, the context pool and its stride,
// create() with its checks and the front-first chunk list read back through the VM's translation, the heap_address lookup, the OOM decisions
// (unknown context, inconsistent counters, in flight, max_chunks, out of memory, a new chunk), step 6, 128 heaps, and allocation failure at every
// index with nothing left behind.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfCsgFirmware.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCsg.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfHeap.hpp"

using namespace hardware::mali_csf;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The CPU's view of a GPU VA of `vm` (RAM is mapped 1:1 in the host test: the physical address is the pointer).
uint8_t* host(const MaliCsfVm& vm, uint64_t va) {
  const Optional<uint64_t> physical = vm.translate(va);
  return physical.has_value() ? reinterpret_cast<uint8_t*>(physical.value()) : nullptr;
}
uint64_t le64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}
bool zero(const uint8_t* p, size_t bytes) {
  for (size_t i = 0; i < bytes; ++i)
    if (p[i] != 0) return false;
  return true;
}

void test_create_and_walk() {
  DmaArena arena;
  {
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_user(48, 0, 0) == Status::Ok);
    MaliCsfHeapPool heaps(arena, vm, 64);
    HeapInfo info;
    CHECK(heaps.create({1, 4, 128u << 10, 2}, &info) == Status::NotFound);   // (no pool yet)
    CHECK(heaps.initialize() == Status::Ok && heaps.initialize() == Status::Busy && heaps.ready());
    CHECK(heaps.stride() == 64 && host(vm, heaps.pool_va()) && host(vm, heaps.pool_va() + 0x1FFF) && !host(vm, heaps.pool_va() + 0x2000));
    // The checks of 10.10.
    CHECK(heaps.create({0, 4, 128u << 10, 2}, &info) == Status::InvalidArgument);
    CHECK(heaps.create({5, 4, 128u << 10, 2}, &info) == Status::InvalidArgument);
    CHECK(heaps.create({1, 4, (128u << 10) + 0x800, 2}, &info) == Status::InvalidArgument);
    CHECK(heaps.create({1, 4, 124u << 10, 2}, &info) == Status::InvalidArgument);
    CHECK(heaps.create({1, 4, (8u << 20) + 0x1000, 2}, &info) == Status::InvalidArgument);
    CHECK(heaps.create({1, 1, 8u << 20, 2}, &info) == Status::Ok && info.id == 0);
    CHECK(heaps.destroy(0) == Status::Ok && heaps.destroy(0) == Status::NotFound);

    // Garbage in context 0, then a heap of three chunks.
    memset(host(vm, heaps.pool_va()), 0xA5, 64);
    CHECK(heaps.create({3, 6, 256u << 10, 2}, &info) == Status::Ok);
    CHECK(info.id == 0 && info.context_va == heaps.pool_va() && heaps.chunk_count(0) == 3);
    CHECK(zero(host(vm, info.context_va), kHeapContextBytes));
    // first -> second -> third -> 0, every header's other 14 words zero.
    uint64_t va = info.first_chunk_va;
    int chunks = 0;
    while (va != 0 && chunks < 8) {
      const uint8_t* header = host(vm, va);
      CHECK(header != nullptr && (va & 0xFFF) == 0 && host(vm, va + (256u << 10) - 1) != nullptr);
      if (!header) break;
      CHECK(zero(header + 8, 56));
      const uint64_t next = le64(header);
      CHECK(next == 0 || (next & 0xFFF) == (256u << 10) >> 12);
      va = next & ~uint64_t{0xFFF};
      ++chunks;
    }
    CHECK(chunks == 3);
    HeapInfo second;
    CHECK(heaps.create({1, 1, 128u << 10, 0}, &second) == Status::Ok && second.id == 1 && second.context_va == heaps.pool_va() + 64);

    // heap_address lookup.
    uint32_t id = 99;
    CHECK(heaps.heap_of(info.context_va, &id) && id == 0 && heaps.heap_of(second.context_va, &id) && id == 1);
    CHECK(!heaps.heap_of(info.context_va + 8, &id) && !heaps.heap_of(heaps.pool_va() + 2 * 64, &id) && !heaps.heap_of(heaps.pool_va() - 64, &id));
    CHECK(!heaps.heap_of(heaps.pool_va() + 128 * 64, &id));

    // OOM decisions.
    GrowResult g = heaps.grow(heaps.pool_va() + 5 * 64, 3, 1, 0);
    CHECK(g.status == Status::NotFound && g.chunk == 0);
    CHECK(heaps.grow(info.context_va, 3, 1, 2).status == Status::InvalidArgument);   // frag_end > vt_end
    CHECK(heaps.grow(info.context_va, 3, 3, 0).status == Status::InvalidArgument);   // vt_end >= vt_start
    g = heaps.grow(info.context_va, 5, 2, 2);                                        // in flight 3 > target 2
    CHECK(g.status == Status::Ok && g.chunk == 0 && g.refused_in_flight && heaps.chunk_count(0) == 3);
    g = heaps.grow(info.context_va, 4, 2, 2);                                        // in flight 2: a chunk
    CHECK(g.status == Status::Ok && g.chunk != 0 && !g.refused_in_flight && !g.refused_max && heaps.chunk_count(0) == 4);
    CHECK((g.chunk & 0xFFF) == 64 && host(vm, g.chunk & ~uint64_t{0xFFF}) && zero(host(vm, g.chunk & ~uint64_t{0xFFF}), 64));
    const uint64_t given = g.chunk;
    CHECK(heaps.grow(info.context_va, 4, 2, 2).chunk != 0 && heaps.grow(info.context_va, 4, 2, 2).chunk != 0 && heaps.chunk_count(0) == 6);
    g = heaps.grow(info.context_va, 4, 2, 2);
    CHECK(g.status == Status::Ok && g.chunk == 0 && g.refused_max);
    // Step 6: a chunk given to an evicted group is freed again.
    CHECK(heaps.release_chunk(0, given) == Status::Ok && heaps.chunk_count(0) == 5 && !host(vm, given & ~uint64_t{0xFFF}));
    CHECK(heaps.release_chunk(0, given) == Status::NotFound && heaps.release_chunk(1, info.first_chunk_va) == Status::NotFound);
    // Out of memory while growing: no chunk, not a fault.
    arena.fail_after(0);
    g = heaps.grow(info.context_va, 4, 2, 2);
    arena.clear_failures();
    CHECK(g.status == Status::Ok && g.chunk == 0 && g.out_of_memory && heaps.chunk_count(0) == 5);
    CHECK(heaps.destroy(0) == Status::Ok && !host(vm, info.first_chunk_va) && !heaps.heap_of(info.context_va, &id));
    heaps.shutdown();
    CHECK(!heaps.ready() && !host(vm, second.first_chunk_va));
  }   // (the VM's tables go with it)
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_limits_and_failures() {
  DmaArena arena(128ull << 20);
  {
    MaliCsfVm vm(arena, true);
    CHECK(vm.initialize_user(48, 0, 0) == Status::Ok);
    MaliCsfHeapPool heaps(arena, vm, 128);
    CHECK(heaps.initialize() == Status::Ok && heaps.stride() == 128);
    // Warm the page tables of the region the chunks go to, then fail every allocation index of a create of four chunks.
    HeapInfo info;
    CHECK(heaps.create({4, 4, 128u << 10, 1}, &info) == Status::Ok && heaps.destroy(info.id) == Status::Ok);
    const uint64_t device = arena.live_device_allocations(), heap = arena.live_heap_allocations();
    bool done = false;
    for (uint32_t n = 0; n < 64 && !done; ++n) {
      arena.fail_after(n);
      const Status s = heaps.create({4, 4, 128u << 10, 1}, &info);
      arena.clear_failures();
      if (s == Status::Ok) {
        done = true;
        CHECK(heaps.chunk_count(info.id) == 4 && heaps.destroy(info.id) == Status::Ok);
      } else {
        CHECK(s == Status::OutOfMemory && heaps.chunk_count(0) == 0);
      }
      CHECK(arena.live_device_allocations() == device && arena.live_heap_allocations() == heap);
    }
    CHECK(done);
    // 128 heaps, then Busy.
    uint32_t made = 0;
    for (uint32_t i = 0; i < kMaxHeaps; ++i) made += heaps.create({1, 2, 128u << 10, 1}, &info) == Status::Ok && info.id == i;
    CHECK(made == kMaxHeaps && heaps.create({1, 2, 128u << 10, 1}, &info) == Status::Busy);
    CHECK(heaps.destroy(77) == Status::Ok && heaps.create({1, 2, 128u << 10, 1}, &info) == Status::Ok && info.id == 77);
    CHECK(info.context_va == heaps.pool_va() + 77 * 128);
  }   // (the pool's destructor shuts it down, then the VM's tables go)
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);

  // The pool's own allocation and mapping failing.
  DmaArena small;
  {
    MaliCsfVm vm2(small, false);
    CHECK(vm2.initialize_user(48, 0, 0) == Status::Ok);
    MaliCsfHeapPool heaps(small, vm2, 64);
    const uint64_t device = small.live_device_allocations();
    small.fail_after(0);
    CHECK(heaps.initialize() == Status::OutOfMemory && !heaps.ready());
    small.clear_failures();
    small.fail_after(1);   // (the pool allocates, the page tables do not)
    const Status s = heaps.initialize();
    small.clear_failures();
    CHECK(s == Status::OutOfMemory && !heaps.ready() && small.live_device_allocations() >= device);
    CHECK(heaps.initialize() == Status::Ok);
  }
  CHECK(small.live_device_allocations() == 0);
}

// The whole OOM work (10.10 steps 1..6) against the firmware model: the counters read from the CS output, the chunk answered in heap_start /
// heap_end with the acknowledgement; inconsistent counters and an unknown context leave the event pending; an evicted group gets nothing.
void test_oom_work() {
  DmaArena arena;
  drivertest::FakeDriverTime time;
  drivertest::FakeMaliCsfCsgFirmware::Config config;
  config.response_delay_us = 0;
  drivertest::FakeMaliCsfCsgFirmware fw(time, config);
  MaliCsfInterfaceWindow window(ByteView(fw.memory(), fw.memory_bytes()));
  InterfaceLayout layout;
  CHECK(parse_interface(window, drivertest::FakeMaliCsfCsgFirmware::kSectionVa, &layout) == InterfaceError::None);
  MaliCsfCsgSlots slots(window, layout, fw.gpu(), config.doorbells, time);
  std::vector<uint8_t> page(0x2000, 0);
  MaliCsfInterfaceWindow pointers(ByteView(page.data(), page.size()));
  {
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_user(48, 0, 0) == Status::Ok);
    MaliCsfHeapPool heaps(arena, vm, 64);
    CHECK(heaps.initialize() == Status::Ok);
    HeapInfo info;
    CHECK(heaps.create({1, 3, 128u << 10, 4}, &info) == Status::Ok);
    QueueBinding q;
    q.cs = 1;
    q.ringbuf_base = 0x8000'0000;
    q.ringbuf_size = 0x4000;
    q.pointers_va = 0x0500'0000;
    q.pointers = &pointers;
    GroupBinding g;
    g.as = 2;
    g.priority = 15;
    uint32_t work = 0;
    CHECK(slots.bind(0, g, ArrayView<const QueueBinding>(&q, 1), &work) == Status::Ok);
    CsgBatch start;
    start.request_state(0, kCsgStart);
    CsgBatchResult r;
    CHECK(slots.run(start, &r) == Status::Ok);
    const uint32_t cs_req = fw.cs_in(0, 1), cs_ack = fw.cs_out(0, 1);

    fw.set_heap_counters(0, 1, 3, 1, 1, info.context_va);
    fw.raise_cs_event(0, 1, 1u << 26);
    uint64_t chunk = 7;
    CHECK(handle_tiler_oom(slots, heaps, 0, 1, &chunk) == Status::Ok && chunk != 0 && heaps.chunk_count(info.id) == 2);
    CHECK(fw.r64(fw.cs_in(0, 1) + 0x20) == chunk && fw.r64(fw.cs_in(0, 1) + 0x28) == chunk);
    CHECK(((fw.r32(cs_req) ^ fw.r32(cs_ack)) & (1u << 26)) == 0);
    // In flight above the target: answered with no chunk (0).
    fw.set_heap_counters(0, 1, 9, 1, 1, info.context_va);
    fw.raise_cs_event(0, 1, 1u << 26);
    CHECK(handle_tiler_oom(slots, heaps, 0, 1, &chunk) == Status::Ok && chunk == 0 && fw.r64(fw.cs_in(0, 1) + 0x20) == 0);
    CHECK(((fw.r32(cs_req) ^ fw.r32(cs_ack)) & (1u << 26)) == 0);
    // Inconsistent counters, an unknown context: left unacknowledged.
    fw.set_heap_counters(0, 1, 2, 2, 1, info.context_va);
    fw.raise_cs_event(0, 1, 1u << 26);
    CHECK(handle_tiler_oom(slots, heaps, 0, 1, &chunk) == Status::InvalidArgument && chunk == 0);
    CHECK(((fw.r32(cs_req) ^ fw.r32(cs_ack)) & (1u << 26)) != 0);
    fw.set_heap_counters(0, 1, 3, 1, 1, info.context_va + 8);
    CHECK(handle_tiler_oom(slots, heaps, 0, 1, &chunk) == Status::NotFound);
    // Evicted meanwhile: the chunk goes back.
    fw.set_heap_counters(0, 1, 3, 1, 1, info.context_va);
    SuspendResult sr;
    CHECK(slots.suspend(1, {}, &sr) == Status::Ok && sr.suspended == 1);
    CHECK(handle_tiler_oom(slots, heaps, 0, 1, &chunk) == Status::Lost && chunk == 0 && heaps.chunk_count(info.id) == 2);
    CHECK(fw.violations.empty());
  }
  CHECK(arena.live_device_allocations() == 0);
}

// Chunks on an active AS whose unmap finds the MMU stuck (9.4): the entries go, the memory is kept (stale) until shutdown(); a chunk whose map
// fails after the tables were written is unmapped again and kept the same way; nothing is left once the pool is shut down.
void test_stale_chunks() {
  DmaArena arena;
  {
    drivertest::FakeDriverTime time;
    drivertest::FakeMaliCsfGpu::Config config;
    config.gpu_id = 0xA8670000;
    config.as_present = 0xFF;
    drivertest::FakeMaliCsfGpu gpu(config, &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(0xA8670000));
    MaliCsfMmu mmu(gpu.registers(), time, control, 0xFF, false);
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_user(48, 0, 0) == Status::Ok && mmu.enable(1, vm) == Status::Ok);
    MaliCsfHeapPool heaps(arena, vm, 64);
    CHECK(heaps.initialize() == Status::Ok);
    HeapInfo info;
    CHECK(heaps.create({2, 4, 128u << 10, 2}, &info) == Status::Ok);
    const uint64_t live = arena.live_device_allocations();
    gpu.as_stuck = true;
    CHECK(heaps.destroy(info.id) == Status::Ok && heaps.stale_chunks() == 2);
    CHECK(!host(vm, info.first_chunk_va) && arena.live_device_allocations() == live);   // (unmapped, not freed)
    gpu.as_stuck = false;
    mmu.clear_reset_request();
    // The heap's id is free again, and the stale chunks are not its chunks.
    CHECK(heaps.create({1, 4, 128u << 10, 2}, &info) == Status::Ok && info.id == 0 && heaps.chunk_count(0) == 1);
    // A grow whose map cannot flush: no chunk, the queue's error; the chunk is unmapped and kept.
    gpu.flush_never = true;
    const GrowResult g = heaps.grow(info.context_va, 4, 2, 2);
    gpu.flush_never = false;
    CHECK(g.status == Status::MmuStuck && g.chunk == 0 && heaps.chunk_count(0) == 1 && heaps.stale_chunks() == 3);
    CHECK(mmu.disable(1) == Status::Ok);
    heaps.shutdown();
    CHECK(heaps.stale_chunks() == 0 && !heaps.ready());
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  test_stale_chunks();
  test_oom_work();
  test_create_and_walk();
  test_limits_and_failures();
  if (g_failed) {
    printf("MaliCsfHeapTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfHeapTest: all passed\n");
  return 0;
}
