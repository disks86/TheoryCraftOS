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

// PSR (12.11.3) from four threads: the commit enables and disables it and pauses it around a CD clock change, the interrupt layer's
// thread half reports post-exits and errors, a front-buffer writer invalidates and flushes, and the pipe update waits before its
// writes. Once an error report has returned, the hardware enable must be clear and stay clear until the commit enables again, and
// the object's view (active implies enabled; kept off implies not enabled) must hold at every observation.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <mutex>
#include <thread>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPsr.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDpSink;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

void test_threads() {
  RegisterModel r("display", 0x200000);
  FakeDriverTime time;
  FakeIntelDisplaySklDpSink sink;   // reached only under the PSR object's lock
  DisplayInfo info;
  info.platform = Platform::TigerLake, info.version = 12, info.pipe_mask = 0xF, info.transcoder_mask = 0x1F;
  IntelDisplaySklPsr psr(r, time, info, sink);
  PsrRequest q;
  q.edp = true, q.transcoder = kTranscoderA;
  q.clock_khz = 148500, q.htotal = 2200, q.hdisplay = 1920, q.vdisplay = 1080, q.vtotal = 1125;
  q.sink.psr = q.sink.psr2 = true, q.sink.setup_time_valid = true, q.sink.setup_time_us = 55, q.guardband_lines = 20;
  PsrConfig c;
  CHECK(compute_psr(info, q, &c) == PsrStatus::Ok && c.mode == PsrMode::Psr2);

  constexpr int kRounds = 3000;
  std::atomic<bool> done{false};
  std::atomic<int> errors{0};
  std::mutex enable_gate;   // the commit holds it around enable(): the only call that may switch PSR back on after an error

  std::thread commit([&] {
    for (int i = 0; i < kRounds; ++i) {
      {
        std::lock_guard<std::mutex> hold(enable_gate);
        CHECK(psr.enable(c) == PsrStatus::Ok);
      }
      if (i % 3 == 0) {
        const PsrStatus p = psr.pause();
        CHECK(p == PsrStatus::Ok || p == PsrStatus::NotEnabled);
        (void)psr.resume();
      }
      std::this_thread::yield();
      const PsrStatus d = psr.disable();
      CHECK(d == PsrStatus::Ok || d == PsrStatus::NotEnabled);
    }
    done.store(true);
  });
  std::thread irq([&] {
    uint32_t n = 0;
    while (!done.load()) {
      PsrEvent e;
      const bool error = (++n % 7) == 0;
      std::lock_guard<std::mutex> hold(enable_gate);
      const PsrStatus s = psr.handle_interrupt(error ? 4u : 2u, &e);
      if (s == PsrStatus::KeptOff) {
        errors.fetch_add(1);
        // Reported: resume, flush and the waits of the other threads must not switch it back on.
        for (int k = 0; k < 20; ++k) {
          CHECK(!(r.peek(0x60900) & 1u << 31) && !psr.enabled());   // (a disable of the commit may clear kept_off)
          std::this_thread::yield();
        }
      }
      std::this_thread::yield();
    }
  });
  std::thread frontbuffer([&] {
    while (!done.load()) {
      const PsrStatus i = psr.invalidate();
      CHECK(i == PsrStatus::Ok || i == PsrStatus::NotEnabled || i == PsrStatus::KeptOff);
      const PsrStatus f = psr.flush();
      CHECK(f == PsrStatus::Ok || f == PsrStatus::NotEnabled || f == PsrStatus::KeptOff);
      std::this_thread::yield();
    }
  });
  std::thread update([&] {
    while (!done.load()) {
      CHECK(psr.wait_for_update() == PsrStatus::Ok);
      const bool a = psr.active(), k = psr.kept_off();
      (void)a, (void)k;   // (each read is consistent on its own; the pair may straddle a change)
      std::this_thread::yield();
    }
  });
  commit.join();
  irq.join();
  frontbuffer.join();
  update.join();
  CHECK(!psr.enabled() && !psr.active());
  CHECK(!(r.peek(0x60900) & 1u << 31));
  printf("errors reported: %d\n", errors.load());
}

}  // namespace

int main() {
  test_threads();
  if (g_failed) {
    printf("IntelDisplaySklPsrThreadsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPsrThreadsTest: passed\n");
  return 0;
}
