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

// Host test of the Tegra integrated GPU's mc, privring and ltc units from several threads at once (Tegra.md 7.8): two threads fill ZBC entries (an
// index/data register pair), one flushes and invalidates the L2, one raises slice and ring interrupts and services them, one changes the interrupt
// sources. The mutex keeps each sequence whole: no ZBC entry holds words of two writers or of another index, no L2 operation starts while one runs,
// every interrupt is serviced, and the allowed set ends as the last change left it. Real threads (tests/HostThreads.cpp).
//
// Run: tests/run_host_tests.sh NvTegraGpuUnitsThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvTegraGpuUnits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuUnits.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void run(NvTegraGpuChip chip) {
  FakeNvTegraGpuUnits model(nullptr, chip == NvTegraGpuChip::Gk20a, chip == NvTegraGpuChip::Gp10b);
  FakeDriverTime time;
  model.set(0x022438, 1);
  model.set(0x17e8dc, 0x20000000);
  model.set(0x12006c, 1);
  model.set(0x17e280, 0x20000000);
  model.set(0x120078, 1);
  NvTegraGpuUnits units;
  NvTegraGpuUnits::Config config;
  config.bar0 = &model;
  config.time = &time;
  config.chip = chip;
  CHECK(units.initialize(config) && units.init() == 0);
  CHECK(units.mc_allow(0, kGpuMcIntrLtc | kGpuMcIntrPrivring) == 0);
  units.mc_arm();
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 1; t <= 2; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 300; ++i) {
        const uint32_t index = 1 + i % 15;
        const uint32_t word = t << 8 | index;
        const uint32_t color[4] = {word, word, word, word};
        if (units.zbc_color(index, color) != 0) ++errors;
      }
    });
  }
  threads.emplace_back([&] {
    for (uint32_t i = 0; i < 300; ++i) {
      if ((i & 1 ? units.l2_invalidate() : units.l2_flush()) != 0) ++errors;
    }
  });
  threads.emplace_back([&] {
    for (uint32_t i = 0; i < 300; ++i) {
      model.set_lts(0, i & 1, ltc_cause::kEvictedCb);
      if (i % 7 == 0) {
        model.set(0x128120, i);
        model.set(0x12005c, 1);
      }
      const uint32_t pending = units.mc_pending(0);
      if ((units.service(pending) & ~pending) != 0) ++errors;
    }
  });
  threads.emplace_back([&] {
    for (uint32_t i = 0; i < 300; ++i) {
      if (units.mc_disallow(1, 0x100) != 0 || units.mc_allow(1, 0x100) != 0) ++errors;
    }
  });
  for (std::thread& t : threads) t.join();
  CHECK(errors == 0);
  for (const std::string& v : model.violations) printf("  violation: %s\n", v.c_str());
  CHECK(model.violations.empty());
  for (uint32_t index = 1; index < 16; ++index) {
    const uint32_t first = model.zbc_color(index, 0);
    CHECK((first & 0xff) == index);
    for (uint32_t w = 1; w < 4; ++w) CHECK(model.zbc_color(index, w) == first);
  }
  // Whatever the last service left pending is serviced now.
  (void)units.service(units.mc_pending(0));
  CHECK(units.mc_pending(0) == 0 && model.lts(0, 0) == 0 && model.lts(0, 1) == 0);
  CHECK(units.ltc_interrupts() > 0 && units.privring_interrupts() > 0 && (units.ltc_causes() & ltc_cause::kEvictedCb) != 0);
  CHECK(units.mc_allowed(1) == 0x100);
}

}  // namespace

int main() {
  run(NvTegraGpuChip::Gk20a);
  run(NvTegraGpuChip::Gm20b);
  run(NvTegraGpuChip::Gp10b);
  if (g_failed) {
    printf("NvTegraGpuUnitsThreadsTest: %d failure(s)\n", g_failed.load());
    return 1;
  }
  printf("NvTegraGpuUnitsThreadsTest: all passed\n");
  return 0;
}
