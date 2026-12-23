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

// Host test of the display heads from several threads at once (Tegra.md 7.2, 7.3, 16): on Tegra186 each of three threads enables its head, takes a
// window of another head's group (so every head powers another one, crossing the head, head-power and hub locks in the documented order), programs and
// releases it, and disables the head; head 0 also contends with head 1 for window 4 (won, or refused with EBUSY); a fourth thread raises the heads'
// interrupt lines meanwhile. Nothing deadlocks, the model sees no access to an unpowered head or a group in reset, and everything is off at the end. On
// Tegra20 two threads drive the coupled DC0 and DC1. Real threads (tests/HostThreads.cpp).
//
// Run: tests/run_host_tests.sh NvTegraDcThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNvTegraDisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

NvTegraPlane plane(uint32_t w, uint32_t h) {
  NvTegraPlane p;
  p.fourcc = tables::fourcc::kXrgb8888;
  p.address[0] = 0x80000000;
  p.pitch[0] = w * 4;
  p.src_w = p.dst_w = w;
  p.src_h = p.dst_h = h;
  return p;
}

NvTegraDcClock clock() {
  NvTegraDcClock c;
  c.dc_hz = 148500000;
  return c;
}

void test_nvdisplay() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra186);
  CHECK(b.build());
  constexpr int kRounds = 60;
  // Head t takes a window of the group the next head powers (kWindowGroupHead: windows 0, 1-2, 3-5 for heads 0, 1, 2).
  const uint32_t window_of[3] = {2, 4, 0};
  std::atomic<int> programmed{0}, busy{0}, stray{0}, contender_won{0}, contender_busy{0};
  std::atomic<bool> stop{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 3; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        if (b.dc[t].enable(mode_1080p(), clock(), NvTegraDcOutput::Sor) != 0) {
          ++stray;
          continue;
        }
        const int e = b.dc[t].set_window(window_of[t], plane(640, 480));
        if (e == 0) ++programmed;
        else if (e == uapi_err::kEbusy) ++busy;
        else ++stray;
        b.dc[t].set_vblank_events(i & 1);
        if (t == 0) {   // head 0 wants head 1's window 4 too: it wins it or is told the window is busy
          const int c = b.dc[0].set_window(4, plane(320, 240));
          if (c == 0) {
            ++contender_won;
            if (b.dc[0].disable_window(4) != 0) ++stray;
          } else if (c == uapi_err::kEbusy) {
            ++contender_busy;
          } else {
            ++stray;
          }
        }
        if (b.dc[t].disable_window(window_of[t]) != 0) ++stray;
        if (b.dc[t].disable() != 0) ++stray;
      }
    });
  }
  // Interrupts while the heads come and go: a routine runs only while it is attached, and so only on a powered head.
  threads.emplace_back([&] {
    while (!stop.load()) {
      for (uint32_t h = 0; h < 3; ++h) {
        if (b.dc[h].enabled()) (void)b.display.raise(h, 0x4 | 0x2);
        (void)b.lines.raise(FakeNvTegraDisplayBoard::kLine + h);
      }
      std::this_thread::yield();
    }
  });
  for (uint32_t t = 0; t < 3; ++t) threads[t].join();
  stop = true;
  for (size_t t = 3; t < threads.size(); ++t) threads[t].join();
  CHECK(stray.load() == 0);
  CHECK(programmed.load() + busy.load() == 3 * kRounds && programmed.load() > 0 && contender_won.load() + contender_busy.load() == kRounds);
  printf("nvdisplay: %d programmed, %d busy; head 0 on window 4: %d won, %d busy\n", programmed.load(), busy.load(), contender_won.load(), contender_busy.load());
  CHECK(b.display.violation_count() == 0);
  if (b.display.violation_count()) printf("first violation: %s\n", b.display.violations[0].c_str());
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0 && !b.hub.powered());
  for (uint32_t w = 0; w < 6; ++w) CHECK(b.display.owner(w) == 0xF && b.hub.owner(w) == kWindowUnowned && b.display.group_reset(w) && b.hub.group_users(w) == 0);
  CHECK(b.lines.total_attached() == 0);
}

void test_coupled() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra20);
  CHECK(b.build());
  constexpr int kRounds = 100;
  std::atomic<int> stray{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        if (b.dc[t].enable(mode_1080p(), clock(), NvTegraDcOutput::Rgb) != 0) {
          ++stray;
          continue;
        }
        if (b.dc[t].set_window(1, plane(800, 600)) != 0) ++stray;
        if (b.dc[t].disable() != 0) ++stray;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(stray.load() == 0 && b.display.violation_count() == 0);
  CHECK(!b.dc[0].powered() && !b.dc[1].powered() && b.resources.all_off() && b.resources.unbalanced == 0);
}

}  // namespace

int main() {
  test_nvdisplay();
  test_coupled();
  if (g_failed.load()) {
    printf("NvTegraDcThreadsTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraDcThreadsTest: all passed\n");
  return 0;
}
