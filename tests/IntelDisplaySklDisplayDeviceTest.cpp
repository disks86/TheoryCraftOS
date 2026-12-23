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


// IntelDisplaySklDisplayDevice, the device object of docs/Hardware/Intel/DisplaySkylakeAndLater.md 7 (FramebufferGpu, IMonitorSource,
// IPanelOutput, the suspend hooks), on an Ice Lake register model (FakeIntelDisplaySklDevice.hpp): a cold start that finds the HDMI
// monitor through the VBT and GMBUS, reads its EDID and lights it at its preferred timing with the plane on the host's surface; a
// mode change; the monitor list and modes; the firmware's lit pipe kept (no mode set, the plane moved to the new surface); FBC and
// present(); suspend and resume restoring the output; a layout of two monitors on one desktop (apply_layout) and its take-over;
// hot-plug through the interrupt line and through polling; and the failures (no
// monitor, no scan-out memory, a buffer that never leaves idle, an unknown mode).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDevice.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDevice;
using drivertest::FakeIntelDisplaySklHost;
using drivertest::FakeVbt;
using drivertest::FakeVbtChild;
using drivertest::RegisterModel;
using hardware::ConnectorInfo;
using hardware::ConnectorType;
using hardware::DisplayMode;
using hardware::MonitorMode;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint16_t kHdmiType = 0x60D2, kDpType = 0x68C6, kEdpType = 0x78C6;
constexpr uint8_t kDvoHdmiB = 1, kDvoDpC = 8, kDvoDpA = 10;
constexpr uint8_t kPinA = 1, kPinB = 2;   // VBT DDC codes 1 and 2 on an ICP PCH
constexpr uint32_t kEnable = 1u << 31;

DisplayInfo icl() {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(0x8A52), 11, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;   // the DSSM strap (the family unit's identify reads it)
  return info;
}

std::vector<uint8_t> hdmi_vbt() {
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(2));
  return vbt.build();
}

struct Rig {
  FakeIntelDisplaySklDevice hw;
  RegisterModel& r = hw.r;
  FakeDriverTime time;
  FakeIntelDisplaySklHost host;
  DmaArena arena;
  std::vector<uint8_t> vbt = hdmi_vbt();
  IntelDisplaySklDeviceConfig config() {
    IntelDisplaySklDeviceConfig c;
    c.allocator = &arena;
    c.registers = &r;
    c.time = &time;
    c.info = icl();
    c.pch = PchType::Icp;
    c.host = &host;
    c.vbt = ConstByteView(vbt.data(), vbt.size());
    return c;
  }
  uint32_t surface(uint8_t pipe) const { return uint32_t(r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kSurf, pipe, 0))); }
  bool buffer_on(uint8_t port) const { return (r.peek(reg::DdiBufCtl(port)) & kEnable) != 0; }
  uint32_t func(uint8_t transcoder) const { return uint32_t(r.peek(reg::TransDdiFuncCtl(transcoder))); }
};

void test_cold_start_hdmi() {
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(!dev.taken_over());
  CHECK(dev.connector_count() == 1);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.connected && info.type == ConnectorType::Hdmi && info.preferred_width == 1920 &&
        info.preferred_height == 1080);
  CHECK(info.name[0] == 'H' && info.name[4] == '-' && info.name[5] == '1');
  // The EDID as the monitor gave it, both blocks.
  uint8_t edid[512] = {};
  CHECK(dev.read_edid(0, ByteView(edid, sizeof(edid))) == 256 && edid[0] == 0x00 && edid[1] == 0xFF && edid[128] == 0x02);
  CHECK(dev.read_edid(5, ByteView(edid, sizeof(edid))) == 0);
  // Pipe A lit on port B in HDMI mode, the plane on the host's surface.
  CHECK(dev.pipe_connector(kPipeA) == 0 && dev.primary_connector() == 0);
  CHECK(rig.buffer_on(kPortB));
  CHECK((rig.func(0) & kEnable) && ((rig.func(0) >> 24) & 7u) == 0);   // TRANS_DDI_FUNC_CTL mode select 0: HDMI
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  CHECK(dev.width() == 1920 && dev.height() == 1080);
  // The framebuffer is the host's memory, cleared.
  CHECK(rig.host.memory[0] == 0 && rig.host.memory[1920 * 4 * 1080 - 1] == 0);
  // Modes: 1080p (preferred, current) and 720p from the CTA block.
  CHECK(dev.mode_count() == 2);
  DisplayMode m;
  CHECK(dev.mode_info(0, &m) && m.width == 1920 && m.height == 1080 && dev.current_mode() == 0);
  CHECK(dev.mode_info(1, &m) && m.width == 1280 && m.height == 720);
  CHECK(!dev.mode_info(2, &m));
  MonitorMode modes[4];
  CHECK(dev.device_modes(0, modes, 4) == 2 && modes[0].preferred && modes[0].refresh_millihz == 60000 && !modes[1].preferred);
  CHECK(dev.mode_available(0, 1280, 720) && !dev.mode_available(0, 1024, 768));
  // The interrupt line is attached: no polling.
  CHECK(rig.host.routine != nullptr && !dev.hotplug_polling());
  CHECK(!rig.host.fire());   // nothing pending: the line is not the display's
  // No built-in panel on this board.
  CHECK(!dev.has_panel_output() && !dev.panel_lit() && dev.light_panel() == hardware::PanelLightStatus::NoPanel);
  dev.shutdown();
  CHECK(rig.host.routine == nullptr && rig.host.detaches == 1);
}

void test_mode_change() {
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.set_mode(1));
  CHECK(dev.width() == 1280 && dev.height() == 720 && dev.current_mode() == 1);
  CHECK(rig.buffer_on(kPortB) && rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->active() && out->plan().modeset.mode.hdisplay == 1280 && out->plan().port_clock == 74250);
  // Back to 1080p through the monitor interface.
  CHECK(dev.set_display_mode(0, 1920, 1080) && dev.width() == 1920 && dev.current_mode() == 0);
  CHECK(dev.output(kPipeA)->plan().port_clock == 148500);
  // A size the monitor does not have: refused, the picture stays.
  CHECK(!dev.set_display_mode(0, 800, 600) && dev.last_error() == SklDisplayError::NoMode && dev.width() == 1920);
  CHECK(!dev.set_mode(7) && dev.width() == 1920);
  // The same mode again: nothing to do.
  const size_t writes = rig.r.writes().size();
  CHECK(dev.set_mode(0) && rig.r.writes().size() == writes);
}

void test_suspend_resume() {
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.suspend() == SuspendStatus::Ok);
  CHECK(!rig.buffer_on(kPortB) && !(rig.func(0) & kEnable));
  CHECK(!dev.output(kPipeA)->active());
  rig.host.ggtt = 0x02000000;   // the host moved the surface while asleep
  CHECK(dev.resume() == SuspendStatus::Ok);
  CHECK(rig.buffer_on(kPortB) && (rig.func(0) & kEnable));
  CHECK(dev.output(kPipeA)->active() && rig.surface(kPipeA) == 0x02000000u && dev.width() == 1920);
  // Twice: refused by the suspend flow.
  CHECK(dev.resume() == SuspendStatus::WrongState);
}

void test_failures() {
  {   // Nothing plugged in.
    Rig rig;
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(!dev.initialize() && dev.last_error() == SklDisplayError::NoDisplay);
    ConnectorInfo info;
    CHECK(dev.connector_info(0, &info) && !info.connected);
  }
  {   // The host has no scan-out memory.
    Rig rig;
    rig.hw.plug(kPinB, drivertest::monitor_edid(true));
    rig.host.scanout_ok = false;
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(!dev.initialize() && dev.last_error() == SklDisplayError::NoScanout);
  }
  {   // A surface the plane cannot scan out (not 256 KiB aligned on version 11).
    Rig rig;
    rig.hw.plug(kPinB, drivertest::monitor_edid(true));
    rig.host.ggtt = 0x01001000;
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(!dev.initialize() && dev.last_error() == SklDisplayError::NoScanout);
  }
  {   // The DDI buffer never leaves idle: the mode set fails and is undone.
    Rig rig;
    rig.hw.plug(kPinB, drivertest::monitor_edid(true));
    rig.hw.buffer_stuck = true;
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(!dev.initialize() && dev.last_error() == SklDisplayError::Output);
    CHECK(!dev.output(kPipeA)->active() && !(rig.func(0) & kEnable));
  }
  {   // A broken VBT: the defaults (every port), the monitor still found on port B.
    Rig rig;
    rig.vbt.assign(64, 0x55);
    rig.hw.plug(kPinB, drivertest::monitor_edid(true));
    IntelDisplaySklDisplayDevice dev(rig.config());
    const bool ok = dev.initialize();
    CHECK(ok && dev.connector_count() >= 1);
    CHECK(ok && dev.connector(dev.primary_connector())->port == kPortB);
  }
}

void test_hotplug_polling() {
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(false));   // DVI: no HDMI vendor block
  rig.host.line_ok = false;                              // no interrupt line: polling
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.hotplug_polling() && rig.host.routine == nullptr);
  CHECK(((rig.func(0) >> 24) & 7u) == 1);   // TRANS_DDI_FUNC_CTL mode select 1: DVI
  CHECK(dev.mode_count() == 1);
  CHECK(!dev.refresh_connectors());   // nothing changed
  rig.hw.unplug(kPinB);
  dev.service();
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.connected);   // still driven by pipe A: reported connected
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  CHECK(dev.refresh_connectors());   // the EDID changed
  CHECK(dev.mode_count() == 2);
}

void test_fbc_present() {
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.fbc_enabled() && rig.host.fbc.live >= 1);
  rig.r.clear_log();
  dev.fill_rect(0, 0, 16, 16, 0x00FF0000);
  dev.present();
  CHECK(!rig.r.writes().empty());   // the compressed copy was nuked
  rig.r.clear_log();
  dev.present();                    // nothing dirty: nothing written
  CHECK(rig.r.writes().empty());
  dev.take_over_for_panic();
  // Without stolen memory there is no FBC.
  Rig plain;
  plain.hw.plug(kPinB, drivertest::monitor_edid(true));
  plain.host.stolen = false;
  IntelDisplaySklDisplayDevice dev2(plain.config());
  CHECK(dev2.initialize() && !dev2.fbc_enabled());
}

void test_takeover_keeps_firmware_mode() {
  // The firmware lit the monitor; the device then starts on the same machine.
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  {
    IntelDisplaySklDisplayDevice firmware(rig.config());
    CHECK(firmware.initialize());
    CHECK(firmware.set_mode(1));   // 720p
    // The firmware's surface elsewhere.
    rig.r.poke(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kSurf, kPipeA, 0), 0x00400000);
    firmware.shutdown();
  }
  rig.host.ggtt = 0x03000000;
  rig.r.clear_log();
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.taken_over());
  CHECK(dev.width() == 1280 && dev.height() == 720);
  CHECK(rig.surface(kPipeA) == 0x03000000u);
  // No mode set: the DDI buffer and the transcoder were never switched off.
  bool buffer_off = false;
  for (const auto& w : rig.r.writes()) buffer_off |= w.offset == reg::DdiBufCtl(kPortB) && !(w.value & kEnable);
  CHECK(!buffer_off && rig.buffer_on(kPortB));
  CHECK(dev.output(kPipeA)->active() && dev.output(kPipeA)->plan().port_clock == 74250);
  // Modes: 1080p, 720p (current).
  CHECK(dev.mode_count() == 2 && dev.current_mode() == 1);
  // A full mode set from the adopted state.
  CHECK(dev.set_mode(0) && dev.width() == 1920);
}

void test_takeover_retires_unknown_port() {
  // The firmware lit port B; the board's VBT names only a DisplayPort connector on port C, with nothing plugged in. The firmware's
  // pipe drives a port the device does not know: it is switched off with the disable order (12.1.3), and with no monitor anywhere
  // the start-up reports that nothing can be shown.
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  {
    IntelDisplaySklDisplayDevice firmware(rig.config());
    CHECK(firmware.initialize() && rig.buffer_on(kPortB) && (rig.func(0) & kEnable));
    firmware.shutdown();
  }
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kDpType).dvo(kDvoDpC).aux(0x20));
  rig.vbt = vbt.build();
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(!dev.initialize() && dev.last_error() == SklDisplayError::NoDisplay);
  CHECK(!dev.taken_over() && dev.firmware_state().active_pipes() == 1);
  CHECK(!rig.buffer_on(kPortB) && !(rig.func(0) & kEnable));
  CHECK(!(rig.r.peek(reg::Transconf(0)) & kEnable));
  CHECK(dev.pipe_connector(kPipeA) == ~0u);
}

void test_edp_panel() {
  // A laptop: the eDP panel on port A (AUX A, the first sequencer) and an HDMI port with nothing plugged in.
  Rig rig;
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kEdpType).dvo(kDvoDpA).aux(0x40));
  vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(2));
  rig.vbt = vbt.build();
  rig.hw.edp_panel(drivertest::monitor_edid(false));
  for (const uint8_t port : {uint8_t(kPortA), uint8_t(kPortB)}) {
    rig.r.define(dp_tp_status_offset(icl(), port, 0)).reset_value(1u << 25);   // DP_TP_STATUS idle done
  }
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.connector_count() == 2 && dev.connector(0)->kind == SklOutputKind::Edp && dev.primary_connector() == 0);
  CHECK(dev.has_panel_output() && dev.panel_lit() && dev.can_light_panel());
  CHECK(rig.buffer_on(kPortA) && (rig.r.peek(0xC7204) & 1u));   // PP_CONTROL power on
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->plan().transcoder == kTranscoderEdp && out->plan().drive == SklOutputKind::Edp);
  CHECK(out != nullptr && out->plan().port_clock == 162000 && out->plan().lanes == 4);   // 3.56 Gb/s: the lowest rate (RBR) on 4 lanes
  CHECK(rig.hw.aux_a.dpcd[0x600] == 0x01);                       // the sink is in D0
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.type == ConnectorType::Internal && info.connected && info.preferred_width == 1920);
  CHECK(dev.connector_info(1, &info) && !info.connected);
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok);    // already lit
  // Released: the panel's power goes off with the sequence of 12.16.4.
  dev.release_panel();
  CHECK(!dev.panel_lit() && !(rig.r.peek(0xC7204) & 1u) && !rig.buffer_on(kPortA));
  CHECK(dev.can_light_panel());
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok && dev.panel_lit() && rig.buffer_on(kPortA));
  // A panel whose link never trains.
  dev.release_panel();
  rig.hw.never_trains = true;
  CHECK(dev.light_panel() == hardware::PanelLightStatus::LinkTraining && !dev.panel_lit());
}

// The pipe's DBUF range of plane 1 (PLANE_BUF_CFG: start [10:0], end [26:16]).
uint32_t buf_cfg(const RegisterModel& r, uint8_t pipe) { return uint32_t(r.peek(0x7027C + 0x1000u * pipe)); }

void test_layout_two_monitors() {
  // A laptop with its eDP panel and an HDMI monitor: one 3840 x 1080 desktop, the panel shows the left half on pipe A and the monitor
  // the right half on pipe B (12.1.3 per pipe, 12.9.5 for the set).
  Rig rig;
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kEdpType).dvo(kDvoDpA).aux(0x40));
  vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(2));
  rig.vbt = vbt.build();
  rig.hw.edp_panel(drivertest::monitor_edid(false));
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  rig.r.define(dp_tp_status_offset(icl(), kPortA, 0)).reset_value(1u << 25);   // DP_TP_STATUS idle done
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.supports_multiple_displays());
  CHECK(dev.pipe_connector(kPipeA) == 0 && dev.pipe_connector(kPipeB) == ~0u);
  const hardware::ScanoutPlacement both[2] = {{0, 0, 0, 1920, 1080}, {1, 1920, 0, 1920, 1080}};
  rig.r.clear_log();
  CHECK(dev.apply_layout(both, 2, 3840, 1080));
  CHECK(dev.width() == 3840 && dev.height() == 1080 && dev.output(kPipeA)->plan().pitch == 3840u * 4u);
  CHECK(dev.pipe_connector(kPipeA) == 0 && dev.pipe_connector(kPipeB) == 1);
  CHECK(rig.buffer_on(kPortA) && rig.buffer_on(kPortB));
  CHECK(dev.output(kPipeA)->plan().transcoder == kTranscoderEdp && dev.output(kPipeB)->plan().transcoder == 1);
  // One surface; pipe B starts 1920 pixels in (PLANE_OFFSET: y [28:16], x [12:0]).
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt) && rig.surface(kPipeB) == uint32_t(rig.host.ggtt));
  CHECK(rig.r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kOffset, kPipeB, 0)) == 1920u);
  CHECK(rig.r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kOffset, kPipeA, 0)) == 0u);
  // 12.9.5 on version 11: with A and B active, A uses S1 and B S2 (both powered), each from the start of its slice; DBOX credits of 11.
  CHECK((rig.r.peek(reg::DbufCtlS(1)) & (1u << 30)) != 0);
  const uint32_t a = buf_cfg(rig.r, kPipeA), b = buf_cfg(rig.r, kPipeB);
  const uint32_t slice = dbuf_slice_blocks(icl());
  CHECK((a & 0x7FFu) == 0 && ((a >> 16) & 0x7FFu) < slice);
  CHECK((b & 0x7FFu) >= slice && ((b >> 16) & 0x7FFu) < 2u * slice);
  for (const uint8_t pipe : {uint8_t(kPipeA), uint8_t(kPipeB)}) CHECK(rig.r.peek(reg::PipeMbusDboxCtl(pipe)) == dbuf_dbox_value(icl(), 0x3, false, pipe));
  // FBC on the pipe that shows the picture from its corner.
  CHECK(dev.fbc_enabled());
  // The panel is part of the layout: lit.
  CHECK(dev.panel_lit());
  // Refusals change nothing: an unknown connector, the same monitor twice, a rectangle outside the desktop, a size it does not have.
  const hardware::ScanoutPlacement twice[2] = {{1, 0, 0, 1920, 1080}, {1, 1920, 0, 1920, 1080}};
  const hardware::ScanoutPlacement outside[1] = {{1, 2000, 0, 1920, 1080}};
  const hardware::ScanoutPlacement odd[1] = {{1, 0, 0, 1024, 768}};
  const hardware::ScanoutPlacement unknown[1] = {{9, 0, 0, 1920, 1080}};
  CHECK(!dev.apply_layout(twice, 2, 3840, 1080) && !dev.apply_layout(outside, 1, 3840, 1080) && !dev.apply_layout(odd, 1, 1024, 768));
  CHECK(!dev.apply_layout(unknown, 1, 1920, 1080) && !dev.apply_layout(nullptr, 1, 1920, 1080) && !dev.apply_layout(both, 0, 3840, 1080));
  CHECK(dev.width() == 3840 && dev.pipe_connector(kPipeB) == 1 && rig.buffer_on(kPortA) && rig.buffer_on(kPortB));
  // Suspend and resume bring both back with the same split.
  CHECK(dev.suspend() == SuspendStatus::Ok && !rig.buffer_on(kPortA) && !rig.buffer_on(kPortB));
  CHECK(dev.resume() == SuspendStatus::Ok);
  CHECK(dev.pipe_connector(kPipeA) == 0 && dev.pipe_connector(kPipeB) == 1 && dev.width() == 3840);
  CHECK(buf_cfg(rig.r, kPipeA) == a && buf_cfg(rig.r, kPipeB) == b);
  // A new layout that cannot be lit (the HDMI buffer stays idle): the old one comes back.
  rig.hw.buffer_stuck = true;
  const hardware::ScanoutPlacement stacked[2] = {{0, 0, 0, 1920, 1080}, {1, 0, 1080, 1920, 1080}};
  CHECK(!dev.apply_layout(stacked, 2, 1920, 2160) && dev.last_error() == SklDisplayError::Output);
  CHECK(dev.width() == 3840 && dev.height() == 1080);   // the picture keeps its size (the old layout is put back as far as it lights)
  CHECK(!dev.output(kPipeB)->active() || dev.output(kPipeB)->plan().fb_x == 1920);
  rig.hw.buffer_stuck = false;
  // Back to one monitor: the monitor alone on pipe A, the other pipe off and S2 released.
  CHECK(dev.set_display_mode(1, 1920, 1080));
  CHECK(dev.pipe_connector(kPipeA) == 1 && dev.pipe_connector(kPipeB) == ~0u && dev.width() == 1920);
  CHECK((rig.r.peek(reg::DbufCtlS(1)) & (1u << 30)) == 0);
  // The single-monitor DBUF range is the whole of S1.
  CHECK(((buf_cfg(rig.r, kPipeA) >> 16) & 0x7FFu) < slice);
}

void test_takeover_two_pipes() {
  // The firmware lit two monitors (pipes A and B): both are adopted, each keeping its share of the DBUF (12.9.5), no mode set.
  Rig rig;
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kEdpType).dvo(kDvoDpA).aux(0x40));
  vbt.children.push_back(FakeVbtChild().type(kHdmiType).dvo(kDvoHdmiB).ddc(2));
  rig.vbt = vbt.build();
  rig.hw.edp_panel(drivertest::monitor_edid(false));
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  rig.r.define(dp_tp_status_offset(icl(), kPortA, 0)).reset_value(1u << 25);
  {
    IntelDisplaySklDisplayDevice firmware(rig.config());
    CHECK(firmware.initialize());
    const hardware::ScanoutPlacement both[2] = {{0, 0, 0, 1920, 1080}, {1, 1920, 0, 1920, 1080}};
    CHECK(firmware.apply_layout(both, 2, 3840, 1080));
    firmware.shutdown();
  }
  rig.r.clear_log();
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.taken_over());
  CHECK(dev.output(kPipeA)->active() && dev.output(kPipeB)->active());
  CHECK(dev.pipe_connector(kPipeA) == 0 && dev.pipe_connector(kPipeB) == 1);
  bool buffer_off = false;
  for (const auto& w : rig.r.writes()) buffer_off |= (w.offset == reg::DdiBufCtl(kPortA) || w.offset == reg::DdiBufCtl(kPortB)) && !(w.value & kEnable);
  CHECK(!buffer_off);
  const uint32_t a = buf_cfg(rig.r, kPipeA), b = buf_cfg(rig.r, kPipeB);
  CHECK(((a >> 16) & 0x7FFu) <= (b & 0x7FFu));   // no overlap
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_cold_start_hdmi();
  test_mode_change();
  test_suspend_resume();
  test_failures();
  test_hotplug_polling();
  test_fbc_present();
  test_takeover_keeps_firmware_mode();
  test_takeover_retires_unknown_port();
  test_edp_panel();
  test_layout_two_monitors();
  test_takeover_two_pipes();
  if (g_failed == 0) printf("IntelDisplaySklDisplayDeviceTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
