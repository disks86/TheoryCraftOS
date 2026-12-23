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

// The access patterns of document section 6 from several threads at once:
//   - Dekel (6.4): index then window must not interleave between CPUs. The model keeps one value per (port, bank) and serves the
//     window from the bank the index register selects now; four threads increment counters with rmw() and the totals must add up.
//   - Message bus (6.3): C20 SRAM words are four writes through shared address/data bytes; threads on the same port and on other
//     ports write and read back their own words.
//   - Wakelock (6.5): threads access covered registers through the wakelocked space; the model counts any access made while the
//     DMC has not acknowledged the lock.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeIntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMsgBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWakelock.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeIntelDisplaySklCx0Phy;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

class HostTime final : public hardware::driver::ITimeSource {
 public:
  uint64_t now_us() const override {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  }
  void delay_us(uint64_t us) override { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
};

constexpr uint32_t kThreads = 4, kEach = 300;

void test_dekel_threads() {
  RegisterModel r("dkl", 0x200000);
  std::atomic<uint32_t> banks[6][4] = {};
  auto bank_of = [&r](uint32_t port) {
    const uint32_t index = uint32_t(r.peek(IntelDisplaySklDekel::index_register(port)));
    return (index >> (8 * (port % 4))) & 3u;
  };
  for (uint32_t port = 0; port < 6; ++port) {
    const uint32_t window = IntelDisplaySklDekel::window_address(port, 0x10);
    r.define(window)
        .on_write([&, port](uint64_t v) { banks[port][bank_of(port)].store(uint32_t(v)); })
        .on_read([&, port](uint64_t) { return uint64_t(banks[port][bank_of(port)].load()); });
  }
  IntelDisplaySklDekel dkl(r);
  std::vector<std::thread> threads;
  std::atomic<uint32_t> failed{0};
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        // Thread t counts in bank t of every port; port 0 and port 4 use different index registers.
        const uint32_t port = (i + t) % 6;
        uint32_t value = 0;
        if (!dkl.read(port, (t << 12) | 0x10, &value)) failed.fetch_add(1);
        if (!dkl.write(port, (t << 12) | 0x10, value + 1)) failed.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failed.load() == 0);
  for (uint32_t t = 0; t < kThreads; ++t) {
    uint32_t total = 0;
    for (uint32_t port = 0; port < 6; ++port) total += banks[port][t].load();
    CHECK(total == kEach);
  }
}

void test_msgbus_threads() {
  RegisterModel r("bus", 0x200000);
  FakeIntelDisplaySklCx0Phy phy(r, 20);
  HostTime time;
  IntelDisplaySklMsgBus bus(r, time, 20);
  std::vector<std::thread> threads;
  std::atomic<uint32_t> failed{0}, wrong{0};
  constexpr uint8_t kPorts[kThreads] = {3, 3, 4, 0};   // two threads share TC1
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach / 3; ++i) {
        const uint16_t address = uint16_t(0xC000 + t * 0x100 + i);
        const uint16_t value = uint16_t((t << 12) ^ (i * 37));
        if (bus.c20_sram_write(kPorts[t], kCx0BothLanes, address, value) != MsgBusStatus::Ok) failed.fetch_add(1);
        uint16_t back = 0;
        if (bus.c20_sram_read(kPorts[t], kCx0Lane0, address, &back) != MsgBusStatus::Ok) failed.fetch_add(1);
        else if (back != value) wrong.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failed.load() == 0);
  CHECK(wrong.load() == 0);
}

void test_wakelock_threads() {
  RegisterModel r("dmc", 0x200000);
  std::atomic<uint32_t> unwoken{0};
  r.define(IntelDisplaySklWakelock::kCtl).on_write([&r](uint64_t v) {
    if (v & IntelDisplaySklWakelock::kReq) r.poke(IntelDisplaySklWakelock::kCtl, v | IntelDisplaySklWakelock::kAck);
    else r.poke(IntelDisplaySklWakelock::kCtl, v & ~uint64_t{IntelDisplaySklWakelock::kAck});
  });
  auto check_awake = [&r, &unwoken](uint64_t v) {
    if (!(r.peek(IntelDisplaySklWakelock::kCtl) & IntelDisplaySklWakelock::kAck)) unwoken.fetch_add(1);
    return v;
  };
  for (uint32_t offset : {0x60000u, 0x70000u, 0x44400u}) r.define(offset).on_read(check_awake);
  HostTime time;
  IntelDisplaySklWakelock lock(r, time, true);
  CHECK(lock.before_dc_enable(2) == WakelockStatus::Ok);
  IntelDisplaySklWakelockedRegisters wrapped(r, lock);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      constexpr uint32_t kOffsets[3] = {0x60000u, 0x70000u, 0x44400u};
      for (uint32_t i = 0; i < kEach; ++i) (void)wrapped.read32(kOffsets[(i + t) % 3]);
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(unwoken.load() == 0);
  CHECK(wrapped.wake_failures() == 0);
  CHECK(lock.users() == 0 && !lock.held());
}

}  // namespace

int main() {
  test_dekel_threads();
  test_msgbus_threads();
  test_wakelock_threads();
  if (g_failed) {
    printf("IntelDisplaySklAccessThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklAccessThreadsTest: all passed\n");
  return 0;
}
