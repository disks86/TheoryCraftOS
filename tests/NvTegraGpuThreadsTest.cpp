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

// Host test of the Tegra integrated GPU from several threads at once (Tegra.md 15.2-15.5): on GK20A and on GM20B in noise-aware mode two threads move
// between performance states while a third runs the on-demand scaling with changing counter values. The mutex keeps every PLL sequence whole: the BAR0
// model sees no M or PL change on a running PLL, no N change outside a slowdown and no VCO out of range, and at the end the PLL runs at the state the
// driver reports with that state's voltage. Real threads (tests/HostThreads.cpp).
//
// Run: tests/run_host_tests.sh NvTegraGpuThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNvTegraGpuBoard.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void run(NvTegraGpuChip chip, int32_t speedo_id) {
  NvTegraGpuBoard b(chip);
  b.fuses.speedo_id = speedo_id;
  CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == 0 && b.gpu.scaling_init() == 0);
  const uint32_t count = b.gpu.pstates().count;
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      uint32_t x = 12345 + t * 777;
      for (int i = 0; i < 150; ++i) {
        x = x * 1103515245u + 12345u;
        if (b.gpu.set_pstate((x >> 8) % count) != 0) ++errors;
      }
    });
  }
  threads.emplace_back([&] {
    for (uint32_t i = 0; i < 150; ++i) {
      b.model.set_count(0, 1000);
      b.model.set_count(4, (i * 137) % 1000);
      if (b.gpu.scaling_step() != 0) ++errors;
    }
  });
  for (std::thread& t : threads) t.join();
  CHECK(errors == 0);
  for (const std::string& v : b.model.violations) printf("  violation: %s\n", v.c_str());
  CHECK(b.model.violations.empty());
  // The PLL and the regulator agree with the state the driver reports.
  const NvTegraGpuPstate& st = b.gpu.pstates().states[b.gpu.pstate()];
  const uint32_t khz = b.model.gpc_khz();
  CHECK(khz != 0 && (khz > st.khz ? khz - st.khz : st.khz - khz) * 100 <= st.khz);   // the search's result is within 1 %
  CHECK(b.resources.microvolts(b.node, "vdd") == st.microvolts && b.gpu.microvolts() == st.microvolts);
  b.gpu.power_down();
  CHECK(b.resources.all_off());
}

}  // namespace

int main() {
  run(NvTegraGpuChip::Gk20a, 0);
  run(NvTegraGpuChip::Gm20b, 1);
  if (g_failed == 0) printf("NvTegraGpuThreadsTest: all checks passed\n");
  return g_failed == 0 ? 0 : 1;
}
