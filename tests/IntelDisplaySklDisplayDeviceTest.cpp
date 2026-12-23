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
#include <functional>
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

// A 4K60 EDID (594 MHz, +hsync +vsync) for a panel that needs DSC on two lanes.
std::vector<uint8_t> uhd_edid() {
  std::vector<uint8_t> e = drivertest::monitor_edid(false);
  const uint8_t dtd[18] = {0x08, 0xE8, 0x00, 0x30, 0xF2, 0x70, 0x5A, 0x80, 0xB0, 0x58, 0x8A, 0x00, 0, 0, 0, 0, 0, 0x1E};
  for (size_t i = 0; i < 18; ++i) e[54 + i] = dtd[i];
  drivertest::edid_checksum(e, 0);
  return e;
}

void test_edp_panel_dsc() {
  // An ICL laptop with a 4K eDP panel on two HBR2 lanes (8.64 Gb/s; 4K60 at 24 bpp needs 14.26): the panel decodes DSC (1, 2 and 4
  // slices, RGB, 8 bpc). Transcoder EDP compresses with the DSC A engines (VDSC PW2), 12 bpp, 4 slices on two engines (12.10).
  Rig rig;
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kEdpType).dvo(kDvoDpA).aux(0x40));
  rig.vbt = vbt.build();
  rig.hw.edp_panel(uhd_edid());
  auto& d = rig.hw.aux_a.dpcd;
  d[0x002] = 0x82;   // enhanced framing, two lanes
  d[0x060] = 0x01, d[0x061] = 0x11, d[0x064] = 0x0B, d[0x065] = 0x00, d[0x066] = 0x01;
  d[0x069] = 0x01, d[0x06A] = 0x02, d[0x06B] = 0x02, d[0x06C] = 8, d[0x06F] = 4;
  rig.r.define(dp_tp_status_offset(icl(), kPortA, 0)).reset_value(1u << 25);
  rig.host.memory.assign(40u << 20, 0xAB);   // 3840 x 2160 x 4 bytes
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.width() == 3840 && dev.height() == 2160 && dev.panel_lit());
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->plan().dsc && !out->plan().fec && out->plan().transcoder == kTranscoderEdp);
  CHECK(out != nullptr && out->plan().port_clock == 540000 && out->plan().lanes == 2 && out->plan().link_bpp_x16 == 12 * 16);
  CHECK(out != nullptr && out->plan().dsc_config.slices == 4);
  // DSS_CTL2: engines 0 and 1; DSS_CTL1: the small joiner of two engines; the PPS of engine 0 carries the bpp (PPS1).
  CHECK((rig.r.peek(reg::kDssCtl2) & (1u << 31 | 1u << 15)) == (1u << 31 | 1u << 15));
  CHECK((rig.r.peek(reg::kDssCtl1) & (1u << 30)) != 0);
  CHECK((rig.r.peek(reg::kDscaPictureParameterSet0 + 4) & 0x3FFu) == 12 * 16);
  // The sink decompresses (DPCD 0x160) and the buffer runs.
  CHECK(d[0x160] == 0x01 && rig.buffer_on(kPortA));
  // Released: the engines and the sink's decompression go off with the link.
  dev.release_panel();
  CHECK(!dev.panel_lit() && rig.r.peek(reg::kDssCtl2) == 0 && rig.r.peek(reg::kDssCtl1) == 0 && d[0x160] == 0x00);
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok && d[0x160] == 0x01 && (rig.r.peek(reg::kDssCtl2) & (1u << 31)) != 0);
  // A link that never trains: everything the commit did is undone, the sink's decompression included.
  dev.release_panel();
  rig.hw.never_trains = true;
  CHECK(dev.light_panel() == hardware::PanelLightStatus::LinkTraining && d[0x160] == 0x00 && rig.r.peek(reg::kDssCtl2) == 0);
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

void test_mbus_join_adlp() {
  // Alder Lake-P (version 13): one pipe A alone runs with the MBUS joined (12.9.5): MBUS_CTL join, 1x4 hashing, no pipe selected (the
  // pipe has a mode set), the joined DBOX A credits (6, Wa_22010947358); two pipes run un-joined, and the bus is un-joined first.
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  IntelDisplaySklDeviceConfig c = rig.config();
  DisplayInfo adlp;
  CHECK(base_capabilities(identify_pci(0x46A6), 13, 0, Stepping{'D', 0, false}, &adlp));
  adlp.reference_khz = 38400;
  c.info = adlp;
  c.pch = PchType::Adp;
  IntelDisplaySklDisplayDevice dev(c);
  const bool up = dev.initialize();
  CHECK(up && dev.pipe_connector(kPipeA) == 0);
  const uint32_t mbus = uint32_t(rig.r.peek(reg::kMbusCtl));
  CHECK((mbus & reg::kMbusJoin.mask()) != 0 && (mbus & reg::kMbusHashingModeMask.mask()) == reg::kMbusHashingMode1x4);
  CHECK((mbus & reg::kMbusJoinPipeSelectMask.mask()) == reg::kMbusJoinPipeSelectNone);
  CHECK((rig.r.peek(reg::PipeMbusDboxCtl(kPipeA)) & 0xFu) == 6);
  // Pipe A alone uses all four slices when joined.
  CHECK((rig.hw.r.peek(reg::DbufCtlS(3)) & (1u << 31)) != 0);
  // Its plane's DBUF range is in the joined numbering: the whole of the four slices is pipe A's.
  // (PLANE_BUF_CFG end [27:16] on 13: past the two slices pipe A has un-joined, short of the four by the cursor's blocks.)
  CHECK(((buf_cfg(rig.r, kPipeA) >> 16) & 0xFFFu) > 2 * dbuf_slice_blocks(adlp) && ((buf_cfg(rig.r, kPipeA) >> 16) & 0xFFFu) < 4 * 1024u);
  // Suspend un-joins with the core (7.1); resume lights pipe A again on the joined bus.
  CHECK(dev.suspend() == SuspendStatus::Ok);
  CHECK(dev.resume() == SuspendStatus::Ok && dev.output(kPipeA)->active());
  CHECK((rig.r.peek(reg::kMbusCtl) & reg::kMbusJoin.mask()) != 0 && (rig.r.peek(reg::PipeMbusDboxCtl(kPipeA)) & 0xFu) == 6);
  dev.shutdown();   // the picture stays lit for the next owner
  // The next owner takes the lit pipe over: its DBUF range is written un-joined, then the bus the pipe ran on joined is un-joined
  // (2x2 hashing, no pipe) and the pipe gets a vblank (12.9.5 un-join order).
  CHECK((rig.r.peek(reg::kMbusCtl) & reg::kMbusJoin.mask()) != 0);
  IntelDisplaySklDisplayDevice again(c);
  CHECK(again.initialize() && again.taken_over() && again.output(kPipeA)->active());
  const uint32_t after = uint32_t(rig.r.peek(reg::kMbusCtl));
  CHECK((after & reg::kMbusJoin.mask()) == 0 && (after & reg::kMbusHashingModeMask.mask()) == reg::kMbusHashingMode2x2);
  CHECK((after & reg::kMbusJoinPipeSelectMask.mask()) == reg::kMbusJoinPipeSelectNone);
  CHECK((rig.r.peek(reg::PipeMbusDboxCtl(kPipeA)) & 0xFu) == 4);   // ADL-P un-joined A credits
  again.shutdown();
}

// ------------------------------------------------------------------ self refresh (12.11) on the eDP panel

// The VBT of a laptop with PSR: the eDP child, block 9 (panel 0: idle frames `idle`, TP1/TP2 codes 0) and block 44 (PSR enabled for
// panel 0) unless `psr_enabled` is false.
std::vector<uint8_t> psr_vbt(bool psr_enabled, uint8_t idle = 2) {
  FakeVbt vbt;
  vbt.children.push_back(FakeVbtChild().type(kEdpType).dvo(kDvoDpA).aux(0x40));
  std::vector<uint8_t> psr(6 * 16, 0);
  psr[1] = idle;
  vbt.extra_blocks.push_back(FakeVbt::block(kBdbPsr, psr));
  std::vector<uint8_t> power(0x1A, 0);
  power[0x18] = psr_enabled ? 0x01 : 0x00;
  vbt.extra_blocks.push_back(FakeVbt::block(kBdbLfpPower, power));
  return vbt.build();
}

constexpr uint32_t kEdpPsrCtlEdp = 0x6F800, kEdpPsr2CtlEdp = 0x6F900, kDipCtlEdp = 0x6F200, kVscDataEdp = 0x6F320;
constexpr uint32_t kCursurfliveA = 0x700AC;
constexpr uint32_t kMasterCtl = 0x44200, kGfxMstr = 0x190010, kMiscIir = 0x44468, kSdeIir = 0xC4008, kShotplugDdi = 0xC4030;

// The interrupt levels of 14.1 on the device rig (GEN11: GFX_MSTR_IRQ display bit 16, DISPLAY_INT_CTL misc 22 and PCH 23), the misc,
// south and EDP_PSR IIRs write-one-to-clear, SHOTPLUG_CTL_DDI with its status nibbles write-one-to-clear.
void irq_levels(RegisterModel& r) {
  for (const uint32_t iir : {kMiscIir, kSdeIir, uint32_t(reg::kEdpPsrIir)}) r.define(iir).write_one_to_clear();
  r.define(kShotplugDdi).write_one_to_clear(0x33333333u);
  auto display = [&r]() -> uint32_t { return (r.peek(kMiscIir) ? 1u << 22 : 0u) | (r.peek(kSdeIir) ? 1u << 23 : 0u); };
  r.define(kMasterCtl).on_read([display](uint64_t v) -> uint64_t { return (v & 0x80000000u) | display(); });
  r.define(kGfxMstr).on_read([display](uint64_t v) -> uint64_t { return (v & 0x80000000u) | (display() ? 1u << 16 : 0u); });
}

struct PsrRig : Rig {
  bool nack_psr_cfg = false;   // the sink refuses the DP_PSR_EN_CFG write that sets the enable
  explicit PsrRig(uint8_t psr_version, bool vbt_psr = true) {
    vbt = psr_vbt(vbt_psr);
    hw.edp_panel(drivertest::monitor_edid(false));
    hw.aux_a.dpcd[0x070] = psr_version;   // 1: PSR1, 2: PSR2
    hw.aux_a.dpcd[0x071] = 0x00;          // setup time code 0: 330 us (23 lines of 1080p60)
    hw.aux_a.dpcd[0x2009] = 0x01;         // synchronisation latency 1 frame
    hw.aux_a.dpcd[0x02E] = 0x01;          // ALPM
    rig_tp_idle();
    irq_levels(r);
    std::function<void()> train = hw.aux_a.on_transfer;
    hw.aux_a.on_transfer = [this, train] {
      train();
      const std::vector<uint8_t> req = hw.aux_a.sent(5);
      const uint32_t address = (uint32_t(req[0] & 0xF) << 16) | uint32_t(req[1]) << 8 | req[2];
      if (nack_psr_cfg && (req[0] >> 4) == 0x8 && address == 0x170 && (req[4] & 1u)) hw.aux_a.script.push_back(ddcfake::FakeAuxSink::Outcome::NativeNack);
    };
  }
  void rig_tp_idle() { r.define(dp_tp_status_offset(icl(), kPortA, 0)).reset_value(1u << 25); }
  uint32_t vsc_word() const { return uint32_t(r.peek(kVscDataEdp)); }
  bool vsc_on() const { return (r.peek(kDipCtlEdp) & (1u << 20)) != 0; }
};

void test_edp_psr1() {
  PsrRig rig(1);
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize() && dev.panel_lit());
  const SklPsrPlan* plan = dev.psr_plan(0);
  CHECK(plan != nullptr && plan->wanted && plan->sink.psr && !plan->sink.psr2 && plan->vbt.present && plan->sink.sync_latency == 1);
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->psr_enabled() && out->psr_mode() == PsrMode::Psr1);
  CHECK(out != nullptr && out->psr_reason() == PsrReason::SinkNoPsr2);
  // 12.11.3: EDP_PSR_CTL enable with max(6, VBT 2, latency + 1) = 6 idle frames; the sink configured (0x170 enable, CRC
  // verification), the error interrupt unmasked and the other two masked.
  const uint32_t ctl = uint32_t(rig.r.peek(kEdpPsrCtlEdp));
  CHECK((ctl & kEnable) && (ctl & 0xFu) == 6 && ((ctl >> 20) & 0x1Fu) == 0x1F);
  CHECK((rig.hw.aux_a.dpcd[0x170] & 0x01) && (rig.hw.aux_a.dpcd[0x170] & 0x04) && !(rig.hw.aux_a.dpcd[0x170] & 0x40));
  CHECK((rig.r.peek(reg::kEdpPsrImr) & 7u) == 3u);
  // 12.16.6: the VSC SDP of PSR1 (revision 2, 8 bytes), header select 2, enabled (version 11: no Wa_14013475917).
  CHECK(rig.vsc_word() == 0x08020700u && rig.vsc_on() && ((rig.r.peek(kDipCtlEdp) >> 25) & 3u) == 2u);
  // The CPU draws: present() forces one update through CURSURFLIVE; nothing drawn, nothing written.
  dev.fill_rect(0, 0, 8, 8, 0x00FFFFFF);
  rig.r.clear_log();
  dev.present();
  CHECK(!rig.r.writes_to(kCursurfliveA).empty());
  rig.r.clear_log();
  dev.present();
  CHECK(rig.r.writes_to(kCursurfliveA).empty());
  // Released: PSR exits, the sink's configuration and the VSC go before the panel's power.
  dev.release_panel();
  CHECK(!(rig.r.peek(kEdpPsrCtlEdp) & kEnable) && rig.hw.aux_a.dpcd[0x170] == 0 && !rig.vsc_on());
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok);
  out = dev.output(kPipeA);
  CHECK(out != nullptr && out->psr_enabled() && (rig.r.peek(kEdpPsrCtlEdp) & kEnable));
  // An error interrupt (EDP_PSR_IIR bit 2 for transcoder EDP, through DE_MISC bit 19): PSR masked, off and kept off; the panel stays lit.
  rig.r.poke(reg::kEdpPsrIir, 1u << 2);
  rig.r.poke(kMiscIir, 1u << 19);
  CHECK(rig.host.fire());
  dev.service();
  CHECK(out != nullptr && !out->psr_enabled() && dev.panel_lit());
  CHECK(!(rig.r.peek(kEdpPsrCtlEdp) & kEnable) && (rig.r.peek(reg::kEdpPsrImr) & (1u << 2)) && !rig.vsc_on());
  rig.r.clear_log();
  dev.fill_rect(0, 0, 8, 8, 0);
  dev.present();
  CHECK(rig.r.writes_to(kCursurfliveA).empty());
}

void test_edp_psr2() {
  PsrRig rig(2);
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  // Ice Lake on transcoder EDP: PSR2 with hardware tracking (no selective fetch for a CPU-drawn surface).
  CHECK(out != nullptr && out->psr_mode() == PsrMode::Psr2 && out->psr_reason() == PsrReason::None);
  CHECK(out != nullptr && out->psr_config().hw_tracking && !out->psr_config().selective_fetch);
  CHECK((rig.r.peek(kEdpPsr2CtlEdp) & kEnable) && !(rig.r.peek(kEdpPsrCtlEdp) & kEnable));
  CHECK((rig.hw.aux_a.dpcd[0x170] & 0x41) == 0x41 && rig.hw.aux_a.dpcd[0x116] == 0x03);   // PSR2 enable; ALPM with lock-error IRQ_HPD
  CHECK(rig.vsc_word() == 0x0E040700u && rig.vsc_on());   // the PSR2 VSC header: revision 4, 14 bytes
  // The sink reports a link CRC error with an IRQ_HPD short pulse on pin A (ICP SHOTPLUG_CTL_DDI nibble 0, south IIR bit 16).
  rig.hw.aux_a.dpcd[0x2006] = 0x01;
  rig.r.poke_bits(kShotplugDdi, 1u);
  rig.r.poke(kSdeIir, 1u << 16);
  CHECK(rig.host.fire());
  dev.service();
  CHECK(out != nullptr && !out->psr_enabled() && dev.panel_lit());
  CHECK(!(rig.r.peek(kEdpPsr2CtlEdp) & kEnable) && rig.hw.aux_a.dpcd[0x170] == 0 && rig.hw.aux_a.dpcd[0x116] == 0);
  // A mode set starts it again (the error state belongs to the session that saw it).
  dev.release_panel();
  rig.hw.aux_a.dpcd[0x2006] = 0;
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok);
  out = dev.output(kPipeA);
  CHECK(out != nullptr && out->psr_mode() == PsrMode::Psr2);
  // Suspend and resume bring it back with the output.
  CHECK(dev.suspend() == SuspendStatus::Ok);
  CHECK(!(rig.r.peek(kEdpPsr2CtlEdp) & kEnable));
  CHECK(dev.resume() == SuspendStatus::Ok);
  out = dev.output(kPipeA);
  CHECK(out != nullptr && out->psr_mode() == PsrMode::Psr2 && (rig.r.peek(kEdpPsr2CtlEdp) & kEnable));
}

DisplayInfo adlp_info() {
  DisplayInfo adlp;
  CHECK(base_capabilities(identify_pci(0x46A6), 13, 0, Stepping{'D', 0, false}, &adlp));
  adlp.reference_khz = 38400;
  return adlp;
}

void test_edp_psr2_selective_fetch() {
  // Alder Lake-P (version 13): the eDP panel runs on transcoder A with PSR2 and selective fetch (12.11.4): the CPU's dirty rectangle
  // becomes the SU area of the next present().
  PsrRig rig(2);
  DisplayInfo adlp = adlp_info();
  rig.r.define(dp_tp_status_offset(adlp, kPortA, kTranscoderA)).reset_value(1u << 25);
  IntelDisplaySklDeviceConfig c = rig.config();
  c.info = adlp;
  c.pch = PchType::Adp;
  IntelDisplaySklDisplayDevice dev(c);
  CHECK(dev.initialize() && dev.panel_lit());
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->plan().transcoder == kTranscoderA);
  CHECK(out != nullptr && out->psr_mode() == PsrMode::Psr2 && out->psr_reason() == PsrReason::None);
  CHECK(out != nullptr && out->psr_config().selective_fetch && !out->psr_config().hw_tracking && out->selective_fetch());
  const uint32_t man_trk = reg::Psr2ManTrkCtl(kTranscoderA);
  const uint32_t sf_ctl = reg::SelFetchPlaneCtl(kPipeA, 0), sf_pos = reg::SelFetchPlanePos(kPipeA, 0);
  const uint32_t sf_offset = reg::SelFetchPlaneOffset(kPipeA, 0), sf_size = reg::SelFetchPlaneSize(kPipeA, 0);
  // Before the enable: a full update (ADL-P: partial frame bit 31 with continuous full frame bit 13), the plane's whole 1920 x 1080.
  CHECK(rig.r.peek(man_trk) == ((1u << 31) | (1u << 13)));
  CHECK(rig.r.peek(sf_ctl) == kEnable && rig.r.peek(sf_size) == ((1079u << 16) | 1919u) && rig.r.peek(sf_pos) == 0 && rig.r.peek(sf_offset) == 0);
  CHECK((rig.r.peek(reg::EdpPsr2Ctl(kTranscoderA)) & kEnable) != 0);
  // ADL-P has no SU-tracking bit and keeps HW tracking out of the way through CHICKEN_PAR1_1 where the part has it.
  CHECK(!(rig.r.peek(reg::EdpPsr2Ctl(kTranscoderA)) & (1u << 30)));
  // The CPU draws lines 203-212: the area is 200-215 (Y granularity 4), PSR2_MAN_TRK_CTL start [28:16] 200, end [12:0] 215, the plane
  // fetches those 16 lines from line 200 of the surface, armed by PLANE_SURF (same address); no forced full update.
  // (What start-up drew is sent first: the whole screen.)
  dev.present();
  CHECK(out != nullptr && out->last_su_area().y1 == 0 && out->last_su_area().y2 == 1080);
  dev.fill_rect(100, 203, 50, 10, 0x00FFFFFF);
  rig.r.clear_log();
  dev.present();
  CHECK(rig.r.peek(man_trk) == ((1u << 31) | (200u << 16) | 215u));
  CHECK(rig.r.peek(sf_pos) == (200u << 16) && rig.r.peek(sf_offset) == (200u << 16) && rig.r.peek(sf_size) == ((15u << 16) | 1919u));
  CHECK(rig.r.peek(sf_ctl) == kEnable);
  CHECK(!rig.r.writes_to(reg::PlaneSurf(kPipeA, 0)).empty() && rig.r.peek(reg::PlaneSurf(kPipeA, 0)) == rig.host.ggtt);
  CHECK(rig.r.writes_to(kCursurfliveA).empty());
  CHECK(out != nullptr && !out->last_su_area().full_update && out->last_su_area().y1 == 200 && out->last_su_area().y2 == 216);
  // The bottom lines: the area ends at the active height.
  dev.fill_rect(0, 1078, 4, 2, 0);
  dev.present();
  CHECK(rig.r.peek(man_trk) == ((1u << 31) | (1076u << 16) | 1079u));
  // Nothing drawn: nothing written.
  rig.r.clear_log();
  dev.present();
  CHECK(rig.r.writes_to(man_trk).empty() && rig.r.writes_to(reg::PlaneSurf(kPipeA, 0)).empty());
  // Released: PSR off first, then every plane's selective fetch enable cleared (12.11.4).
  dev.release_panel();
  CHECK(rig.r.peek(sf_ctl) == 0 && !(rig.r.peek(reg::EdpPsr2Ctl(kTranscoderA)) & kEnable));
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok);
  out = dev.output(kPipeA);
  CHECK(out != nullptr && out->selective_fetch() && rig.r.peek(sf_ctl) == kEnable);
  // An error interrupt keeps PSR off: present() no longer programs an area.
  rig.hw.aux_a.dpcd[0x2006] = 0x01;
  rig.r.poke_bits(kShotplugDdi, 1u);
  rig.r.poke(kSdeIir, 1u << 16);
  (void)rig.host.fire();
  dev.service();
  CHECK(out != nullptr && !out->psr_enabled() && !out->selective_fetch() && rig.r.peek(sf_ctl) == 0);
  rig.r.clear_log();
  dev.fill_rect(0, 0, 8, 8, 0);
  dev.present();
  CHECK(rig.r.writes_to(man_trk).empty());
}

// ------------------------------------------------------------------ LSPCON (12.5.7)

// A board with a MegaChips LSPCON on port B (AUX B) in front of an HDMI connector: the chip's DPCD (DP 1.2, HBR2 x4, branch OUI
// 00-60-AD), its dual-mode registers at I2C 0x40 (the mode-change register 0x40 takes effect on the current mode 0x41), the HDMI
// monitor's EDID over I2C-over-AUX, and link training that completes at once.
struct LspconRig : Rig {
  static constexpr uint16_t kDualModeType = 0x60D6;   // DP with TMDS and HDMI (DP++)
  static constexpr uint8_t kDvoDpB = 7, kAuxB = 0x10;
  ddcfake::FakeAuxSink aux_b{r, 0x64110};
  bool parade_busy = false;   // the Parade AVI control (DPCD 0x51E) never leaves busy
  explicit LspconRig(uint32_t oui = 0x0060AD, bool vbt_flag = true) {
    FakeVbt v;
    FakeVbtChild child = FakeVbtChild().type(kDualModeType).dvo(kDvoDpB).ddc(kPinB).aux(kAuxB);
    if (vbt_flag) child.u8(0x17, 0x04);   // byte 0x17 bit 2: LSPCON (BDB 192+)
    v.children.push_back(child);
    vbt = v.build();
    aux_b.dpcd[0x000] = 0x12, aux_b.dpcd[0x001] = 0x14, aux_b.dpcd[0x002] = 0x84, aux_b.dpcd[0x005] = 0x01;
    aux_b.dpcd[0x500] = uint8_t(oui >> 16), aux_b.dpcd[0x501] = uint8_t(oui >> 8), aux_b.dpcd[0x502] = uint8_t(oui);
    aux_b.i2c.add_edid(drivertest::monitor_edid(true));
    ddcfake::FakeI2cDevice chip;
    chip.memory.assign(256, 0);
    const char id[] = "DP-HDMI ADAPTOR\x04";
    for (uint32_t i = 0; i < 16; ++i) chip.memory[i] = uint8_t(id[i]);
    chip.memory[0x10] = 0xA8;
    chip.memory[0x41] = 0;   // LS mode after power-on
    aux_b.i2c.devices[0x40] = chip;
    aux_b.on_transfer = [this] {
      auto chip_at = aux_b.i2c.devices.find(0x40);
      if (chip_at != aux_b.i2c.devices.end() && chip_at->second.memory.size() > 0x41) {
        std::vector<uint8_t>& m = chip_at->second.memory;
        m[0x41] = m[0x40] & 1u;
      }
      if (!parade_busy) aux_b.dpcd[0x51E] &= 0x7F;   // the Parade firmware takes each block at once
      const uint8_t pattern = aux_b.dpcd[0x102] & 0x0F;
      const uint8_t lane = pattern == 0 ? 0 : pattern == 1 ? 0x1 : 0x7;
      aux_b.dpcd[0x202] = aux_b.dpcd[0x203] = uint8_t(lane | lane << 4);
      aux_b.dpcd[0x204] = pattern > 1 ? 0x01 : 0x00;
    };
    r.define(dp_tp_status_offset(icl(), kPortB, 0)).reset_value(1u << 25);
  }
  uint8_t chip_mode() { return aux_b.i2c.devices[0x40].memory[0x41]; }
};

void test_lspcon_hdmi() {
  LspconRig rig;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.connector_count() == 1);
  const SklConnector* c = dev.connector(0);
  CHECK(c != nullptr && c->lspcon && c->kind == SklOutputKind::Dp && !c->dual_mode);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.connected && info.type == ConnectorType::Hdmi && info.preferred_width == 1920);
  CHECK(info.name[0] == 'H' && info.name[5] == '1');
  // The chip was found and switched from LS to PCON mode; the vendor from the branch OUI.
  CHECK(dev.lspcon_status(0) == LspconStatus::Ok && dev.lspcon(0) != nullptr && dev.lspcon(0)->vendor() == LspconVendor::Mca);
  CHECK(rig.chip_mode() == 1);
  // Pipe A runs DP SST on port B (TRANS_DDI_FUNC_CTL mode select 2), trained with the chip at HBR2.
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->active() && out->plan().drive == SklOutputKind::Dp && out->plan().port_clock <= 540000);
  CHECK((rig.func(0) & kEnable) && ((rig.func(0) >> 24) & 7u) == 2);
  CHECK(rig.buffer_on(kPortB));
  // The AVI infoframe (type 0x82, version 2, 13 bytes) went into the MCA window at DPCD 0x5C0 and was kicked off; the transcoder's
  // own DIP AVI slot stays off.
  CHECK(rig.aux_b.dpcd[0x5C0] == 0x82 && rig.aux_b.dpcd[0x5C1] == 2 && rig.aux_b.dpcd[0x5C2] == 13 && (rig.aux_b.dpcd[0x5DF] & 0x03) == 0x01);
  CHECK(out != nullptr && out->lspcon_status() == LspconStatus::Ok);
  CHECK((rig.r.peek(kVideoDipCtl) & (1u << 12)) == 0);   // VIDEO_DIP_CTL of transcoder A: AVI enable [12]
  // Suspend; the chip comes back in LS mode: resume waits for the port's hot-plug live state, switches to PCON and lights again.
  CHECK(dev.suspend() == SuspendStatus::Ok);
  rig.aux_b.i2c.devices[0x40].memory[0x40] = 0;
  rig.aux_b.i2c.devices[0x40].memory[0x41] = 0;
  rig.r.poke(0xC4000, hpd_sde_bits(icl(), PchType::Icp, 1u << c->hpd_pin));   // SDEISR: the pin is live
  CHECK(dev.resume() == SuspendStatus::Ok);
  CHECK(rig.chip_mode() == 1 && dev.output(kPipeA) != nullptr && dev.output(kPipeA)->active());
  // Pulled out across a suspend (the live state never comes): the output stays off, the resume says so.
  CHECK(dev.suspend() == SuspendStatus::Ok);
  rig.r.poke(0xC4000, 0);
  CHECK(dev.resume() == SuspendStatus::Outputs);
  CHECK(dev.lspcon_status(0) == LspconStatus::HotplugTimeout && (dev.output(kPipeA) == nullptr || !dev.output(kPipeA)->active()));
}

void test_lspcon_refused() {
  {
    // A chip of another vendor: refused (12.5.7), nothing lit, the connector shows nothing.
    LspconRig rig(0x001234);
    IntelDisplaySklDisplayDevice dev(rig.config());
    (void)dev.initialize();
    ConnectorInfo info;
    CHECK(dev.connector_info(0, &info) && !info.connected && info.type == ConnectorType::Hdmi);
    CHECK(dev.lspcon_status(0) == LspconStatus::UnknownVendor && !(rig.func(0) & kEnable));
  }
  {
    // No chip answers at I2C 0x40: probed again at the next look, found once it answers.
    LspconRig rig;
    rig.aux_b.i2c.devices.erase(0x40);
    IntelDisplaySklDisplayDevice dev(rig.config());
    (void)dev.initialize();
    CHECK(dev.lspcon_status(0) == LspconStatus::I2cError && (dev.output(kPipeA) == nullptr || !dev.output(kPipeA)->active()));
    LspconRig good;
    rig.aux_b.i2c.devices[0x40] = good.aux_b.i2c.devices[0x40];
    CHECK(dev.refresh_connectors());
    CHECK(dev.lspcon_status(0) == LspconStatus::Ok && rig.chip_mode() == 1);
  }
  {
    // A Parade chip that never takes the AVI frame (DPCD 0x51E busy): the mode set fails and is undone (12.5.7 / 12.1.3).
    LspconRig rig(0x001CF8);
    rig.parade_busy = true;
    rig.aux_b.dpcd[0x51E] = 0x80;
    IntelDisplaySklDisplayDevice dev(rig.config());
    (void)dev.initialize();
    CHECK(dev.lspcon_status(0) == LspconStatus::Ok && dev.lspcon(0)->vendor() == LspconVendor::Parade);
    const IntelDisplaySklOutput* out = dev.output(kPipeA);
    CHECK(out == nullptr || (!out->active() && out->lspcon_status() == LspconStatus::InfoframeTimeout));
    CHECK(!(rig.func(0) & kEnable) && !rig.buffer_on(kPortB));
    // The chip takes it once it is no longer busy: the next mode set lights.
    rig.parade_busy = false;
    rig.aux_b.dpcd[0x51E] = 0;
    CHECK(dev.set_display_mode(0, 1920, 1080));
    CHECK(dev.output(kPipeA) != nullptr && dev.output(kPipeA)->active() && dev.output(kPipeA)->lspcon_status() == LspconStatus::Ok);
    // Four 8-byte blocks, each kicked off with 0x80 | block (the last one, 3, stays in the data window: the payload's tail, zeros).
    uint32_t kicks = 0;
    for (const std::vector<uint8_t>& req : rig.aux_b.requests) {
      const uint32_t address = (uint32_t(req[0] & 0xF) << 16) | uint32_t(req[1]) << 8 | req[2];
      if ((req[0] >> 4) == 0x8 && address == 0x51E && req.size() > 4 && (req[4] & 0x80u)) ++kicks;
    }
    CHECK(kicks == 4 && (rig.aux_b.dpcd[0x51E] & 0x7Fu) == 3 && rig.aux_b.dpcd[0x516] == 0);
  }
  {
    // The same board without the VBT flag: a plain DP++ port; the DP side answers, so it is a DisplayPort connector.
    LspconRig rig(0x0060AD, false);
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(dev.initialize());
    ConnectorInfo info;
    CHECK(dev.connector_info(0, &info) && info.type == ConnectorType::DisplayPort && dev.lspcon(0) == nullptr);
    CHECK(dev.lspcon_status(0) == LspconStatus::NotProbed && rig.chip_mode() == 0);
  }
}

void test_edp_psr_refused() {
  {
    // The VBT gives the device no PSR: nothing is written, the reason says so.
    PsrRig rig(1, false);
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(dev.initialize() && dev.panel_lit());
    const IntelDisplaySklOutput* out = dev.output(kPipeA);
    CHECK(out != nullptr && !out->psr_enabled() && out->psr_reason() == PsrReason::NoVbtPsr);
    CHECK(rig.r.writes_to(kEdpPsrCtlEdp).empty() && rig.hw.aux_a.dpcd[0x170] == 0 && !rig.vsc_on());
  }
  {
    // A panel without PSR: no PSR data at all.
    PsrRig rig(0);
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(dev.initialize() && dev.panel_lit());
    CHECK(dev.psr_plan(0) != nullptr && !dev.psr_plan(0)->wanted && !dev.output(kPipeA)->psr_enabled());
  }
  {
    // The sink refuses the configuration write: PSR stays off, the VSC is taken back, the panel is lit.
    PsrRig rig(1);
    rig.nack_psr_cfg = true;
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(dev.initialize() && dev.panel_lit());
    const IntelDisplaySklOutput* out = dev.output(kPipeA);
    CHECK(out != nullptr && !out->psr_enabled() && out->psr_status() == PsrStatus::AuxFailed);
    CHECK(!(rig.r.peek(kEdpPsrCtlEdp) & kEnable) && !rig.vsc_on() && !(rig.hw.aux_a.dpcd[0x170] & 1u));
  }
  // The VSC headers of 12.16.6 per mode.
  uint8_t h[4] = {};
  CHECK(!skl_psr_vsc_header(PsrMode::None, h));
  CHECK(skl_psr_vsc_header(PsrMode::PanelReplay, h) && h[0] == 0 && h[1] == 7 && h[2] == 6 && h[3] == 0x10);
}

void test_takeover_retires_mst_stream() {
  // The firmware left an MST stream on port A (transcoder EDP's TRANS_DDI_FUNC_CTL in MST mode) and an HDMI monitor on pipe B. The
  // MST stream cannot be kept (7.2): it is switched off in the order of 12.5.5 (VC payload, transcoder, the sink's payload table
  // cleared, MST off in the sink, the link down), and only pipe B is adopted, with the DBUF of the set that stays.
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
  const uint32_t func_edp = uint32_t(rig.r.peek(reg::TransDdiFuncCtl(kTranscoderEdp)));
  rig.r.poke(reg::TransDdiFuncCtl(kTranscoderEdp), (func_edp & ~(7u << 24)) | (3u << 24));   // mode select 3: DP MST
  rig.hw.aux_a.dpcd[0x111] = 0x01;                 // MSTM_CTRL: MST on
  rig.hw.aux_a.dpcd[0x2C0] = 0x01;                 // the payload table reports its updates
  rig.r.clear_log();
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.taken_over() && dev.firmware_state().active_pipes() == 3);
  CHECK(!dev.output(kPipeA)->active() && dev.pipe_connector(kPipeA) == ~0u);
  CHECK(dev.output(kPipeB)->active() && dev.pipe_connector(kPipeB) == 1 && dev.primary_connector() == 1);
  CHECK(!rig.buffer_on(kPortA) && rig.buffer_on(kPortB));
  CHECK(!(rig.r.peek(0x7F008) & kEnable) && rig.func(kTranscoderEdp) == 0);
  CHECK(rig.hw.aux_a.dpcd[0x1C0] == 0 && rig.hw.aux_a.dpcd[0x1C1] == 0 && rig.hw.aux_a.dpcd[0x1C2] == 0x3F);   // the table cleared
  CHECK(rig.hw.aux_a.dpcd[0x111] == 0 && rig.hw.aux_a.dpcd[0x600] == 0x02);   // MST off, the sink in D3
  // Pipe B's buffer was never switched off and its plane points at the new surface; the framebuffer is pipe B's picture.
  bool b_off = false;
  for (const auto& w : rig.r.writes()) b_off |= w.offset == reg::DdiBufCtl(kPortB) && !(w.value & kEnable);
  CHECK(!b_off && rig.surface(kPipeB) == uint32_t(rig.host.ggtt) && dev.width() == 1920);
}

void test_takeover_retires_joined_set() {
  // Alder Lake-P: the firmware ran pipes A and B as a big-joiner set (ICL_PIPE_DSS_CTL1 joiner bits, pipe A the primary). A joined
  // set is not kept: both pipes go off with their DSC engines and joiner bits (12.1.4, 12.10.4), then the monitor is lit by a mode set.
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  IntelDisplaySklDeviceConfig c = rig.config();
  DisplayInfo adlp;
  CHECK(base_capabilities(identify_pci(0x46A6), 13, 0, Stepping{'D', 0, false}, &adlp));
  adlp.reference_khz = 38400;
  c.info = adlp;
  c.pch = PchType::Adp;
  {
    IntelDisplaySklDisplayDevice firmware(c);
    CHECK(firmware.initialize() && firmware.pipe_connector(kPipeA) == 0);
    firmware.shutdown();
  }
  constexpr uint32_t kBigJoiner = 1u << 29, kBigPrimary = 1u << 28;
  rig.r.poke(reg::IclPipeDssCtl1(kPipeA), kBigJoiner | kBigPrimary);
  rig.r.poke(reg::IclPipeDssCtl1(kPipeB), kBigJoiner);
  rig.r.clear_log();
  IntelDisplaySklDisplayDevice dev(c);
  CHECK(dev.initialize());
  CHECK(!dev.taken_over() && dev.pipe_connector(kPipeA) == 0);
  // The set went off (both pipes' joiner bits cleared, the buffer switched off once) before the mode set lit pipe A alone.
  bool off = false, a_cleared = false, b_cleared = false;
  for (const auto& w : rig.r.writes()) {
    off |= w.offset == reg::DdiBufCtl(kPortB) && !(w.value & kEnable);
    a_cleared |= w.offset == reg::IclPipeDssCtl1(kPipeA) && (w.value & (kBigJoiner | kBigPrimary)) == 0;
    b_cleared |= w.offset == reg::IclPipeDssCtl1(kPipeB) && (w.value & kBigJoiner) == 0;
  }
  CHECK(off && a_cleared && b_cleared);
  CHECK(rig.buffer_on(kPortB) && !(rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & kBigJoiner) && !(rig.r.peek(reg::IclPipeDssCtl1(kPipeB)) & kBigJoiner));
  CHECK(dev.output(kPipeA)->active() && dev.output(kPipeA)->plan().pipes() == 1 && !dev.output(kPipeB)->active());
  dev.shutdown();
}

// An HDMI 2.0 monitor whose 4K modes come from its CTA video data block (1080p native, VIC 97: 3840x2160p60 at 594 MHz, VIC 118:
// 3840x2160p120 at 1188 MHz), with an HF-VSDB (600 MHz, SCDC) and the 720p DTD.
std::vector<uint8_t> hdmi20_vic_edid() {
  std::vector<uint8_t> e = drivertest::monitor_edid(true);
  uint8_t* x = &e[128];
  for (size_t i = 4; i < 127; ++i) x[i] = 0;
  const uint8_t collection[] = {0x43, 0x90, 97, 118,                                 // video data block
                                0x65, 0x03, 0x0C, 0x00, 0x10, 0x00,                  // HDMI vendor block
                                0x67, 0xD8, 0x5D, 0xC4, 0x01, 120, 0x80, 0x00};      // HF-VSDB: 600 MHz, SCDC present
  size_t n = 4;
  for (const uint8_t b : collection) x[n++] = b;
  x[2] = uint8_t(n);
  for (size_t i = 0; i < 18; ++i) x[n + i] = drivertest::kDtd720p[i];
  drivertest::edid_checksum(e, 1);
  return e;
}

void test_hdmi_cta_formats() {
  Rig rig;
  rig.hw.plug(kPinB, hdmi20_vic_edid());
  ddcfake::FakeI2cDevice scdc;
  scdc.memory.assign(256, 0);
  scdc.memory[0x21] = 0x01;   // Scrambling_Status: the sink descrambles
  rig.hw.gmbus.pins[kPinB].devices[0x54] = scdc;
  rig.host.memory.assign(3840u * 2160u * 4u, 0xAB);   // room for a 4K picture
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  // The preferred DTD is lit first.
  CHECK(dev.width() == 1920 && dev.height() == 1080 && dev.output(kPipeA)->plan().port_clock == 148500);
  // The modes: 1080p, 720p and 3840x2160 from the VICs; VIC 16 is the DTD again.
  CHECK(dev.mode_count() == 3);
  DisplayMode m;
  CHECK(dev.mode_info(2, &m) && m.width == 3840 && m.height == 2160);
  // The device's own list leaves out the 120 Hz format: 1188 MHz is beyond HDMI 2.0's 600 MHz.
  MonitorMode modes[8];
  CHECK(dev.device_modes(0, modes, 8) == 3 && modes[2].width == 3840 && modes[2].refresh_millihz == 60000);
  CHECK(dev.mode_available(0, 3840, 2160));
  // 3840x2160 is lit at 60 Hz (VIC 97, the drivable one of that size) with scrambling and the high TMDS character rate.
  CHECK(dev.set_display_mode(0, 3840, 2160) && dev.width() == 3840 && dev.height() == 2160);
  const SklOutputPlan& plan = dev.output(kPipeA)->plan();
  CHECK(plan.port_clock == 594000 && plan.hdmi_scrambling && plan.modeset.mode.htotal == 4400 && plan.modeset.mode.vtotal == 2250);
  CHECK(rig.hw.gmbus.pins[kPinB].devices[0x54].memory[0x20] == 0x03);   // TMDS_Config: scrambling on, ratio 1/40
  CHECK(rig.buffer_on(kPortB) && rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  // 120 Hz at this size is the 1188 MHz format: refused, the picture stays at 60 Hz.
  CHECK(dev.can_set_refresh(0) && !dev.set_refresh(0, 120000));
  CHECK(dev.width() == 3840 && dev.output(kPipeA)->active() && dev.output(kPipeA)->plan().port_clock == 594000);
  CHECK(dev.set_refresh(0, 60000) && dev.output(kPipeA)->plan().port_clock == 594000);
  // Back to 1080p: scrambling off at the sink.
  CHECK(dev.set_display_mode(0, 1920, 1080) && !dev.output(kPipeA)->plan().hdmi_scrambling);
  CHECK(rig.hw.gmbus.pins[kPinB].devices[0x54].memory[0x20] == 0x00);
  // Without SCDC in the EDID (an HDMI 1.4 monitor naming the same VICs), the 4K format is not offered at all.
  Rig old;
  std::vector<uint8_t> e = hdmi20_vic_edid();
  e[128 + 4 + 4 + 6] = 0x00;   // the HF-VSDB header: a zero-length reserved block, the bytes after it are not a block either
  for (size_t i = 128 + 4 + 4 + 6; i < 128 + 4 + 4 + 6 + 8; ++i) e[i] = 0;
  drivertest::edid_checksum(e, 1);
  old.hw.plug(kPinB, e);
  IntelDisplaySklDisplayDevice dev14(old.config());
  CHECK(dev14.initialize() && dev14.mode_count() == 2 && !dev14.mode_available(0, 3840, 2160));
  CHECK(!dev14.set_display_mode(0, 3840, 2160) && dev14.width() == 1920);
}

// An external DisplayPort monitor whose native mode only DisplayID can describe: 5120x2880 at 60 Hz, 938.25 MHz (a DTD stops at
// 655.35 MHz), in a DisplayID 2.0 section as a type VII timing marked preferred, next to a 1080p DTD in the base block.
std::vector<uint8_t> dp_5k_edid() {
  std::vector<uint8_t> e = drivertest::monitor_edid(false);
  drivertest::add_displayid(e, 0x20, {{0x22, 0x00, drivertest::did_timing(938250, 0x80, 5120, 160, 48, 32, 2880, 82, 3, 5)}});
  return e;
}

void test_dp_displayid_5k() {
  Rig rig;
  FakeVbt vbt;
  constexpr uint8_t kDvoDpB = 7, kAuxB = 0x10;
  vbt.children.push_back(FakeVbtChild().type(kDpType).dvo(kDvoDpB).aux(kAuxB));
  rig.vbt = vbt.build();
  rig.hw.dp_monitor(dp_5k_edid());
  rig.r.define(dp_tp_status_offset(icl(), kPortB, 0)).reset_value(1u << 25);   // DP_TP_STATUS idle done
  rig.host.memory.assign(5120u * 2880u * 4u, 0xAB);
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  // The base block's DTD is the preferred timing (EDID 1.4); the 5K mode is listed from DisplayID.
  CHECK(dev.width() == 1920 && dev.height() == 1080 && dev.mode_count() == 2);
  DisplayMode m;
  CHECK(dev.mode_info(1, &m) && m.width == 5120 && m.height == 2880 && dev.mode_available(0, 5120, 2880));
  // 22.5 Gb/s at 24 bpp: HBR3 on four lanes (25.92 Gb/s of payload), uncompressed, one pipe (938 MHz is within one pipe's
  // two pixels per clock on version 11, and 5120 within its width).
  CHECK(dev.set_display_mode(0, 5120, 2880) && dev.width() == 5120 && dev.height() == 2880);
  const SklOutputPlan& plan = dev.output(kPipeA)->plan();
  CHECK(plan.port_clock == 810000 && plan.lanes == 4 && !plan.dsc && plan.pipe_mask() == 1u && plan.modeset.dp);
  CHECK(plan.modeset.mode.clock_khz == 938250 && plan.modeset.mode.htotal == 5280 && plan.modeset.mode.vtotal == 2962);
  CHECK(rig.buffer_on(kPortB) && rig.hw.aux_b.dpcd[0x100] == 0x1E && (rig.hw.aux_b.dpcd[0x101] & 0x1F) == 4);
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  // Suspend and resume bring the 5K mode back.
  CHECK(dev.suspend() == SuspendStatus::Ok && !rig.buffer_on(kPortB));
  CHECK(dev.resume() == SuspendStatus::Ok && dev.width() == 5120 && dev.output(kPipeA)->plan().port_clock == 810000);
  // A monitor of HBR2 (17.28 Gb/s of payload on four lanes) without DSC cannot carry it: the mode is not offered, and asking for it
  // changes nothing.
  Rig slow;
  slow.vbt = rig.vbt;
  slow.hw.dp_monitor(dp_5k_edid());
  slow.hw.aux_b.dpcd[0x001] = 0x14;
  slow.r.define(dp_tp_status_offset(icl(), kPortB, 0)).reset_value(1u << 25);
  slow.host.memory.assign(5120u * 2880u * 4u, 0xAB);
  IntelDisplaySklDisplayDevice hbr2(slow.config());
  CHECK(hbr2.initialize() && hbr2.mode_count() == 1 && !hbr2.mode_available(0, 5120, 2880));
  MonitorMode modes[4];
  CHECK(hbr2.device_modes(0, modes, 4) == 1 && modes[0].width == 1920);
  CHECK(!hbr2.set_display_mode(0, 5120, 2880) && hbr2.width() == 1920 && hbr2.output(kPipeA)->plan().port_clock <= 540000);
}

// An 8K DisplayPort monitor that names its 7680x4320 mode only by VIC 196 (30 Hz, 1188 MHz) in a CTA video data block, next to the
// 1080p DTD of the base block and the 720p DTD of the extension.
std::vector<uint8_t> dp_8k_vic_edid() {
  std::vector<uint8_t> e = drivertest::monitor_edid(true);
  uint8_t* x = &e[128];
  for (size_t i = 4; i < 127; ++i) x[i] = 0;
  x[4] = 0x41, x[5] = 196;   // video data block: VIC 196
  x[2] = 6;
  for (size_t i = 0; i < 18; ++i) x[6 + i] = drivertest::kDtd720p[i];
  drivertest::edid_checksum(e, 1);
  return e;
}

// DP_TP_STATUS of an ICL port (one per port below version 12): idle done, and FEC decoding live [28] while DP_TP_CTL has FEC [30].
void fec_follows(RegisterModel& r, uint8_t port) {
  const uint32_t ctl = dp_tp_ctl_offset(icl(), port, 0);
  r.define(dp_tp_status_offset(icl(), port, 0)).on_read([&r, ctl](uint64_t) -> uint64_t {
    return (1u << 25) | ((r.peek(ctl) & (1u << 30)) != 0 ? 1u << 28 : 0u);
  });
}

// An eDP MSO panel (12.5.2): two SST links over the four lanes, each a 964-pixel segment that overlaps its neighbour by 4 pixels. The
// EDID's DTD is one segment (74.25 MHz), its DisplayID 2.0 VESA block the overlap; the picture is 1920 x 1080 at 148.5 MHz.
std::vector<uint8_t> mso_panel_edid(uint8_t mso_byte) {
  std::vector<uint8_t> e = drivertest::monitor_edid(false);
  const uint8_t dtd[18] = {0x01, 0x1D, 0xC4, 0x8C, 0x30, 0x38, 0x2D, 0x40, 0x2C, 0x16, 0x45, 0x00, 0, 0, 0, 0, 0, 0x1E};
  for (size_t i = 0; i < 18; ++i) e[54 + i] = dtd[i];
  drivertest::edid_checksum(e, 0);
  drivertest::add_displayid(e, 0x20, {{0x7E, 0x00, {0x3A, 0x02, 0x92, 0x00, mso_byte}}});
  return e;
}

void test_edp_mso() {
  // Alder Lake-P: the panel on transcoder A with PSR2 and selective fetch; MSO with Wa_14014971492 (the SU area starts at line 0).
  PsrRig rig(2);
  rig.hw.aux_a.i2c.add_edid(mso_panel_edid(0x24));
  rig.hw.aux_a.dpcd[0x7A4] = 0x02;   // two SST links
  DisplayInfo adlp = adlp_info();
  rig.r.define(dp_tp_status_offset(adlp, kPortA, kTranscoderA)).reset_value(1u << 25);
  IntelDisplaySklDeviceConfig c = rig.config();
  c.info = adlp;
  c.pch = PchType::Adp;
  IntelDisplaySklDisplayDevice dev(c);
  CHECK(dev.initialize() && dev.panel_lit() && dev.width() == 1920 && dev.height() == 1080);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.preferred_width == 1920);
  const IntelDisplaySklOutput* out = dev.output(kPipeA);
  CHECK(out != nullptr && out->plan().transcoder == kTranscoderA && !out->plan().dsc && out->plan().pipes() == 1);
  const ModesetConfig& m = out->plan().modeset;
  CHECK(m.mso_links == 2 && m.mso_overlap == 4 && m.mode.hdisplay == 1920 && m.mode.clock_khz == 148500);
  CHECK(m.segment.hdisplay == 964 && m.segment.htotal == 1104 && m.segment.clock_khz == 74250);
  // Every lane, the lowest rate that carries 148.5 MHz at 24 bpp: RBR x4.
  CHECK(out->plan().lanes == 4 && out->plan().port_clock == 162000);
  // Link M/N follow one segment's clock; data M is scaled up by the links (the whole picture's data rate).
  CHECK(m.m_n.link_n != 0 && m.m_n.data_n != 0);
  const double link = double(m.m_n.link_m) / m.m_n.link_n, data = double(m.m_n.data_m) / m.m_n.data_n;
  CHECK(link > 74250.0 / 162000 * 0.999 && link < 74250.0 / 162000 * 1.001);
  CHECK(data > 0.6875 * 0.999 && data < 0.6875 * 1.001);
  // The transcoder runs the segment's timing; the pipe source is the whole picture.
  CHECK(rig.r.peek(reg::TransHtotal(kTranscoderA)) == ((1103u << 16) | 963u));
  CHECK(rig.r.peek(reg::Pipesrc(kPipeA)) == ((1919u << 16) | 1079u));
  // ICL_PIPE_DSS_CTL1: splitter on, two segments ([26:25] 0), 4 pixels overlap, written before the link trained.
  const uint32_t dss = uint32_t(rig.r.peek(reg::IclPipeDssCtl1(kPipeA)));
  CHECK((dss & (1u << 31)) != 0 && ((dss >> 25) & 3u) == 0 && ((dss >> 16) & 0xFu) == 4);
  // Wa_14014971492: a dirty rectangle in the middle still updates from line 0.
  CHECK(out->psr_mode() == PsrMode::Psr2 && out->selective_fetch());
  dev.present();
  dev.fill_rect(100, 203, 50, 10, 0x00FFFFFF);
  dev.present();
  CHECK(!out->last_su_area().full_update && out->last_su_area().y1 == 0 && out->last_su_area().y2 == 216);
  // Released: the splitter goes off with the link; lit again, back on; suspend and resume keep the split.
  dev.release_panel();
  CHECK(!dev.panel_lit() && (rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & (1u << 31)) == 0);
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok && (rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & (1u << 31)) != 0);
  CHECK(dev.suspend() == SuspendStatus::Ok && dev.resume() == SuspendStatus::Ok && dev.output(kPipeA)->active());
  CHECK((rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & (1u << 31)) != 0 && dev.output(kPipeA)->plan().modeset.mso_links == 2);
  // A link that never trains: the splitter is undone with the rest.
  dev.release_panel();
  rig.hw.never_trains = true;
  CHECK(dev.light_panel() == hardware::PanelLightStatus::LinkTraining && (rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & (1u << 31)) == 0);
  rig.hw.never_trains = false;
  // The next owner finds the splitter on: the pipe is switched off and lit again by a mode set of its own, split the same way.
  CHECK(dev.light_panel() == hardware::PanelLightStatus::Ok);
  dev.shutdown();
  IntelDisplaySklDisplayDevice again(c);
  CHECK(again.initialize() && again.panel_lit() && again.width() == 1920);
  CHECK(again.output(kPipeA) != nullptr && again.output(kPipeA)->plan().modeset.mso_links == 2);
  CHECK((rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & (1u << 31)) != 0);
}

void test_edp_mso_refused() {
  // An odd link count, more links than lanes, an eDP 1.3 panel, Ice Lake (version 11): no MSO, the segment is the picture.
  struct Case {
    uint8_t links, lanes_byte, revision;
    bool adlp;
  };
  for (const Case k : {Case{3, 0x84, 3, true}, Case{4, 0x82, 3, true}, Case{2, 0x84, 2, true}, Case{2, 0x84, 3, false}}) {
    PsrRig rig(1);
    rig.hw.aux_a.i2c.add_edid(mso_panel_edid(0x24));
    rig.hw.aux_a.dpcd[0x7A4] = k.links;
    rig.hw.aux_a.dpcd[0x002] = k.lanes_byte;
    rig.hw.aux_a.dpcd[0x700] = k.revision;
    DisplayInfo info = k.adlp ? adlp_info() : icl();
    rig.r.define(dp_tp_status_offset(info, kPortA, k.adlp ? kTranscoderA : kTranscoderEdp)).reset_value(1u << 25);
    IntelDisplaySklDeviceConfig c = rig.config();
    c.info = info;
    c.pch = k.adlp ? PchType::Adp : PchType::Icp;
    IntelDisplaySklDisplayDevice dev(c);
    CHECK(dev.initialize() && dev.panel_lit() && dev.width() == 964);
    CHECK(dev.output(kPipeA) != nullptr && dev.output(kPipeA)->plan().modeset.mso_links == 0);
    CHECK((rig.r.peek(reg::IclPipeDssCtl1(kPipeA)) & (1u << 31)) == 0);
  }
  // Four links on four lanes, no DisplayID overlap block: 4 x 964 = 3856 pixels at 297 MHz (HBR x4 carries it).
  PsrRig rig(1);
  std::vector<uint8_t> e = mso_panel_edid(0x24);
  e.resize(128);
  e[126] = 0;
  drivertest::edid_checksum(e, 0);
  rig.hw.aux_a.i2c.add_edid(e);
  rig.hw.aux_a.dpcd[0x7A4] = 0x04;
  DisplayInfo adlp = adlp_info();
  rig.r.define(dp_tp_status_offset(adlp, kPortA, kTranscoderA)).reset_value(1u << 25);
  rig.host.memory.assign(3856u * 1080u * 4u, 0xAB);
  IntelDisplaySklDeviceConfig c = rig.config();
  c.info = adlp;
  c.pch = PchType::Adp;
  IntelDisplaySklDisplayDevice dev(c);
  CHECK(dev.initialize() && dev.panel_lit() && dev.width() == 3856);
  const uint32_t dss = uint32_t(rig.r.peek(reg::IclPipeDssCtl1(kPipeA)));
  CHECK((dss & (1u << 31)) != 0 && ((dss >> 25) & 3u) == 1 && ((dss >> 16) & 0xFu) == 0);
  CHECK(dev.output(kPipeA)->plan().port_clock == 270000 && dev.output(kPipeA)->plan().lanes == 4);
}

void test_dp_vic_8k_big_joiner() {
  // ICL port B, HBR3 x4: 7680 pixels are more than one pipe takes (5120) and 1188 MHz x 24 bpp more than the link (25.92 Gb/s), so
  // the set is two pipes (B and C: transcoder A has no DSC engine on version 11) joined with DSC and FEC (12.10.4).
  Rig rig;
  FakeVbt vbt;
  constexpr uint8_t kDvoDpB = 7, kAuxB = 0x10;
  vbt.children.push_back(FakeVbtChild().type(kDpType).dvo(kDvoDpB).aux(kAuxB));
  rig.vbt = vbt.build();
  rig.hw.dp_monitor(dp_8k_vic_edid());
  auto& d = rig.hw.aux_b.dpcd;
  d[0x060] = 0x01, d[0x061] = 0x11, d[0x064] = 0x2B, d[0x065] = 0x00, d[0x066] = 0x01;   // DSC 1.1, 1/2/4/8 slices
  d[0x069] = 0x01, d[0x06A] = 0x02, d[0x06B] = 0x02, d[0x06C] = 8, d[0x06F] = 4;          // RGB, 8 bpc, 2560-pixel slices
  d[0x090] = 0x01;                                                                         // FEC capable
  fec_follows(rig.r, kPortB);
  rig.host.memory.assign(7680u * 4320u * 4u, 0xAB);
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize() && dev.width() == 1920);
  CHECK(dev.mode_count() == 3 && dev.mode_available(0, 7680, 4320));
  CHECK(dev.set_display_mode(0, 7680, 4320) && dev.width() == 7680 && dev.height() == 4320);
  const IntelDisplaySklOutput* out = dev.output(kPipeB);
  // The output of pipe B drives the set; pipe C is its secondary, not an output of its own, and pipe A stays off.
  CHECK(out != nullptr && out->active() && dev.pipe_connector(kPipeB) == 0 && dev.pipe_connector(kPipeC) == ~0u && dev.pipe_connector(kPipeA) == ~0u);
  if (out == nullptr) return;
  const SklOutputPlan& plan = out->plan();
  CHECK(plan.dsc && plan.fec && plan.pipes() == 2 && plan.pipe_mask() == 6 && plan.modeset.src_width == 3840);
  CHECK(plan.port_clock == 810000 && plan.lanes == 4 && plan.modeset.mode.clock_khz == 1188000 && plan.modeset.mode.htotal == 9000);
  CHECK(plan.link_bpp_x16 >= 8 * 16 && plan.link_bpp_x16 <= 16 * 16 && plan.dsc_config.slices >= 4 && plan.dsc_config.joined_pipes == 2);
  // DSS_CTL1 of pipes B and C: the big joiner with B as primary; the planes show their halves of one surface.
  CHECK((rig.r.peek(reg::IclPipeDssCtl1(kPipeB)) & (1u << 29 | 1u << 28)) == (1u << 29 | 1u << 28));
  CHECK((rig.r.peek(reg::IclPipeDssCtl1(kPipeC)) & (1u << 29 | 1u << 28)) == 1u << 29);
  CHECK(rig.surface(kPipeB) == uint32_t(rig.host.ggtt) && rig.surface(kPipeC) == uint32_t(rig.host.ggtt));
  CHECK(rig.r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kOffset, kPipeC, 0)) == 3840u);
  // The sink decompresses and corrects (DPCD 0x160, 0x120), and the port runs.
  CHECK(d[0x160] == 0x01 && (d[0x120] & 0x01) != 0 && rig.buffer_on(kPortB));
  // Back to 1080p: one pipe, no DSC, the joiner bits and the sink's decompression off.
  CHECK(dev.set_display_mode(0, 1920, 1080) && dev.width() == 1920);
  CHECK(rig.r.peek(reg::IclPipeDssCtl1(kPipeB)) == 0 && rig.r.peek(reg::IclPipeDssCtl1(kPipeC)) == 0 && d[0x160] == 0x00);
  // Without FEC at the sink the 8K mode cannot be compressed on an external 8b/10b link: not offered.
  Rig nofec;
  nofec.vbt = rig.vbt;
  nofec.hw.dp_monitor(dp_8k_vic_edid());
  for (uint32_t a = 0x060; a < 0x070; ++a) nofec.hw.aux_b.dpcd[a] = d[a];
  fec_follows(nofec.r, kPortB);
  nofec.host.memory.assign(7680u * 4320u * 4u, 0xAB);
  IntelDisplaySklDisplayDevice dev2(nofec.config());
  CHECK(dev2.initialize() && dev2.mode_count() == 2 && !dev2.mode_available(0, 7680, 4320) && !dev2.set_display_mode(0, 7680, 4320));
}

// 15.6 through the device: a lit pipe reports its first FIFO underrun (pipe IMR bit 31 open after the mode set), FBC on it goes off,
// reporting is masked until the next mode set, which re-arms it; a pipe being switched off stops reporting first.
void test_fifo_underrun() {
  Rig rig;
  rig.hw.plug(kPinB, drivertest::monitor_edid(true));
  constexpr uint32_t kPipeIirA = 0x44408, kPipeImrA = 0x44404, kUnderrun = 1u << 31;
  rig.r.define(kPipeIirA).write_one_to_clear();
  RegisterModel& r = rig.r;
  // GEN11: GFX_MSTR_IRQ display bit 16, DISPLAY_INT_CTL bit 16 for DE pipe A.
  rig.r.define(kMasterCtl).on_read([&r](uint64_t v) -> uint64_t { return (v & 0x80000000u) | (r.peek(kPipeIirA) ? 1u << 16 : 0u); });
  rig.r.define(kGfxMstr).on_read([&r](uint64_t v) -> uint64_t { return (v & 0x80000000u) | (r.peek(kPipeIirA) ? 1u << 16 : 0u); });
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize() && dev.fbc_enabled());
  const uint32_t fbc_ctl = reg::IlkDpfcControl(0);
  CHECK((rig.r.peek(kPipeImrA) & kUnderrun) == 0);   // reporting on after the mode set
  CHECK((rig.r.peek(fbc_ctl) & kEnable) != 0);
  rig.r.poke(kPipeIirA, kUnderrun);
  CHECK(rig.host.fire());
  dev.service();
  CHECK(dev.underruns(kPipeA) == 1);
  CHECK((rig.r.peek(kPipeImrA) & kUnderrun) != 0);    // masked until the next mode set
  CHECK((rig.r.peek(fbc_ctl) & kEnable) == 0);        // FBC off on that pipe
  // A second underrun is not reported (the bit is masked; a stale IIR bit is cleared and dropped).
  rig.r.poke(kPipeIirA, kUnderrun);
  (void)rig.host.fire();
  dev.service();
  CHECK(dev.underruns(kPipeA) == 1);
  // The next mode set re-arms it.
  CHECK(dev.set_mode(1));
  CHECK((rig.r.peek(kPipeImrA) & kUnderrun) == 0);
  rig.r.poke(kPipeIirA, kUnderrun);
  CHECK(rig.host.fire());
  dev.service();
  CHECK(dev.underruns(kPipeA) == 2);
  // Suspend switches the pipe off with reporting masked first; resume's mode set opens it again.
  CHECK(dev.set_mode(0));
  CHECK(dev.suspend() == SuspendStatus::Ok);
  CHECK(dev.resume() == SuspendStatus::Ok);
  CHECK((rig.r.peek(kPipeImrA) & kUnderrun) == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_fifo_underrun();
  test_cold_start_hdmi();
  test_mode_change();
  test_suspend_resume();
  test_failures();
  test_hotplug_polling();
  test_fbc_present();
  test_takeover_keeps_firmware_mode();
  test_takeover_retires_unknown_port();
  test_edp_panel();
  test_edp_panel_dsc();
  test_mbus_join_adlp();
  test_layout_two_monitors();
  test_takeover_two_pipes();
  test_takeover_retires_mst_stream();
  test_takeover_retires_joined_set();
  test_edp_psr1();
  test_edp_psr2();
  test_edp_psr2_selective_fetch();
  test_edp_psr_refused();
  test_lspcon_hdmi();
  test_lspcon_refused();
  test_hdmi_cta_formats();
  test_dp_displayid_5k();
  test_dp_vic_8k_big_joiner();
  test_edp_mso();
  test_edp_mso_refused();
  if (g_failed == 0) printf("IntelDisplaySklDisplayDeviceTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
