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

// The section 17 interface (VivGcDevice) with real threads (tests/HostThreads.cpp): two cores, several threads that each make buffers,
// submit jobs naming their own buffer and one shared buffer (implicit synchronisation across the cores), wait with WAIT_FENCE, GEM_WAIT
// and CPU_PREP, and close their buffers while jobs may still run, and one thread that polls the cores and asks GET_PARAM and the
// performance queries meanwhile. Also run under -fsanitize=thread (see docs/Hardware/Status/Vivante/GCSeries.md).
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeVivGcBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcUapi.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
namespace u = hardware::viv_gc::uapi;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kThreads = 4, kJobsPerThread = 12;

VivGcGpu* g_cores[kMaxPipes] = {};
VivGcGpu* test_cores(uint32_t pipe) { return pipe < kMaxPipes ? g_cores[pipe] : nullptr; }

std::vector<uint8_t> marker_stream(uint32_t value) {
  std::vector<uint8_t> out;
  for (uint32_t w : FakeVivGcBoard::stream(value))
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  return out;
}

void run(bool interrupts) {
  FakeVivGcBoard first(FakeVivGcBoard::Chip{}), second(FakeVivGcBoard::Chip{});
  VivGcGpu gpu0, gpu1;
  first.gpu = &gpu0;
  second.gpu = &gpu1;
  CHECK(gpu0.start(first.config(interrupts)) == StartStatus::Done);
  CHECK(gpu1.start(second.config(interrupts)) == StartStatus::Done);
  g_cores[0] = &gpu0;
  g_cores[1] = &gpu1;
  {
    VivGcDevice device(first.arena, first.time, &test_cores);
    uint32_t shared = 0;
    CHECK(device.gem_new(4096, u::kBoWc, &shared) == UapiError::None);
    std::atomic<bool> done{false};
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < kThreads; ++t) {
      threads.emplace_back([&, t] {
        const uint32_t pipe = t & 1;
        FakeVivGcBoard& board = pipe == 0 ? first : second;
        for (uint32_t j = 0; j < kJobsPerThread; ++j) {
          uint32_t own = 0;
          CHECK(device.gem_new(4096 * (1 + j % 3), j % 2 ? u::kBoCached : u::kBoUncached, &own) == UapiError::None);
          const std::vector<uint8_t> stream = marker_stream(0x1000 * (t + 1) + j);
          const u::SubmitBo bos[] = {{u::kSubmitBoWrite, own, 0}, {j % 2 ? u::kSubmitBoWrite : u::kSubmitBoRead, shared, 0}};
          const u::SubmitReloc relocs[] = {{4, 0, 0, 0}};
          u::SubmitArgs args;
          args.pipe = pipe;
          args.stream = ConstByteView(stream.data(), stream.size());
          args.bos = ArrayView<const u::SubmitBo>(bos);
          args.relocs = ArrayView<const u::SubmitReloc>(relocs);
          uint64_t fence = 0;
          const UapiError submitted = device.gem_submit(args, &fence);
          CHECK(submitted == UapiError::None);
          if (submitted == UapiError::None) {
            const uint64_t deadline = board.clock.now_us() + 5'000'000;
            switch (j % 3) {
              case 0: CHECK(device.wait_fence(pipe, fence, 0, deadline) == UapiError::None); break;
              case 1: CHECK(device.gem_wait(pipe, own, 0, deadline) == UapiError::None); break;
              default: CHECK(device.gem_cpu_prep(own, u::kPrepWrite, deadline) == UapiError::None); break;
            }
          }
          // Every other buffer is closed while its job may still run: freed later by whichever call reaps it.
          if (j % 2 == 0 || submitted != UapiError::None) CHECK(device.gem_close(own) == UapiError::None);
          else CHECK(device.gem_cpu_fini(own, 0) == UapiError::None && device.gem_close(own) == UapiError::None);
        }
      });
    }
    std::thread other([&] {
      while (!done.load()) {
        gpu0.poll();
        gpu1.poll();
        uint64_t value = 0;
        CHECK(device.get_param(1, u::kParamGpuModel, &value) == UapiError::None && value == 0x2000);
        PerfDomainInfo domain;
        CHECK(device.pm_query_domain(0, 0, &domain) == UapiError::None);
        (void)device.buffer_count();
        std::this_thread::yield();
      }
    });
    for (std::thread& thread : threads) thread.join();
    done.store(true);
    other.join();
    CHECK(device.gem_cpu_prep(shared, u::kPrepWrite, first.clock.now_us() + 5'000'000) == UapiError::None);
    CHECK(device.gem_close(shared) == UapiError::None);
    CHECK(first.markers().size() + second.markers().size() == kThreads * kJobsPerThread);
    CHECK(first.violations().empty() && second.violations().empty());
  }
  // The device freed everything it made and unmapped it from both cores.
  CHECK(gpu0.address_space()->user_mappings() == 0 && gpu1.address_space()->user_mappings() == 0);
  g_cores[0] = g_cores[1] = nullptr;
  gpu0.stop();
  gpu1.stop();
  CHECK(first.resources.all_off() && second.resources.all_off());
  CHECK(first.arena.live_device_allocations() == 0 && second.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  run(true);
  run(false);
  if (g_failed) {
    printf("VivGcUapiThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("VivGcUapiThreadTest: all passed\n");
  return 0;
}
