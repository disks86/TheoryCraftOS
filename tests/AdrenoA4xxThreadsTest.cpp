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

// The A4xx device (AdrenoA4xxGpu) with real threads (tests/HostThreads.cpp): its deferred-work thread and housekeeping thread run, the interrupt
// arrives through FakeInterruptLines on the submitting thread, and several threads submit and wait at once while others read statistics and GET_PARAM
// and the clock runs on. A hang in the middle is found by the housekeeping thread and recovered while the others keep submitting; runtime suspend and
// power-up race with submissions. Also run under -fsanitize=thread (see the status file).
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIrq = 65;
constexpr uint32_t kThreads = 4, kPerThread = 40;

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}

void run(uint32_t chip_id, bool inject_hang) {
  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res(log);
  FakeInterruptLines lines;
  RegisterModel regs("a4xx", 0x40000);
  FakeAdrenoA4xxGpu gpu(regs, &arena, &lines, kIrq);
  driver::PlatformDevice device = FakePlatformBus::make("gpu@fdb00000", "qcom,adreno-430.2");
  FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
  for (const char* c : {"core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, c, 1);
  const std::vector<uint8_t> pm4 = firmware_file(64, 0x1000), pfp = firmware_file(48, 0x2000);
  const driver::MemoryFirmwareSource::Image images[2] = {{"qcom/a420_pm4.fw", ConstByteView(pm4.data(), pm4.size())},
                                                         {"qcom/a420_pfp.fw", ConstByteView(pfp.data(), pfp.size())}};
  driver::MemoryFirmwareSource firmware(ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2));
  AdrenoA4xxGpu dev;
  AdrenoA4xxGpu::Config config;
  config.allocator = &arena;
  config.time = &time;
  config.registers = &regs;
  config.resources = &res;
  config.firmware = &firmware;
  config.interrupts = &lines;
  config.device = &device;
  config.chip = find_chip(chip_id);
  config.has_interrupt = true;
  config.interrupt = kIrq;
  config.threads = true;
  CHECK(dev.start(config) == GpuStartError::None);
  CHECK(dev.interrupt_driven());
  GpuBuffer buffers[kThreads];
  for (GpuBuffer& b : buffers) {
    CHECK(dev.create_buffer(64, &b));
    for (uint32_t i = 0; i < 16; ++i) b.view()[i * 4 + 3] = 0x80;   // type-2 fillers
    b.clean();
  }
  std::atomic<bool> done{false};
  std::atomic<uint32_t> finished{0}, failed{0}, refused{0};
  // The clock: 5 ms of driver time per real millisecond, so that the hang check and runtime suspend happen during the run.
  std::thread clock([&] {
    while (!done.load()) {
      time.advance(5'000);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  std::thread reader([&] {
    while (!done.load()) {
      uint64_t v = 0;
      CHECK(dev.get_param(GpuParam::GpuId, &v) == ParamStatus::Ok && v == config.chip->revn);
      (void)dev.statistics();
      (void)dev.pending();
      std::this_thread::yield();
    }
  });
  // The hang: every fence is lost (so later ones cannot cover the first) until the device has recovered once.
  std::thread hang([&] {
    if (!inject_hang) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    gpu.drop_fences = 1u << 30;
    for (uint32_t i = 0; i < 10'000 && dev.statistics().recoveries == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    gpu.drop_fences = 0;
  });
  std::vector<std::thread> submitters;
  for (uint32_t t = 0; t < kThreads; ++t) {
    submitters.emplace_back([&, t] {
      for (uint32_t i = 0; i < kPerThread; ++i) {
        GpuSubmit s;
        s.buffers[0] = {buffers[t].gpu, 16, CommandBufferType::Buffer};
        s.count = 1;
        s.context = t;
        uint64_t fence = 0;
        GpuSubmitError e;
        while ((e = dev.submit(s, &fence)) == GpuSubmitError::QueueFull) std::this_thread::yield();
        if (e != GpuSubmitError::None) {
          ++refused;
          continue;
        }
        const driver::FenceStatus st = dev.wait(fence, 30'000'000);
        CHECK(st != driver::FenceStatus::TimedOut);
        (st == driver::FenceStatus::Done ? finished : failed)++;
        if (i % 10 == 9) std::this_thread::sleep_for(std::chrono::milliseconds(20));   // idle long enough for a runtime suspend now and then
      }
    });
  }
  for (std::thread& s : submitters) s.join();
  hang.join();
  done = true;
  clock.join();
  reader.join();
  const GpuStatistics st = dev.statistics();
  CHECK(refused.load() == 0);
  CHECK(finished.load() + failed.load() == kThreads * kPerThread);
  CHECK(st.submits == kThreads * kPerThread && st.retired == finished.load() && st.failed == failed.load());
  if (inject_hang) CHECK(st.hangs >= 1 && st.recoveries == st.hangs && failed.load() >= 1);
  else CHECK(failed.load() == 0 && st.hangs == 0);
  CHECK(gpu.bad_accesses == 0 && !gpu.faulted);
  for (GpuBuffer& b : buffers) dev.destroy_buffer(&b);
  dev.stop();
  CHECK(res.all_off() && lines.attached(kIrq) == 0 && arena.live_device_allocations() == 0);
  printf("  %s%s: %u done, %u failed, %llu interrupts, %llu power-ups, %llu hangs\n", part_name(config.chip->part), inject_hang ? " with a hang" : "",
         finished.load(), failed.load(), static_cast<unsigned long long>(st.interrupts), static_cast<unsigned long long>(st.power_ups),
         static_cast<unsigned long long>(st.hangs));
}

}  // namespace

int main() {
  run(0x04020000, false);
  run(0x04030002, false);
  run(0x04030002, true);
  run(0x04000500, true);
  if (g_failed) {
    printf("AdrenoA4xxThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA4xxThreadsTest: all passed\n");
  return 0;
}
