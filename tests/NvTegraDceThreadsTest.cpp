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

// Host test of NvTegraDce under real threads (tests/HostThreads.cpp): the event work runs on its own thread from the interrupt line, while several
// threads make RM RPCs at once on the one-frame RM channel and the firmware sends events and interrupt words. Every call must get its own reply,
// every event must arrive exactly once, and nothing may race (ThreadSanitizer-clean under the sanitizer build's locks).
//
// Run: tests/run_host_tests.sh NvTegraDceThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvTegraDce.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDce.hpp"

using namespace hardware::nv_tegra;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakeNvTegraDce;
using Error = NvTegraDce::Error;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Sink final : INvTegraDceEvents {
  std::mutex mutex;
  std::vector<uint32_t> heads;
  void post_event(const NvTegraDcePostEvent&, ConstByteView) override {}
  void rg_line_interrupt(uint32_t head, uint32_t) override {
    std::lock_guard<std::mutex> guard(mutex);
    heads.push_back(head);
  }
  void display_modeset(bool, uint32_t, uint32_t) override {}
  size_t count() {
    std::lock_guard<std::mutex> guard(mutex);
    return heads.size();
  }
};

void test_concurrent() {
  DmaArena arena;
  FakeDriverTime time;
  FakeInterruptLines lines;
  FakeNvTegraDce fw(false);
  Sink sink;
  fw.lines = &lines;
  fw.line = 5;
  NvTegraDce::Config config;
  config.registers = &fw;
  config.time = &time;
  config.allocator = &arena;
  config.interrupts = &lines;
  config.has_line = true;
  config.line = 5;
  config.stream_id = 8;
  config.events = &sink;
  NvTegraDce dce;
  CHECK(dce.start(config) == Error::None);

  constexpr uint32_t kThreads = 4, kCalls = 150, kEvents = 300;
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> callers;
  for (uint32_t t = 0; t < kThreads; ++t) {
    callers.emplace_back([&, t] {
      for (uint32_t i = 0; i < kCalls; ++i) {
        // Each call carries its own marker in the parameters, and must get it back.
        uint8_t params[8] = {};
        const uint32_t marker = t << 16 | i;
        std::memcpy(params, &marker, 4);
        uint32_t status = 1;
        if (dce.rm_control(0xC1, 0xC1, 0x100 + t, ByteView(params), &status) != Error::None || status != 0) ++failures;
        uint32_t back = 0;
        std::memcpy(&back, params, 4);
        if (back != marker) ++failures;
      }
    });
  }
  std::thread events([&] {
    std::vector<uint8_t> line(8, 0);
    for (uint32_t i = 0; i < kEvents; ++i) {
      const uint32_t head = i % 4;
      std::memcpy(line.data(), &head, 4);
      while (!fw.send_event(0x1007, line)) std::this_thread::yield();   // (the ring is full until the work thread empties it)
      if (i % 50 == 0) fw.send_interrupt(1u << 22);
    }
  });
  for (std::thread& c : callers) c.join();
  events.join();
  for (int i = 0; i < 2000 && sink.count() < kEvents; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(failures.load() == 0);
  CHECK(sink.count() == kEvents);
  CHECK(dce.unknown_events() == 0 && dce.stray_replies() == 0);
  CHECK(fw.rpcs.size() == kThreads * kCalls);
  dce.stop();
  CHECK(arena.live_device_allocations() == 0 && lines.total_attached() == 0);
}

}  // namespace

int main() {
  test_concurrent();
  if (g_failed) {
    printf("NvTegraDceThreadsTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDceThreadsTest: all passed\n");
  return 0;
}
