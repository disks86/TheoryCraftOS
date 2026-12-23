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

// The GMU interrupt lines and the GPU-interrupt guard of the Adreno GMU unit (AdrenoGmu/AdrenoGmuInterrupts, docs/Hardware/Qualcomm/AdrenoGmu.md
// section 14): mask values, the fast routines against status registers that clear when written back, both CM3_FAULT bits, the keepalive and
// fence poll with its timeout per generation, and the fast routines running on two threads while a third takes the faults.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
const ChipInfo& chip(uint32_t id) { return *find_chip(id, {}); }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  AdrenoGmuRegisterMap map;
  const ChipInfo& info;
  explicit World(uint32_t id, PowerControl power = PowerControl::Gmu) : info(chip(id)) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(info, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    // Writing a status value to its clear register clears those bits (both lines).
    gmu.define(g(reg::gmu::kGmuAoHostInterruptClr)).clears(g(reg::gmu::kGmuAoHostInterruptStatus));
    gmu.define(g(reg::gmu::kGmuGmu2hostIntrClr)).clears(g(reg::gmu::kGmuGmu2hostIntrInfo));
  }
  uint64_t g(uint32_t r) const { return map.gmu_byte(r); }
};

void test_masks() {
  CHECK(kAoMask == 0xffffffd6u && kHfiMask == 0xff7f7fffu);
  World w(0x43050a01);
  AdrenoGmuInterrupts irq;
  irq.bind(w.map);
  irq.unmask_gmu_line();
  irq.unmask_hfi_line();
  irq.mask_all();
  using namespace reg::gmu;
  CHECK(w.gmu.wrote_exactly({{w.g(kGmuAoHostInterruptClr), 0xffffffff}, {w.g(kGmuAoHostInterruptMask), 0xffffffd6},
                             {w.g(kGmuGmu2hostIntrClr), 0xffffffff}, {w.g(kGmuGmu2hostIntrMask), 0xff7f7fff},
                             {w.g(kGmuAoHostInterruptMask), 0xffffffff}, {w.g(kGmuGmu2hostIntrMask), 0xffffffff}}));
}

void test_gmu_line() {
  using namespace reg::gmu;
  World w(0x43050a01);
  AdrenoGmuInterrupts irq;
  CHECK(!irq.on_gmu_line() && !irq.on_hfi_line());   // not bound: never claims a line
  irq.bind(w.map);
  CHECK(!irq.on_gmu_line() && w.gmu.writes().empty());   // nothing pending: not ours, nothing written
  w.gmu.poke(w.g(kGmuAoHostInterruptStatus), kAoWdogBite | kAoFenceErr | kAoHostAhbBusError | kAoRsccComp);
  w.gmu.poke(w.g(kGmuAhbFenceStatus), 0x2);
  CHECK(irq.on_gmu_line());
  CHECK(w.gmu.writes_to(w.g(kGmuAoHostInterruptClr)) == std::vector<uint64_t>{0x2b});
  CHECK(w.gmu.peek(w.g(kGmuAoHostInterruptStatus)) == 0);
  CHECK(irq.watchdog_count() == 1 && irq.fence_error_count() == 1 && irq.bus_error_count() == 1 && irq.last_fence_status() == 2);
  CHECK(irq.take_faults() == kFaultWatchdog && irq.take_faults() == 0);
  // A fence error alone is logged, not a fault.
  w.gmu.poke(w.g(kGmuAoHostInterruptStatus), kAoFenceErr);
  w.gmu.poke(w.g(kGmuAhbFenceStatus), 0x1);
  CHECK(irq.on_gmu_line() && irq.take_faults() == 0 && irq.last_fence_status() == 1 && irq.fence_error_count() == 2);
}

void test_hfi_line() {
  using namespace reg::gmu;
  World w(0x06050002);
  AdrenoGmuInterrupts irq;
  irq.bind(w.map);
  // Linux's bit 23, then KGSL's bit 15: both count as a CM3 fault, and which fired is remembered.
  w.gmu.poke(w.g(kGmuGmu2hostIntrInfo), kCm3FaultLinux);
  CHECK(irq.on_hfi_line() && irq.take_faults() == kFaultCm3 && irq.cm3_fault_bits_seen() == kCm3FaultLinux);
  w.gmu.poke(w.g(kGmuGmu2hostIntrInfo), kCm3FaultKgsl | 1);
  CHECK(irq.on_hfi_line() && irq.take_faults() == kFaultCm3 && irq.cm3_fault_bits_seen() == (kCm3FaultLinux | kCm3FaultKgsl));
  CHECK(irq.cm3_fault_count() == 2 && w.gmu.peek(w.g(kGmuGmu2hostIntrInfo)) == 0);
  // Another bit (an OOB acknowledgement the line is masked for) is cleared and claimed, but is no fault.
  w.gmu.poke(w.g(kGmuGmu2hostIntrInfo), 1u << 31);
  CHECK(irq.on_hfi_line() && irq.take_faults() == 0);
  CHECK(!irq.on_hfi_line());
}

void test_guard() {
  using namespace reg::gmu;
  {
    World w(0x43050a01);   // A7xx: keepalive, fence open, handle, keepalive off
    GpuInterruptGuard guard = begin_gpu_interrupt(w.map, w.info, PowerControl::Gmu, w.time);
    CHECK(guard.serviced && guard.keepalive_taken && w.gmu.peek(w.g(kGmuGmuPwrColKeepaliveA6xxA7xx)) == 1);
    end_gpu_interrupt(w.map, guard);
    CHECK(w.gmu.writes_to(w.g(kGmuGmuPwrColKeepaliveA6xxA7xx)) == (std::vector<uint64_t>{1, 0}) && !guard.keepalive_taken);
    end_gpu_interrupt(w.map, guard);   // a second end does nothing
    CHECK(w.gmu.writes_to(w.g(kGmuGmuPwrColKeepaliveA6xxA7xx)).size() == 2);
  }
  {
    World w(0x43050a01);   // the fence opens after 30 us
    const uint64_t start = w.time.now_us();
    w.gmu.define(w.g(kGmuAoAhbFenceCtrl)).on_read([&](uint64_t) -> uint64_t { return w.time.now_us() - start < 30 ? 1 : 0; });
    GpuInterruptGuard guard = begin_gpu_interrupt(w.map, w.info, PowerControl::Gmu, w.time);
    CHECK(guard.serviced && w.time.total_delay_us() >= 30 && w.time.total_delay_us() < 40);
    end_gpu_interrupt(w.map, guard);
  }
  {
    World w(0x43050a01);   // the fence never opens: not serviced, keepalive dropped at once, not a GMU fault on A7xx
    w.gmu.poke(w.g(kGmuAoAhbFenceCtrl), 2);
    w.gmu.poke(w.g(kGmuRbbmIntUnmaskedStatus), 0x80);
    GpuInterruptGuard guard = begin_gpu_interrupt(w.map, w.info, PowerControl::Gmu, w.time);
    CHECK(!guard.serviced && !guard.gmu_fault && guard.fence_value == 2 && guard.unmasked_status == 0x80 && !guard.keepalive_taken);
    CHECK(w.time.total_delay_us() >= 100 && w.time.total_delay_us() < 110);
    CHECK(w.gmu.writes_to(w.g(kGmuGmuPwrColKeepaliveA6xxA7xx)) == (std::vector<uint64_t>{1, 0}));
  }
  {
    World w(0x44050001);   // A8xx: the keepalive at 0x1f7e4; a fence timeout is a GMU fault
    w.gmu.poke(w.g(kGmuAoAhbFenceCtrl), 1);
    GpuInterruptGuard guard = begin_gpu_interrupt(w.map, w.info, PowerControl::Gmu, w.time);
    CHECK(!guard.serviced && guard.gmu_fault);
    CHECK(w.gmu.writes_to(w.g(kGmuGmuPwrColKeepaliveA8xx)) == (std::vector<uint64_t>{1, 0}));
    CHECK(w.gmu.writes_to(w.g(kGmuGmuPwrColKeepaliveA6xxA7xx)).empty());
    // Hardware scheduling: the keepalive without the fence poll; a hard fault leaves it to the recovery.
    World h(0x44050001);
    h.gmu.poke(h.g(kGmuAoAhbFenceCtrl), 1);
    GpuInterruptGuard hs = begin_gpu_interrupt(h.map, h.info, PowerControl::Gmu, h.time, true);
    CHECK(hs.serviced && h.gmu.read_count(h.g(kGmuAoAhbFenceCtrl)) == 0 && h.time.total_delay_us() == 0);
    end_gpu_interrupt(h.map, hs, true);
    CHECK(h.gmu.peek(h.g(kGmuGmuPwrColKeepaliveA8xx)) == 1 && hs.keepalive_taken);
  }
  {
    World w(0x06010000, PowerControl::Wrapper);   // wrapper chips: nothing
    GpuInterruptGuard guard = begin_gpu_interrupt(w.map, w.info, PowerControl::Wrapper, w.time);
    end_gpu_interrupt(w.map, guard);
    CHECK(guard.serviced && w.gmu.writes().empty() && w.gmu.read_count(w.g(kGmuAoAhbFenceCtrl)) == 0);
  }
}

// Two "cores" take the two lines while the thread half collects the faults: every fault raised is taken exactly once.
void test_threads() {
  using namespace reg::gmu;
  World w(0x43050a01);
  AdrenoGmuInterrupts irq;
  irq.bind(w.map);
  constexpr uint32_t kRounds = 2000;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> watchdog_taken{0}, cm3_taken{0};
  std::thread ao([&] {
    for (uint32_t i = 0; i < kRounds; ++i) {
      w.gmu.poke_bits(w.g(kGmuAoHostInterruptStatus), kAoWdogBite);
      (void)irq.on_gmu_line();
    }
  });
  std::thread hfi([&] {
    for (uint32_t i = 0; i < kRounds; ++i) {
      w.gmu.poke_bits(w.g(kGmuGmu2hostIntrInfo), kCm3FaultLinux);
      (void)irq.on_hfi_line();
    }
  });
  std::thread taker([&] {
    while (!done.load()) {
      const uint32_t faults = irq.take_faults();
      if (faults & kFaultWatchdog) watchdog_taken.fetch_add(1);
      if (faults & kFaultCm3) cm3_taken.fetch_add(1);
    }
  });
  ao.join();
  hfi.join();
  done.store(true);
  taker.join();
  const uint32_t rest = irq.take_faults();
  CHECK(irq.watchdog_count() == kRounds && irq.cm3_fault_count() == kRounds);
  // Faults fold together between two takes, but none is lost: at least one of each was taken.
  CHECK(watchdog_taken.load() + ((rest & kFaultWatchdog) ? 1 : 0) >= 1 && cm3_taken.load() + ((rest & kFaultCm3) ? 1 : 0) >= 1);
  CHECK(irq.take_faults() == 0);
}

}  // namespace

int main() {
  test_masks();
  test_gmu_line();
  test_hfi_line();
  test_guard();
  test_threads();
  if (g_failed) {
    printf("AdrenoGmuInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuInterruptsTest: all passed\n");
  return 0;
}
