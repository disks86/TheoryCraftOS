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

// The display device with more than one monitor at a time (IMonitorSource::apply_layout; DisplayLegacy.md sections 5.2, 9, 12.1 to
// 12.4): on G45 a VGA and an HDMI monitor side by side in one picture (pipe A and pipe B, each primary plane on the shared scan-out at
// its rectangle's offset through DSPLINOFF/DSPTILEOFF with the picture's stride), the picture's size in the mode list, a refresh or a
// suspend that keeps both monitors, back to one monitor with set_display_mode; on Haswell two DisplayPort sinks (DSPOFFSET), and a
// layout whose second sink never trains, after which the monitor shown before is lit again as it was; and every refusal before a
// write: no placements, more monitors than pipes, a connector twice, a rectangle outside the picture or of a size the monitor lacks, a
// monitor that is not there, scan-out memory too small for the picture; and two threads, one changing the layout and probing the
// connectors while the other reads the connectors and modes.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <thread>
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

intel_display_legacy::DisplayMode xga() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 65000;
  m.hdisplay = 1024;
  m.hsync_start = 1048;
  m.hsync_end = 1184;
  m.htotal = 1344;
  m.vdisplay = 768;
  m.vsync_start = 771;
  m.vsync_end = 777;
  m.vtotal = 806;
  return m;
}

intel_display_legacy::DisplayMode hd() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.hsync_start = 2008;
  m.hsync_end = 2052;
  m.htotal = 2200;
  m.vdisplay = 1080;
  m.vsync_start = 1084;
  m.vsync_end = 1089;
  m.vtotal = 1125;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

constexpr uint8_t kPinVga = 2, kPinHdmiB = 5;

int32_t connector_named(IntelDisplayLegacyDisplayDevice& d, const char* name) {
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (!d.connector_info(i, &info)) continue;
    bool same = true;
    for (uint32_t k = 0; name[k] != 0 || info.name[k] != 0; ++k) {
      if (name[k] != info.name[k]) {
        same = false;
        break;
      }
    }
    if (same) return static_cast<int32_t>(i);
  }
  return -1;
}

void dump(const char* what, IntelDisplayLegacyDisplayDevice& d) {
  printf("%s: %s engine %s mode set %s plan %s\n", what, legacy_display_error_name(d.last_error()), display_status_name(d.engine_status()),
         display_status_name(d.mode_set_status()), pipe_plan_check_name(d.plan_check()));
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (d.connector_info(i, &info)) printf("  connector %s connected %d preferred %ux%u\n", info.name, info.connected, info.preferred_width, info.preferred_height);
  }
}

bool lit(FakeDisplayMachine& m, uint8_t transcoder) { return (m.transconf(transcoder) & reg::kTransconfEnable) != 0; }

}  // namespace

static void test_g45_side_by_side() {
  FakeDisplayMachine m(Platform::G45);
  m.strap_g4x_hdmi(1);
  m.plug(kPinVga, machine_edid(xga(), false));
  m.plug(kPinHdmiB, machine_edid(hd(), true));
  m.host.memory.resize(2944u * 4u * 1080u);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  const bool ok = device->initialize();
  if (!ok) dump("g45", *device);
  CHECK(ok);
  CHECK(device->supports_multiple_displays());
  const int32_t vga = connector_named(*device, "VGA-1");
  const int32_t hdmi = connector_named(*device, "HDMI-1");
  CHECK(vga >= 0 && hdmi >= 0);
  CHECK(device->displays_lit() == 1 && lit(m, 0) && !lit(m, 1));

  // HDMI on the left (1920x1080 at 0,0), VGA on the right (1024x768 at 1920,0): one 2944x1080 picture.
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(hdmi), 0, 0, 1920, 1080}, {static_cast<uint32_t>(vga), 1920, 0, 1024, 768}};
  const bool applied = device->apply_layout(layout, 2, 2944, 1080);
  if (!applied) dump("g45 layout", *device);
  CHECK(applied);
  CHECK(device->displays_lit() == 2 && lit(m, 0) && lit(m, 1));
  CHECK(device->width() == 2944 && device->height() == 1080);
  CHECK(device->primary_connector() == static_cast<uint32_t>(hdmi));
  const Optional<uint32_t> on_a = device->pipe_connector(0), on_b = device->pipe_connector(1);
  CHECK(on_a.has_value() && on_a.value() == static_cast<uint32_t>(hdmi));
  CHECK(on_b.has_value() && on_b.value() == static_cast<uint32_t>(vga));
  CHECK(device->pipe_x(1) == 1920 && device->pipe_y(1) == 0);
  // Both planes fetch the one scan-out with the picture's stride (2944 * 4 = 11776, a multiple of 64); plane B starts 1920 pixels in.
  CHECK(m.plane_surface(0) == m.host.ggtt && m.plane_surface(1) == m.host.ggtt);
  CHECK(m.plane_stride(0) == 11776 && m.plane_stride(1) == 11776);
  CHECK(m.rig.mmio.peek(0x70184) == 0 && m.rig.mmio.peek(0x701A4) == 0);                         // DSPALINOFF, DSPATILEOFF
  CHECK(m.rig.mmio.peek(0x71184) == 1920u * 4u && m.rig.mmio.peek(0x711A4) == 1920u);             // DSPBLINOFF, DSPBTILEOFF (y << 16 | x)
  CHECK(m.pipe_source(0) == ((1919u << 16) | 1079u) && m.pipe_source(1) == ((1023u << 16) | 767u));
  CHECK((m.rig.mmio.peek(0x61140) & reg::kSdvoEnable) != 0 && (m.rig.mmio.peek(0x61100) & (1u << 31)) != 0);   // HDMI B and the DAC
  // The DAC is on pipe B (ADPA pipe select bit 30), the HDMI port on pipe A (bit 30 clear).
  CHECK((m.rig.mmio.peek(0x61100) & (1u << 30)) != 0 && (m.rig.mmio.peek(0x61140) & (1u << 30)) == 0);
  // The picture's size is a mode of its own, and the current one.
  hardware::DisplayMode current{};
  CHECK(device->mode_info(device->current_mode(), &current) && current.width == 2944 && current.height == 1080);
  CHECK(device->set_mode(device->current_mode()) && device->displays_lit() == 2);

  // A suspend and resume keep both monitors (15.7).
  CHECK(device->suspend() == DisplayStatus::Ok);
  CHECK(!lit(m, 0) && !lit(m, 1));
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK(lit(m, 0) && lit(m, 1) && device->displays_lit() == 2);
  CHECK(m.rig.mmio.peek(0x71184) == 1920u * 4u);

  // A refused layout changes nothing.
  const size_t writes = m.rig.mmio.writes().size();
  CHECK(!device->apply_layout(nullptr, 2, 2944, 1080));
  CHECK(!device->apply_layout(layout, 0, 2944, 1080));
  const ScanoutPlacement three[3] = {layout[0], layout[1], {static_cast<uint32_t>(vga), 0, 0, 1024, 768}};
  CHECK(!device->apply_layout(three, 3, 2944, 1080) && device->last_error() == LegacyDisplayError::NoMode);   // two pipes only
  const ScanoutPlacement twice[2] = {layout[1], {static_cast<uint32_t>(vga), 0, 0, 1024, 768}};
  CHECK(!device->apply_layout(twice, 2, 2944, 1080));
  const ScanoutPlacement outside[2] = {layout[0], {static_cast<uint32_t>(vga), 1921, 0, 1024, 768}};
  CHECK(!device->apply_layout(outside, 2, 2944, 1080) && device->last_error() == LegacyDisplayError::NoMode);
  const ScanoutPlacement huge[1] = {{static_cast<uint32_t>(vga), 0xFFFFFFF0u, 0, 1024, 768}};
  CHECK(!device->apply_layout(huge, 1, 2944, 1080));
  const ScanoutPlacement no_size[2] = {layout[0], {static_cast<uint32_t>(vga), 1920, 0, 800, 600}};
  CHECK(!device->apply_layout(no_size, 2, 2944, 1080) && device->last_error() == LegacyDisplayError::NoMode);
  const ScanoutPlacement nobody[1] = {{99, 0, 0, 1024, 768}};
  CHECK(!device->apply_layout(nobody, 1, 1024, 768) && device->last_error() == LegacyDisplayError::NoDisplay);
  CHECK(!device->apply_layout(layout, 2, 0, 1080));
  // The scan-out memory holds 2944 x 1080 only: a taller picture is refused before anything goes dark.
  const ScanoutPlacement tall[2] = {layout[0], {static_cast<uint32_t>(vga), 1920, 1080, 1024, 768}};
  CHECK(!device->apply_layout(tall, 2, 2944, 1848) && device->last_error() == LegacyDisplayError::NoScanout);
  CHECK(m.rig.mmio.writes().size() == writes);
  CHECK(device->displays_lit() == 2 && device->width() == 2944);

  // Stacked: VGA above HDMI (the rectangles' corners in both registers), the primary now VGA.
  m.host.memory.resize(1920u * 4u * (768u + 1080u));
  const ScanoutPlacement stacked[2] = {{static_cast<uint32_t>(vga), 0, 0, 1024, 768}, {static_cast<uint32_t>(hdmi), 0, 768, 1920, 1080}};
  CHECK(device->apply_layout(stacked, 2, 1920, 1848));
  CHECK(device->primary_connector() == static_cast<uint32_t>(vga) && device->width() == 1920 && device->height() == 1848);
  const Optional<uint8_t> hdmi_pipe = [&]() -> Optional<uint8_t> {
    for (uint8_t p = 0; p < 2; ++p) {
      const Optional<uint32_t> k = device->pipe_connector(p);
      if (k.has_value() && k.value() == static_cast<uint32_t>(hdmi)) return p;
    }
    return {};
  }();
  CHECK(hdmi_pipe.has_value());
  if (hdmi_pipe.has_value()) {
    const uint64_t plane = 0x1000u * hdmi_pipe.value();
    CHECK(m.rig.mmio.peek(0x70184 + plane) == 768u * 7680u && m.rig.mmio.peek(0x701A4 + plane) == (768u << 16));
    CHECK(m.plane_stride(hdmi_pipe.value()) == 7680);
  }

  // One monitor again: set_display_mode shows the HDMI monitor alone, pipe B goes dark.
  CHECK(device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080));
  CHECK(device->displays_lit() == 1 && device->width() == 1920 && device->height() == 1080);
  CHECK(lit(m, 0) && !lit(m, 1));
  CHECK(m.plane_stride(0) == 7680 && m.rig.mmio.peek(0x70184) == 0);
  CHECK(m.rig.mmio.violations().empty());
}

// Two threads on one device: one changes the layout and probes the connectors again, the other reads the connectors, their modes and
// the mode list the whole time (the readers take the device's lock: refresh_connectors() rewrites the connectors).
static void test_g45_threads() {
  FakeDisplayMachine m(Platform::G45);
  m.strap_g4x_hdmi(1);
  m.plug(kPinVga, machine_edid(xga(), false));
  m.plug(kPinHdmiB, machine_edid(hd(), true));
  m.host.memory.resize(2944u * 4u * 1080u);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  CHECK(device->initialize());
  const int32_t vga = connector_named(*device, "VGA-1");
  const int32_t hdmi = connector_named(*device, "HDMI-1");
  CHECK(vga >= 0 && hdmi >= 0);
  if (vga < 0 || hdmi < 0) return;
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(hdmi), 0, 0, 1920, 1080}, {static_cast<uint32_t>(vga), 1920, 0, 1024, 768}};
  bool done = false;
  int writer_failures = 0, reader_failures = 0;
  std::thread writer([&] {
    for (int i = 0; i < 6; ++i) {
      writer_failures += !device->apply_layout(layout, 2, 2944, 1080);
      (void)device->refresh_connectors();
      writer_failures += !device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080);
    }
    __atomic_store_n(&done, true, __ATOMIC_RELEASE);
  });
  std::thread reader([&] {
    while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
      for (uint32_t k = 0; k < device->connector_count(); ++k) {
        ConnectorInfo info;
        MonitorMode modes[16];
        reader_failures += !device->connector_info(k, &info);
        const uint32_t n = device->device_modes(k, modes, 16);
        // A connected monitor's mode list is never seen half-written: its preferred size is one of its modes.
        bool preferred_listed = !info.connected || n == 0;
        for (uint32_t i = 0; i < n; ++i) preferred_listed |= modes[i].width == info.preferred_width && modes[i].height == info.preferred_height;
        reader_failures += !preferred_listed;
        (void)device->mode_available(k, 1024, 768);
        (void)device->can_set_refresh(k);
      }
      hardware::DisplayMode mode{};
      (void)device->mode_info(0, &mode);
    }
  });
  writer.join();
  reader.join();
  CHECK(writer_failures == 0 && reader_failures == 0);
  CHECK(device->displays_lit() == 1 && lit(m, 0) && !lit(m, 1));
  CHECK(m.rig.mmio.violations().empty());
}

static void test_hsw_two_dp() {
  FakeDisplayMachine m(Platform::Haswell, Pch::LynxPointH);
  m.strap_ddi(true, true, false, false);
  m.attach_dp(1, 4, machine_edid(hd(), false));
  m.attach_dp(2, 4, machine_edid(xga(), false));
  m.host.memory.resize(2944u * 4u * 1080u);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  const bool ok = device->initialize();
  if (!ok) dump("hsw", *device);
  CHECK(ok);
  const int32_t dp1 = connector_named(*device, "DP-1"), dp2 = connector_named(*device, "DP-2");
  CHECK(dp1 >= 0 && dp2 >= 0);
  CHECK(device->connected(static_cast<uint32_t>(dp1)) && device->connected(static_cast<uint32_t>(dp2)));
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(dp1), 0, 0, 1920, 1080}, {static_cast<uint32_t>(dp2), 1920, 312, 1024, 768}};
  const bool applied = device->apply_layout(layout, 2, 2944, 1080);
  if (!applied) dump("hsw layout", *device);
  CHECK(applied);
  CHECK(lit(m, 0) && lit(m, 1) && !lit(m, 2));
  CHECK((m.rig.mmio.peek(0x64100) & reg::kDdiBufCtlEnable) != 0 && (m.rig.mmio.peek(0x64200) & reg::kDdiBufCtlEnable) != 0);
  CHECK(m.plane_stride(0) == 11776 && m.plane_stride(1) == 11776);
  CHECK(m.rig.mmio.peek(0x701A4) == 0 && m.rig.mmio.peek(0x711A4) == ((312u << 16) | 1920u));   // DSPOFFSET y << 16 | x
  CHECK(m.plane_surface(0) == m.host.ggtt && m.plane_surface(1) == m.host.ggtt);
  // The second monitor has one timing at its size: no refresh to choose.
  CHECK(!device->can_set_refresh(static_cast<uint32_t>(dp2)));
  CHECK(m.rig.mmio.violations().empty());
}

static void test_hsw_layout_rolls_back() {
  FakeDisplayMachine m(Platform::Haswell, Pch::LynxPointH);
  m.strap_ddi(true, true, false, false);
  m.attach_dp(1, 4, machine_edid(hd(), false));
  FakeAuxSink& bad = m.attach_dp(2, 4, machine_edid(xga(), false));
  m.host.memory.resize(2944u * 4u * 1080u);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  CHECK(device->initialize());
  const int32_t dp1 = connector_named(*device, "DP-1"), dp2 = connector_named(*device, "DP-2");
  CHECK(dp1 >= 0 && dp2 >= 0 && device->primary_connector() == static_cast<uint32_t>(dp1));
  bad.set_dpcd(0x202, {0x00, 0x00, 0x00});   // the second sink stops training
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(dp1), 0, 0, 1920, 1080}, {static_cast<uint32_t>(dp2), 1920, 0, 1024, 768}};
  CHECK(!device->apply_layout(layout, 2, 2944, 1080));
  CHECK(device->last_error() == LegacyDisplayError::ModeSet && device->mode_set_status() == DisplayStatus::LinkFailed);
  // What was shown before is back: DP-1 alone at 1920x1080 on pipe A, DDI C off.
  CHECK(device->displays_lit() == 1 && lit(m, 0) && !lit(m, 1));
  CHECK(device->width() == 1920 && device->height() == 1080 && m.plane_stride(0) == 7680);
  CHECK((m.rig.mmio.peek(0x64200) & reg::kDdiBufCtlEnable) == 0 && (m.rig.mmio.peek(0x64100) & reg::kDdiBufCtlEnable) != 0);
  const Optional<uint32_t> shown = device->pipe_connector(0);
  CHECK(shown.has_value() && shown.value() == static_cast<uint32_t>(dp1));
}

int main() {
  test_g45_side_by_side();
  test_g45_threads();
  test_hsw_two_dp();
  test_hsw_layout_rolls_back();
  if (g_failed) {
    printf("IntelDisplayLegacyDisplayDeviceLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDisplayDeviceLayoutTest: all passed\n");
  return 0;
}
