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

// Host test: the address-space manager (docs/Hardware/Arm/MaliMidgard.md 9.1, 9.4, 9.5, 14.3, 16) against FakeMaliMidgardGpu: AS allocation
// (reuse, lowest free, LRU eviction of idle contexts, "busy"), the flush of bound spaces (skipped when unbound or powered off), the MMU
// interrupt's top and bottom half with heap growth (first and repeat faults, out of memory at every allocation), fatal faults (faulty set,
// mask, disable, re-enable on reuse), the errata 9630, 6367, 8245 and 8316, AS command timeouts, and several threads at once.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliMidgardGpu.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmuManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

using namespace hardware::mali_midgard;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliMidgardGpu;
namespace r = hardware::mali_midgard::reg;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static bool no_violations(const FakeMaliMidgardGpu& gpu) {
  const std::vector<std::string> v = gpu.violations();
  for (const std::string& s : v) printf("  violation: %s\n", s.c_str());
  return v.empty();
}

static Identity identity_of(uint32_t gpu_id) {
  Identity id;
  CHECK(identify(gpu_id, &id));
  return id;
}

static constexpr uint32_t kT860 = 0x08602000, kT600Dev = 0x69560001;

struct Board {
  FakeDriverTime time;
  DmaArena memory;
  FakeMaliMidgardGpu gpu;
  MaliMidgardMmuManager mmu;
  explicit Board(uint32_t as_present = 0xFF, uint32_t gpu_id = kT860, IMaliMidgardCycleSource* cycles = nullptr)
      : gpu(time, &memory, nullptr, config(as_present, gpu_id)), mmu(gpu.regs, time) {
    mmu.configure(identity_of(gpu_id), as_present, cycles);
    mmu.set_powered(true);
    gpu.regs.write32(r::kMmuIrqMask, 0xFFFFFFFF);   // as the bring-up leaves it (7 step 9)
  }
  static FakeMaliMidgardGpu::Config config(uint32_t as_present, uint32_t gpu_id) {
    FakeMaliMidgardGpu::Config c;
    c.as_present = as_present;
    c.gpu_id = gpu_id;
    return c;
  }
  std::vector<FakeMaliMidgardGpu::AsCommandRecord> commands_on(uint32_t as) const {
    std::vector<FakeMaliMidgardGpu::AsCommandRecord> out;
    for (const auto& c : gpu.as_commands())
      if (c.as == as) out.push_back(c);
    return out;
  }
};

static void test_allocation() {
  Board board(0x3);   // two address spaces
  MaliMidgardAddressSpace a(board.memory), b(board.memory), c(board.memory), unready(board.memory);
  CHECK(a.initialize(false, 40) && b.initialize(false, 40) && c.initialize(false, 40));
  uint32_t as = 99;
  CHECK(board.mmu.acquire(unready, &as) == BindStatus::kNotReady);
  CHECK(board.mmu.acquire(a, &as) == BindStatus::kOk && as == 0);
  // Enable sequence: FLUSH_MEM over everything, then UPDATE with the space's TRANSTAB.
  const auto on0 = board.commands_on(0);
  CHECK(on0.size() == 2 && on0[0].command == r::kAsCommandFlushMem && on0[0].lockaddr == 63 && on0[1].command == r::kAsCommandUpdate);
  CHECK(board.gpu.live_transtab(0) == a.transtab());
  CHECK(board.mmu.acquire(a, &as) == BindStatus::kOk && as == 0);   // reuse: no new commands
  CHECK(board.commands_on(0).size() == 2 && board.mmu.references(0) == 2);
  CHECK(board.mmu.acquire(b, &as) == BindStatus::kOk && as == 1);
  CHECK(board.mmu.acquire(c, &as) == BindStatus::kBusy);           // both held
  board.mmu.release(0);
  CHECK(board.mmu.acquire(c, &as) == BindStatus::kBusy);           // a still holds one reference
  board.mmu.release(0);
  board.mmu.release(1);
  // Both idle: the least recently used one (b was used last) is AS 0, a's.
  CHECK(board.mmu.acquire(c, &as) == BindStatus::kOk && as == 0);
  CHECK(board.mmu.as_of(a) == -1 && board.mmu.as_of(c) == 0 && board.mmu.as_of(b) == 1);
  CHECK(board.gpu.live_transtab(0) == c.transtab());
  CHECK(board.mmu.acquire(a, &as) == BindStatus::kOk && as == 1);  // b idle: evicted
  CHECK(!board.mmu.unbind(a));                                     // still referenced
  board.mmu.release(1);
  CHECK(board.mmu.unbind(a) && board.mmu.as_of(a) == -1);
  CHECK(board.gpu.live_transtab(1) == 0);                          // disabled: unmapped
  CHECK(board.mmu.unbind(b));                                      // not bound: nothing to do
  board.mmu.release(5);                                            // harmless
  // Powered off: nothing is bound; forget_all drops every binding.
  board.mmu.set_powered(false);
  CHECK(board.mmu.acquire(a, &as) == BindStatus::kPoweredOff);
  board.mmu.forget_all();
  CHECK(board.mmu.as_of(c) == -1 && board.mmu.references(0) == 0);
  board.mmu.set_powered(true);
  CHECK(board.mmu.acquire(b, &as) == BindStatus::kOk && as == 0);
  CHECK(strcmp(bind_status_name(BindStatus::kBusy), "unknown") != 0);
  CHECK(no_violations(board.gpu));
}

static void test_flush() {
  Board board;
  MaliMidgardAddressSpace space(board.memory);
  CHECK(space.initialize(false, 40));
  space.set_flush(&board.mmu);
  hardware::driver::DmaBuffer buffer;
  CHECK(buffer.allocate(board.memory, 0x3000, 4096, hardware::driver::DmaZone::Below4G));
  uint64_t va = 0;
  CHECK(space.map(buffer.bus(), buffer.size(), {}, &va) == MapStatus::kOk);   // not bound: no command
  CHECK(board.gpu.as_commands().empty());
  uint32_t as = 0;
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk);
  const size_t before = board.gpu.as_commands().size();
  uint64_t va2 = 0;
  CHECK(space.map(buffer.bus(), 0x1000, {}, &va2) == MapStatus::kOk);
  auto commands = board.gpu.as_commands();
  CHECK(commands.size() == before + 1 && commands.back().command == r::kAsCommandFlushPt && commands.back().as == as);
  CHECK(commands.back().lockaddr == lock_region(va2, va2 + 0xFFF));
  board.mmu.set_powered(false);
  CHECK(space.unmap(va2, 0x1000));                                       // powered off: the flush is skipped
  CHECK(board.gpu.as_commands().size() == before + 1);
  board.mmu.set_powered(true);
  board.gpu.as_stuck = true;
  uint64_t va3 = 0;
  CHECK(space.map(buffer.bus(), 0x1000, {}, &va3) == MapStatus::kFlushFailed);
  CHECK(board.mmu.reset_pending());
  board.mmu.clear_reset_pending();
  board.gpu.as_stuck = false;
}

static void test_heap_growth() {
  Board board;
  MaliMidgardAddressSpace space(board.memory);
  CHECK(space.initialize(false, 40));
  space.set_flush(&board.mmu);
  uint64_t heap = 0;
  CHECK(space.reserve_growable(5 << 20, &heap) == MapStatus::kOk);    // rounded to 6 MiB
  CHECK((heap & (MaliMidgardAddressSpace::kHeapChunkBytes - 1)) == 0 && space.backed_chunks(heap) == 0);
  uint32_t as = 0;
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk);
  // The tiler writes 3 MiB in: a translation fault on the second chunk.
  CHECK(!board.gpu.access(as, heap + 0x30'0010, FakeMaliMidgardGpu::Access::kWrite));
  CHECK(board.gpu.mmu_irq_line() != 0);
  CHECK(board.mmu.top_half());
  CHECK(board.gpu.mmu_irq_line() == 0 && board.gpu.regs.peek(r::kMmuIrqMask) == 0);
  const size_t before = board.gpu.as_commands().size();
  CHECK(board.mmu.bottom_half() == 1);
  CHECK(board.gpu.regs.peek(r::kMmuIrqMask) == 0xFFFFFFFF && board.mmu.faulty() == 0);
  CHECK(space.backed_chunks(heap) == 1);
  CHECK(board.gpu.translate(as, heap + 0x30'0010, FakeMaliMidgardGpu::Access::kWrite).ok);
  CHECK(board.gpu.translate(as, heap + 0x20'0000).ok && !board.gpu.translate(as, heap + 0x1F'FFFF).ok);
  CHECK(board.gpu.translate(as, heap + 0x20'0000, FakeMaliMidgardGpu::Access::kExecute).fault != 0);   // no execute
  auto commands = board.gpu.as_commands();
  CHECK(commands.size() == before + 1 && commands.back().command == r::kAsCommandFlushPt);
  CHECK(commands.back().lockaddr == lock_region(heap + 0x20'0000, heap + 0x40'0000 - 1));
  MmuFault fault;
  CHECK(board.mmu.fault_count() == 1 && board.mmu.fault(0, &fault) && fault.handled && fault.as == as && fault.address == heap + 0x30'0010);
  CHECK(exception_is_translation_fault(fault.exception()) && fault.page_fault && !fault.bus_fault);
  // A repeat fault on the backed chunk (several faults can be in flight): handled without a second allocation.
  board.gpu.raise_mmu_fault(as, heap + 0x20'0100, 0xC3);
  CHECK(board.mmu.top_half() && board.mmu.bottom_half() == 1);
  CHECK(space.backed_chunks(heap) == 1 && board.mmu.faulty() == 0);
  CHECK(board.mmu.fault(0, &fault) && fault.handled);
  // Releasing the heap unmaps and flushes every chunk before freeing it.
  const uint64_t live = board.memory.live_device_allocations();
  CHECK(space.release_growable(heap));
  CHECK(board.memory.live_device_allocations() == live - 1);
  CHECK(!board.gpu.translate(as, heap + 0x20'0000).ok);
  CHECK(!space.release_growable(heap));
  CHECK(no_violations(board.gpu));
}

static void test_heap_out_of_memory() {
  // Every allocation the growth makes (the chunk, then page tables) fails in turn; the fault is then fatal, and once the space is gone
  // nothing is left allocated (tables a failed map emptied are kept until the space goes, PageTableBuilder's rule).
  for (uint32_t n = 0; n < 8; ++n) {
    Board board;
    const uint64_t base = board.memory.live_device_allocations();
    bool handled = false;
    {
      MaliMidgardAddressSpace space(board.memory);
      CHECK(space.initialize(false, 40));
      space.set_flush(&board.mmu);
      uint64_t heap = 0;
      CHECK(space.reserve_growable(2 << 20, &heap) == MapStatus::kOk);
      uint32_t as = 0;
      CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk);
      board.memory.fail_after(n, true);
      CHECK(!board.gpu.access(as, heap + 8, FakeMaliMidgardGpu::Access::kWrite));
      CHECK(board.mmu.top_half());
      (void)board.mmu.bottom_half();
      board.memory.clear_failures();
      MmuFault fault;
      CHECK(board.mmu.fault(0, &fault));
      handled = fault.handled;
      if (handled) {
        CHECK(space.backed_chunks(heap) == 1 && !space.faulted());
      } else {
        CHECK(space.backed_chunks(heap) == 0 && space.faulted() && (board.mmu.faulty() & (1u << as)) != 0);
      }
      board.mmu.release(as);
      CHECK(board.mmu.unbind(space));
    }
    CHECK(board.memory.live_device_allocations() == base);
    if (handled) break;   // every allocation succeeded from here on
    CHECK(n < 7);
  }
}

static void test_fatal_fault() {
  Board board;
  MaliMidgardAddressSpace space(board.memory);
  CHECK(space.initialize(false, 40));
  uint32_t as = 0;
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk && as == 0);
  MaliMidgardAddressSpace other(board.memory);
  CHECK(other.initialize(false, 40));
  uint32_t other_as = 0;
  CHECK(board.mmu.acquire(other, &other_as) == BindStatus::kOk && other_as == 1);
  // A read of an unmapped address (not in a heap) on AS 0 and a bus fault on AS 1, both pending: lowest AS first.
  CHECK(!board.gpu.access(0, 0x0300'0000));
  board.gpu.raise_mmu_fault(1, 0x0400'0000, 0x48, true);
  CHECK(board.mmu.top_half());
  CHECK(board.mmu.bottom_half() == 2);
  const uint32_t faulty = (1u << 0) | (1u << 16) | (1u << 1) | (1u << 17);
  CHECK(board.mmu.faulty() == faulty);
  CHECK(board.gpu.regs.peek(r::kMmuIrqMask) == ~faulty);
  CHECK(space.faulted() && other.faulted());
  CHECK(board.gpu.live_transtab(0) == 0 && board.gpu.live_transtab(1) == 0);   // disabled: every access faults
  CHECK(!board.mmu.reset_pending());                                           // not an 8245 part
  MmuFault fault;
  CHECK(board.mmu.fault(0, &fault) && fault.as == 1 && fault.bus_fault && !fault.handled);
  CHECK(board.mmu.fault(1, &fault) && fault.as == 0 && fault.page_fault && (fault.exception() & 0xF8) == 0xC0);
  CHECK(!board.mmu.fault(5, &fault));
  // A faulty AS raises no more interrupts.
  board.gpu.raise_mmu_fault(0, 0x0300'0000, 0xC1);
  CHECK(board.gpu.mmu_irq_line() == 0 && !board.mmu.top_half());
  // The context submits again (9.1 step 1): its bits are cleared, the mask restored, the AS enabled again.
  board.mmu.release(0);
  const size_t writes = board.gpu.regs.writes().size();
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk && as == 0);
  CHECK(board.gpu.regs.wrote_in_order({{r::kMmuIrqClear, (1u << 0) | (1u << 16)}, {r::kMmuIrqMask, ~((1u << 1) | (1u << 17))}}));
  CHECK(board.gpu.regs.writes().size() > writes);
  CHECK(board.mmu.faulty() == ((1u << 1) | (1u << 17)) && board.gpu.live_transtab(0) == space.transtab());
  // Its flushes are issued again; the other one's (still faulty) are skipped.
  CHECK(board.mmu.flush(space, 0x0200'0000, 0x1000));
  const size_t commands = board.gpu.as_commands().size();
  CHECK(board.mmu.flush(other, 0x0200'0000, 0x1000) && board.gpu.as_commands().size() == commands);
  // A new context takes the faulty AS 1 once it is idle: cleared and enabled for it.
  board.mmu.release(1);
  CHECK(board.mmu.unbind(other));
  MaliMidgardAddressSpace third(board.memory);
  CHECK(third.initialize(false, 40));
  uint32_t third_as = 0;
  CHECK(board.mmu.acquire(third, &third_as) == BindStatus::kOk && third_as == 1);
  CHECK(board.mmu.faulty() == 0 && board.gpu.regs.peek(r::kMmuIrqMask) == 0xFFFFFFFF);
  CHECK(no_violations(board.gpu));
}

static void test_top_half_not_ours() {
  Board board;
  CHECK(!board.mmu.top_half());                     // STATUS reads 0
  board.gpu.raise_mmu_fault(0, 0x1000, 0xC0);
  board.mmu.set_powered(false);
  CHECK(!board.mmu.top_half());                     // suspended: the line is ignored
  CHECK(board.mmu.bottom_half() == 0);
  board.mmu.set_powered(true);
  CHECK(board.mmu.top_half());
  CHECK(board.mmu.bottom_half() == 1);              // a fault on an AS no context holds: fatal, recorded
  CHECK((board.mmu.faulty() & 1) != 0);
}

static void test_errata_t600_dev() {
  Board board(0xFF, kT600Dev);
  CHECK(board.mmu.hardware().unlock_after_flush() && board.mmu.needs_8316());
  CHECK(board.mmu.allocation_granule() == 16 * 1024);
  MaliMidgardAddressSpace space(board.memory);
  CHECK(space.initialize(false, 40));
  space.set_allocation_granule(board.mmu.allocation_granule());
  space.set_flush(&board.mmu);
  uint32_t as = 0;
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk);
  // 9630: FLUSH_MEM of the enable, then UNLOCK twice, then UPDATE.
  auto on = board.commands_on(as);
  CHECK(on.size() == 4 && on[0].command == r::kAsCommandFlushMem && on[1].command == r::kAsCommandUnlock && on[2].command == r::kAsCommandUnlock &&
        on[3].command == r::kAsCommandUpdate);
  // 8316: a 4 KiB request takes 16 KiB; the next mapping starts 16 KiB later.
  hardware::driver::DmaBuffer buffer;
  CHECK(buffer.allocate(board.memory, 0x4000, 4096, hardware::driver::DmaZone::Below4G));
  uint64_t va1 = 0, va2 = 0;
  // (6367 applies too, but no cycle source was given: the drain cannot run, so the flush reports failure and a reset is requested.)
  CHECK(space.map(buffer.bus(), 0x1000, {}, &va1) == MapStatus::kFlushFailed && board.mmu.reset_pending());
  board.mmu.clear_reset_pending();
  board.mmu.set_powered(false);
  CHECK(space.map(buffer.bus(), 0x1000, {}, &va2) == MapStatus::kOk && va2 == va1 + 0x4000);
  CHECK(board.gpu.translate(as, va1 + 0x3000).ok);   // the whole 16 KiB is mapped
  CHECK(!space.unmap(va1, 0x5000) && space.unmap(va1, 0x1000));
  board.mmu.set_powered(true);
  // 8316: UNLOCK every 5 ms between a soft stop and the chain's completion.
  CHECK(board.mmu.unlock_tick(as));
  CHECK(!board.mmu.unlock_tick(as));
  board.time.advance(5'000);
  CHECK(board.mmu.unlock_tick(as));
  board.mmu.end_unlock_ticks(as);
  CHECK(board.mmu.unlock_tick(as));
  CHECK(!board.mmu.unlock_tick(7));                 // nothing bound there
  CHECK(board.commands_on(as).back().command == r::kAsCommandUnlock);
  // 8245: a bus fault requests the reset instead of switching the AS to unmapped first.
  const uint64_t transtab = board.gpu.live_transtab(as);
  board.gpu.raise_mmu_fault(as, 0x0500'0000, 0x48, true);
  CHECK(board.mmu.top_half() && board.mmu.bottom_half() == 1);
  CHECK(board.mmu.reset_pending() && board.gpu.live_transtab(as) == transtab);
  CHECK(no_violations(board.gpu));
}

class FakeCycles final : public IMaliMidgardCycleSource {
 public:
  explicit FakeCycles(FakeDriverTime& time) : time_(time) {}
  void cycle_counter_get() override { ++users; ++gets; }
  void cycle_counter_put() override { --users; }
  uint64_t read_cycle_count() override { return moving ? time_.now_us() * 100 : 5; }   // 100 MHz
  int users = 0, gets = 0;
  bool moving = true;

 private:
  FakeDriverTime& time_;
};

static void test_erratum_6367() {
  // T600 r0p1 (0x69560010) has 6367 but not 9630 or 8316.
  Identity id = identity_of(0x69560010);
  CHECK(id.has(Issue::kI6367));
  Board board(0xFF, 0x69560010);
  FakeCycles cycles(board.time);
  FakeDriverTime* clock = &board.time;
  board.mmu.configure(id, 0xFF, &cycles);
  board.mmu.set_powered(true);
  MaliMidgardAddressSpace space(board.memory);
  CHECK(space.initialize(false, 40));
  uint32_t as = 0;
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kOk);
  const uint64_t start = clock->now_us();
  CHECK(board.mmu.flush(space, 0x0200'0000, 0x1000));
  CHECK(cycles.gets == 1 && cycles.users == 0);
  CHECK(clock->now_us() - start >= 10 && clock->now_us() - start < 100);   // 1000 cycles at 100 MHz: 10 us
  cycles.moving = false;
  CHECK(!board.mmu.flush(space, 0x0200'0000, 0x1000));
  CHECK(board.mmu.reset_pending() && cycles.users == 0);
}

static void test_as_timeout() {
  Board board;
  MaliMidgardAddressSpace space(board.memory);
  CHECK(space.initialize(false, 40));
  board.gpu.as_stuck = true;
  uint32_t as = 0;
  const uint64_t start = board.time.now_us();
  CHECK(board.mmu.acquire(space, &as) == BindStatus::kTimeout);
  CHECK(board.time.now_us() - start >= MaliMidgardMmuHardware::kWaitLimitUs);
  CHECK(board.mmu.reset_pending() && board.mmu.as_of(space) == -1);
}

static void test_threads() {
  // Four contexts on two address spaces, each mapping, binding and releasing in a loop, while another thread takes MMU faults.
  Board board(0x3);
  std::atomic<bool> stop{false};
  std::atomic<int> busy{0}, bound{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&board, &busy, &bound] {
      MaliMidgardAddressSpace space(board.memory);
      if (!space.initialize(false, 40)) return;
      space.set_flush(&board.mmu);
      hardware::driver::DmaBuffer buffer;
      if (!buffer.allocate(board.memory, 0x2000, 4096, hardware::driver::DmaZone::Below4G)) return;
      for (int i = 0; i < 200; ++i) {
        uint32_t as = 0;
        const BindStatus status = board.mmu.acquire(space, &as);
        if (status == BindStatus::kBusy) {
          ++busy;
          continue;
        }
        if (status != BindStatus::kOk) continue;
        ++bound;
        uint64_t va = 0;
        if (space.map(buffer.bus(), buffer.size(), {}, &va) == MapStatus::kOk) (void)space.unmap(va, buffer.size());
        board.mmu.release(as);
      }
      while (!board.mmu.unbind(space)) std::this_thread::yield();
    });
  }
  std::thread faults([&board, &stop] {
    while (!stop.load()) {
      if (board.mmu.top_half()) (void)board.mmu.bottom_half();
      std::this_thread::yield();
    }
  });
  for (std::thread& t : threads) t.join();
  stop = true;
  faults.join();
  CHECK(bound.load() > 0);
  CHECK(no_violations(board.gpu));
}

int main() {
  test_allocation();
  test_flush();
  test_heap_growth();
  test_heap_out_of_memory();
  test_fatal_fault();
  test_top_half_not_ours();
  test_errata_t600_dev();
  test_erratum_6367();
  test_as_timeout();
  test_threads();
  if (g_failed) {
    printf("MaliMidgardMmuManagerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardMmuManagerTest: all passed\n");
  return 0;
}
