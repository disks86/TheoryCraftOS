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

// Host test of the platform display's device under real threads (tests/HostThreads.cpp): one thread draws, presents (and with it runs the connector
// service every 100 ms of a clock that a third thread moves) and changes modes, as FramebufferGpu's callers do; two more ask the IMonitorSource side
// (connectors, EDID, modes, refresh) at the same time. Checks that every answer is one of the states the device can be in and that the head, the window
// and the output end as the last mode left them. Run also under -fsanitize=thread.
//
// Run: tests/run_host_tests.sh NvTegraDisplayThreadsTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraDisplayBoard.hpp"
#include "FakeNvTegraDisplayOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayDevice.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

int main() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra124);
  CHECK(b.build());
  DmaArena arena(256ull << 20);
  FakeNvTegraOutput dp;
  EdidSpec s;
  s.base = {timing_1080p(), timing_720p()};
  dp.edid = make_edid(s);
  NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
  CHECK(device.add_output(dp) && device.initialize() && device.showing());
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  threads.emplace_back([&] {
    for (uint32_t i = 0; i < 400; ++i) {
      device.fill_rect(i % 600, i % 400, 8, 8, 0x00FF00FF);
      device.present();
      if (i % 40 == 39) CHECK(device.set_mode((i / 40) % 2 == 0 ? 1u : 0u));
    }
    done = true;
  });
  threads.emplace_back([&] {
    while (!done) b.time.advance(NvTegraDisplayDevice::kServiceIntervalUs / 4);
  });
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      uint8_t edid[128];
      MonitorMode modes[8];
      while (!done) {
        ConnectorInfo info;
        CHECK(device.connector_info(0, &info) && info.connected && info.preferred_width == 1920);
        CHECK(device.read_edid(0, ByteView(edid, sizeof(edid))) == 128 && edid[0] == 0 && edid[1] == 0xFF);
        CHECK(device.device_modes(0, modes, 8) == 3 && device.mode_available(0, 1280, 720));
        CHECK(!device.refresh_connectors());
      }
    });
  }
  for (std::thread& t : threads) t.join();
  // 10 mode changes, the last to 1080p (index 0).
  CHECK(device.current_mode() == 0 && device.width() == 1920 && dp.enabled && b.dc[0].enabled() && b.dc[0].window_enabled(0));
  CHECK(b.display.win_active(0, 0x800) == static_cast<uint32_t>(device.framebuffer_address()));
  CHECK(dp.polls > 0);
  device.shutdown();
  CHECK(b.display.clean() && !b.dc[0].enabled());
  if (g_failed) {
    printf("NvTegraDisplayThreadsTest: %d checks failed\n", g_failed.load());
    return 1;
  }
  printf("NvTegraDisplayThreadsTest: all checks passed\n");
  return 0;
}
