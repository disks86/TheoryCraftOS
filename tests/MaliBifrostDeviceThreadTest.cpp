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

// The Mali Bifrost device with real threads (tests/HostThreads.cpp): the housekeeping thread, the deferred work of the "job" and "mmu" lines, and
// several submitting threads, each with its own context, against tests/FakeMaliBifrostJobManager.hpp. A clock thread moves the fake time, so chains
// complete, interrupts arrive from that thread while the others submit, wait, create buffers and grow heaps, and the GPU autosuspends and resumes in
// between. Every chain must finish with its value in memory, in fence order, and nothing may leak.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeMaliBifrostGpu.hpp"
#include "FakeMaliBifrostJobManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint32_t kThreads = 4, kChainsPerThread = 40;

void run(bool with_lines) {
  FakeDriverTime time;
  DmaArena arena(256 * kMiB);
  FakeMaliBifrostGpu gpu(time);
  FakeMaliBifrostJobManager jm(gpu, arena);
  FakeInterruptLines lines;
  if (with_lines) jm.raise = [&](uint32_t line) { (void)lines.raise(line == 0 ? 40 : 41); };
  auto device = std::make_unique<MaliBifrostDevice>();
  DeviceConfig config;
  config.allocator = &arena;
  config.registers = &gpu.regs;
  config.time = &time;
  if (with_lines) {
    config.interrupts = &lines;
    config.job = LineSetup{true, 40, true, true};
    config.mmu = LineSetup{true, 41, true, true};
  }
  CHECK(device->start(config) == DeviceStartError::None);
  CHECK(device->threaded());

  std::atomic<bool> stop_clock{false};
  std::thread clock([&] {
    while (!stop_clock.load()) {
      time.advance(20);
      std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
  });

  std::atomic<uint32_t> done{0};
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < kThreads; ++t) {
    workers.emplace_back([&, t] {
      MaliBifrostContext* context = device->create_context();
      CHECK(context);
      if (!context) return;
      MaliBifrostBuffer* jobs = nullptr;
      MaliBifrostBuffer* target = nullptr;
      MaliBifrostBuffer* heap = nullptr;
      CHECK(device->create_buffer(*context, kChainsPerThread * 128, bo_flag::kNoExec, &jobs) == VmError::None);
      CHECK(device->create_buffer(*context, 4096, bo_flag::kNoExec, &target) == VmError::None);
      CHECK(device->create_buffer(*context, 4 * kMiB, bo_flag::kNoExec | bo_flag::kHeap, &heap) == VmError::None);
      if (!jobs || !target || !heap) return;
      std::vector<JobHandle> handles;
      for (uint32_t i = 0; i < kChainsPerThread; ++i) {
        const uint64_t at = i * 128;
        const bool to_heap = i == kChainsPerThread / 2;   // one chain per thread grows the heap through an MMU fault
        JobHeader first;
        first.index = 1;
        first.next = jobs->gpu_va + at + kJobBytes;
        WriteValue write;
        write.address = to_heap ? heap->gpu_va + 2 * kMiB + t * 4 : target->gpu_va + i * 4;
        write.type = desc::common::write_value_type::kImmediate32;
        write.immediate = t << 16 | i;
        CHECK(write_write_value_job(jobs->view().subview(at, kJobBytes), first, write));
        JobHeader second;
        second.index = 2;
        CHECK(write_null_job(jobs->view().subview(at + kJobBytes, kJobBytes), second));
        JobHandle handle;
        SubmitError error;
        // (QueueFull: the other threads keep the slot busy; wait for the oldest of this thread's chains and try again)
        while ((error = device->submit(*context, Submission{jobs->gpu_va + at, (i & 1) != 0, false}, &handle)) == SubmitError::QueueFull) {
          if (!handles.empty()) (void)device->wait(handles.front(), 1'000'000);
          std::this_thread::yield();
        }
        CHECK(error == SubmitError::None);
        handles.push_back(handle);
      }
      for (const JobHandle& h : handles) {
        const driver::FenceStatus status = device->wait(h, 60'000'000);
        CHECK(status == driver::FenceStatus::Done);
        done += status == driver::FenceStatus::Done;
      }
      for (uint32_t i = 0; i < kChainsPerThread; ++i) {
        if (i == kChainsPerThread / 2) continue;
        uint32_t v;
        memcpy(&v, target->view().subview(i * 4, 4).data(), 4);
        CHECK(v == (t << 16 | i));
      }
      CHECK(heap->backed_chunks() == 1);
      device->destroy_context(context);
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(done.load() == kThreads * kChainsPerThread);
  const DeviceStatistics st = device->statistics();
  CHECK(st.chains_done == kThreads * kChainsPerThread && st.chains_failed == 0 && st.resets == 0);
  CHECK(st.heap_growths == kThreads);
  device->stop();
  stop_clock = true;
  clock.join();
  device.reset();
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  run(true);
  run(false);
  if (g_failed) {
    printf("MaliBifrostDeviceThreadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliBifrostDeviceThreadTest: all passed\n");
  return 0;
}
