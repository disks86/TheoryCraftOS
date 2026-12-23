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

// Vc4DisplayDevice over a scripted IOutputBackend: the first connected monitor shown at its preferred mode, modes from EDID or the output's fallback
// list, set_mode / set_display_mode / set_refresh / apply_layout, a refused configuration restoring the old one, the framebuffer allocated before the
// old one goes (and every allocation failure leaving the old picture), the DMA window check, hotplug through present(), suspend and resume, panic.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeVc4DisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayModes.hpp"

using namespace hardware::vc4_display;
using hardware::ConnectorType;

static int g_failures = 0;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
      ++g_failures;                                                    \
    }                                                                  \
  } while (0)

namespace {

class ScriptedBackend final : public IOutputBackend {
 public:
  struct Out {
    bool connected = false;
    std::vector<uint8_t> edid;
    std::vector<DisplayMode> fallback;
    ConnectorType type = ConnectorType::Hdmi;
    uint32_t max_width = 4096;   // check_mode refuses wider modes
  };
  std::vector<Out> outs;
  uint64_t window_bytes = ~uint64_t{0};   // scanout_address refuses memory at or past this
  uint32_t refuse_applies = 0;            // the next n applies fail
  bool suspend_fails = false, resume_fails = false;
  bool hotplug = false, retrain = false;
  uint32_t housekeeping_calls = 0, applies = 0, disables = 0;
  std::vector<Scanout> shown;

  const char* backend_name() const override { return "scripted"; }
  uint32_t output_count() const override { return static_cast<uint32_t>(outs.size()); }
  ConnectorType output_type(uint32_t output) const override { return outs[output].type; }
  const char* output_name(uint32_t output) const override { return output == 0 ? "HDMI-A-1" : "HDMI-A-2"; }
  bool detect(uint32_t output) override { return outs[output].connected; }
  ConstByteView edid(uint32_t output) const override { return ConstByteView(outs[output].edid.data(), outs[output].edid.size()); }
  ArrayView<const DisplayMode> fallback_modes(uint32_t output) const override {
    return ArrayView<const DisplayMode>(outs[output].fallback.data(), outs[output].fallback.size());
  }
  bool check_mode(uint32_t output, DisplayMode& mode) const override { return mode.hdisplay <= outs[output].max_width; }
  Optional<uint64_t> scanout_address(uint64_t physical, uint64_t bytes) const override {
    if (physical >= window_bytes || bytes > window_bytes - physical) return {};
    return physical | 0xc0000000ull << 32;   // (a marker: the device must hand the plane this, not the CPU address)
  }
  bool apply(ArrayView<const Scanout> scanouts) override {
    ++applies;
    if (refuse_applies) {
      --refuse_applies;
      shown.clear();
      return false;
    }
    shown.assign(scanouts.begin(), scanouts.end());
    return true;
  }
  void disable_all() override {
    ++disables;
    shown.clear();
  }
  void housekeeping() override { ++housekeeping_calls; }
  bool take_hotplug() override {
    const bool h = hotplug;
    hotplug = false;
    return h;
  }
  bool take_retrain() override {
    const bool r = retrain;
    retrain = false;
    return r;
  }
  bool suspend() override { return !suspend_fails; }
  bool resume() override { return !resume_fails; }
  const char* last_error() const override { return "scripted refusal"; }
};

struct Rig {
  drivertest::Vc4LowArena arena;
  drivertest::FakeDriverTime time;
  ScriptedBackend backend;
  Rig(uint32_t outputs = 1) { backend.outs.resize(outputs); }
};

void test_initial_mode() {
  Rig r(2);
  r.backend.outs[1].connected = true;
  r.backend.outs[1].edid = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60});
  {
    Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
    CHECK(device.initialize());
    CHECK(device.primary_output() == 1);
    CHECK(device.active_outputs() == 1);
    CHECK(device.width() == 1920 && device.height() == 1080);
    CHECK(device.mode_count() == 2);
    CHECK(r.backend.shown.size() == 1 && r.backend.shown[0].output == 1);
    const PlaneState& plane = r.backend.shown[0].plane;
    CHECK(plane.pitch[0] == framebuffer_pitch(1920) && plane.pitch[0] % 64 == 0);
    CHECK(plane.address[0] == device.framebuffer_bus_address());
    CHECK((plane.address[0] >> 32) == 0xc0000000ull);   // the backend's bus address
    CHECK(plane.src_w == 1920u << 16 && plane.crtc_w == 1920 && plane.blend == BlendMode::None);
    CHECK(device.framebuffer().size() >= uint64_t{plane.pitch[0]} * 1080);
    hardware::ConnectorInfo info;
    CHECK(device.connector_info(1, &info) && info.connected && info.preferred_width == 1920 && info.type == ConnectorType::Hdmi);
    CHECK(device.connector_info(0, &info) && !info.connected);
    CHECK(!device.connector_info(2, &info));
    uint8_t edid[256];
    CHECK(device.read_edid(1, ByteView(edid, sizeof(edid))) == 128 && edid[1] == 0xff);
    CHECK(device.read_edid(0, ByteView(edid, sizeof(edid))) == 0);
    CHECK(device.read_edid(1, ByteView(edid, 8)) == 8);
    hardware::MonitorMode modes[4];
    CHECK(device.device_modes(1, modes, 4) == 2 && modes[0].preferred && modes[0].refresh_millihz == 60000);
    CHECK(device.mode_available(1, 1280, 720) && !device.mode_available(1, 1024, 768));
    CHECK(device.supports_multiple_displays());
    // Drawing marks lines dirty; present() cleans them (a range inside the buffer) and does the periodic work only after the interval.
    device.fill_rect(10, 10, 100, 2, 0xffffff);
    device.present();
    const uint32_t calls = r.backend.housekeeping_calls;   // (the clock may not start at 0)
    device.present();
    CHECK(r.backend.housekeeping_calls == calls);   // not again before the interval has passed
    r.time.advance(kHousekeepingIntervalUs);
    device.present();
    CHECK(r.backend.housekeeping_calls == calls + 1);
  }
  CHECK(r.backend.disables == 1);   // the destructor turned the output off
  CHECK(r.arena.live() == 0);
}

void test_no_monitor_then_hotplug() {
  Rig r;
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  CHECK(device.initialize());
  CHECK(device.active_outputs() == 0 && device.width() == 0);
  CHECK(!device.set_mode(0) && device.last_error() == DeviceError::NoMode);
  // A monitor without EDID: the fallback list, the largest preferred.
  r.backend.outs[0].connected = true;
  r.backend.outs[0].fallback.assign(hdmi_fallback_modes().begin(), hdmi_fallback_modes().end());
  r.backend.outs[0].max_width = 1280;   // the output refuses 1080p
  r.backend.hotplug = true;
  r.time.advance(kHousekeepingIntervalUs);
  device.present();
  CHECK(device.active_outputs() == 1 && device.width() == 1280 && device.height() == 720);
  CHECK(device.mode_count() == 3);
  // Unplugged: everything off, the framebuffer kept.
  r.backend.outs[0].connected = false;
  CHECK(device.refresh_connectors());
  CHECK(device.active_outputs() == 0 && r.backend.shown.empty());
  CHECK(!device.refresh_connectors());   // nothing changed
  // A retrain request re-applies what is shown.
  r.backend.outs[0].connected = true;
  CHECK(device.refresh_connectors() && device.active_outputs() == 1);
  const uint32_t applies = r.backend.applies;
  r.backend.retrain = true;
  CHECK(!device.refresh_connectors());
  CHECK(r.backend.applies == applies + 1);
}

void test_mode_changes_and_refusal() {
  Rig r;
  r.backend.outs[0].connected = true;
  r.backend.outs[0].edid = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60});
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  CHECK(device.initialize());
  const uint64_t first_bus = device.framebuffer_bus_address();
  CHECK(device.set_mode(1) && device.width() == 1280 && device.current_mode() == 1);
  CHECK(device.framebuffer_bus_address() != 0);
  // Refused: the old configuration is applied again, the old buffer kept.
  const uint64_t bus = device.framebuffer_bus_address();
  r.backend.refuse_applies = 1;
  CHECK(!device.set_mode(0));
  CHECK(device.last_error() == DeviceError::ModeRefused);
  CHECK(device.width() == 1280 && device.framebuffer_bus_address() == bus);
  CHECK(r.backend.shown.size() == 1 && r.backend.shown[0].mode.hdisplay == 1280);
  // Refused twice (the restore too): nothing shown, and the device says so.
  r.backend.refuse_applies = 2;
  CHECK(!device.set_mode(0));
  CHECK(device.active_outputs() == 0);
  CHECK(device.set_mode(0) && device.width() == 1920);
  (void)first_bus;
  // set_display_mode, set_refresh.
  CHECK(device.set_display_mode(0, 1280, 720) && device.width() == 1280);
  CHECK(!device.set_display_mode(0, 800, 600) && device.last_error() == DeviceError::NoMode);
  CHECK(device.set_refresh(0, 60000));
  CHECK(!device.set_refresh(0, 30000) && device.last_error() == DeviceError::NoMode);
  CHECK(!device.set_display_mode(3, 1280, 720));
}

void test_allocation_failures() {
  // Every allocation the mode change makes, failed in turn: the call fails with OutOfMemory and the old picture stays.
  for (uint32_t n = 0; n < 4; ++n) {
    Rig r;
    r.backend.outs[0].connected = true;
    r.backend.outs[0].edid = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60});
    Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
    CHECK(device.initialize());
    const uint64_t bus = device.framebuffer_bus_address();
    r.arena.fail_after(n);
    const bool done = device.set_mode(1);
    r.arena.clear_failures();
    if (!done) {
      CHECK(device.last_error() == DeviceError::OutOfMemory);
      CHECK(device.framebuffer_bus_address() == bus && device.width() == 1920);
      CHECK(r.backend.shown.size() == 1 && r.backend.shown[0].mode.hdisplay == 1920);
    } else {
      CHECK(device.width() == 1280);
    }
  }
  // At start-up: no framebuffer, nothing shown, the error said.
  Rig r;
  r.backend.outs[0].connected = true;
  r.backend.outs[0].edid = drivertest::make_edid({drivertest::k1080p60});
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  r.arena.fail_after(0);
  CHECK(!device.initialize());
  r.arena.clear_failures();
  CHECK(device.last_error() == DeviceError::OutOfMemory && device.active_outputs() == 0 && r.backend.applies == 0);
}

void test_dma_window() {
  Rig r;
  r.backend.outs[0].connected = true;
  r.backend.outs[0].edid = drivertest::make_edid({drivertest::k720p60});
  r.backend.window_bytes = 0x1000;   // nothing the arena hands out is reachable
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  CHECK(!device.initialize());
  CHECK(device.last_error() == DeviceError::OutsideDmaWindow && r.backend.applies == 0);
  CHECK(r.arena.live() == 0);   // the buffer that could not be used was freed
}

void test_layout() {
  Rig r(2);
  for (auto& o : r.backend.outs) {
    o.connected = true;
    o.edid = drivertest::make_edid({drivertest::k1080p60, drivertest::k720p60});
  }
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  CHECK(device.initialize());
  const hardware::ScanoutPlacement side[2] = {{0, 0, 0, 1920, 1080}, {1, 1920, 0, 1280, 720}};
  CHECK(device.apply_layout(side, 2, 3200, 1080));
  CHECK(device.width() == 3200 && device.active_outputs() == 2);
  CHECK(r.backend.shown.size() == 2 && r.backend.shown[1].plane.src_x == 1920u << 16 && r.backend.shown[1].mode.hdisplay == 1280);
  CHECK(r.backend.shown[0].plane.address[0] == r.backend.shown[1].plane.address[0]);   // one framebuffer, two windows into it
  // Overlapping the desktop edge, a connector twice, a missing mode, out-of-range connector: refused, nothing changed.
  const hardware::ScanoutPlacement off[1] = {{0, 2000, 0, 1920, 1080}};
  CHECK(!device.apply_layout(off, 1, 3200, 1080) && device.last_error() == DeviceError::BadLayout);
  const hardware::ScanoutPlacement twice[2] = {{0, 0, 0, 1920, 1080}, {0, 1920, 0, 1280, 720}};
  CHECK(!device.apply_layout(twice, 2, 3200, 1080) && device.last_error() == DeviceError::BadLayout);
  const hardware::ScanoutPlacement odd[1] = {{0, 0, 0, 1024, 768}};
  CHECK(!device.apply_layout(odd, 1, 1024, 768) && device.last_error() == DeviceError::NoMode);
  const hardware::ScanoutPlacement wrong[1] = {{5, 0, 0, 1920, 1080}};
  CHECK(!device.apply_layout(wrong, 1, 1920, 1080));
  CHECK(!device.apply_layout(side, 0, 3200, 1080) && !device.apply_layout(nullptr, 1, 3200, 1080) && !device.apply_layout(side, 2, 0, 0));
  CHECK(device.width() == 3200 && device.active_outputs() == 2);
  // The second monitor unplugged: the first keeps showing its part of the same framebuffer.
  r.backend.outs[1].connected = false;
  CHECK(device.refresh_connectors());
  CHECK(device.active_outputs() == 1 && device.width() == 3200 && r.backend.shown.size() == 1 && r.backend.shown[0].output == 0);
}

void test_suspend_and_panic() {
  Rig r;
  r.backend.outs[0].connected = true;
  r.backend.outs[0].edid = drivertest::make_edid({drivertest::k720p60});
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  CHECK(device.initialize());
  r.backend.suspend_fails = true;
  CHECK(!device.suspend());
  r.backend.suspend_fails = false;
  CHECK(device.suspend() && device.suspend());
  CHECK(!device.refresh_connectors());   // suspended: no detection
  const uint32_t applies = r.backend.applies;
  r.backend.resume_fails = true;
  CHECK(!device.resume());
  r.backend.resume_fails = false;
  CHECK(device.resume());
  CHECK(r.backend.applies == applies + 1 && r.backend.shown.size() == 1);
  // After the resume's apply is refused, nothing is shown.
  CHECK(device.suspend());
  r.backend.refuse_applies = 1;
  CHECK(!device.resume());
  CHECK(device.active_outputs() == 0);
  // A panic: present() takes no lock and does no periodic work.
  const uint32_t calls = r.backend.housekeeping_calls;
  device.take_over_for_panic();
  r.time.advance(kHousekeepingIntervalUs * 2);
  device.present();
  CHECK(r.backend.housekeeping_calls == calls);
}

void test_no_outputs() {
  Rig r(0);
  Vc4DisplayDevice device(r.arena, r.backend, r.time, "vc4");
  CHECK(!device.initialize() && device.last_error() == DeviceError::NoOutputs);
  CHECK(device.mode_count() == 0 && !device.supports_multiple_displays());
  hardware::DisplayMode mode;
  CHECK(!device.mode_info(0, &mode));
  CHECK(std::string(device_error_name(DeviceError::OutsideDmaWindow)).find("reach") != std::string::npos);
}

}  // namespace

int main() {
  test_initial_mode();
  test_no_monitor_then_hotplug();
  test_mode_changes_and_refusal();
  test_allocation_failures();
  test_dma_window();
  test_layout();
  test_suspend_and_panic();
  test_no_outputs();
  if (g_failures) {
    printf("Vc4DisplayDeviceTest: %d failures\n", g_failures);
    return 1;
  }
  printf("Vc4DisplayDeviceTest: all passed\n");
  return 0;
}
