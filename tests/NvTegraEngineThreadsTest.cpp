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

// Host test of an engine's counted power from several threads at once (Tegra.md 7.5, 15.1): threads open and close "contexts" (get/put) on one VIC
// while another suspends and resumes it; every power-up boots the Falcon cleanly, the counts balance, and everything is off at the end. Real threads
// (tests/HostThreads.cpp); also run under -fsanitize=thread (status file).
//
// Run: tests/run_host_tests.sh NvTegraEngineThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraEngine.hpp"
#include "FakeNvTegraFirmware.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int main() {
  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl resources(log);
  FakeNvTegraEngine model(arena, nullptr);   // (reached only under the engine's lock)
  CountingFirmware firmware;
  firmware.images["nvidia/tegra210/vic04_ucode.bin"] = make_falcon_image();
  driver::PlatformDevice node = FakePlatformBus::make("vic@54340000", "nvidia,tegra210-vic");
  FakePlatformBus::add_range(node, "", 0x54340000, 0x40000);
  FakePlatformBus::add_reference(node, driver::PlatformReferenceKind::Clock, "vic", 1, {1});
  FakePlatformBus::add_reference(node, driver::PlatformReferenceKind::Reset, "vic", 1, {1});
  resources.observer = [&](const char* call, const driver::PlatformDevice&, const std::string&) {
    if (std::string(call) == "clock_disable") model.power_cycle();
  };
  NvTegraEngine engine;
  NvTegraEngine::Config config;
  config.device = &node;
  config.soc = soc_info(NvTegraSoc::Tegra210);
  config.kind = NvTegraEngineKind::Vic;
  config.registers = &model;
  config.resources = &resources;
  config.time = &time;
  config.allocator = &arena;
  config.firmware = &firmware;
  CHECK(engine.initialize(config));

  constexpr int kThreads = 4, kRounds = 200;
  std::atomic<int> opened{0}, refused{0};
  std::atomic<bool> stop{false};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < kRounds; ++i) {
        const int e = engine.get();
        if (e == 0) {
          ++opened;
          CHECK(engine.powered() || engine.users() != 0);
          engine.put();
        } else {
          CHECK(e == uapi_err::kEbusy);   // the system sleeps
          ++refused;
        }
      }
    });
  }
  std::thread sleeper([&] {
    while (!stop.load()) {
      engine.suspend();
      CHECK(engine.resume());
      std::this_thread::yield();
    }
  });
  for (std::thread& t : threads) t.join();
  stop = true;
  sleeper.join();
  CHECK(opened.load() + refused.load() == kThreads * kRounds && opened.load() > 0);
  CHECK(engine.users() == 0 && !engine.powered());
  CHECK(resources.all_off() && resources.unbalanced == 0);
  CHECK(model.violations.empty());
  CHECK(engine.boots() >= 1 && firmware.reads["nvidia/tegra210/vic04_ucode.bin"] == 1);
  if (g_failed) {
    printf("NvTegraEngineThreadsTest: %d failure(s)\n", g_failed.load());
    return 1;
  }
  printf("NvTegraEngineThreadsTest: all passed\n");
  return 0;
}
