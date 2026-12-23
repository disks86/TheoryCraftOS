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

// The display device end to end (DisplayLegacy.md section 7.1 with 7.8, 8, 9, 12, 14, 15.7) on the device model of
// FakeIntelDisplayLegacyMachine.hpp: G45 with a VGA and an HDMI monitor on their DDC pins (EDID over GMBUS, the CRT force detect,
// the AVI infoframe of an HDMI sink), the first mode, the mode list, set_mode, moving the picture to another connector, polling for an
// unplugged monitor, suspend and resume, the fastboot takeover of the pipe a previous driver lit; Ivy Bridge mobile with an eDP panel on
// the CPU port A (DPCD and EDID over AUX, the panel power sequencer, the backlight) and an HDMI port; Haswell with a DisplayPort sink on
// DDI B; the panel brightness through the PWM (Ivy Bridge eDP, GM45 LVDS) and the DPCD (an eDP panel with the VESA interface, and one
// without it that falls back to the PWM); LVDS end to end on GM45; and every failure: no configuration, an engine that does not come up, no scan-out memory, a buffer too small, no monitor, a
// DisplayPort sink that never trains (every fallback link tried), and the pipes and interrupts left off after each.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "FakeIntelDisplayLegacySdvo.hpp"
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

intel_display_legacy::DisplayMode panel_mode() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 76300;
  m.hdisplay = 1366;
  m.hsync_start = 1414;
  m.hsync_end = 1446;
  m.htotal = 1544;
  m.vdisplay = 768;
  m.vsync_start = 771;
  m.vsync_end = 777;
  m.vtotal = 823;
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

bool has_size(IntelDisplayLegacyDisplayDevice& d, uint32_t w, uint32_t h, uint32_t* index = nullptr) {
  for (uint32_t i = 0; i < d.mode_count(); ++i) {
    hardware::DisplayMode m{};
    if (d.mode_info(i, &m) && m.width == w && m.height == h) {
      if (index) *index = i;
      return true;
    }
  }
  return false;
}

// On a failed bring-up: the outputs found and what each connector saw.
void dump(const char* what, IntelDisplayLegacyDisplayDevice& d) {
  printf("%s: %s engine %s mode set %s plan %s\n", what, legacy_display_error_name(d.last_error()), display_status_name(d.engine_status()),
         display_status_name(d.mode_set_status()), pipe_plan_check_name(d.plan_check()));
  for (const OutputInfo& o : d.outputs().view()) printf("  output kind %u port %u ddc %u aux %u\n", unsigned(o.kind), o.port, o.ddc_pin, o.aux_port);
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (d.connector_info(i, &info)) printf("  connector %s connected %d preferred %ux%u\n", info.name, info.connected, info.preferred_width, info.preferred_height);
  }
}

}  // namespace

static void test_g45() {
  FakeDisplayMachine m(Platform::G45);
  m.strap_g4x_hdmi(1);
  m.plug(kPinVga, machine_edid(xga(), false));
  m.plug(kPinHdmiB, machine_edid(hd(), true));
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  const bool ok = device->initialize();
  if (!ok) dump("g45", *device);
  CHECK(ok);
  CHECK(device->outputs().has(OutputKind::Vga) && device->outputs().has(OutputKind::Hdmi, 1));
  const int32_t vga = connector_named(*device, "VGA-1");
  const int32_t hdmi = connector_named(*device, "HDMI-1");
  CHECK(vga >= 0 && hdmi >= 0);
  CHECK(device->connected(static_cast<uint32_t>(vga)) && device->connected(static_cast<uint32_t>(hdmi)));
  // Nothing was lit: the first connected monitor (VGA) gets its preferred mode on pipe A.
  CHECK(device->primary_connector() == static_cast<uint32_t>(vga) && device->primary_pipe() == 0 && !device->taken_over());
  CHECK(device->width() == 1024 && device->height() == 768);
  CHECK((m.transconf(0) & reg::kTransconfEnable) != 0);
  CHECK(m.plane_surface(0) == m.host.ggtt && m.plane_stride(0) == 4096);
  CHECK((m.rig.mmio.peek(0x61100) & (1u << 31)) != 0);   // ADPA DAC on
  // The EDID as read over GMBUS.
  uint8_t edid[256] = {};
  CHECK(device->read_edid(static_cast<uint32_t>(vga), ByteView(edid, sizeof edid)) == 128 && edid[54] == (65000 / 10 & 0xFF));
  ConnectorInfo info;
  CHECK(device->connector_info(static_cast<uint32_t>(hdmi), &info) && info.connected && info.type == ConnectorType::Hdmi &&
        info.preferred_width == 1920 && info.preferred_height == 1080);
  // The VGA monitor's modes: its own timing, and the DMT modes named only by the established timings would need the bits (none set).
  CHECK(has_size(*device, 1024, 768));
  MonitorMode modes[8];
  CHECK(device->device_modes(static_cast<uint32_t>(hdmi), modes, 8) >= 1 && modes[0].width == 1920 && modes[0].preferred &&
        modes[0].refresh_millihz == 60000);
  CHECK(device->mode_available(static_cast<uint32_t>(hdmi), 1920, 1080) && !device->mode_available(static_cast<uint32_t>(hdmi), 1280, 720));

  // The picture moves to the HDMI monitor: pipe A again, the HDMI port on with the AVI infoframe, the DAC off.
  CHECK(device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080));
  CHECK(device->primary_connector() == static_cast<uint32_t>(hdmi) && device->width() == 1920 && device->height() == 1080);
  CHECK((m.rig.mmio.peek(0x61140) & reg::kSdvoEnable) != 0);
  CHECK((m.rig.mmio.peek(0x61100) & (1u << 31)) == 0);
  CHECK(m.plane_stride(0) == 7680 && m.pipe_source(0) == ((1919u << 16) | 1079u));
  CHECK(device->mode_count() == 1 && device->current_mode() == 0);

  // Polling: the VGA monitor pulled out.
  m.unplug(kPinVga);
  CHECK(device->refresh_connectors());
  CHECK(!device->connected(static_cast<uint32_t>(vga)));
  CHECK(!device->refresh_connectors());
  CHECK(!device->set_display_mode(static_cast<uint32_t>(vga), 1024, 768));
  CHECK(!device->set_mode(5));

  // Suspend and resume (15.7): the pipe goes off and comes back with the same plane.
  CHECK(device->suspend() == DisplayStatus::Ok);
  CHECK((m.transconf(0) & reg::kTransconfEnable) == 0);
  m.rig.mmio.poke(0x7019C, 0);   // the registers are lost
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK((m.transconf(0) & reg::kTransconfEnable) != 0 && m.plane_surface(0) == m.host.ggtt);
  CHECK(m.rig.mmio.violations().empty());

  // Fastboot: a second driver finds the HDMI pipe lit as it would light it and keeps it.
  device->shutdown();
  device.reset();
  m.plug(kPinVga, machine_edid(xga(), false));
  const size_t writes = m.rig.mmio.writes().size();
  auto second = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  CHECK(second->initialize());
  if (!second->taken_over()) {
    dump("g45 fastboot", *second);
    printf("  mismatch %#x primary %u\n", second->takeover_mismatch(), second->primary_connector());
  }
  CHECK(second->taken_over() && second->takeover_mismatch() == 0);
  CHECK(second->primary_connector() == static_cast<uint32_t>(hdmi) && second->width() == 1920);
  // The transcoder never went off on the way.
  bool stopped = false;
  const auto all = m.rig.mmio.writes();
  for (size_t i = writes; i < all.size(); ++i) {
    if (all[i].offset == 0x70008 && !(all[i].value & reg::kTransconfEnable)) stopped = true;
  }
  CHECK(!stopped);
  // The kept pipe is ours now: a firmware switch-off of it is refused; one of the idle pipe B does nothing.
  const ReadoutClocks clocks{96000, 96000, 0};
  CHECK(second->pipes().switch_off_firmware_pipe(0, clocks) == DisplayStatus::WrongState);
  CHECK(second->pipes().switch_off_firmware_pipe(1, clocks) == DisplayStatus::Ok);
  CHECK(second->pipes().switch_off_firmware_pipe(7, clocks) == DisplayStatus::InvalidArgument);

  // A third driver finds HDMI lit but its monitor gone: the firmware's pipe is switched off (section 7.1 step 9) and VGA lit.
  second->shutdown();
  second.reset();
  m.unplug(kPinHdmiB);
  auto third = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  CHECK(third->initialize());
  CHECK(!third->taken_over() && third->primary_connector() == static_cast<uint32_t>(vga) && third->width() == 1024);
  CHECK((m.rig.mmio.peek(0x61140) & reg::kSdvoEnable) == 0 && (m.rig.mmio.peek(0x61100) & (1u << 31)) != 0);
  CHECK((m.transconf(0) & reg::kTransconfEnable) != 0 && m.plane_stride(0) == 4096);
  CHECK(m.rig.mmio.violations().empty());
}

static void test_ivb_edp() {
  FakeDisplayMachine m(Platform::IvyBridge, Pch::CougarPoint, true);
  m.strap_cpu_edp();
  m.strap_pch_hdmi(1);
  m.plug(kPinHdmiB, machine_edid(hd(), true));
  m.attach_dp(0, 2, machine_edid(panel_mode(), false));
  VbtInfo vbt = vbt_defaults(Platform::IvyBridge);
  vbt.int_lvds_support = false;
  vbt.backlight.pwm_hz = 200;
  vbt.backlight.min_level = 51;
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
  const bool ok = device->initialize();
  if (!ok) dump("ivb", *device);
  CHECK(ok);
  const int32_t edp = connector_named(*device, "eDP-1");
  CHECK(edp >= 0 && device->primary_connector() == static_cast<uint32_t>(edp));
  CHECK(device->width() == 1366 && device->height() == 768);
  CHECK((m.transconf(0) & reg::kTransconfEnable) != 0);
  CHECK((m.rig.mmio.peek(0x64000) & reg::kDpPortEn) != 0);
  CHECK((m.rig.mmio.peek(m.rig.io.address(reg::kPpControl, 0)) & 1u) != 0);   // panel power on
  // The link: two lanes at 1.62 or 2.7 Gbit/s as the sink allows; the sink was set to D0 and trained.
  CHECK(m.aux[0]->dpcd(0x101) == (0x80 | 2));
  CHECK(m.rig.mmio.violations().empty());
  // HDMI B is there too.
  const int32_t hdmi = connector_named(*device, "HDMI-1");
  CHECK(hdmi >= 0 && device->connected(static_cast<uint32_t>(hdmi)));
  // Brightness through the PWM (12.17): rawclk 125 MHz / (200 Hz * 128) = 4882 levels, the VBT minimum 51 of 255 = 976 for 0 %.
  IBacklight* backlight = device->backlight();
  CHECK(backlight != nullptr && !device->brightness_through_dpcd());
  const BrightnessRange range = device->brightness_range();
  CHECK(range.max == 4882 && range.min == 976 && backlight->steps() == 4882 - 976 + 1);
  uint8_t percent = 0;
  CHECK(backlight->percent(&percent) && percent == 100);   // the panel starts at the maximum
  CHECK((m.rig.mmio.peek(0x48254) & 0xFFFF) == 4882 && (m.rig.mmio.peek(0x48250) & (1u << 31)) != 0);
  CHECK(backlight->set_percent(50));
  CHECK(device->current_brightness_level() == 976 + 1953 && (m.rig.mmio.peek(0x48254) & 0xFFFF) == 976 + 1953);
  CHECK(backlight->percent(&percent) && percent == 50);
  CHECK(backlight->set_percent(0) && (m.rig.mmio.peek(0x48254) & 0xFFFF) == 976);   // never dark
  CHECK(backlight->set_percent(250) && (m.rig.mmio.peek(0x48254) & 0xFFFF) == 4882);   // clamped
  CHECK(backlight->set_percent(40));
  const uint32_t forty = 976 + 1562;
  CHECK((m.rig.mmio.peek(0x48254) & 0xFFFF) == forty);
  // Suspend and resume: the level comes back.
  CHECK(device->suspend() == DisplayStatus::Ok);
  m.rig.mmio.poke(0x48254, 0);
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK((m.rig.mmio.peek(0x48254) & 0xFFFF) == forty && (m.rig.mmio.peek(0x48250) & (1u << 31)) != 0);
  // Moving to HDMI B: the panel powers down, the PCH transcoder lights through FDI.
  CHECK(device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080));
  CHECK((m.rig.mmio.peek(m.rig.io.address(reg::kPpControl, 0)) & 1u) == 0);
  CHECK((m.rig.mmio.peek(0xF0008) & reg::kTransEnable) != 0 && (m.rig.mmio.peek(0xE1140) & reg::kSdvoEnable) != 0);
  CHECK((m.rig.mmio.peek(0x48250) & (1u << 31)) == 0);   // the PWM went off with the panel
  // While the panel is dark a new level is kept, not written, and applied when the panel lights again.
  CHECK(backlight->set_percent(75));
  CHECK((m.rig.mmio.peek(0x48254) & 0xFFFF) == 0);
  CHECK(device->set_display_mode(static_cast<uint32_t>(edp), 1366, 768));
  CHECK((m.rig.mmio.peek(0x48254) & 0xFFFF) == 976 + 2930);
  CHECK(m.rig.mmio.violations().empty());
}

// An eDP panel whose VBT names the VESA DPCD backlight (12.17.1): AUX enable and brightness, 16-bit levels, the bit count chosen for
// the VBT frequency; the level kept through a move to HDMI and back; and a panel whose capability bytes do not allow the VESA
// interface, which falls back to the PWM.
static void test_ivb_edp_dpcd() {
  for (int variant = 0; variant < 2; ++variant) {
    FakeDisplayMachine m(Platform::IvyBridge, Pch::CougarPoint, true);
    m.strap_cpu_edp();
    m.strap_pch_hdmi(1);
    m.plug(kPinHdmiB, machine_edid(hd(), true));
    FakeAuxSink& sink = m.attach_dp(0, 2, machine_edid(panel_mode(), false));
    // eDP 1.4; TCON adjust and AUX enable; AUX brightness, 16-bit; bit count 8 in 1..10; DPCD mode at level 0x0100.
    sink.set_dpcd(0x700, {0x03, variant == 0 ? uint8_t{0x05} : uint8_t{0x00}, 0x06, 0x00});
    sink.set_dpcd(0x720, {0x00, 0x02, 0x01, 0x00, 0x08, 0x01, 0x0A});
    VbtInfo vbt = vbt_defaults(Platform::IvyBridge);
    vbt.int_lvds_support = false;
    vbt.backlight.pwm_hz = 200;
    vbt.backlight.control_type = static_cast<uint8_t>(VbtBacklightType::VesaEdpAux);
    auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
    const bool ok = device->initialize();
    if (!ok) dump("ivb dpcd", *device);
    CHECK(ok);
    IBacklight* backlight = device->backlight();
    CHECK(backlight != nullptr);
    if (variant == 1) {
      // 0x701 = 0: the VESA interface is not usable, the PWM drives the panel.
      CHECK(!device->brightness_through_dpcd() && device->brightness_range().max == 4882);
      CHECK(backlight->set_percent(100) && (m.rig.mmio.peek(0x48254) & 0xFFFF) == 4882);
      CHECK(sink.dpcd(0x721) == 0x02 && (sink.dpcd(0x720) & 1u) == 0);   // the DPCD never touched
      continue;
    }
    // 27 MHz / 200 Hz = 135000: bit count 10 (F = 132, 135168 inside 101250..168750), levels 0 to 1023; the panel's level 256 kept.
    CHECK(device->brightness_through_dpcd());
    const BrightnessRange range = device->brightness_range();
    CHECK(range.min == 0 && range.max == 1023 && device->current_brightness_level() == 256);
    CHECK(sink.dpcd(0x724) == 10 && sink.dpcd(0x721) == 0x02 && (sink.dpcd(0x720) & 1u) != 0);
    CHECK(sink.dpcd(0x722) == 0x01 && sink.dpcd(0x723) == 0x00);
    CHECK((m.rig.mmio.peek(0x48250) & (1u << 31)) == 0);   // the panel needs no GPU PWM
    uint8_t percent = 0;
    CHECK(backlight->percent(&percent) && percent == 25);
    CHECK(backlight->set_percent(100) && sink.dpcd(0x722) == 0x03 && sink.dpcd(0x723) == 0xFF);
    CHECK(backlight->set_percent(50) && sink.dpcd(0x722) == 0x02 && sink.dpcd(0x723) == 0x00);   // 1023 / 2 = 511.5 -> 512
    // An AUX failure on a level change: refused, the level kept.
    sink.queue(FakeAuxSink::Fault::NativeNack, 4);
    CHECK(!backlight->set_percent(10));
    sink.clear_faults();
    CHECK(device->current_brightness_level() == 512);
    // Away to HDMI: the DPCD backlight off with the panel; a level set meanwhile comes with the panel when it lights again.
    const int32_t hdmi = connector_named(*device, "HDMI-1");
    const int32_t edp = connector_named(*device, "eDP-1");
    CHECK(device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080));
    CHECK((sink.dpcd(0x720) & 1u) == 0);
    CHECK(backlight->set_percent(100) && sink.dpcd(0x722) == 0x02);
    CHECK(device->set_display_mode(static_cast<uint32_t>(edp), 1366, 768));
    CHECK((sink.dpcd(0x720) & 1u) != 0 && sink.dpcd(0x722) == 0x03 && sink.dpcd(0x723) == 0xFF);
    CHECK(m.rig.mmio.violations().empty());
  }
}

// LVDS end to end on GM45 (12.14, 12.16, 12.17): the panel on pipe B with the VBT's fixed mode, the firmware's PPS delays, the panel
// powered and the backlight at the maximum, brightness through the Gen4 PWM, suspend and resume, and the move to a VGA monitor that
// powers the panel down.
static void test_gm45_lvds() {
  FakeDisplayMachine m(Platform::GM45, Pch::None, true);
  m.plug(kPinVga, machine_edid(xga(), false));
  // The firmware's PPS delays (100 us units): power up 400, backlight on 20, power down 50, backlight off 20, cycle 5.
  m.rig.mmio.poke(m.rig.io.address(reg::kPpOnDelays, 0), (400u << 16) | 20u);
  m.rig.mmio.poke(m.rig.io.address(reg::kPpOffDelays, 0), (50u << 16) | 20u);
  VbtInfo vbt = vbt_defaults(Platform::GM45);
  vbt.int_lvds_support = true;
  vbt.panel.has_mode = true;
  vbt.panel.fixed_mode = panel_mode();
  vbt.backlight.pwm_hz = 200;
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
  const bool ok = device->initialize();
  if (!ok) dump("gm45 lvds", *device);
  CHECK(ok);
  const int32_t lvds = connector_named(*device, "LVDS-1");
  CHECK(lvds >= 0 && device->primary_connector() == static_cast<uint32_t>(lvds));
  ConnectorInfo info;
  CHECK(device->connector_info(static_cast<uint32_t>(lvds), &info) && info.connected && info.type == ConnectorType::Internal);
  // Pipe B, the panel's own mode, plane B on the scan-out buffer.
  CHECK(device->primary_pipe() == 1 && device->width() == 1366 && device->height() == 768);
  CHECK((m.transconf(1) & reg::kTransconfEnable) != 0 && (m.transconf(0) & reg::kTransconfEnable) == 0);
  CHECK(m.plane_surface(1) == m.host.ggtt && m.pipe_source(1) == ((1365u << 16) | 767u));
  // The LVDS port on, on pipe B; the panel powered with the firmware's delays kept.
  const uint32_t port = static_cast<uint32_t>(m.rig.mmio.peek(0x61180));
  CHECK((port & (1u << 31)) != 0 && (port & (1u << 30)) != 0);
  CHECK((m.rig.mmio.peek(m.rig.io.address(reg::kPpControl, 0)) & 1u) != 0);
  CHECK((m.rig.mmio.peek(m.rig.io.address(reg::kPpOnDelays, 0)) & 0x1FFF0000u) == (400u << 16));
  // The Gen4 PWM: enabled on pipe B, the duty at the maximum, then 50 %.
  const uint32_t ctl2 = static_cast<uint32_t>(m.rig.mmio.peek(0x61250));
  CHECK((ctl2 & (1u << 31)) != 0 && (ctl2 & (1u << 29)) != 0);
  IBacklight* backlight = device->backlight();
  CHECK(backlight != nullptr);
  const BrightnessRange range = device->brightness_range();
  CHECK(range.adjustable() && range.max == (m.rig.mmio.peek(0x61254) >> 16));
  CHECK((m.rig.mmio.peek(0x61254) & 0xFFFF) == range.max);
  CHECK(backlight->set_percent(50));
  const uint32_t half = brightness_level(range, 50);
  CHECK((m.rig.mmio.peek(0x61254) & 0xFFFF) == half);
  // Suspend and resume: the panel and the level come back.
  CHECK(device->suspend() == DisplayStatus::Ok);
  CHECK((m.rig.mmio.peek(m.rig.io.address(reg::kPpControl, 0)) & 1u) == 0);
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK((m.rig.mmio.peek(m.rig.io.address(reg::kPpControl, 0)) & 1u) != 0 && (m.rig.mmio.peek(0x61254) & 0xFFFF) == half);
  CHECK((m.transconf(1) & reg::kTransconfEnable) != 0);
  // The picture moves to VGA (pipe A): the panel powers down, the port and the PWM go off.
  const int32_t vga = connector_named(*device, "VGA-1");
  CHECK(vga >= 0 && device->set_display_mode(static_cast<uint32_t>(vga), 1024, 768));
  CHECK(device->primary_pipe() == 0 && (m.transconf(1) & reg::kTransconfEnable) == 0 && (m.transconf(0) & reg::kTransconfEnable) != 0);
  CHECK((m.rig.mmio.peek(0x61180) & (1u << 31)) == 0 && (m.rig.mmio.peek(m.rig.io.address(reg::kPpControl, 0)) & 1u) == 0);
  CHECK((m.rig.mmio.peek(0x61250) & (1u << 31)) == 0);
  // And back to the panel.
  CHECK(device->set_display_mode(static_cast<uint32_t>(lvds), 1366, 768));
  CHECK(device->primary_pipe() == 1 && (m.rig.mmio.peek(0x61180) & (1u << 31)) != 0 && (m.rig.mmio.peek(0x61254) & 0xFFFF) == half);
  CHECK(m.rig.mmio.violations().empty());
}

// SDVO on G45 (12.13): the chip on the GPIO pair of pin 5 at 0x70 (the VBT's mapping), an HDMI monitor behind its DDC switch; the
// TMDS output lit with HDMI encode and the AVI infoframe; an analog monitor on the chip's RGB output with the 2x clock, found gone and
// back by polling; a chip that does not answer.
static void test_g45_sdvo() {
  FakeDisplayMachine m(Platform::G45);
  m.strap_g4x_hdmi(1);   // SDVO_DETECTED of SDVOB
  FakeSdvoChip chip(0x70);
  chip.caps[6] = static_cast<uint8_t>(sdvo::kOutputTmds0 | sdvo::kOutputRgb0);
  chip.attached = sdvo::kOutputTmds0;
  chip.edid = machine_edid(hd(), true);
  chip.hbuf_size[sdvo::kHbufIndexAvi] = 17;
  chip.hotplug_support = static_cast<uint16_t>(sdvo::kOutputTmds0 | sdvo::kOutputRgb0);
  m.attach_i2c(kPinHdmiB, &chip, {0x38, 0x50, 0x30});
  VbtInfo vbt = vbt_defaults(Platform::G45);
  vbt.sdvo[0].valid = true;
  vbt.sdvo[0].target_addr = 0x70;
  vbt.sdvo[0].ddc_pin = 0x20;   // DDC2 behind the chip
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
  const bool ok = device->initialize();
  if (!ok) dump("g45 sdvo", *device);
  CHECK(ok);
  const int32_t sdvo = connector_named(*device, "SDVO-1");
  CHECK(sdvo >= 0 && device->primary_connector() == static_cast<uint32_t>(sdvo));
  ConnectorInfo info;
  CHECK(device->connector_info(static_cast<uint32_t>(sdvo), &info) && info.connected && info.type == ConnectorType::Hdmi &&
        info.preferred_width == 1920);
  CHECK(chip.ddc_bus == sdvo::kControlBusDdc2 && chip.ddc_transfers > 0);
  // Lit: the port on, HDMI encode, the AVI infoframe sent every vsync, the TMDS output active, 1x clock (148.5 MHz).
  CHECK(device->width() == 1920 && (m.transconf(0) & reg::kTransconfEnable) != 0);
  CHECK((m.rig.mmio.peek(0x61140) & reg::kSdvoEnable) != 0);
  CHECK(chip.active == sdvo::kOutputTmds0 && chip.encode == 1 && chip.clock_mult == sdvo::kClockRateMult1X);
  CHECK(chip.hbuf.count(sdvo::kHbufIndexAvi) == 1 && chip.hbuf[sdvo::kHbufIndexAvi].size() >= 4 && chip.hbuf[sdvo::kHbufIndexAvi][0] == 0x82);
  uint8_t edid[256] = {};
  CHECK(device->read_edid(static_cast<uint32_t>(sdvo), ByteView(edid, sizeof edid)) == 256);
  // Section 12.18: the TMDS output (not the RGB one the chip also offers) set to signal hotplug, the SDVO B pin enabled.
  CHECK(chip.hotplug_active == sdvo::kOutputTmds0);
  CHECK((m.rig.mmio.peek(0x61110) & reg::kSdvobHotplugIntEn) != 0 && (m.rig.mmio.peek(0x61110) & reg::kSdvocHotplugIntEn) == 0);
  // The monitor goes away: the chip raises its pin (PORT_HOTPLUG_STAT bit 2 on G4x, IIR bit 17); the interrupt and the thread half
  // detect it without polling.
  m.rig.mmio.define(0x20A4).write_one_to_clear();
  m.rig.mmio.define(0x61114).write_one_to_clear(0xCu);
  chip.attached = 0;
  m.rig.mmio.poke(0x61114, m.rig.mmio.peek(0x61114) | reg::kSdvobHotplugIntStatusG4x);
  m.rig.mmio.poke(0x20A4, 1u << 17);
  CHECK(device->handle_interrupt());
  CHECK((m.rig.mmio.peek(0x61114) & 0xCu) == 0 && m.rig.mmio.peek(0x20A4) == 0);
  CHECK(device->service() && !device->connected(static_cast<uint32_t>(sdvo)));
  // And comes back.
  chip.attached = sdvo::kOutputTmds0;
  m.rig.mmio.poke(0x61114, m.rig.mmio.peek(0x61114) | reg::kSdvobHotplugIntStatusG4x);
  m.rig.mmio.poke(0x20A4, 1u << 17);
  CHECK(device->handle_interrupt() && device->service() && device->connected(static_cast<uint32_t>(sdvo)));
  // A pin event of another port changes nothing here.
  CHECK(!device->service());
  // Suspend and resume: the chip lost its hotplug setting with the power and gets it again.
  CHECK(device->suspend() == DisplayStatus::Ok);
  chip.hotplug_active = 0;
  CHECK(device->resume() == DisplayStatus::Ok && chip.hotplug_active == sdvo::kOutputTmds0);
  CHECK(m.rig.mmio.violations().empty());

  device->shutdown();
  device.reset();

  // Another machine with an analog monitor on the chip's RGB output: 65 MHz takes the 2x clock (section 12.13), no HDMI encode.
  FakeDisplayMachine m2(Platform::G45);
  m2.strap_g4x_hdmi(1);
  FakeSdvoChip rgb(0x70);
  rgb.caps[6] = static_cast<uint8_t>(sdvo::kOutputTmds0 | sdvo::kOutputRgb0);
  rgb.attached = sdvo::kOutputRgb0;
  rgb.edid = machine_edid(xga(), false);
  m2.attach_i2c(kPinHdmiB, &rgb, {0x38, 0x50, 0x30});
  auto second = std::make_unique<IntelDisplayLegacyDisplayDevice>(m2.config(&vbt));
  CHECK(second->initialize());
  CHECK(second->connector_info(static_cast<uint32_t>(sdvo), &info) && info.connected && info.type == ConnectorType::Vga &&
        info.preferred_width == 1024);
  CHECK(second->primary_connector() == static_cast<uint32_t>(sdvo) && second->width() == 1024);
  CHECK(rgb.active == sdvo::kOutputRgb0 && rgb.clock_mult == sdvo::kClockRateMult2X && rgb.encode != 1);
  CHECK(m2.rig.mmio.violations().empty());
  // Polling while another output is on the screen sees the analog monitor go and come back.
  const int32_t vga = connector_named(*second, "VGA-1");
  CHECK(vga >= 0);
  m2.plug(kPinVga, machine_edid(xga(), false));
  CHECK(second->refresh_connectors());
  CHECK(second->set_display_mode(static_cast<uint32_t>(vga), 1024, 768));
  CHECK((m2.rig.mmio.peek(0x61140) & reg::kSdvoEnable) == 0 && rgb.active == 0);
  rgb.attached = 0;
  CHECK(second->refresh_connectors() && !second->connected(static_cast<uint32_t>(sdvo)));
  rgb.attached = sdvo::kOutputRgb0;
  CHECK(second->refresh_connectors() && second->connected(static_cast<uint32_t>(sdvo)));
  // Back to the SDVO output.
  CHECK(second->set_display_mode(static_cast<uint32_t>(sdvo), 1024, 768) && rgb.active == sdvo::kOutputRgb0);
  second->shutdown();
  second.reset();

  // A chip that does not answer: the connector is there but never connected; the VGA monitor is lit instead.
  FakeDisplayMachine m3(Platform::G45);
  m3.strap_g4x_hdmi(1);
  FakeSdvoChip dead(0x70);
  dead.nak = true;
  m3.attach_i2c(kPinHdmiB, &dead, {0x38, 0x50, 0x30});
  m3.plug(kPinVga, machine_edid(xga(), false));
  auto third = std::make_unique<IntelDisplayLegacyDisplayDevice>(m3.config(&vbt));
  CHECK(third->initialize());
  const int32_t vga3 = connector_named(*third, "VGA-1");
  CHECK(!third->connected(static_cast<uint32_t>(sdvo)) && third->primary_connector() == static_cast<uint32_t>(vga3));
  CHECK((m3.rig.mmio.peek(0x61140) & reg::kSdvoEnable) == 0);
  CHECK(m3.rig.mmio.violations().empty());
  // The dead chip never had hotplug set; its pin stays off.
  CHECK((m3.rig.mmio.peek(0x61110) & reg::kSdvobHotplugIntEn) == 0);
  third->shutdown();
  third.reset();

  // A chip without the hotplug commands: polled, its pin off.
  FakeDisplayMachine m4(Platform::G45);
  m4.strap_g4x_hdmi(1);
  FakeSdvoChip plain(0x70);
  plain.caps[6] = static_cast<uint8_t>(sdvo::kOutputTmds0);
  plain.attached = sdvo::kOutputTmds0;
  plain.edid = machine_edid(hd(), false);
  plain.unsupported.insert(static_cast<uint8_t>(sdvo::kCmdGetHotPlugSupport));
  m4.attach_i2c(kPinHdmiB, &plain, {0x38, 0x50, 0x30});
  auto fourth = std::make_unique<IntelDisplayLegacyDisplayDevice>(m4.config(&vbt));
  CHECK(fourth->initialize() && fourth->connected(static_cast<uint32_t>(sdvo)));
  CHECK((m4.rig.mmio.peek(0x61110) & reg::kSdvobHotplugIntEn) == 0);
  fourth->shutdown();
  fourth.reset();

  // i945G: the SDVO pin is not used there (the reference driver's erratum: VGA noise), so the chip is never asked.
  FakeDisplayMachine m5(Platform::I945G);
  m5.strap_g4x_hdmi(1);
  FakeSdvoChip i945(0x70);
  i945.caps[6] = static_cast<uint8_t>(sdvo::kOutputTmds0);
  i945.attached = sdvo::kOutputTmds0;
  i945.edid = machine_edid(xga(), false);
  i945.hotplug_support = sdvo::kOutputTmds0;
  m5.attach_i2c(kPinHdmiB, &i945, {0x38, 0x50, 0x30});
  VbtInfo vbt945 = vbt_defaults(Platform::I945G);
  vbt945.sdvo[0] = vbt.sdvo[0];
  auto fifth = std::make_unique<IntelDisplayLegacyDisplayDevice>(m5.config(&vbt945));
  (void)fifth->initialize();
  bool asked = false;
  for (const auto& entry : i945.log) asked |= entry.opcode == sdvo::kCmdGetHotPlugSupport || entry.opcode == sdvo::kCmdSetActiveHotPlug;
  CHECK(!asked && i945.hotplug_active == 0 && (m5.rig.mmio.peek(0x61110) & reg::kSdvobHotplugIntEn) == 0);
  fifth->shutdown();
}

static void test_hsw_dp() {
  FakeDisplayMachine m(Platform::Haswell, Pch::LynxPointH);
  m.strap_ddi(true, false, false, false);
  m.attach_dp(1, 4, machine_edid(hd(), false));
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  const bool ok = device->initialize();
  if (!ok) dump("hsw", *device);
  CHECK(ok);
  const int32_t dp = connector_named(*device, "DP-1");
  CHECK(dp >= 0 && device->primary_connector() == static_cast<uint32_t>(dp) && device->width() == 1920);
  CHECK((m.rig.mmio.peek(0x64100) & reg::kDdiBufCtlEnable) != 0);
  CHECK((m.transconf(0) & reg::kTransconfEnable) != 0);
  CHECK(m.plane_surface(0) == m.host.ggtt);
  CHECK(m.rig.mmio.violations().empty());
}

static void test_failures() {
  {  // No allocator: refused before any access.
    FakeDisplayMachine m(Platform::G45);
    DisplayDeviceConfig c = m.config();
    c.allocator = nullptr;
    IntelDisplayLegacyDisplayDevice device(c);
    CHECK(!device.initialize() && device.last_error() == LegacyDisplayError::BadConfig);
    CHECK(m.rig.mmio.writes().empty());
  }
  {  // A PCH platform without a detected PCH has no sequence.
    FakeDisplayMachine m(Platform::IvyBridge, Pch::None);
    IntelDisplayLegacyDisplayDevice device(m.config());
    CHECK(!device.initialize() && device.last_error() == LegacyDisplayError::BadConfig);
  }
  {  // The engine does not come up (Ivy Bridge without a raw clock): nothing lit, interrupts never installed.
    FakeDisplayMachine m(Platform::IvyBridge, Pch::CougarPoint);
    m.rig.mmio.poke(0xC6204, 0);
    m.strap_pch_hdmi(1);
    m.plug(kPinHdmiB, machine_edid(hd(), true));
    IntelDisplayLegacyDisplayDevice device(m.config());
    CHECK(!device.initialize() && device.last_error() == LegacyDisplayError::Engine && device.engine_status() == DisplayStatus::DeviceGone);
    CHECK((m.transconf(0) & reg::kTransconfEnable) == 0);
  }
  {  // No monitor anywhere: NoDisplay, the interrupts uninstalled again.
    FakeDisplayMachine m(Platform::G45);
    IntelDisplayLegacyDisplayDevice device(m.config());
    CHECK(!device.initialize() && device.last_error() == LegacyDisplayError::NoDisplay);
    CHECK((m.transconf(0) & reg::kTransconfEnable) == 0 && (m.transconf(1) & reg::kTransconfEnable) == 0);
    CHECK(m.rig.mmio.peek(0x20A0) == 0);   // IER
  }
  {  // No scan-out memory, then one too small, then a misaligned one.
    for (int variant = 0; variant < 3; ++variant) {
      FakeDisplayMachine m(Platform::G45);
      m.plug(kPinVga, machine_edid(xga(), false));
      if (variant == 0) m.host.fail = true;
      if (variant == 1) m.host.memory.resize(1024u * 4u * 100u);
      if (variant == 2) m.host.ggtt = 0x00400100;
      IntelDisplayLegacyDisplayDevice device(m.config());
      CHECK(!device.initialize() && device.last_error() == LegacyDisplayError::NoScanout);
      CHECK((m.transconf(0) & reg::kTransconfEnable) == 0);
    }
  }
  {  // A DisplayPort sink that never trains: every fallback link is tried, then ModeSet with LinkFailed and the port off.
    FakeDisplayMachine m(Platform::Haswell, Pch::LynxPointH);
    m.strap_ddi(true, false, false, false);
    FakeAuxSink& sink = m.attach_dp(1, 4, machine_edid(xga(), false));
    sink.set_dpcd(0x202, {0x00, 0x00, 0x00});
    IntelDisplayLegacyDisplayDevice device(m.config());
    CHECK(!device.initialize() && device.last_error() == LegacyDisplayError::ModeSet && device.mode_set_status() == DisplayStatus::LinkFailed);
    CHECK((m.rig.mmio.peek(0x64100) & reg::kDdiBufCtlEnable) == 0 && (m.transconf(0) & reg::kTransconfEnable) == 0);
  }
}

int main() {
  test_g45();
  test_ivb_edp();
  test_ivb_edp_dpcd();
  test_gm45_lvds();
  test_g45_sdvo();
  test_hsw_dp();
  test_failures();
  if (g_failed) {
    printf("IntelDisplayLegacyDisplayDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDisplayDeviceTest: all passed\n");
  return 0;
}
