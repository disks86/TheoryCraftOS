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

// Host test of AdrenoA3xxGpu with real threads (tests/HostThreads.cpp): the deferred work runs on its own thread, the interrupt arrives from the CP model
// as the ring is written, and several submitter threads queue jobs and wait for them at once, with a thread calling service() meanwhile. Every fence
// must finish Done, in order per submitter, with at most 8 jobs in flight; then a hang during concurrent submission is recovered with the other jobs
// finishing.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAdrenoA3xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxRig;
using adreno_cs::SubmitCmd;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_concurrent_submit() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  CHECK(gpu.interrupt_driven());
  constexpr int kThreads = 4, kJobs = 60;
  std::vector<SubmitCmd> cmds;
  for (int t = 0; t < kThreads; ++t) cmds.push_back(rig.marker(static_cast<uint32_t>(t)));
  std::atomic<bool> stop{false};
  std::thread poller([&] {
    while (!stop.load()) {
      gpu.service();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> threads;
  std::atomic<int> done{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      uint64_t last = 0;
      for (int j = 0; j < kJobs; ++j) {
        uint64_t fence = 0;
        const AdrenoA3xxGpu::SubmitStatus s = gpu.submit(ArrayView<const SubmitCmd>(&cmds[t], 1), static_cast<uint32_t>(t + 1), &fence);
        CHECK(s == AdrenoA3xxGpu::SubmitStatus::Ok);
        CHECK(fence > last);
        last = fence;
        CHECK(gpu.inflight() <= kMaxInflight);
        if (j % 3 == 0) CHECK(gpu.wait(fence, 5'000'000) == driver::FenceStatus::Done);
      }
      CHECK(gpu.wait(last, 5'000'000) == driver::FenceStatus::Done);
      done.fetch_add(1);
    });
  }
  for (std::thread& t : threads) t.join();
  stop.store(true);
  poller.join();
  CHECK(done.load() == kThreads);
  CHECK(gpu.fences().last_signalled() == uint64_t{kThreads} * kJobs);
  CHECK(gpu.memptrs().fence() == uint32_t{kThreads} * kJobs && gpu.inflight() == 0);
  CHECK(rig.gpu.fences_written == uint32_t{kThreads} * kJobs);
  gpu.stop();
  CHECK(rig.resources.all_off());
}

void test_hang_under_load() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  const SubmitCmd cmd = rig.marker(5);
  uint64_t first = 0;
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(&cmd, 1), 1, &first) == AdrenoA3xxGpu::SubmitStatus::Ok);
  CHECK(gpu.wait(first, 5'000'000) == driver::FenceStatus::Done);
  rig.gpu.hang = true;
  uint64_t hung = 0;
  CHECK(gpu.submit(ArrayView<const SubmitCmd>(&cmd, 1), 1, &hung) == AdrenoA3xxGpu::SubmitStatus::Ok);
  std::vector<std::thread> threads;
  std::atomic<int> done{0}, failed{0};
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&] {
      uint64_t fence = 0;
      CHECK(gpu.submit(ArrayView<const SubmitCmd>(&cmd, 1), 2, &fence) == AdrenoA3xxGpu::SubmitStatus::Ok);
      const driver::FenceStatus s = gpu.wait(fence, 10'000'000);
      (s == driver::FenceStatus::Done ? done : failed).fetch_add(1);
    });
  }
  // The hang check runs from the waits; the fake clock moves with their polling only when nothing blocks, so move it here.
  while (gpu.fences().last_signalled() < hung + 3) {
    rig.time.advance(10'000);
    gpu.service();
    std::this_thread::yield();
  }
  for (std::thread& t : threads) t.join();
  CHECK(gpu.fences().wait(hung, 0) == driver::FenceStatus::Failed);
  CHECK(done.load() == 3 && failed.load() == 0 && gpu.recoveries() == 1);
  gpu.stop();
}

}  // namespace

int main() {
  test_concurrent_submit();
  test_hang_under_load();
  if (g_failed.load()) {
    printf("AdrenoA3xxGpuThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA3xxGpuThreadTest: all passed\n");
  return 0;
}
