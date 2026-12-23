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

// Mali Utgard PMU, L2 cache, MMU and GPU address spaces against the device model (FakeMaliUtgardGpu): the exact register sequences of 7.3, 7.4, 7.6,
// 9 and 15.3, the timeouts when a unit never answers, and the address space under allocation failure at every point.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliUtgardGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardL2Cache.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPmu.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeMaliUtgardGpu;
using Write = FakeMaliUtgardGpu::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const std::vector<Write>& got, const std::vector<Write>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < got.size(); ++i) ok = got[i].offset == want[i].offset && got[i].value == want[i].value;
  if (!ok) {
    printf("  writes:");
    for (const Write& w : got) printf(" %llx=%x", static_cast<unsigned long long>(w.offset), w.value);
    printf("\n");
  }
  return ok;
}

void test_pmu() {
  {
    // 7.3 on Mali-400: everything off at power-on.
    FakeMaliUtgardGpu gpu(Model::Mali400, 0xF, true);
    FakeDriverTime time;
    driver::RegisterWindow window(gpu, kPmuBase, kPmuWindow);
    MaliUtgardPmu pmu(window, time, Model::Mali400);
    CHECK(MaliUtgardPmu::model_domains(Model::Mali400) == 0x3F && MaliUtgardPmu::model_domains(Model::Mali450) == 0x0F && MaliUtgardPmu::model_domains(Model::Mali470) == 0x03);
    CHECK(pmu.initialize() == MaliUtgardPmu::Status::Ok);
    CHECK(gpu.pmu_off() == 0);
    CHECK(same(gpu.writes_in(kPmuBase, kPmuWindow), {{reg::kPmuIntMask, 0}, {reg::kPmuSwDelay, 0xFFFF}, {reg::kPmuPowerUp, 0x3F}, {reg::kPmuIntClear, 1}}));
    // Already on: no command.
    gpu.clear_log();
    CHECK(pmu.power_up(0x3F) == MaliUtgardPmu::Status::Ok && gpu.writes().empty());
    // Two PP domains down, then back up: only the domains that change are written.
    CHECK(pmu.power_down(0x0C) == MaliUtgardPmu::Status::Ok && gpu.pmu_off() == 0x0C);
    CHECK(pmu.power_up(0x3C) == MaliUtgardPmu::Status::Ok && gpu.pmu_off() == 0);
    CHECK(same(gpu.writes(), {{kPmuBase + reg::kPmuPowerDown, 0x0C}, {kPmuBase + reg::kPmuIntClear, 1}, {kPmuBase + reg::kPmuPowerUp, 0x0C}, {kPmuBase + reg::kPmuIntClear, 1}}));
    // Every domain off on Mali-400: no completion comes, and no wait is made.
    gpu.clear_log();
    const uint64_t before = time.now_us();
    CHECK(pmu.power_down(0x3F) == MaliUtgardPmu::Status::Ok && gpu.pmu_off() == 0x3F && time.now_us() == before);
    CHECK(same(gpu.writes(), {{kPmuBase + reg::kPmuPowerDown, 0x3F}, {kPmuBase + reg::kPmuIntClear, 1}}));
    CHECK(gpu.violations().empty());
  }
  {
    // Mali-450: every domain off does complete, and is waited for.
    FakeMaliUtgardGpu gpu(Model::Mali450, 0xFF, true);
    FakeDriverTime time;
    driver::RegisterWindow window(gpu, kPmuBase, kPmuWindow);
    MaliUtgardPmu pmu(window, time, Model::Mali450);
    CHECK(pmu.initialize() == MaliUtgardPmu::Status::Ok && gpu.pmu_off() == 0);
    CHECK(gpu.writes_in(kPmuBase, kPmuWindow)[2].value == 0x0F);
    CHECK(pmu.power_down(0x0F) == MaliUtgardPmu::Status::Ok);
    CHECK(gpu.read_count(kPmuBase + reg::kPmuIntRawstat) == 2);   // one wait for each command
  }
  {
    // A PMU that never completes: the wait gives up after 100 ms of virtual time and the interrupt is not cleared.
    FakeMaliUtgardGpu gpu(Model::Mali470, 0xF, true);
    FakeDriverTime time;
    gpu.pmu_stuck = true;
    driver::RegisterWindow window(gpu, kPmuBase, kPmuWindow);
    MaliUtgardPmu pmu(window, time, Model::Mali470);
    const uint64_t before = time.now_us();
    CHECK(pmu.initialize() == MaliUtgardPmu::Status::Timeout);
    CHECK(time.now_us() - before >= 100000 && time.now_us() - before < 101000);
    const std::vector<Write> w = gpu.writes();
    CHECK(!w.empty() && w.back().offset == kPmuBase + reg::kPmuPowerUp && w.back().value == 0x03);
    CHECK(pmu.power_down(0x1) == MaliUtgardPmu::Status::Timeout);
  }
}

void test_l2() {
  CHECK(decode_l2_size(0x07110206).cache_bytes == 128 * 1024 && decode_l2_size(0x07110206).line_bytes == 64);
  CHECK(decode_l2_size(0x07110206).associativity == 4 && decode_l2_size(0x07110206).bus_width_bits == 128);
  CHECK(decode_l2_size(0x20202020).cache_bytes == 0 && decode_l2_size(0xFFFFFFFF).line_bytes == 0);
  {
    // 7.4: flush (wait idle, CLEAR_ALL, wait idle), ENABLE, MAX_READS.
    FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, false);
    FakeDriverTime time;
    gpu.l2_busy_reads = 3;
    driver::RegisterWindow window(gpu, 0x1000, kL2Window);
    MaliUtgardL2Cache l2(window, time);
    CHECK(l2.initialize() == MaliUtgardL2Cache::Status::Ok);
    CHECK(same(gpu.writes_in(0x1000, kL2Window), {{reg::kL2Command, reg::kL2CommandClearAll}, {reg::kL2Enable, 3}, {reg::kL2MaxReads, 0x1C}}));
    CHECK(gpu.l2_flushes(0) == 1 && gpu.l2_enable(0) == 3 && gpu.l2_max_reads(0) == 0x1C && gpu.violations().empty());
    CHECK(l2.size().cache_bytes == 128 * 1024);
    // Up to three pages: one CLEAR_PAGE each (page-aligned), waiting for each; more: CLEAR_ALL.
    const uint32_t pages[] = {0x12345678, 0x2000, 0x3000};
    CHECK(l2.invalidate_pages(ArrayView<const uint32_t>(pages, 3)) == MaliUtgardL2Cache::Status::Ok);
    CHECK((gpu.l2_pages_cleared(0) == std::vector<uint32_t>{0x12345000, 0x2000, 0x3000}) && gpu.violations().empty());
    const uint32_t four[] = {0x1000, 0x2000, 0x3000, 0x4000};
    CHECK(l2.invalidate_pages(ArrayView<const uint32_t>(four, 4)) == MaliUtgardL2Cache::Status::Ok && gpu.l2_flushes(0) == 2);
    CHECK(gpu.l2_pages_cleared(0).size() == 3);
    CHECK(l2.invalidate_pages(ArrayView<const uint32_t>()) == MaliUtgardL2Cache::Status::Ok);
  }
  {
    // Mali-450's three caches at their own bases.
    FakeMaliUtgardGpu gpu(Model::Mali450, 0xFF, false);
    FakeDriverTime time;
    for (uint32_t i = 0; i < 3; ++i) {
      driver::RegisterWindow window(gpu, l2_base(Model::Mali450, i), kL2Window);
      MaliUtgardL2Cache l2(window, time);
      CHECK(l2.initialize() == MaliUtgardL2Cache::Status::Ok && gpu.l2_flushes(i) == 1);
    }
    CHECK(gpu.violations().empty());
  }
  {
    // Busy forever: nothing is issued, the wait ends at 1 ms.
    FakeMaliUtgardGpu gpu(Model::Mali400, 0x1, false);
    FakeDriverTime time;
    gpu.l2_stuck = true;
    driver::RegisterWindow window(gpu, 0x1000, kL2Window);
    MaliUtgardL2Cache l2(window, time);
    const uint64_t before = time.now_us();
    CHECK(l2.initialize() == MaliUtgardL2Cache::Status::Timeout);
    CHECK(time.now_us() - before >= 1000 && time.now_us() - before < 1100 && gpu.writes().empty());
    const uint32_t page[] = {0x1000};
    CHECK(l2.invalidate_pages(ArrayView<const uint32_t>(page, 1)) == MaliUtgardL2Cache::Status::Timeout && gpu.writes().empty());
  }
}

void test_mmu() {
  FakeMaliUtgardGpu gpu(Model::Mali400, 0x3, false);
  FakeDriverTime time;
  driver::RegisterWindow window(gpu, kGpMmuBase, kMmuWindow);
  MaliUtgardMmu mmu(window, time);
  // 7.6: marker, HARD_RESET, DTE poll; INT_MASK, DTE, ENABLE_PAGING, poll.
  CHECK(mmu.initialize(0x40001000) == MmuStatus::Ok);
  CHECK(same(gpu.writes_in(kGpMmuBase, kMmuWindow), {{reg::kMmuDteAddr, 0xCAFEBABE}, {reg::kMmuCommand, reg::kMmuCommandHardReset}, {reg::kMmuIntMask, 3},
                                                    {reg::kMmuDteAddr, 0x40001000}, {reg::kMmuCommand, reg::kMmuCommandEnablePaging}}));
  CHECK(gpu.mmu(0).paging && gpu.mmu(0).dte == 0x40001000 && gpu.mmu(0).int_mask == 3 && mmu.armed() && mmu.paging_enabled());
  // A switch: stall, DTE, ZAP, unstall (5.3), with no DTE-while-running violation.
  gpu.clear_log();
  CHECK(mmu.switch_to(0x40005000) == MmuStatus::Ok);
  CHECK(same(gpu.writes_in(kGpMmuBase, kMmuWindow), {{reg::kMmuCommand, reg::kMmuCommandEnableStall}, {reg::kMmuDteAddr, 0x40005000},
                                                    {reg::kMmuCommand, reg::kMmuCommandZapCache}, {reg::kMmuCommand, reg::kMmuCommandDisableStall}}));
  CHECK(gpu.mmu(0).dte == 0x40005000 && !gpu.mmu(0).stalled && gpu.mmu(0).zaps == 1 && gpu.violations().empty());
  CHECK(mmu.directory() == 0x40005000);
  // A stall that never takes: StallTimeout; the switch then undoes the stall request and leaves DTE alone.
  gpu.mmu_stall_stuck = true;
  gpu.clear_log();
  CHECK(mmu.switch_to(0x40009000) == MmuStatus::StallTimeout && gpu.mmu(0).dte == 0x40005000);
  CHECK(gpu.writes().back().value == reg::kMmuCommandDisableStall);
  gpu.mmu_stall_stuck = false;

  // A page fault (14): the fast routine records it, masks the MMU and clears it; the MMU cannot be stalled while it lasts.
  gpu.mmu_fault(0, 0x00123456, true, 0x05);
  CHECK(mmu.handle_interrupt());
  const MmuFault fault = mmu.last_fault();
  CHECK(fault.page_fault && !fault.bus_error && fault.address == 0x00123456 && fault.write && fault.bus_id == 0x05);
  CHECK(gpu.mmu(0).int_mask == 0 && mmu.fault_count() == 1 && mmu.page_fault_active());
  CHECK(!mmu.handle_interrupt());   // masked: INT_STATUS is 0 now
  CHECK(mmu.stall() == MmuStatus::NeedsReset && mmu.switch_to(0x40001000) == MmuStatus::NeedsReset);
  // 15.3: the flush directory and PAGE_FAULT_DONE, then the reset; paging comes back.
  gpu.clear_log();
  mmu.release_fault(0x7000);
  CHECK(same(gpu.writes_in(kGpMmuBase, kMmuWindow), {{reg::kMmuDteAddr, 0x7000}, {reg::kMmuCommand, reg::kMmuCommandPageFaultDone}}));
  CHECK(!gpu.mmu(0).fault && gpu.violations().empty());
  CHECK(mmu.initialize(0x40001000) == MmuStatus::Ok && gpu.mmu(0).dte == 0x40001000);
  // A read bus error.
  gpu.mmu_bus_error(0);
  CHECK(mmu.handle_interrupt() && mmu.last_fault().bus_error && mmu.fault_count() == 2);
  // Disarmed (powered off, reset): the routine does not touch the MMU.
  mmu.quiesce();
  const uint64_t accesses = gpu.access_count();
  gpu.mmu_bus_error(0);
  CHECK(!mmu.handle_interrupt() && gpu.access_count() == accesses);

  // Failures: a reset that never completes, paging that never comes on.
  gpu.mmu_reset_stuck = true;
  CHECK(mmu.hard_reset() == MmuStatus::ResetTimeout && !mmu.armed());
  CHECK(mmu.initialize(0x40001000) == MmuStatus::ResetTimeout);
  gpu.mmu_reset_stuck = false;
  gpu.mmu_paging_stuck = true;
  CHECK(mmu.initialize(0x40001000) == MmuStatus::EnableTimeout && !mmu.armed() && gpu.mmu(0).int_mask == 0);
  CHECK(StringView(mmu_status_name(MmuStatus::NeedsReset)).equals("needs reset") || mmu_status_name(MmuStatus::NeedsReset) != nullptr);

  // A PP MMU of the second PP, at its own window.
  gpu.mmu_paging_stuck = false;
  driver::RegisterWindow pp1(gpu, pp_mmu_base(Model::Mali400, 1), kMmuWindow);
  MaliUtgardMmu mmu1(pp1, time);
  CHECK(mmu1.initialize(0x40001000) == MmuStatus::Ok && gpu.mmu(2).paging && gpu.mmu(2).resets == 1 && !gpu.mmu(1).paging);
}

// The page entry the MMU would read for `va` in `space`, walking the directory in memory as the hardware does.
// Entry `index` of the 4 KiB table at bus address `table`, little-endian as the GPU reads it.
uint32_t table_word(uint64_t table, uint32_t index) {
  const uint8_t* bytes = driver::dma_pointer(table) + uint64_t{index} * 4;
  return uint32_t{bytes[0]} | uint32_t{bytes[1]} << 8 | uint32_t{bytes[2]} << 16 | uint32_t{bytes[3]} << 24;
}

uint32_t walk(const MaliUtgardAddressSpace& space, uint32_t va) {
  const uint32_t pde = table_word(space.directory(), va >> 22);
  if ((pde & 1) == 0) return 0;
  return table_word(pde & 0xFFFFF000u, (va >> 12) & 0x3FF);
}

void test_address_space() {
  const MaliUtgardPageFormat format;
  CHECK(format.table_entry(0x40003000, 0) == 0x40003001 && format.leaf_entry(0x40004000, kPageDefault, 1) == 0x400041DF);
  CHECK(format.leaf_entry(0x40004000, 0xFFFFFFFF, 1) == 0x400041FF && format.leaf_entry(0x40004ABC, 0, 1) == 0x40004001);
  CHECK(format.present(1, 0) && !format.present(0x1DE, 1) && format.table_address(0x40003001, 0) == 0x40003000);
  const driver::PageTableShape shape = MaliUtgardPageFormat::shape();
  CHECK(shape.valid() && shape.address_bits() == 32 && shape.table_bytes(0) == 4096 && shape.table_bytes(1) == 4096);

  DmaArena arena;
  {
    MaliUtgardAddressSpace space(arena);
    CHECK(!space.ready() && space.directory() == 0);
    CHECK(!space.initialize(Model::Mali450));   // Mali-450 needs the DLBU page
    CHECK(space.initialize(Model::Mali400) && space.ready() && space.va_end() == 0xFFFFF000);
    CHECK(!space.initialize(Model::Mali400));   // twice
    driver::DmaBuffer buffer;
    CHECK(buffer.allocate(arena, 3 * 4096 + 100, 4096, driver::DmaZone::Below4G));
    uint32_t va = 0;
    TouchedPages touched;
    CHECK(space.map(buffer, kPageDefault, &va, &touched));
    CHECK(va >= kPageBytes && (va & 0xFFF) == 0);
    // A new table: the directory page and the table page are both touched.
    CHECK(touched.count == 2 && !touched.many && touched.pages[0] == space.directory());
    for (uint32_t page = 0; page < 4; ++page) {
      CHECK(walk(space, va + page * 4096) == ((static_cast<uint32_t>(buffer.bus()) + page * 4096) | kPageDefault));
      CHECK(space.translate(va + page * 4096 + 0x10).value_or(0) == buffer.bus() + page * 4096 + 0x10);
    }
    CHECK(walk(space, va + 4 * 4096) == 0 && !space.translate(va + 4 * 4096));
    CHECK(space.entry(va) == walk(space, va) && space.range_count() == 1 && space.table_count() == 2);
    // A second mapping in the same table: only the table is touched.
    driver::DmaBuffer second;
    CHECK(second.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
    uint32_t va2 = 0;
    TouchedPages touched2;
    CHECK(space.map(second, kPageUncached, &va2, &touched2) && va2 != va);
    CHECK(touched2.count == 1 && touched2.pages[0] == touched.pages[1]);
    CHECK(walk(space, va2) == (static_cast<uint32_t>(second.bus()) | kPageUncached));
    // unmap keeps the reservation; release frees it; a release of a non-start or unknown address fails.
    TouchedPages touched3;
    CHECK(space.unmap(va, 4096, &touched3) && walk(space, va) == 0 && walk(space, va + 4096) != 0 && touched3.count == 1);
    CHECK(!space.release(va + 4096) && !space.release(0x80000000));
    CHECK(space.release(va) && walk(space, va + 4096) == 0 && space.range_count() == 1);
    CHECK(!space.unmap(va, 4096));   // no longer reserved
    // Bad arguments.
    uint32_t bad = 0;
    CHECK(!space.map(0x40000123, 4096, kPageDefault, &bad) && !space.map(uint64_t{1} << 32, 4096, kPageDefault, &bad));
    CHECK(!space.map(0xFFFFF000, 0x2000, kPageDefault, &bad) && !space.map(0x1000, 0, kPageDefault, &bad));
    CHECK(!space.reserve(4096, 4096 + 1, &bad) && !space.reserve(4096, 2048, &bad) && !space.reserve(0, 4096, &bad));
    CHECK(!space.map_at(0x123000, 0x40000000, 4096, kPageDefault));   // not reserved
    // map_at inside a reservation, at 4 MiB alignment, crossing tables; a second map_at onto the same page fails and changes nothing.
    uint32_t big = 0;
    CHECK(space.reserve(8 << 20, 4 << 20, &big) && (big & 0x3FFFFF) == 0);
    CHECK(space.map_at(big + (4 << 20) - 4096, second.bus(), 2 * 4096, kPageDefault, nullptr));
    CHECK(walk(space, big + (4 << 20)) == (static_cast<uint32_t>(second.bus() + 4096) | kPageDefault));
    CHECK(!space.map_at(big + (4 << 20), second.bus(), 4096, kPageDefault));
    CHECK(!space.map_at(big + (8 << 20) - 4096, second.bus(), 2 * 4096, kPageDefault));   // runs past the reservation
    // Many tables touched: `many`.
    TouchedPages wide;
    CHECK(space.unmap(big, 8 << 20, &wide) && wide.count == 2);
    for (uint32_t i = 0; i < 5; ++i) wide.add(0x1000 * (i + 10));
    CHECK(wide.many && wide.count == 3);
    space.shutdown();
    CHECK(!space.ready() && space.directory() == 0);
    second.release();
    buffer.release();
  }
  CHECK(arena.live_device_allocations() == 0);
  {
    // Mali-450: the DLBU page at 0xFFF00000, out of reach of the allocator.
    driver::DmaBuffer dlbu;
    CHECK(dlbu.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
    MaliUtgardAddressSpace space(arena);
    CHECK(!space.initialize(Model::Mali450, dlbu.bus() + 4));
    CHECK(space.initialize(Model::Mali450, dlbu.bus()) && space.va_end() == 0xFFF00000);
    CHECK(walk(space, 0xFFF00000) == (static_cast<uint32_t>(dlbu.bus()) | kPageDefault));
    uint32_t va = 0;
    CHECK(!space.reserve(0xFFF00000, 4096, &va));
    CHECK(space.reserve(0xFFF00000 - 0x1000, 4096, &va) && va == 0x1000);
    space.shutdown();
    dlbu.release();
  }
  CHECK(arena.live_device_allocations() == 0);
  // Allocation failure at every point of initialize + map: false, nothing leaked, nothing half-mapped.
  for (uint32_t fail = 0; fail < 6; ++fail) {
    driver::DmaBuffer buffer;
    CHECK(buffer.allocate(arena, 4096, 4096, driver::DmaZone::Below4G));
    {
      MaliUtgardAddressSpace space(arena);
      arena.fail_after(fail, true);
      uint32_t va = 0;
      const bool ok = space.initialize(Model::Mali400) && space.map(buffer, kPageDefault, &va);
      arena.clear_failures();
      if (ok) CHECK(walk(space, va) == (static_cast<uint32_t>(buffer.bus()) | kPageDefault));
      else CHECK(!space.ready() || space.range_count() == 0);
      CHECK(fail < 2 || ok);
      space.shutdown();
    }
    buffer.release();
    CHECK(arena.live_device_allocations() == 0);
  }
  // Several threads map and unmap in one space at once.
  {
    MaliUtgardAddressSpace space(arena);
    CHECK(space.initialize(Model::Mali400));
    std::vector<std::thread> threads;
    int failures[4] = {};
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&space, &failures, t] {
        for (uint32_t i = 0; i < 200; ++i) {
          const uint64_t physical = 0x10000000ull + (uint64_t(t) << 24) + uint64_t(i) * 4096;
          uint32_t va = 0;
          if (!space.map(physical, 4096, kPageDefault, &va)) { ++failures[t]; continue; }
          if (space.translate(va).value_or(0) != physical) ++failures[t];
          if (!space.release(va)) ++failures[t];
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
    CHECK(failures[0] + failures[1] + failures[2] + failures[3] == 0 && space.range_count() == 0);
    space.shutdown();
  }
  // The fault-flush directory: every address resolves to its one zeroed page, uncached.
  {
    MaliUtgardFlushDirectory flush;
    CHECK(flush.initialize(arena) && flush.ready());
    const uint32_t table = table_word(flush.directory(), 0) & 0xFFFFF000u;
    bool all = true;
    for (uint32_t i = 0; i < 1024; ++i) all &= table_word(flush.directory(), i) == (table | 1u);
    for (uint32_t i = 0; i < 1024; ++i) all &= table_word(table, i) == (flush.page() | kPageUncached);
    CHECK(all);
    flush.shutdown();
    for (uint32_t fail = 0; fail < 3; ++fail) {
      arena.fail_after(fail, true);
      CHECK(!flush.initialize(arena) && !flush.ready());
      arena.clear_failures();
    }
  }
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_pmu();
  test_l2();
  test_mmu();
  test_address_space();
  if (g_failed) {
    printf("MaliUtgardUnitsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardUnitsTest: all passed\n");
  return 0;
}
