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

// Host test of the A5xx device with real threads (tests/HostThreads.cpp; docs/Hardware/Qualcomm/AdrenoA5xx.md 10, 14, 15): four submitters, one
// per ring (so that preemption switches rings under load), wait for their fences while an "interrupt line" thread raises the GPU's interrupt whenever
// RBBM_INT_0_STATUS has a bit set, the deferred work runs on its own thread, a housekeeping thread calls poll(), a reader takes the always-on counter
// and toggles SYSPROF 2, and the clock runs on (runtime suspend and power-up race with submissions). In the second run the CP stops fetching in the
// middle of a burst: the hang check (or the ring-space wait) finds it and the device recovers while the others keep submitting. Also run under
// -fsanitize=thread (see the status file).
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeAdrenoA5xxRingCp.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeAdrenoA5xxRingCp;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using Kind = driver::PlatformReferenceKind;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;
constexpr uint32_t kIrq = 332;
constexpr uint32_t kThreads = 4, kPerThread = 40;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

std::vector<uint8_t> cp_file(uint32_t tag, uint32_t dwords, bool where_am_i) {
  std::vector<uint32_t> w{0x00000001};
  for (uint32_t i = 0; i < dwords; ++i) w.push_back(tag | i);
  w[1] = where_am_i ? 0x0000000a : 0x00000005;
  w[3] = where_am_i ? 0x00000001 : 0x00000000;
  std::vector<uint8_t> out;
  for (uint32_t v : w)
    for (uint32_t b = 0; b < 4; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
  return out;
}

void run(bool inject_hang) {
  EventLog log;
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu("gpu", kSpace);
  FakeDriverTime time;
  FakeAdrenoA5xxRingCp model(gpu, map);
  FakeResourceControl resources(log);
  FakeInterruptLines lines;
  driver::PlatformDevice node = FakePlatformBus::make("gpu@b00000", "qcom,adreno-512.0");
  FakePlatformBus::add_range(node, "kgsl_3d0_reg_memory", 0xb00000, 0x3f000);
  FakePlatformBus::add_interrupt(node, "", kIrq);
  for (const char* c : {"core", "iface", "rbbmtimer", "mem", "mem_iface"}) FakePlatformBus::add_reference(node, Kind::Clock, c, 10, {1});
  FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 11, {0});
  FakePlatformBus::add_reference(node, Kind::Interconnect, "gfx-mem", 12, {0, 1});
  // The observer runs inside the driver's power-down (under its mutex): the CP model loses its state, and a stuck CP runs again after the reset.
  std::atomic<uint32_t> power_offs{0};
  resources.observer = [&](const char* call, const driver::PlatformDevice&, const std::string&) {
    if (std::string(call) == "power_off") {
      model.power_cycle();
      model.stuck = false;
      ++power_offs;
    }
  };
  gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).reset_value(0xF);
  const std::vector<uint8_t> pm4 = cp_file(0x4D000000, 300, false), pfp = cp_file(0x50000000, 200, true);
  const driver::MemoryFirmwareSource::Image images[2] = {{"qcom/a530_pm4.fw", ConstByteView(pm4.data(), pm4.size())},
                                                         {"qcom/a530_pfp.fw", ConstByteView(pfp.data(), pfp.size())}};
  driver::MemoryFirmwareSource firmware(ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2));
  A5xxDeviceConfig config;
  config.chip = &chip(ChipKind::A512);
  config.highest_bank_bit = 15;
  config.fast.hz = 850'000'000;
  config.fast.peak_kbps = 6'400'000;
  config.gpu = &gpu;
  config.resources = &resources;
  config.device = &node;
  config.firmware = &firmware;
  config.time = &time;
  config.allocator = &arena;
  config.map = &map;
  config.interrupts = &lines;
  config.interrupt = kIrq;
  UniquePointer<AdrenoA5xxDevice> device = AdrenoA5xxDevice::create(config);
  CHECK(device.get() != nullptr);
  if (!device) return;
  CHECK(device->start() == DeviceStatus::Ok);
  CHECK(device->interrupt_attached());
  const uint32_t rings = device->ring_count();
  CHECK(rings == kThreads);

  std::atomic<bool> done{false};
  std::atomic<uint32_t> finished{0}, failed{0}, timed_out{0}, refused{0};
  // The clock: 5 ms of driver time per real millisecond, so that the hang check and runtime suspend happen during the run.
  std::thread clock([&] {
    while (!done.load()) {
      time.advance(5'000);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  // The interrupt line: raised while the GPU has a status bit set (the handler runs on this thread, as on another core).
  std::thread line([&] {
    while (!done.load()) {
      if (gpu.peek(reg::byte(reg::kRbbmInt0Status)) != 0) (void)lines.raise(kIrq);
      std::this_thread::yield();
    }
  });
  std::thread housekeeping([&] {
    while (!done.load()) {
      device->poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  });
  std::thread reader([&] {
    uint32_t i = 0;
    while (!done.load()) {
      uint64_t value = 0;
      // Now and then only: each read counts as use and holds off runtime suspend.
      ++i;
      if (i % 6 == 0) (void)device->read_always_on(&value);
      if (i % 16 == 0) (void)device->set_keep_powered((i / 16) % 4 == 1);
      (void)device->recoveries();
      (void)device->powered();
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    (void)device->set_keep_powered(false);
  });
  std::vector<std::thread> submitters;
  for (uint32_t t = 0; t < kThreads; ++t) {
    submitters.emplace_back([&, t] {
      std::vector<A5xxCommand> cmds(1);
      cmds[0].address = 0x2000'0000 + uint64_t{t} * 0x10'0000;
      cmds[0].dwords = 16;
      cmds[0].type = adreno_cs::CmdType::Buffer;
      A5xxSubmission s;
      s.ring = t % rings;
      s.context = t + 1;
      s.commands = ArrayView<const A5xxCommand>(cmds.data(), cmds.size());
      for (uint32_t i = 0; i < kPerThread; ++i) {
        uint64_t fence = 0;
        // The hang: the CP stops fetching just before this submit, in the middle of a burst (work in flight, so no runtime suspend resets it).
        // Cleared by the recovery's power-down.
        if (inject_hang && t == 0 && i == 15) model.stuck = true;
        SubmitStatus e;
        while ((e = device->submit(s, &fence)) == SubmitStatus::Full) std::this_thread::yield();
        // Hung: the submit is in flight and runs after the recovery the device ran before returning.
        if (e != SubmitStatus::Ok && e != SubmitStatus::Hung) {
          ++refused;
          continue;
        }
        const driver::FenceStatus st = device->wait(s.ring, fence, 60'000'000);
        if (st == driver::FenceStatus::Done) ++finished;
        else if (st == driver::FenceStatus::Failed) ++failed;
        else ++timed_out;
        if (i % 10 == 9) std::this_thread::sleep_for(std::chrono::milliseconds(80));   // idle now and then (400 ms of driver time): runtime suspend
      }
    });
  }
  for (std::thread& s : submitters) s.join();
  done = true;
  clock.join();
  line.join();
  housekeeping.join();
  reader.join();

  CHECK(refused.load() == 0);
  CHECK(timed_out.load() == 0);
  CHECK(finished.load() + failed.load() == kThreads * kPerThread);
  CHECK(device->running());
  CHECK(model.bad_headers == 0 && model.faults == 0);
  if (inject_hang) {
    // Found by the hang check (or the ring-space wait) and recovered from; the submit running when it hung is blamed.
    CHECK(device->recoveries() >= 1);
    CHECK(failed.load() >= 1);
  } else {
    CHECK(failed.load() == 0);
    CHECK(device->recoveries() == 0);
  }
  CHECK(device->runtime_suspends() >= 1);   // idle phases of 400 ms of driver time
  printf("  %s: %u done, %u failed, %u recoveries, %u runtime suspends, %u power-offs, %u switches\n", inject_hang ? "with a hang" : "no hang",
         finished.load(), failed.load(), device->recoveries(), device->runtime_suspends(), power_offs.load(), model.switches);
  device->stop();
  CHECK(!device->powered() && resources.all_off());
  CHECK(map.live() == 0);
  CHECK(lines.total_attached() == 0);
  device.reset();
}

}  // namespace

int main() {
  run(false);
  run(true);
  if (g_failed) {
    printf("AdrenoA5xxDeviceThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA5xxDeviceThreadsTest: all passed\n");
  return 0;
}
