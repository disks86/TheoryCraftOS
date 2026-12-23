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

// Power domains from several threads at once (IntelDisplaySklPowerWells, document 15.1): four threads take and drop overlapping
// domains of a Tiger Lake (pipes, Type-C AUX through TC-cold and pcode, DDI IO). While a thread holds a domain every well serving it
// must be on in the model; at the end every count is zero and every DRIVER request is clear.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "FakeIntelDisplaySklPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPowerWells.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeIntelDisplaySklPower;
using power::Domain;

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

struct Hooks final : IPowerWellHooks, IDcStateHooks {
  std::atomic<uint32_t> restores{0}, resets{0};
  void pipe_interrupts_restore(uint8_t) override { restores.fetch_add(1); }
  void pipe_interrupts_reset(uint8_t) override { resets.fetch_add(1); }
  void vga_disable() override {}
  bool dpio_common_power(uint8_t, bool) override { return true; }
  bool dpio_common_enabled(uint8_t) override { return false; }
  bool aux_drives_edp(uint8_t) override { return false; }
  bool tc_port_legacy(uint8_t) override { return false; }
  bool verify_after_dc_exit() override { return true; }
  void psr_dc_possible(bool) override {}
  void pps_reset_all() override {}
  void pps_unlock() override {}
};

void test_threads() {
  FakeIntelDisplaySklPower hw;
  HostTime time;
  Hooks hooks;
  DisplayInfo info;
  CHECK(base_capabilities(identify_pci(0x9A49), 12, 0, Stepping{}, &info));
  IntelDisplaySklPcode pcode(hw.r, time);
  IntelDisplaySklDekel dekel(hw.r);
  IntelDisplaySklWakelock wakelock(hw.r, time, false);
  IntelDisplaySklDcStates dc(hw.r, time, info, wakelock, hooks, dc_caps(info).default_level);
  IntelDisplaySklPowerWells wells(hw.r, time, info, pcode, dekel, dc, hooks);
  const int pw2 = wells.find(power::WellId::Pw2), pw3 = wells.find(power::WellId::Pw3);
  const int pw5 = wells.find("PW_5"), usbc1 = wells.find("AUX_USBC1");
  CHECK(pw2 > 0 && pw3 > 0 && pw5 > 0 && usbc1 > 0);

  constexpr uint32_t kThreads = 4, kEach = 150;
  const Domain domains[kThreads][2] = {
      {Domain::PipeD, Domain::AuxUsbc1}, {Domain::PipeB, Domain::PortDdiIoTc1}, {Domain::AuxUsbc1, Domain::PipeC}, {Domain::PipeD, Domain::AudioMmio}};
  std::atomic<uint32_t> failed{0}, not_on{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        const Domain d = domains[t][i & 1];
        if (wells.get(d) != PowerWellStatus::Ok) {
          failed.fetch_add(1);
          continue;
        }
        // Every well serving d is on (state bit) while it is held.
        bool on = true;
        if (d == Domain::PipeD) on = hw.state(0, 1) && hw.state(0, 2) && hw.state(0, 3) && hw.state(0, 4);
        if (d == Domain::AuxUsbc1) on = hw.state(1, 3) && hw.state(0, 1);
        if (d == Domain::PortDdiIoTc1) on = hw.state(2, 3);
        if (!on) not_on.fetch_add(1);
        if (wells.put(d) != PowerWellStatus::Ok) failed.fetch_add(1);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failed.load() == 0);
  CHECK(not_on.load() == 0);
  for (uint32_t i = 0; i < wells.wells().size(); ++i) CHECK(wells.users(i) == 0);
  CHECK((hw.request(0, 1) & 0xAAAAAAAAu) == 0);
  CHECK((hw.request(1, 1) & 0xAAAAAAAAu) == 0);
  CHECK((hw.request(2, 1) & 0xAAAAAAAAu) == 0);
  CHECK(hooks.restores.load() == hooks.resets.load());
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklPowerThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPowerThreadsTest: all passed\n");
  return 0;
}
