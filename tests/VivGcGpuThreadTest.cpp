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

// VivGcGpu with real threads (tests/HostThreads.cpp): the deferred work runs in its own thread, the interrupt routine runs in whichever
// thread steps the board, and several threads submit, wait, poll and change the throttle step at once. Also run under -fsanitize=thread
// (see docs/Hardware/Status/Vivante/GCSeries.md). The same runs on a GC355-class VG core (PIPE_VG with FE20, GCSeries.md section 13), whose
// jobs go through FE20 one at a time, the next one started from the stop interrupt or the poll, whichever thread gets there.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeVivGcBoard.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kThreads = 4, kJobsPerThread = 25;

// A GC355 with VG21 (chipFeatures PIPE_VG bit 26 and FE20 bit 28, chipMinorFeatures0 VG21 bit 18), as in VivGcVgTest.
FakeVivGcBoard::Chip gc355() {
  FakeVivGcBoard::Chip chip;
  chip.model = 0x355;
  chip.revision = 0x1215;
  chip.features = (1u << 26) | (1u << 28);
  chip.minor[0] = 1u << 18;
  return chip;
}

// A VG job's stream: one FE20 STATE writing the board's marker state.
std::vector<uint32_t> vg_stream(uint32_t value) {
  std::vector<uint32_t> words(4, 0);
  VivGcFe20Writer writer(ArrayView<uint32_t>(words.data(), words.size()));
  const uint32_t values[1] = {value};
  writer.states(FakeVivGcBoard::kMarkerState, 0, ArrayView<const uint32_t>(values));
  words.resize(writer.position());
  return words;
}

void run(bool interrupts, bool vg) {
  FakeVivGcBoard board(vg ? gc355() : FakeVivGcBoard::Chip{});
  VivGcGpu gpu;
  board.gpu = &gpu;
  CHECK(gpu.start(board.config(interrupts)) == StartStatus::Done);
  CHECK(gpu.threaded() && gpu.vg_core() == vg);
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t j = 0; j < kJobsPerThread; ++j) {
        const uint32_t marker = 0x1000 * (t + 1) + j;
        const std::vector<uint32_t> words = vg ? vg_stream(marker) : FakeVivGcBoard::stream(marker);
        VivGcJob job;
        job.stream = ArrayView<const uint32_t>(words.data(), words.size());
        if (vg) job.pipe = Pipe::Vg;
        uint64_t fence = 0;
        const SubmitStatus status = gpu.submit(job, &fence);
        CHECK(status == SubmitStatus::Done);
        if (status == SubmitStatus::Done) CHECK(gpu.wait(fence, 5'000'000) == driver::FenceStatus::Done);
      }
    });
  }
  std::thread other([&] {
    uint32_t step = 0;
    while (!done.load()) {
      gpu.poll();
      CHECK(gpu.set_freq_scale(step));
      step = (step + 1) % 7;
      (void)gpu.statistics();
      std::this_thread::yield();
    }
  });
  for (std::thread& thread : threads) thread.join();
  done.store(true);
  other.join();
  const VivGcStatistics stats = gpu.statistics();
  CHECK(stats.jobs_done == kThreads * kJobsPerThread && stats.jobs_failed == 0 && stats.hangs == 0);
  CHECK(board.markers().size() == kThreads * kJobsPerThread);
  CHECK(board.violations().empty());
  if (vg) CHECK(stats.vg_starts == kThreads * kJobsPerThread && board.fe20_starts == kThreads * kJobsPerThread);
  // Each thread's jobs ran in its own order.
  for (uint32_t t = 0; t < kThreads; ++t) {
    uint32_t next = 0;
    for (const uint32_t marker : board.markers())
      if (marker / 0x1000 == t + 1) CHECK(marker % 0x1000 == next++);
    CHECK(next == kJobsPerThread);
  }
  gpu.stop();
  CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  run(true, false);
  run(false, false);
  run(true, true);
  run(false, true);
  if (g_failed) {
    printf("VivGcGpuThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("VivGcGpuThreadTest: all passed\n");
  return 0;
}
