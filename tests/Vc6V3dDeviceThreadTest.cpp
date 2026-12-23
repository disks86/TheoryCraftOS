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

// Vc6V3dDevice with real threads (HostThreads): its interrupt work thread and housekeeping thread, several submitting and waiting threads, a
// thread that makes and frees buffers, and another that reads statistics and performance monitors, against the job-taking model of
// FakeVc6V3dGpu.hpp, whose completions arrive through the interrupt lines from whichever thread wrote the start register.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeVc6V3dGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dDevice.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakeVc6V3dBoard;
using hardware::driver::FenceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void run(uint32_t version) {
  FakeVc6V3dBoard board(version);
  Vc6V3dDevice device;
  CHECK(device.start(board.config(chip_for(board.device))) == Vc6V3dDevice::StartError::None);
  CHECK(device.threaded());
  CHECK(device.interrupt_driven());
  uint32_t monitor = 0;
  const uint8_t sources[2] = {1, 2};
  CHECK(device.perfmon_create(sources, 2, &monitor) == PerfmonError::None);

  constexpr uint32_t kSubmitters = 4, kRounds = 40;
  std::atomic<uint32_t> done{0}, failed{0};
  std::atomic<bool> stop_side{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kSubmitters; ++t) {
    threads.emplace_back([&, t] {
      Vc6V3dBuffer bcl, rcl;
      if (device.create_buffer(8192, &bcl) != BufferError::None || device.create_buffer(8192, &rcl) != BufferError::None) {
        failed += 1;
        return;
      }
      for (uint32_t round = 0; round < kRounds; ++round) {
        Vc6V3dClSubmit s;
        s.bcl_start = bcl.gpu_address;
        s.bcl_end = bcl.gpu_address + 64;
        s.rcl_start = rcl.gpu_address;
        s.rcl_end = rcl.gpu_address + 64;
        s.flush_cache = (round & 1) != 0;
        s.perfmon = (t == 0 && (round % 8) == 0) ? monitor : 0;
        s.client = t;
        Vc6V3dSubmitted out;
        SubmitError e = device.submit_cl(s, &out);
        while (e == SubmitError::QueueFull) {
          std::this_thread::yield();
          e = device.submit_cl(s, &out);
        }
        if (e != SubmitError::None) {
          failed += 1;
          continue;
        }
        Vc6V3dSubmitted tfu;
        Vc6V3dTfuSubmit job;
        job.waits.fences[0] = out.jobs[0];
        job.waits.count = 1;
        e = device.submit_tfu(job, &tfu);
        while (e == SubmitError::QueueFull) {
          std::this_thread::yield();
          e = device.submit_tfu(job, &tfu);
        }
        const bool ok = device.wait(out.last, 5'000'000) == FenceStatus::Done && e == SubmitError::None &&
                        device.wait(tfu.last, 5'000'000) == FenceStatus::Done;
        (ok ? done : failed) += 1;
      }
      device.destroy_buffer(bcl);
      device.destroy_buffer(rcl);
    });
  }
  threads.emplace_back([&] {
    while (!stop_side.load()) {
      Vc6V3dBuffer b;
      if (device.create_buffer(16384, &b) == BufferError::None) device.destroy_buffer(b);
      std::this_thread::yield();
    }
  });
  threads.emplace_back([&] {
    uint64_t values[2];
    while (!stop_side.load()) {
      (void)device.statistics();
      (void)device.perfmon_values(monitor, values, 2);
      device.poll();
      std::this_thread::yield();
    }
  });
  for (uint32_t t = 0; t < kSubmitters; ++t) threads[t].join();
  stop_side = true;
  for (uint32_t t = kSubmitters; t < threads.size(); ++t) threads[t].join();
  CHECK(failed.load() == 0);
  CHECK(done.load() == kSubmitters * kRounds);
  const Vc6V3dStatistics st = device.statistics();
  CHECK(st.queues[0].jobs_done == kSubmitters * kRounds);
  CHECK(st.queues[1].jobs_done == kSubmitters * kRounds);
  CHECK(st.queues[2].jobs_done == kSubmitters * kRounds);
  CHECK(st.resets == 0);
  device.stop();
  CHECK(board.resources.all_off());
  CHECK(board.lines.total_attached() == 0);
  CHECK(board.arena.live_device_allocations() == 0);
  for (const std::string& v : board.gpu.violations()) {
    printf("  violation: %s\n", v.c_str());
    CHECK(false);
  }
}

}  // namespace

int main() {
  for (const uint32_t v : {42u, 71u}) run(v);
  if (g_failed) {
    printf("Vc6V3dDeviceThreadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dDeviceThreadTest: all passed\n");
  return 0;
}
