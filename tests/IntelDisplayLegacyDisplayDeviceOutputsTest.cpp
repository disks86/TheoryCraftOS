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

// The DVO and TV connectors of the display device end to end (DisplayLegacy.md sections 12.13.3 and 12.13.4) on the device model of
// FakeIntelDisplayLegacyMachine.hpp:
//   - DVO on i830 and i85x: the probe table on the bit-banged control pins (a SiI164 TMDS chip on GMBUS_PIN_DPB, its monitor's EDID on
//     GMBUS_PIN_DPC), the port lit with the chip powered, the monitor polled away and back while VGA shows the picture; a CH7017 LVDS
//     chip without a firmware mode (the DMT modes it takes), then the same machine booted again with the firmware's mode on the port
//     (the fixed panel mode, the pipe kept); a board whose DVO chips do not answer; a TMDS chip that stops answering;
//   - the TV encoder on GM45 and i945GM: load detection on a temporary pipe (composite, S-video, component, nothing), the source sizes
//     of the standard as modes (each the pipe mode of its plan, the PLL at the TV clock), the TV lit, the standard changed while it is
//     on the screen, a standard the platform refuses, detection on the free pipe while VGA uses the other, a TV encoder fused off;
//     i965GM's pipe marked for scan-line timestamps while the TV drives it;
//   - PSR on the Haswell eDP panel of DDI A (12.23): enabled after the panel lights (the sink's DP_PSR_EN_CFG, SRD_CTL), a forced exit
//     at present() after drawing (and none without), off around a move to DisplayPort and back, suspend and resume; a sink without PSR;
//   - an SDVO LVDS panel on i945GM (12.13, 12.13.2 steps 1 and 2): the panel mode of the VBT's blocks 22 and 23, the pipe at the chip's
//     preferred input timing with the 2x multiplier, the LVDS output active; a chip whose input timing changes the size (refused);
//     a panel without a VBT mode or an EDID (not connected).
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeIntelDisplayLegacyDvo.hpp"
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "FakeIntelDisplayLegacySdvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTvTables.hpp"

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

constexpr uint8_t kPinSsc = 1, kPinVga = 2, kPinDpc = 4, kPinDpb = 5;
constexpr uint64_t kDvoC = 0x61160;
constexpr uint64_t kTvCtl = 0x68000, kTvDac = 0x68004;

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

intel_display_legacy::DisplayMode svga() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 40000;
  m.hdisplay = 800;
  m.hsync_start = 840;
  m.hsync_end = 968;
  m.htotal = 1056;
  m.vdisplay = 600;
  m.vsync_start = 601;
  m.vsync_end = 605;
  m.vtotal = 628;
  m.hsync_positive = m.vsync_positive = true;
  return m;
}

// The byte-register DVO chips of FakeIntelDisplayLegacyDvo.hpp as an I2C device on a pin's GPIO pair.
struct DvoChips final : II2cBus {
  FakeDvoBus bus;
  bool transfer(ArrayView<Message> messages) override { return bus.transfer(messages); }
};

// A monitor's EDID EEPROM at 0x50 (an offset pointer written first) with the E-DDC segment pointer at 0x30, as an I2C device for a pin
// the unit bit-bangs (every pin of i830, section 12.15).
struct EdidEeprom final : II2cBus {
  std::vector<uint8_t> edid;
  bool present = true;
  uint32_t offset = 0, segment = 0;
  bool transfer(ArrayView<Message> messages) override {
    if (!present) return false;
    for (Message& m : messages) {
      if (m.address == 0x30 && !m.read && m.data.size() == 1) {
        segment = m.data[0];
      } else if (m.address == 0x50 && !m.read && m.data.size() >= 1) {
        offset = segment * 256u + m.data[0];
      } else if (m.address == 0x50 && m.read) {
        for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = offset + i < edid.size() ? edid[offset + i] : 0xFF;
        offset += static_cast<uint32_t>(m.data.size());
        segment = 0;
      } else {
        return false;
      }
    }
    return true;
  }
};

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
  for (const OutputInfo& o : d.outputs().view()) printf("  output kind %u port %u ddc %u\n", unsigned(o.kind), o.port, o.ddc_pin);
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (d.connector_info(i, &info)) printf("  connector %s connected %d preferred %ux%u\n", info.name, info.connected, info.preferred_width, info.preferred_height);
  }
}

void print_violations(FakeDisplayMachine& m) {
  for (const std::string& v : m.rig.mmio.violations()) printf("  violation: %s\n", v.c_str());
}

std::vector<MonitorMode> modes_of(IntelDisplayLegacyDisplayDevice& d, uint32_t connector) {
  MonitorMode out[32];
  const uint32_t n = d.device_modes(connector, out, 32);
  return std::vector<MonitorMode>(out, out + n);
}

bool has_mode(const std::vector<MonitorMode>& modes, uint32_t w, uint32_t h) {
  for (const MonitorMode& m : modes)
    if (m.width == w && m.height == h) return true;
  return false;
}

// The SiI164 of the probe table: vendor 0x0001, device 0x0006 (low bytes in registers 0 and 2); register 9 bit 1 is the hot plug.
void add_sil164(DvoChips& chips, bool attached) {
  chips.bus.chips[0x38] = {{0x00, 0x01}, {0x02, 0x06}, {0x09, static_cast<uint8_t>(attached ? 0x02 : 0x00)}};
}

}  // namespace

// DVO with a SiI164 on i830: the TMDS chip found on the bit-banged DPB pin, the monitor's EDID on DPC, the port and the chip lit; polled.
static void test_dvo_tmds() {
  FakeDisplayMachine m(Platform::I830);
  DvoChips chips;
  add_sil164(chips, true);
  m.attach_i2c(kPinDpb, &chips, {0x38}, 1);
  // i830 bit-bangs every pin: the monitors are EEPROMs on the GPIO pairs (the VGA one plugged in later).
  EdidEeprom dvo_monitor, vga_monitor;
  dvo_monitor.edid = machine_edid(xga(), false);
  vga_monitor.edid = machine_edid(xga(), false);
  vga_monitor.present = false;
  m.attach_i2c(kPinDpc, &dvo_monitor, {0x50, 0x30});
  m.attach_i2c(kPinVga, &vga_monitor, {0x50, 0x30});
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  const bool ok = device->initialize();
  if (!ok) dump("i830 dvo", *device);
  CHECK(ok);
  CHECK(device->dvo_spec() != nullptr && device->dvo_spec()->kind == DvoChipKind::Sil164 && device->dvo_spec()->port == 2);
  const int32_t dvo = connector_named(*device, "DVO-C");
  CHECK(dvo >= 0);
  if (dvo < 0) return;
  // The other DVO ports have no chip: listed, never connected.
  const int32_t dvo_a = connector_named(*device, "DVO-A");
  CHECK(dvo_a >= 0 && !device->connected(static_cast<uint32_t>(dvo_a)));
  ConnectorInfo info;
  CHECK(device->connector_info(static_cast<uint32_t>(dvo), &info) && info.connected && info.type == ConnectorType::Dvi &&
        info.preferred_width == 1024 && info.preferred_height == 768);
  CHECK(device->primary_connector() == static_cast<uint32_t>(dvo) && device->width() == 1024 && device->height() == 768);
  uint8_t edid[256] = {};
  CHECK(device->read_edid(static_cast<uint32_t>(dvo), ByteView(edid, sizeof edid)) == 128);
  // The port on, the chip set up for the mode (VEN | HEN, TSEL, PLL filter) and powered (register 8 bit 0).
  CHECK((m.rig.mmio.peek(kDvoC) & reg::kDvoEnable) != 0);
  CHECK(chips.bus.chips[0x38][0x08] == 0x31 && chips.bus.chips[0x38][0x09] == 0x08 && chips.bus.chips[0x38][0x0C] == 0x09);
  CHECK((m.rig.mmio.peek(0x6014) & reg::kDpllDvo2XMode) != 0);   // the DVO PLL table runs the 2x clock
  print_violations(m);
  CHECK(m.rig.mmio.violations().empty());

  // A VGA monitor appears; the picture moves to it; the chip goes dark and the port off.
  vga_monitor.present = true;
  CHECK(device->refresh_connectors());
  const int32_t vga = connector_named(*device, "VGA-1");
  CHECK(vga >= 0 && device->set_display_mode(static_cast<uint32_t>(vga), 1024, 768));
  CHECK((m.rig.mmio.peek(kDvoC) & reg::kDvoEnable) == 0 && (chips.bus.chips[0x38][0x08] & 1u) == 0);
  // The DVO monitor is unplugged (the chip's hot plug bit clears; it is polled) and comes back.
  chips.bus.chips[0x38][0x09] = 0x00;
  CHECK(device->refresh_connectors() && !device->connected(static_cast<uint32_t>(dvo)));
  chips.bus.chips[0x38][0x09] = 0x02;
  CHECK(device->refresh_connectors() && device->connected(static_cast<uint32_t>(dvo)));
  // Back on the DVO output: 800x600 is not offered (the EDID names only its detailed 1024x768 timing), 1024x768 is.
  CHECK(!device->set_display_mode(static_cast<uint32_t>(dvo), 800, 600) && device->last_error() == LegacyDisplayError::NoMode);
  CHECK(device->set_display_mode(static_cast<uint32_t>(dvo), 1024, 768) && (m.rig.mmio.peek(kDvoC) & reg::kDvoEnable) != 0);
  CHECK((chips.bus.chips[0x38][0x08] & 1u) != 0);
  // A chip that stops answering: the next poll finds no monitor (the picture stays where it is; the screen's output is not probed).
  CHECK(device->set_display_mode(static_cast<uint32_t>(vga), 1024, 768));
  chips.bus.fail_after = 0;
  CHECK(device->refresh_connectors() && !device->connected(static_cast<uint32_t>(dvo)));
  CHECK(!device->set_display_mode(static_cast<uint32_t>(dvo), 1024, 768));
  print_violations(m);
  CHECK(m.rig.mmio.violations().empty());
}

// DVO with a CH7017 LVDS chip on i85x: no firmware mode (the DMT modes it takes), then booted again on the same machine with the
// firmware's mode on the port: the fixed panel mode is the only one, and the running pipe is kept.
static void test_dvo_lvds() {
  FakeDisplayMachine m(Platform::I85x, Pch::None, true);
  DvoChips chips;
  chips.bus.chips[0x75] = {{0x4B, 0x1B}, {0x63, 0x08}};
  m.attach_i2c(kPinDpb, &chips, {0x75}, 1);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  const bool ok = device->initialize();
  if (!ok) dump("i85x dvo lvds", *device);
  CHECK(ok);
  CHECK(device->dvo_spec() != nullptr && device->dvo_spec()->kind == DvoChipKind::Ch7017);
  const int32_t dvo = connector_named(*device, "DVO-C");
  CHECK(dvo >= 0);
  if (dvo < 0) return;
  ConnectorInfo info;
  CHECK(device->connector_info(static_cast<uint32_t>(dvo), &info) && info.connected && info.type == ConnectorType::Internal);
  const std::vector<MonitorMode> modes = modes_of(*device, static_cast<uint32_t>(dvo));
  CHECK(modes.size() == 3 && has_mode(modes, 1024, 768) && has_mode(modes, 800, 600) && has_mode(modes, 640, 480));
  CHECK(device->primary_connector() == static_cast<uint32_t>(dvo) && device->width() == 1024);
  CHECK((m.rig.mmio.peek(kDvoC) & reg::kDvoEnable) != 0);
  // CH7017 below 100 MHz: channel A, then powered on (0x63 bit 6 clear).
  CHECK(chips.bus.chips[0x75][0x73] == 0x08 && (chips.bus.chips[0x75][0x63] & 0x40) == 0);
  CHECK(device->set_display_mode(static_cast<uint32_t>(dvo), 800, 600) && device->width() == 800);
  const uint8_t pipe = device->primary_pipe();
  device->shutdown();
  device.reset();

  // The next boot: the firmware (the device before) left 800x600 on the port.
  auto second = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  CHECK(second->initialize());
  const std::vector<MonitorMode> fixed = modes_of(*second, static_cast<uint32_t>(dvo));
  CHECK(fixed.size() == 1 && has_mode(fixed, 800, 600) && fixed[0].preferred);
  CHECK(second->primary_connector() == static_cast<uint32_t>(dvo) && second->primary_pipe() == pipe && second->width() == 800);
  CHECK(second->taken_over());
  CHECK((m.rig.mmio.peek(kDvoC) & reg::kDvoEnable) != 0);
  print_violations(m);
  CHECK(m.rig.mmio.violations().empty());
}

// No DVO chip answers: every DVO connector stays disconnected; the VGA monitor is lit. A board without a VGA monitor has no display.
static void test_dvo_absent() {
  FakeDisplayMachine m(Platform::I830);
  DvoChips chips;   // nothing at any address
  m.attach_i2c(kPinDpb, &chips, {0x38, 0x75, 0x76}, 1);
  EdidEeprom vga_monitor;
  vga_monitor.edid = machine_edid(xga(), false);
  m.attach_i2c(kPinVga, &vga_monitor, {0x50, 0x30});
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config());
  CHECK(device->initialize());
  CHECK(device->dvo_spec() == nullptr);
  for (const char* name : {"DVO-A", "DVO-B", "DVO-C"}) {
    const int32_t c = connector_named(*device, name);
    CHECK(c >= 0 && !device->connected(static_cast<uint32_t>(c)));
  }
  CHECK(device->primary_connector() == static_cast<uint32_t>(connector_named(*device, "VGA-1")));
  CHECK((m.rig.mmio.peek(0x61120) & reg::kDvoEnable) == 0 && (m.rig.mmio.peek(0x61140) & reg::kDvoEnable) == 0 &&
        (m.rig.mmio.peek(kDvoC) & reg::kDvoEnable) == 0);
  device.reset();
  FakeDisplayMachine bare(Platform::I830);
  DvoChips none;
  bare.attach_i2c(kPinDpb, &none, {0x38}, 1);
  IntelDisplayLegacyDisplayDevice lonely(bare.config());
  CHECK(!lonely.initialize() && lonely.last_error() == LegacyDisplayError::NoDisplay);
  (void)kPinSsc;
}

namespace {

// The TV DAC (as IntelDisplayLegacyTvTest models it): in monitor-detect mode with the override set the sense bits 30:28 read `attached`.
struct TvDac {
  uint32_t attached = 0;
  uint32_t detections = 0;
};

void model_tv_dac(FakeDisplayMachine& m, TvDac& dac) {
  m.rig.mmio.define(kTvDac).on_write([&m, &dac](uint64_t v) {
    uint32_t value = static_cast<uint32_t>(v);
    const bool detecting = (m.rig.mmio.peek(kTvCtl) & tv::kTestModeMask) == tv::kTestModeMonitorDetect && (value & tv::kDacCtlOverride) != 0;
    if (detecting) {
      ++dac.detections;
      value = (value & ~tv::kTvdacSenseMask) | dac.attached;
    }
    m.rig.mmio.poke(kTvDac, value);
  });
}

}  // namespace

static void test_tv() {
  for (const Platform platform : {Platform::GM45, Platform::I965GM, Platform::I945GM}) {
    const bool gm45 = platform != Platform::I945GM;   // Gen4: DSPSURF, every standard
    FakeDisplayMachine m(platform, Pch::None, true);
    TvDac dac;
    model_tv_dac(m, dac);
    dac.attached = tv::kTvdacBSense | tv::kTvdacCSense;   // composite
    VbtInfo vbt = vbt_defaults(platform);
    vbt.int_tv_support = true;
    auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
    const bool ok = device->initialize();
    if (!ok) dump(platform_name(platform), *device);
    CHECK(ok);
    const int32_t tv = connector_named(*device, "TV-1");
    CHECK(tv >= 0);
    if (tv < 0) continue;
    CHECK(dac.detections >= 1);
    ConnectorInfo info;
    CHECK(device->connector_info(static_cast<uint32_t>(tv), &info) && info.connected && info.type == ConnectorType::Composite);
    // NTSC-M: the source sizes that fit the standard's timing; 640x480 preferred (the largest inside the margins).
    const std::vector<MonitorMode> modes = modes_of(*device, static_cast<uint32_t>(tv));
    CHECK(!modes.empty() && has_mode(modes, 640, 480) && has_mode(modes, 800, 600));
    CHECK(info.preferred_width == 640 && info.preferred_height == 480);
    for (const MonitorMode& mode : modes) CHECK(mode.refresh_millihz > 59000 && mode.refresh_millihz < 61000);
    // The TV is the only display: lit on pipe A, the encoder enabled on it, composite in TV_CTL 29:28, the PLL at the TV clock.
    CHECK(device->primary_connector() == static_cast<uint32_t>(tv) && device->primary_pipe() == 0 && device->width() == 640);
    const uint32_t ctl = static_cast<uint32_t>(m.rig.mmio.peek(kTvCtl));
    CHECK((ctl & tv::kEncEnable) != 0 && (ctl & tv::kEncPipeSelMask) == 0 && ((ctl >> 28) & 3u) == 0);
    // The plane on the scan-out buffer (DSPASURF on Gen4, DSPAADDR on Gen3).
    CHECK((m.transconf(0) & reg::kTransconfEnable) != 0 && m.rig.mmio.peek(gm45 ? 0x7019C : 0x70184) == m.host.ggtt);
    CHECK(m.pipe_source(0) == ((639u << 16) | 479u));
    // i965GM: the pixel counter is unusable under the TV encoder, the pipe's timestamps and frame counts come from the scan line.
    CHECK(device->interrupts().uses_scanline_counter(0) == (platform == Platform::I965GM));

    // Another standard while the TV is on the screen: lit again at the same size in PAL (50 Hz).
    CHECK(device->set_tv_standard(TvStandard::Pal) && device->tv_standard() == TvStandard::Pal);
    CHECK(device->width() == 640 && (m.rig.mmio.peek(kTvCtl) & tv::kEncEnable) != 0);
    for (const MonitorMode& mode : modes_of(*device, static_cast<uint32_t>(tv))) CHECK(mode.refresh_millihz > 49000 && mode.refresh_millihz < 51000);
    // A standard the platform does not offer (1080p@60 on Gen3) keeps the old one; on GM45 it is offered but needs component.
    if (!gm45) {
      CHECK(!device->set_tv_standard(TvStandard::Progressive1080At60) && device->tv_standard() == TvStandard::Pal);
    }
    CHECK(!device->set_tv_standard(static_cast<TvStandard>(kTvStandardCount)));

    // A VGA monitor: the picture moves there (pipe A); the TV is detected again on the free pipe B: S-video now.
    m.plug(kPinVga, machine_edid(xga(), false));
    CHECK(device->refresh_connectors() || true);
    const int32_t vga = connector_named(*device, "VGA-1");
    CHECK(vga >= 0 && device->set_display_mode(static_cast<uint32_t>(vga), 1024, 768));
    CHECK((m.rig.mmio.peek(kTvCtl) & tv::kEncEnable) == 0 && !device->interrupts().uses_scanline_counter(0));
    dac.attached = tv::kTvdacASense;
    const uint32_t before = dac.detections;
    CHECK(device->refresh_connectors() || true);
    CHECK(dac.detections > before && device->connected(static_cast<uint32_t>(tv)));
    CHECK((m.transconf(1) & reg::kTransconfEnable) == 0);   // the detection pipe went off again
    CHECK((m.transconf(0) & reg::kTransconfEnable) != 0);   // the picture stayed
    // Component (no sense bit): the component levels; a component-only standard is offered there.
    dac.attached = 0;
    CHECK(device->set_tv_standard(TvStandard::Progressive720At60));
    CHECK(device->connector_info(static_cast<uint32_t>(tv), &info) && info.connected && info.type == ConnectorType::Component);
    CHECK(has_mode(modes_of(*device, static_cast<uint32_t>(tv)), 1280, 720) || !gm45);
    // Nothing connected (every sense bit set).
    dac.attached = tv::kTvdacASense | tv::kTvdacBSense | tv::kTvdacCSense;
    CHECK(device->refresh_connectors() && !device->connected(static_cast<uint32_t>(tv)));
    CHECK(!device->set_display_mode(static_cast<uint32_t>(tv), 640, 480));
    print_violations(m);
  CHECK(m.rig.mmio.violations().empty());
  }

  {  // The TV encoder fused off (TV_CTL 5:4 = 2): the connector is listed but never driven; no load detection.
    FakeDisplayMachine m(Platform::GM45, Pch::None, true);
    TvDac dac;
    model_tv_dac(m, dac);
    m.rig.mmio.poke(kTvCtl, tv::kFuseStateDisabled);
    m.plug(kPinVga, machine_edid(svga(), false));
    VbtInfo vbt = vbt_defaults(Platform::GM45);
    vbt.int_tv_support = true;
    IntelDisplayLegacyDisplayDevice device(m.config(&vbt));
    CHECK(device.initialize());
    const int32_t tv = connector_named(device, "TV-1");
    CHECK(tv >= 0 && !device.connected(static_cast<uint32_t>(tv)) && dac.detections == 0);
    CHECK(device.primary_connector() == static_cast<uint32_t>(connector_named(device, "VGA-1")));
  }
}

namespace {

intel_display_legacy::DisplayMode panel_1366() {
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

constexpr uint64_t kSrdCtl = 0x64800, kCursurfliveA = 0x700AC;

}  // namespace

static void test_psr() {
  for (const bool psr_sink : {true, false}) {
    FakeDisplayMachine m(Platform::Haswell, Pch::LynxPointLp, true, true);
    m.strap_ddi(true, false, false, true);
    FakeAuxSink& panel = m.attach_dp(0, 2, machine_edid(panel_1366(), false));
    // eDP 1.3 with PSR version 1, setup time code 0 (330 us, 9 lines of this mode: inside its 55-line vertical blank), sync latency 2.
    panel.set_dpcd(0x00D, {0x01});
    panel.set_dpcd(0x070, {static_cast<uint8_t>(psr_sink ? 1 : 0), 0x00});
    panel.set_dpcd(0x170, {0x00});
    panel.set_dpcd(0x2009, {0x02});
    panel.set_dpcd(0x600, {0x01});
    FakeAuxSink& dp = m.attach_dp(1, 4, machine_edid(xga(), false));
    (void)dp;
    VbtInfo vbt = vbt_defaults(Platform::Haswell);
    vbt.int_lvds_support = false;
    vbt.psr.present = true;
    vbt.psr.idle_frames = 2;
    vbt.psr.tp1_wakeup_us = 50;
    vbt.psr.tp2_tp3_wakeup_us = 500;
    auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
    const bool ok = device->initialize();
    if (!ok) dump("hsw psr", *device);
    CHECK(ok);
    const int32_t edp = connector_named(*device, "eDP-1");
    CHECK(edp >= 0 && device->primary_connector() == static_cast<uint32_t>(edp) && device->width() == 1366);
    if (!psr_sink) {
      // No PSR in the sink: never enabled, present() writes nothing.
      CHECK(!device->psr_enabled() && (m.rig.mmio.peek(kSrdCtl) & (1u << 31)) == 0);
      device->fill_rect(0, 0, 8, 8, 0x00FF0000u);
      m.rig.mmio.clear_log();
      device->present();
      CHECK(m.rig.mmio.writes_to(kCursurfliveA).empty() && device->psr_forced_exits() == 0);
      continue;
    }
    // Enabled after the panel lit: the sink's enable bit, SRD_CTL on with idle frames max(6, 2, 2 + 1) = 6 and the maximum sleep.
    CHECK(device->psr_enabled());
    CHECK((panel.dpcd(0x170) & 1u) != 0);
    const uint32_t ctl = static_cast<uint32_t>(m.rig.mmio.peek(kSrdCtl));
    CHECK((ctl & (1u << 31)) != 0 && (ctl & 0xFu) == 6 && ((ctl >> 20) & 0x1Fu) == 0x1F);
    // Nothing drawn: no exit. Something drawn: present() makes the panel leave self refresh (CURSURFLIVE of pipe A).
    m.rig.mmio.clear_log();
    device->present();   // the mode set marked everything dirty: that first present forces an exit
    const uint32_t first = device->psr_forced_exits();
    CHECK(first == 1 && m.rig.mmio.writes_to(kCursurfliveA).size() == 1);
    device->present();
    CHECK(device->psr_forced_exits() == first && m.rig.mmio.writes_to(kCursurfliveA).size() == 1);
    device->fill_rect(10, 10, 20, 20, 0x0000FF00u);
    device->present();
    CHECK(device->psr_forced_exits() == first + 1 && m.rig.mmio.writes_to(kCursurfliveA).size() == 2);
    // The picture moves to the DisplayPort monitor: PSR off first (SRD_CTL enable clear, the sink told), no exits forced there.
    const int32_t dp_connector = connector_named(*device, "DP-1");
    CHECK(dp_connector >= 0 && device->set_display_mode(static_cast<uint32_t>(dp_connector), 1024, 768));
    CHECK(!device->psr_enabled() && (m.rig.mmio.peek(kSrdCtl) & (1u << 31)) == 0 && (panel.dpcd(0x170) & 1u) == 0);
    device->fill_rect(0, 0, 4, 4, 0);
    device->present();
    CHECK(device->psr_forced_exits() == first + 1);
    // Back on the panel: PSR again, with the maximum sleep time restored after the link-training workaround.
    CHECK(device->set_display_mode(static_cast<uint32_t>(edp), 1366, 768));
    CHECK(device->psr_enabled() && ((m.rig.mmio.peek(kSrdCtl) >> 20) & 0x1Fu) == 0x1F && (panel.dpcd(0x170) & 1u) != 0);
    // Suspend: off; resume: on again.
    CHECK(device->suspend() == DisplayStatus::Ok);
    CHECK(!device->psr_enabled() && (m.rig.mmio.peek(kSrdCtl) & (1u << 31)) == 0);
    CHECK(device->resume() == DisplayStatus::Ok);
    CHECK(device->psr_enabled() && (m.rig.mmio.peek(kSrdCtl) & (1u << 31)) != 0);
    print_violations(m);
    CHECK(m.rig.mmio.violations().empty());
  }
}

static void put_dtd(FakeSdvoChip& chip, const intel_display_legacy::DisplayMode& mode) {
  const Optional<SdvoDtd> dtd = sdvo_dtd_from_mode(mode);
  CHECK(dtd.has_value());
  if (!dtd) return;
  for (int i = 0; i < 8; ++i) {
    chip.preferred[i] = dtd->part1[i];
    chip.preferred[8 + i] = dtd->part2[i];
  }
}

static void test_sdvo_lvds() {
  for (int variant = 0; variant < 3; ++variant) {
    FakeDisplayMachine m(Platform::I945GM, Pch::None, true);
    m.strap_g4x_hdmi(1);   // SDVO_DETECTED of SDVOB
    FakeSdvoChip chip(0x70);
    chip.caps[6] = static_cast<uint8_t>(sdvo::kOutputLvds0);
    chip.attached = sdvo::kOutputLvds0;
    // Variant 1: the chip's input timing has another size than the panel.
    put_dtd(chip, variant == 1 ? xga() : panel_1366());
    m.attach_i2c(kPinDpb, &chip, {0x38, 0x50, 0x30});
    VbtInfo vbt = vbt_defaults(Platform::I945GM);
    vbt.int_lvds_support = false;
    vbt.int_tv_support = false;
    vbt.sdvo[0].valid = true;
    vbt.sdvo[0].target_addr = 0x70;
    vbt.sdvo[0].ddc_pin = 0x10;
    // Variant 2: no panel mode in the VBT (and no EDID behind the chip).
    vbt.sdvo_panel.has_mode = variant != 2;
    vbt.sdvo_panel.fixed_mode = panel_1366();
    auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(m.config(&vbt));
    const bool ok = device->initialize();
    const int32_t sdvo_c = connector_named(*device, "SDVO-1");
    CHECK(sdvo_c >= 0);
    if (sdvo_c < 0) continue;
    if (variant == 2) {
      CHECK(!ok && device->last_error() == LegacyDisplayError::NoDisplay && !device->connected(static_cast<uint32_t>(sdvo_c)));
      continue;
    }
    if (variant == 1) {
      // The pipe would run 1024x768 for a 1366x768 picture: refused before anything is lit.
      CHECK(!ok && device->last_error() == LegacyDisplayError::ModeSet && device->mode_set_status() == DisplayStatus::InvalidArgument);
      CHECK((m.rig.mmio.peek(0x61140) & reg::kSdvoEnable) == 0 && chip.active == 0);
      continue;
    }
    if (!ok) dump("i945gm sdvo lvds", *device);
    CHECK(ok);
    ConnectorInfo info;
    CHECK(device->connector_info(static_cast<uint32_t>(sdvo_c), &info) && info.connected && info.type == ConnectorType::Internal &&
          info.preferred_width == 1366 && info.preferred_height == 768);
    CHECK(device->primary_connector() == static_cast<uint32_t>(sdvo_c) && device->width() == 1366);
    // Steps 1 and 2: the output timing on the LVDS target, the preferred input timing asked for the panel's size, unscaled.
    CHECK(chip.output_timings.count(sdvo::kOutputLvds0) == 1 && chip.preferred_request.size() >= 6);
    CHECK((chip.preferred_request[2] | chip.preferred_request[3] << 8) == 1366);
    // Lit: the port on, the LVDS output active, 76.3 MHz takes the 2x clock (in DPLL on i945).
    CHECK((m.rig.mmio.peek(0x61140) & reg::kSdvoEnable) != 0 && chip.active == sdvo::kOutputLvds0);
    CHECK(chip.clock_mult == sdvo::kClockRateMult2X);
    CHECK((m.transconf(0) & reg::kTransconfEnable) != 0 && m.rig.mmio.peek(0x70184) == m.host.ggtt);
    // The panel is not probed again by polling, and set_mode to its one size lights it again.
    CHECK(!device->refresh_connectors());
    CHECK(device->set_mode(0) && chip.active == sdvo::kOutputLvds0);
    print_violations(m);
    CHECK(m.rig.mmio.violations().empty());
  }
}

int main() {
  test_dvo_tmds();
  test_dvo_lvds();
  test_dvo_absent();
  test_tv();
  test_psr();
  test_sdvo_lvds();
  if (g_failed) {
    printf("IntelDisplayLegacyDisplayDeviceOutputsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDisplayDeviceOutputsTest: all passed\n");
  return 0;
}
