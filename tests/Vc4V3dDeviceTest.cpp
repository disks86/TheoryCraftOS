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

// The V3D device (Vc4V3dDevice) with real threads (tests/HostThreads.cpp): the interrupt's thread half, the out-of-memory worker and the
// housekeeping thread run on their own, and the block model finishes lists on a thread of its own. Several client threads submit binning and
// render-only jobs at once through the five-jobs throttle and wait for them; every job must finish, in seqno order, with no model violation; then
// the same with polling (no interrupt line), a perfmon shared by the clients, and stop() while clients are still waiting.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeVc4V3dBoard.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using drivertest::FakeVc4V3dBlock;
using drivertest::FakeVc4V3dBoard;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void clients(bool polled) {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  board->lines.refuse_attach = polled;
  board->block.out_of_memory_bins = 6;
  board->block.start_completion_thread();
  Vc4V3dDevice device;
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None && device.threaded() && device.interrupt_driven() == !polled);
  const uint8_t events[] = {16};
  const uint32_t perfmon = device.create_perfmon(ArrayView<const uint8_t>(events, 1));
  CHECK(perfmon != 0);
  constexpr int kClients = 4, kJobs = 12;
  std::vector<std::thread> threads;
  std::atomic<uint64_t> done{0};
  for (int c = 0; c < kClients; ++c) {
    threads.emplace_back([&, c] {
      Vc4V3dBuffer* color = nullptr;
      if (device.create_buffer(64 * 64 * 4, BufferKind::User, &color) != BufferError::None) {
        CHECK(false);
        return;
      }
      uint64_t last = 0;
      for (int i = 0; i < kJobs; ++i) {
        drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, (i + c) % 2 == 0);
        uint64_t seqno = 0;
        const SubmitError error = job.run(device, &seqno, (i % 3 == 0) ? perfmon : 0);
        CHECK(error == SubmitError::None);
        if (error != SubmitError::None) continue;
        CHECK(seqno > last);
        last = seqno;
        if (i % 4 == 3) {
          CHECK(device.wait(seqno, 5'000'000) == driver::FenceStatus::Done);
        }
      }
      if (last) CHECK(device.wait(last, 5'000'000) == driver::FenceStatus::Done);
      done += kJobs;
      CHECK(device.destroy_buffer(color) == BufferError::None);
    });
  }
  for (std::thread& t : threads) t.join();
  const Vc4V3dStatistics s = device.statistics();
  CHECK(s.jobs_submitted == kClients * kJobs && s.jobs_done == kClients * kJobs && s.jobs_failed == 0 && s.hangs == 0);
  CHECK(s.out_of_memory == 6 && device.finished_seqno() == kClients * kJobs);
  if (s.out_of_memory != 6 || device.finished_seqno() != kClients * kJobs)
    printf("  polled %d: out_of_memory %llu (timeouts %llu), finished seqno %llu, interrupts %llu, power ups %llu, downs %llu\n", polled ? 1 : 0,
           static_cast<unsigned long long>(s.out_of_memory), static_cast<unsigned long long>(s.out_of_memory_timeouts),
           static_cast<unsigned long long>(device.finished_seqno()), static_cast<unsigned long long>(s.interrupts),
           static_cast<unsigned long long>(s.power_ups), static_cast<unsigned long long>(s.power_downs));
  uint64_t values[1] = {};
  CHECK(device.perfmon_values(perfmon, ArrayView<uint64_t>(values, 1)) && values[0] > 0);
  device.stop();
  board->block.stop_thread();
  const std::vector<std::string> v = board->block.violations();
  for (const std::string& line : v) printf("  violation: %s\n", line.c_str());
  CHECK(v.empty() && board->resources.all_off() && board->lines.total_attached() == 0);
  CHECK(board->arena.live_device_allocations() == 0 && board->arena.live_heap_allocations() == 0);
}

void stop_while_waiting() {
  auto board = std::make_unique<FakeVc4V3dBoard>();
  Vc4V3dDevice device;   // (manual completion: nothing finishes by itself)
  CHECK(device.start(board->config()) == Vc4V3dDevice::StartError::None);
  Vc4V3dBuffer* color = nullptr;
  CHECK(device.create_buffer(64 * 64 * 4, BufferKind::User, &color) == BufferError::None);
  drivertest::FakeVc4V3dJob job = drivertest::fake_vc4v3d_job(board->arena, color, true);
  uint64_t seqno = 0;
  CHECK(job.run(device, &seqno) == SubmitError::None);
  std::atomic<int> status{-1};
  std::thread waiter([&] { status = static_cast<int>(device.wait(seqno, 60'000'000)); });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  device.stop();   // the job is abandoned: the waiter wakes with Failed
  waiter.join();
  CHECK(status == static_cast<int>(driver::FenceStatus::Failed));
  CHECK(board->resources.all_off() && board->arena.live_device_allocations() == 0 && board->arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  clients(false);
  clients(true);
  stop_while_waiting();
  if (g_failed) {
    printf("Vc4V3dDeviceTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("Vc4V3dDeviceTest: all passed\n");
  return 0;
}
