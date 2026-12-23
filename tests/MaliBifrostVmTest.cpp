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

// GPU address spaces of Mali Bifrost (MaliBifrostVm, MaliBifrostAddressSpaces) against docs/Hardware/Arm/MaliBifrost.md section 9 and
// tests/FakeMaliBifrostGpu.hpp: the virtual-address layout and the executable-placement rule, heap buffers that grow on faults, the binding of contexts to
// the hardware address spaces (reuse, lowest free, least recently used steal), the fault handler (heap growth, already backed, fatal faults that disable
// the address space and mask it until it is bound again), and out-of-memory at every allocation.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostAddressSpaces.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;

VmConfig lpae() {
  VmConfig c;
  c.format = PageFormat::MaliLpae;
  c.va_bits = 48;
  c.pa_bits = 40;
  return c;
}

void test_exec_placement() {
  CHECK(exec_placement_ok(32 * kMiB, 4096));
  CHECK(exec_placement_ok(32 * kMiB, 16 * kMiB));
  CHECK(!exec_placement_ok(40 * kMiB, 16 * kMiB));             // crosses a 16 MiB boundary
  CHECK(!exec_placement_ok(4ull << 30, 4096));                 // starts on a 4 GiB boundary
  CHECK(!exec_placement_ok((4ull << 30) - 4096, 4096));        // ends on it
  CHECK(!exec_placement_ok((4ull << 30) - 16 * kMiB, 4096));   // 16 MiB or less below it
  CHECK(exec_placement_ok((4ull << 30) - 32 * kMiB, 4096));
}

void test_layout() {
  DmaArena arena;
  MaliBifrostVm vm(arena, lpae());
  MaliBifrostBuffer* buffer = nullptr;
  VmRange changed;
  CHECK(vm.create_buffer(4096, 0, &buffer, &changed) == VmError::NotReady && !buffer);
  CHECK(vm.initialize());
  // Executable: in [32 MiB, 512 MiB), aligned to its size rounded up to a power of two.
  CHECK(vm.create_buffer(12 * 1024, 0, &buffer, &changed) == VmError::None);
  CHECK(buffer->gpu_va >= vm_layout::kExecStart && buffer->gpu_va < vm_layout::kExecEnd && buffer->gpu_va % 16384 == 0 && buffer->executable());
  CHECK(changed.start == buffer->gpu_va && changed.bytes == buffer->bytes && buffer->bytes == 12 * 1024);
  CHECK(exec_placement_ok(buffer->gpu_va, buffer->bytes));
  CHECK(vm.create_buffer(17 * kMiB, 0, &buffer, &changed) == VmError::BadSize);   // above 16 MiB
  // Data: in [512 MiB, 4 GiB), 2 MiB aligned from 2 MiB up.
  CHECK(vm.create_buffer(3 * kMiB, bo_flag::kNoExec, &buffer, &changed) == VmError::None);
  CHECK(buffer->gpu_va >= vm_layout::kDataStart && buffer->gpu_va < vm_layout::kDataEnd && buffer->gpu_va % (2 * kMiB) == 0 && !buffer->executable());
  // It is mapped: every page translates into its memory.
  const uint64_t va = buffer->gpu_va;
  const auto pa = vm.translate(va + 5 * 4096 + 12);
  CHECK(pa.has_value() && *pa == buffer->memory.bus() + 5 * 4096 + 12);
  CHECK(vm.find(va + 100) == buffer && !vm.find(va + 4 * kMiB));
  // Bad flags and sizes.
  CHECK(vm.create_buffer(4096, 1u << 7, &buffer, &changed) == VmError::BadFlags);
  CHECK(vm.create_buffer(4096, bo_flag::kHeap, &buffer, &changed) == VmError::BadFlags);   // a heap must be no-exec
  CHECK(vm.create_buffer(4096, bo_flag::kHeap | bo_flag::kNoExec | bo_flag::kWbMmap, &buffer, &changed) == VmError::BadFlags);
  CHECK(vm.create_buffer(0, bo_flag::kNoExec, &buffer, &changed) == VmError::BadSize);
  // Destroying unmaps and gives the memory back.
  MaliBifrostBuffer* data = vm.find(va);
  const uint64_t live = arena.live_device_bytes();
  vm.destroy_buffer(data, &changed);
  CHECK(changed.start == va && changed.bytes == 3 * kMiB);
  CHECK(!vm.translate(va).has_value() && arena.live_device_bytes() < live);
  vm.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

void test_heap() {
  DmaArena arena;
  MaliBifrostVm vm(arena, lpae());
  CHECK(vm.initialize());
  MaliBifrostBuffer* heap = nullptr;
  VmRange changed;
  CHECK(vm.create_buffer(5 * kMiB, bo_flag::kHeap | bo_flag::kNoExec, &heap, &changed) == VmError::None);
  CHECK(heap->heap() && heap->bytes == 6 * kMiB && heap->backed_chunks() == 0 && changed.empty());
  CHECK(!vm.translate(heap->gpu_va).has_value());
  CHECK(vm.grow_heap(heap->gpu_va + 2 * kMiB + 77, &changed) == MaliBifrostVm::Grow::Grown);
  CHECK(changed.start == heap->gpu_va + 2 * kMiB && changed.bytes == 2 * kMiB && heap->backed_chunks() == 1);
  CHECK(vm.translate(heap->gpu_va + 2 * kMiB + 77).has_value() && !vm.translate(heap->gpu_va).has_value());
  CHECK(vm.grow_heap(heap->gpu_va + 3 * kMiB, &changed) == MaliBifrostVm::Grow::AlreadyBacked);
  CHECK(vm.grow_heap(0x1000, &changed) == MaliBifrostVm::Grow::NotHeap);
  arena.fail_after(0, true);
  CHECK(vm.grow_heap(heap->gpu_va, &changed) == MaliBifrostVm::Grow::OutOfMemory && heap->backed_chunks() == 1);
  arena.clear_failures();
  vm.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

// Out of memory at every allocation of initialize() and create_buffer(): an error, nothing leaked.
void test_out_of_memory() {
  for (uint32_t fail = 0; fail < 64; ++fail) {
    DmaArena arena;
    {
      MaliBifrostVm vm(arena, lpae());
      arena.fail_after(fail);
      bool ok = vm.initialize();
      MaliBifrostBuffer* a = nullptr;
      MaliBifrostBuffer* b = nullptr;
      VmRange changed;
      if (ok) ok = vm.create_buffer(64 * 1024, 0, &a, &changed) == VmError::None;
      if (ok) ok = vm.create_buffer(4 * kMiB, bo_flag::kNoExec, &b, &changed) == VmError::None;
      if (ok) CHECK(vm.translate(a->gpu_va).has_value() && vm.translate(b->gpu_va + 4 * kMiB - 1).has_value());
      arena.clear_failures();
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  }
}

void test_address_too_wide() {
  DmaArena arena;
  VmConfig c = lpae();
  c.pa_bits = 20;   // nothing the arena hands out fits
  MaliBifrostVm vm(arena, c);
  if (vm.initialize()) {
    MaliBifrostBuffer* buffer = nullptr;
    VmRange changed;
    CHECK(vm.create_buffer(4096, bo_flag::kNoExec, &buffer, &changed) == VmError::AddressTooWide);
  }
  vm.shutdown();
  CHECK(arena.live_device_allocations() == 0);
}

struct Rig {
  FakeDriverTime time;
  DmaArena arena;
  FakeMaliBifrostGpu gpu{time};
  MaliBifrostAddressSpaces spaces{gpu.regs, time};
  Rig() { spaces.configure(0xF); }
};

void test_binding() {
  Rig rig;
  rig.spaces.reset();
  CHECK(rig.gpu.regs.peek(mbr::kMmuIntMask) == 0xFFFFFFFFu);
  std::vector<std::unique_ptr<MaliBifrostVm>> vms;
  for (int i = 0; i < 6; ++i) {
    vms.push_back(std::make_unique<MaliBifrostVm>(rig.arena, lpae()));
    CHECK(vms.back()->initialize());
  }
  uint32_t as = 99;
  CHECK(rig.spaces.bind(*vms[0], &as) == BindStatus::Ok && as == 0 && vms[0]->bound_as == 0);
  CHECK(rig.gpu.as_state[0].transtab == (vms[0]->setup().transtab));
  uint32_t again = 99;
  CHECK(rig.spaces.bind(*vms[0], &again) == BindStatus::Ok && again == 0 && rig.spaces.references(0) == 2);
  for (int i = 1; i < 4; ++i) CHECK(rig.spaces.bind(*vms[i], &as) == BindStatus::Ok && as == static_cast<uint32_t>(i));
  // Every present address space referenced: nothing to steal.
  CHECK(rig.spaces.bind(*vms[4], &as) == BindStatus::NoAddressSpace && vms[4]->bound_as == -1);
  // Release references: the least recently used unreferenced one is stolen (AS 1 before AS 2).
  rig.spaces.put(1);
  rig.spaces.put(2);
  CHECK(rig.spaces.bind(*vms[4], &as) == BindStatus::Ok && as == 1 && vms[1]->bound_as == -1 && vms[4]->bound_as == 1);
  CHECK(rig.spaces.bind(*vms[5], &as) == BindStatus::Ok && as == 2 && vms[2]->bound_as == -1);
  // Release disables the address space and frees it.
  rig.spaces.put(3);
  CHECK(rig.spaces.release(*vms[3], true) == MmuStatus::Ok && vms[3]->bound_as == -1 && !rig.spaces.bound(3));
  CHECK((rig.gpu.as_state[3].transcfg & 0xF) == mbr::kAsTranscfgAdrmodeUnmapped);
  // A flush of a bound context locks and flushes the range; an unbound one does nothing.
  const size_t before = rig.gpu.as_state[0].flushed_regions.size();
  CHECK(rig.spaces.flush(*vms[0], VmRange{0x20000000, 0x4000}, true) == MmuStatus::Ok);
  CHECK(rig.gpu.as_state[0].flushed_regions.size() == before + 1);
  CHECK(rig.spaces.flush(*vms[1], VmRange{0x20000000, 0x4000}, true) == MmuStatus::Ok);
  // An MMU that never goes idle: Hung.
  rig.gpu.as_stuck = true;
  rig.spaces.put(1);
  CHECK(rig.spaces.bind(*vms[3], &as) == BindStatus::Hung);
  rig.gpu.as_stuck = false;
  rig.spaces.forget_all();
  for (const auto& vm : vms) CHECK(vm->bound_as == -1);
  vms.clear();
  CHECK(rig.arena.live_device_allocations() == 0);
}

void test_faults() {
  Rig rig;
  rig.spaces.reset();
  rig.spaces.set_quiet(false);
  MaliBifrostVm vm(rig.arena, lpae());
  CHECK(vm.initialize());
  MaliBifrostBuffer* heap = nullptr;
  VmRange changed;
  CHECK(vm.create_buffer(4 * kMiB, bo_flag::kHeap | bo_flag::kNoExec, &heap, &changed) == VmError::None);
  uint32_t as = 0;
  CHECK(rig.spaces.bind(vm, &as) == BindStatus::Ok && as == 0);
  // Nothing pending: the fast routine says so and leaves the mask alone.
  CHECK(!rig.spaces.handle_interrupt());
  // A translation fault in the heap: the fast routine masks, the handler grows the heap and flushes, then unmasks.
  rig.gpu.set_as_fault(0, 0xC3, heap->gpu_va + 100);
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 0);
  CHECK(rig.spaces.handle_interrupt() && rig.gpu.regs.peek(mbr::kMmuIntMask) == 0);
  FaultSummary summary = rig.spaces.service_faults(true);
  CHECK(summary.heap_growths == 1 && summary.fatal == 0 && !summary.hung && heap->backed_chunks() == 1);
  CHECK(rig.gpu.regs.peek(mbr::kMmuIntRawstat) == 0 && rig.gpu.regs.peek(mbr::kMmuIntMask) == 0xFFFFFFFFu);
  CHECK(vm.translate(heap->gpu_va + 100).has_value());
  // The same chunk faulting again (a second core raced the first): already backed, nothing more.
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 0);
  summary = rig.spaces.service_faults(true);
  CHECK(summary.already_backed == 1 && summary.heap_growths == 0 && summary.fatal == 0);
  // A fault outside every heap: fatal; the address space is disabled and masked until bound again.
  rig.gpu.set_as_fault(0, 0xC2, 0x7000'0000);
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 0);
  summary = rig.spaces.service_faults(true);
  CHECK(summary.fatal == 1 && summary.fatal_mask == 1 && rig.spaces.faulty() == 1 && vm.fatal_faults == 1 && vm.last_fault_address == 0x70000000);
  CHECK(rig.gpu.regs.peek(mbr::kMmuIntMask) == (0xFFFFFFFFu & ~0x10001u));
  CHECK((rig.gpu.as_state[0].transcfg & 0xF) == mbr::kAsTranscfgAdrmodeUnmapped);
  // A pending fault on the faulty address space is not serviced again.
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 0);
  summary = rig.spaces.service_faults(true);
  CHECK(summary.fatal == 0 && summary.heap_growths == 0);
  // Binding again clears it, enables the address space and restores the mask.
  uint32_t again = 9;
  CHECK(rig.spaces.bind(vm, &again) == BindStatus::Ok && again == 0 && rig.spaces.faulty() == 0);
  CHECK(rig.gpu.regs.peek(mbr::kMmuIntMask) == 0xFFFFFFFFu && rig.gpu.regs.peek(mbr::kMmuIntRawstat) == 0);
  CHECK(rig.gpu.as_state[0].transtab == vm.setup().transtab);
  // A bus error is always fatal, even in a heap.
  rig.gpu.set_as_fault(0, 0xC3, heap->gpu_va + 3 * kMiB);
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 16);
  summary = rig.spaces.service_faults(true);
  CHECK(summary.fatal == 1 && summary.bus_errors == 1 && heap->backed_chunks() == 1);
  // Heap growth out of memory: fatal.
  CHECK(rig.spaces.bind(vm, &again) == BindStatus::Ok);
  rig.arena.fail_after(0, true);
  rig.gpu.set_as_fault(0, 0xC3, heap->gpu_va + 3 * kMiB);
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 0);
  summary = rig.spaces.service_faults(true);
  CHECK(summary.fatal == 1 && summary.heap_growths == 0);
  rig.arena.clear_failures();
  // A window that reads all ones (the GPU fell off the bus): nothing is serviced and the fast routine declines.
  rig.gpu.regs.set_dead(true);
  CHECK(!rig.spaces.handle_interrupt());
  summary = rig.spaces.service_faults(true);
  CHECK(summary.fatal == 0 && summary.heap_growths == 0);
  rig.gpu.regs.set_dead(false);
  // Quiet: the fast routine declines.
  rig.spaces.set_quiet(true);
  rig.gpu.regs.poke_bits(mbr::kMmuIntRawstat, 1u << 0);
  CHECK(!rig.spaces.handle_interrupt());
  rig.spaces.put(0);
  rig.spaces.put(0);
  rig.spaces.put(0);
  CHECK(rig.spaces.release(vm, true) == MmuStatus::Ok);
  vm.shutdown();
  CHECK(rig.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_exec_placement();
  test_layout();
  test_heap();
  test_out_of_memory();
  test_address_too_wide();
  test_binding();
  test_faults();
  if (g_failed) {
    printf("MaliBifrostVmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostVmTest: all passed\n");
  return 0;
}
