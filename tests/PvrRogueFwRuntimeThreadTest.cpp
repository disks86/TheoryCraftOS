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


// The PowerVR Rogue kernel CCB with several senders at once (tests/HostThreads.cpp, real threads): every command reaches the firmware model exactly once,
// in a slot of its own, and every sender sees its own return slot; meanwhile one thread drains the firmware CCB the model fills.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakePvrRogueFwBench.hpp"

using namespace hardware::pvr_rogue;
using pvrtest::Bench;
using pvrtest::FwProc;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Count final : IFwccbHandler {
  uint32_t seen = 0;
  void on_fwccb(const FwCommand& command) override { seen += command.type() == fwccb::kUpdateStats; }
};

void test_senders() {
  Bench bench(FwProc::RiscV);
  CHECK(bench.ok && bench.boot());
  constexpr uint32_t kThreads = 4, kEach = 150;
  std::atomic<uint32_t> ok{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        const FwCommand command = make_cleanup_command(CleanupType::Freelist, 0xD0000000u | (t << 16) | i);
        uint32_t word = 0;
        if (bench.runtime.send_and_wait(command, kCommandTimeoutUs, &word) == FwStatus::Ok && word == kccb::kRtnExecuted) ++ok;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(ok.load() == kThreads * kEach);
  CHECK(bench.runtime.kccb_commands_executed() == kThreads * kEach && bench.firmware.commands.size() == kThreads * kEach);
  // Every (thread, index) pair arrived once.
  std::vector<uint8_t> seen(kThreads * kEach, 0);
  for (const auto& command : bench.firmware.commands) {
    const uint32_t address = uint32_t(command.bytes[12]) | uint32_t(command.bytes[13]) << 8 | uint32_t(command.bytes[14]) << 16;
    const uint32_t index = (address >> 16) * kEach + (address & 0xFFFF);
    if (index < seen.size()) ++seen[index];
  }
  for (uint8_t count : seen) CHECK(count == 1);
  CHECK(bench.firmware.violations().empty());
}

void test_fwccb_reader() {
  Bench bench(FwProc::Meta);
  CHECK(bench.ok && bench.boot());
  // The model is not thread-safe: it pushes from this thread only, a reader thread drains.
  Count count;
  std::atomic<bool> stop{false};
  std::thread reader([&] {
    while (!stop.load()) {
      (void)bench.runtime.drain_fwccb(count);
      std::this_thread::yield();
    }
    (void)bench.runtime.drain_fwccb(count);
  });
  uint32_t pushed = 0;
  while (pushed < 500) {
    if (bench.firmware.push_fwccb(fwccb::kUpdateStats, {}, false)) ++pushed;
    else std::this_thread::yield();
  }
  stop.store(true);
  reader.join();
  CHECK(count.seen == 500 && bench.runtime.dropped() == 0);
}

}  // namespace

int main() {
  test_senders();
  test_fwccb_reader();
  if (g_failed.load()) {
    printf("PvrRogueFwRuntimeThreadTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("PvrRogueFwRuntimeThreadTest: all passed\n");
  return 0;
}
