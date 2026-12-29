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

// Host test of the platform display's device (D15; DriverArchitecture.md 4.2) on the display model of tests/FakeNvTegraDisplay.hpp with connectors of
// tests/FakeNvTegraDisplayOutput.hpp: the modes of a monitor (EDID timings the output carries, the fail-safe mode on DP and HDMI), the preferred one
// shown at start (head enabled with the output's clock, the output enabled on it, window A over the framebuffer: the active start address and stride
// in the model), mode changes, a mode that fails (undone, the previous one shown again), a framebuffer that cannot be allocated (nothing changes), every
// mode failing, the IMonitorSource side (connectors, EDID, modes, refresh, choosing the connector), hot unplug and replug through the service, two
// connectors, no EDID, a built-in panel without one, the nvdisplay output LUT (contents, address handed to the output, window ownership), a head that
// cannot be enabled, drawing and present(), suspend and resume, shutdown.
//
// Run: tests/run_host_tests.sh NvTegraDisplayDeviceTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraDisplayBoard.hpp"
#include "FakeNvTegraDisplayOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Err = NvTegraDisplayError;
constexpr uint32_t kWinbufStart = 0x800, kLineStride = 0x70a;

std::vector<uint8_t> monitor_edid() {
  EdidSpec s;
  s.base = {timing_1080p(), timing_720p()};
  return make_edid(s);
}

bool last_call(const FakeNvTegraOutput& o, const std::string& call) { return !o.calls.empty() && o.calls.back() == call; }

void test_legacy() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra124);
  CHECK(b.build());
  DmaArena arena;
  FakeNvTegraOutput dp;
  dp.edid = monitor_edid();
  NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test display");
  CHECK(device.connector_count() == 0 && !device.initialize());   // no connector
  CHECK(device.add_output(dp));
  CHECK(device.initialize() && device.showing() && device.shown_connector() == 0);
  CHECK(!device.add_output(dp));   // after initialize
  CHECK(device.mode_count() == 3 && device.current_mode() == 0 && device.width() == 1920 && device.height() == 1080);
  DisplayMode m;
  CHECK(device.mode_info(1, &m) && m.width == 1280 && m.height == 720);
  CHECK(device.mode_info(2, &m) && m.width == 640 && m.height == 480);
  CHECK(!device.mode_info(3, &m) && !device.mode_info(0, nullptr));
  CHECK(dp.calls.size() == 1 && dp.calls[0] == "enable 1920x1080 head-on" && dp.last_lut == 0 && b.dc[0].enabled());
  CHECK(dp.last_mode.clock_khz == 148500 && dp.last_sink.mode_count == 2);
  CHECK(device.framebuffer_pitch() == 7680 && device.framebuffer_address() != 0 && device.lut_address() == 0);
  CHECK(b.display.win_active(0, kWinbufStart) == static_cast<uint32_t>(device.framebuffer_address()));
  CHECK((b.display.win_active(0, kLineStride) & 0xFFFF) == 7680);
  CHECK(b.dc[0].window_enabled(0));
  // Drawing lands in the framebuffer the window scans out.
  device.fill_rect(10, 20, 4, 2, 0x00336699);
  device.present();
  const uint32_t* pixels = reinterpret_cast<const uint32_t*>(device.framebuffer_address());
  CHECK(pixels[20 * 1920 + 10] == 0x00336699 && pixels[21 * 1920 + 13] == 0x00336699 && pixels[22 * 1920 + 10] == 0);
  // A mode change: everything down, then up in the new mode over a new framebuffer.
  CHECK(device.set_mode(1) && device.current_mode() == 1 && device.width() == 1280 && device.height() == 720);
  CHECK(dp.calls.size() == 3 && dp.calls[1] == "disable" && dp.calls[2] == "enable 1280x720 head-on");
  CHECK(device.framebuffer_pitch() == 5120 && b.display.win_active(0, kWinbufStart) == static_cast<uint32_t>(device.framebuffer_address()));
  CHECK(device.set_mode(1) && dp.calls.size() == 3);   // the same mode: nothing happens
  CHECK(!device.set_mode(3) && device.last_error() == Err::NoMode);
  // A mode the output refuses: undone, and the previous mode shown again on the old framebuffer.
  const uint64_t shown = device.framebuffer_address();
  dp.fail_widths = {640};
  CHECK(!device.set_mode(2) && device.last_error() == Err::Output && device.last_errno() == -5);
  CHECK(device.current_mode() == 1 && device.showing() && device.width() == 1280 && dp.enabled && last_call(dp, "enable 1280x720 head-on"));
  CHECK(device.framebuffer_address() == shown && b.display.win_active(0, kWinbufStart) == static_cast<uint32_t>(shown));
  dp.fail_widths.clear();
  // No memory for the new framebuffer: nothing is taken down.
  const size_t calls = dp.calls.size();
  arena.fail_after(0, true);
  CHECK(!device.set_mode(0) && device.last_error() == Err::OutOfMemory && dp.calls.size() == calls && device.current_mode() == 1 && b.dc[0].enabled());
  arena.clear_failures();
  // IMonitorSource.
  ConnectorInfo info;
  CHECK(device.connector_info(0, &info) && info.connected && info.type == ConnectorType::DisplayPort && strcmp(info.name, "DP-1") == 0);
  CHECK(info.preferred_width == 1920 && info.preferred_height == 1080 && !device.connector_info(1, &info));
  uint8_t edid[256] = {};
  CHECK(device.read_edid(0, ByteView(edid, sizeof(edid))) == 128 && memcmp(edid, dp.edid.data(), 128) == 0);
  CHECK(device.read_edid(0, ByteView(edid, 16)) == 16 && device.read_edid(1, ByteView(edid, 16)) == 0);
  MonitorMode modes[8];
  CHECK(device.device_modes(0, modes, 8) == 3 && modes[0].preferred && modes[0].refresh_millihz == 60000 && !modes[2].preferred);
  CHECK(modes[2].width == 640 && modes[2].refresh_millihz == 59940 && device.device_modes(0, modes, 1) == 1 && device.device_modes(2, modes, 8) == 0);
  CHECK(device.mode_available(0, 1280, 720) && !device.mode_available(0, 800, 600) && !device.mode_available(1, 1280, 720));
  CHECK(device.set_display_mode(0, 1920, 1080) && device.current_mode() == 0 && device.width() == 1920);
  CHECK(!device.set_display_mode(0, 800, 600) && device.last_error() == Err::NoMode && !device.set_display_mode(1, 1920, 1080));
  CHECK(device.can_set_refresh(0) && !device.can_set_refresh(1));
  CHECK(device.set_refresh(0, 60000) && !device.set_refresh(0, 50000) && device.last_error() == Err::NoMode);
  CHECK(device.monitor_source() == &device && !device.supports_multiple_displays());
  // Unplugged: the output, window and head go down; the connector is empty.
  dp.connected = false;
  CHECK(device.refresh_connectors() && !device.showing() && !dp.enabled && !b.dc[0].enabled() && !b.dc[0].window_enabled(0));
  CHECK(device.connector_info(0, &info) && !info.connected && device.read_edid(0, ByteView(edid, 16)) == 0 && device.mode_count() == 0);
  CHECK(!device.set_mode(0) && device.last_error() == Err::NotConnected);
  CHECK(!device.refresh_connectors());   // nothing new
  // Plugged in again: the service (every 100 ms from present()) reads the EDID again and shows the preferred mode.
  dp.connected = true;
  device.present();
  CHECK(!device.showing());   // less than 100 ms since the last look
  b.time.advance(NvTegraDisplayDevice::kServiceIntervalUs);
  const int polls = dp.polls;
  device.present();
  CHECK(device.showing() && device.width() == 1920 && dp.polls == polls + 1 && dp.edid_reads == 2 && dp.enabled);
  // Suspended: the service leaves the hardware alone and mode changes are refused.
  device.suspend();
  CHECK(!device.set_mode(1) && !device.refresh_connectors());
  b.time.advance(NvTegraDisplayDevice::kServiceIntervalUs);
  device.present();
  CHECK(dp.polls == polls + 1);
  device.resume();
  CHECK(device.set_mode(1) && device.width() == 1280);
  device.shutdown();
  CHECK(!dp.enabled && !b.dc[0].enabled() && !device.showing() && device.width() == 0);
  device.shutdown();
  CHECK(b.display.clean());
}

void test_without_edid() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra210);
  CHECK(b.build());
  DmaArena arena;
  // A DP monitor whose EDID cannot be read: the fail-safe mode only, 8 bpc.
  FakeNvTegraOutput dp;
  dp.edid_ok = false;
  {
    NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
    CHECK(device.add_output(dp) && device.initialize() && device.mode_count() == 1 && device.width() == 640 && dp.last_sink.bpc == 8);
  }
  CHECK(!dp.enabled && !b.dc[0].enabled());   // the destructor shut it down
  // A built-in panel without an EDID has no mode at all: connected, but nothing to show.
  FakeNvTegraOutput panel("eDP-1", ConnectorType::Internal);
  panel.edid_ok = false;
  panel.failsafe = false;
  {
    NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
    CHECK(device.add_output(panel) && !device.initialize() && !device.showing() && panel.calls.empty());
  }
  // Nothing connected at start: initialize succeeds, the monitor is shown when it appears.
  FakeNvTegraOutput later;
  later.edid = monitor_edid();
  later.connected = false;
  NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
  CHECK(device.add_output(later) && device.initialize() && !device.showing() && later.edid_reads == 0);
  later.connected = true;
  CHECK(device.refresh_connectors() && device.showing() && device.width() == 1920);
  // A limit of the output: modes above it are not offered.
  device.shutdown();
  later.max_clock_khz = 100000;
  CHECK(device.initialize() && device.mode_count() == 2 && device.width() == 1280);
  CHECK(b.display.clean());
}

void test_failures() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra124);
  CHECK(b.build());
  DmaArena arena;
  // Every mode fails: initialize fails, nothing stays enabled; every mode was tried, the preferred first.
  FakeNvTegraOutput dp;
  dp.edid = monitor_edid();
  dp.enable_result = -110;
  {
    NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
    CHECK(device.add_output(dp) && !device.initialize() && device.last_error() == Err::Output && device.last_errno() == -110);
    CHECK(dp.calls.size() == 3 && dp.calls[0] == "enable 1920x1080 head-on" && dp.calls[1] == "enable 1280x720 head-on" && dp.calls[2] == "enable 640x480 head-on");
    CHECK(!device.showing() && !b.dc[0].enabled());
  }
  // The head cannot be enabled (its clock refused): the output is never asked.
  FakeNvTegraOutput other;
  other.edid = monitor_edid();
  b.resources.fail("clock_enable", "dc", driver::ResourceStatus::Failed, false);
  {
    NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
    CHECK(device.add_output(other) && !device.initialize() && device.last_error() == Err::Head && other.calls.empty());
  }
  b.resources.clear_failures();
  // No framebuffer can be allocated for any mode: the output is never asked.
  FakeNvTegraOutput third;
  third.edid = monitor_edid();
  arena.fail_after(0, true);
  {
    NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
    CHECK(device.add_output(third) && !device.initialize() && device.last_error() == Err::OutOfMemory && third.calls.empty());
  }
  arena.clear_failures();
  CHECK(b.display.clean());
}

void test_two_connectors() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra210);
  CHECK(b.build());
  DmaArena arena;
  FakeNvTegraOutput edp("eDP-1", ConnectorType::Internal), hdmi("HDMI-1", ConnectorType::Hdmi);
  EdidSpec panel;
  panel.base = {timing_1080p()};
  edp.edid = make_edid(panel);
  edp.failsafe = false;
  hdmi.edid = monitor_edid();
  hdmi.dc = NvTegraDcOutput::Hdmi;
  NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
  CHECK(device.add_output(edp) && device.add_output(hdmi) && device.initialize() && device.shown_connector() == 0 && device.mode_count() == 1);
  CHECK(edp.enabled && !hdmi.enabled && hdmi.edid_reads == 1);
  ConnectorInfo info;
  CHECK(device.connector_info(1, &info) && info.connected && info.type == ConnectorType::Hdmi && strcmp(info.name, "HDMI-1") == 0);
  // The HDMI monitor instead: the panel goes down first.
  CHECK(device.set_display_mode(1, 1280, 720) && device.shown_connector() == 1 && !edp.enabled && hdmi.enabled && device.width() == 1280);
  CHECK(last_call(edp, "disable") && last_call(hdmi, "enable 1280x720 head-on"));
  CHECK(device.mode_count() == 3);
  // The HDMI monitor is pulled out: the panel is shown again.
  hdmi.connected = false;
  CHECK(device.refresh_connectors() && device.shown_connector() == 0 && edp.enabled && !hdmi.enabled && device.width() == 1920);
  CHECK(b.display.clean());
}

void test_nvdisplay() {
  FakeNvTegraDisplayBoard b(NvTegraSoc::Tegra186);
  CHECK(b.build());
  DmaArena arena;
  FakeNvTegraOutput dp;
  dp.edid = monitor_edid();
  NvTegraDisplayDevice device(arena, b.time, b.dc[0], "test");
  CHECK(device.add_output(dp) && device.initialize() && device.showing());
  CHECK(device.lut_address() != 0 && dp.last_lut == device.lut_address());
  const uint64_t* lut = reinterpret_cast<const uint64_t*>(device.lut_address());
  const uint64_t v0 = tables::kDefaultOutputLut[0], v1024 = tables::kDefaultOutputLut[1024];
  CHECK(lut[0] == (v0 << 32 | v0 << 16 | v0) && lut[1024] == (v1024 << 32 | v1024 << 16 | v1024));
  CHECK(b.display.owner(0) == 0 && b.display.win_active(0, kWinbufStart) == static_cast<uint32_t>(device.framebuffer_address()));
  // LUT memory refused: initialize fails before anything is touched.
  arena.fail_after(0, true);
  FakeNvTegraOutput other;
  other.edid = monitor_edid();
  {
    NvTegraDisplayDevice second(arena, b.time, b.dc[1], "test");
    CHECK(second.add_output(other) && !second.initialize() && second.last_error() == Err::OutOfMemory && other.calls.empty());
  }
  arena.clear_failures();
  device.shutdown();
  CHECK(b.display.owner(0) == 0xF && !b.dc[0].enabled());
  CHECK(b.display.clean());
}

}  // namespace

int main() {
  test_legacy();
  test_without_edid();
  test_failures();
  test_two_connectors();
  test_nvdisplay();
  if (g_failed) {
    printf("NvTegraDisplayDeviceTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDisplayDeviceTest: all checks passed\n");
  return 0;
}
