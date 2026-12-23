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

// The display interrupt path of the NvEvo unit with real threads (tests/HostThreads.cpp): the deferred routine in its own thread, the
// fast routine raised from four threads at once (as several cores taking the line) while a fifth thread polls (a wait loop racing the
// line), with vblanks and exceptions on every round. Checks that every event reaches the sink exactly as often as the device raised it
// (vblank folding aside), that no exception is lost or duplicated, and that stop() ends the thread. Also built with -fsanitize=thread.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeInterruptLines;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct Sink final : INvEvoEventSink {
  void on_display_events(const NvEvoEvents& events) override {
    // The routine is serialized by the unit; the lock here only guards the test's own containers against the reader in main().
    std::lock_guard<std::mutex> guard(mutex);
    ++runs;
    vblanks += events.vblank_heads != 0;
    dropped += events.exceptions_dropped;
    exceptions += events.exception_count;
  }
  std::mutex mutex;
  uint32_t runs = 0, vblanks = 0, exceptions = 0, dropped = 0;
};

}  // namespace

int main() {
  RegisterModel bar("bar0", 0x1000000);
  // EVO2 (GF119): the top-level status follows the exception and head registers. Each exception is posted under the model's own
  // serialization (one poster at a time through `device`), as one channel's hardware would report one error after another.
  bar.define(0x61009c).write_one_to_clear();
  bar.define(0x6100bc).write_one_to_clear();
  bar.define(0x610088).on_read([&bar](uint64_t) -> uint64_t {
    uint64_t v = 0;
    if (bar.peek(0x61009c)) v |= 2;
    if (bar.peek(0x6100bc)) v |= 0x01000000u;
    return v;
  });
  bar.poke(0x000100, 0x04000000u);
  const NvEvoChip c = *nv_evo_identify_chipset(0xd9);
  Sink sink;
  NvEvoIrq irq(bar, c, NvEvoInterruptContext{0xf, false}, nullptr, nullptr, sink);
  CHECK(irq.start("nvevo"));   // a real thread
  FakeInterruptLines lines;
  CHECK(lines.attach(7, true, true, &NvEvoIrq::fast_routine, &irq, "nvevo"));

  constexpr uint32_t kThreads = 4, kRounds = 300;
  std::mutex device;   // the device posts one exception at a time and waits until the driver has taken it
  uint32_t posted = 0;
  std::atomic<bool> polling{true};
  std::thread poller([&] {
    while (polling.load()) {
      irq.poll();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> cores;
  for (uint32_t t = 0; t < kThreads; ++t) {
    cores.emplace_back([&, t] {
      for (uint32_t r = 0; r < kRounds; ++r) {
        const uint32_t method = (t * kRounds + r) * 4u;
        {
          std::lock_guard<std::mutex> guard(device);
          bar.poke(0x6101f0, 0x00001000u | (method & 0xffcu));
          bar.poke(0x6101f4, method);   // the full number in the data word
          bar.poke(0x61009c, 1);
          bar.poke(0x6100bc, 1);
          // Raise until the driver has taken it (another core or the poller may be inside the routine and take it instead).
          while (bar.peek(0x61009c) != 0) {
            (void)lines.raise(7);
            std::this_thread::yield();
          }
          // And until the deferred thread has handed it to the sink, so that the ring never runs over in this test.
          ++posted;
          for (;;) {
            {
              std::lock_guard<std::mutex> seen(sink.mutex);
              if (sink.exceptions + sink.dropped >= posted) break;
            }
            std::this_thread::yield();
          }
        }
        (void)lines.raise(7);
      }
    });
  }
  for (std::thread& th : cores) th.join();
  // Let the deferred thread drain, then stop polling.
  for (int i = 0; i < 2000; ++i) {
    {
      std::lock_guard<std::mutex> guard(sink.mutex);
      if (sink.exceptions + sink.dropped >= kThreads * kRounds) break;
    }
    irq.poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  polling.store(false);
  poller.join();
  irq.poll();
  lines.detach(7, &NvEvoIrq::fast_routine, &irq);
  irq.stop();

  std::lock_guard<std::mutex> guard(sink.mutex);
  // Every exception was taken exactly once: none dropped (the device waits for each), none duplicated.
  CHECK(sink.dropped == 0);
  CHECK(sink.exceptions == kThreads * kRounds);
  CHECK(sink.vblanks >= 1 && sink.runs >= 1);
  CHECK(bar.peek(0x61009c) == 0);
  if (g_failed) {
    printf("NvEvoIrqThreadTest: %d failed (runs %u, exceptions %u, dropped %u)\n", g_failed, sink.runs, sink.exceptions, sink.dropped);
    return 1;
  }
  printf("NvEvoIrqThreadTest: all passed\n");
  return 0;
}
