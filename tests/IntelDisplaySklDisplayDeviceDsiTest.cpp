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

// Host test: IntelDisplaySklDisplayDevice with a MIPI DSI tablet panel (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.7, 12.15.1)
// on the Ice Lake class model of FakeIntelDisplaySklDevice.hpp plus the DSI transcoders of FakeIntelDisplaySklDsi.hpp: the DSI-1
// connector from the VBT MIPI child with the VBT timing, the cold start lighting it (the combo DPLL for AFE / 5, the panel's VBT
// sequences as DCS packets, the native panel-reset GPIO on the HPD pin of DDI A, TRANSCONF of DSI 0, plane 1 on the surface, the
// pipe's line time), release and light again through IPanelOutput (display off, reset low, transcoder off, PLL off), the DCS
// backlight, a command-mode panel's periodic frame updates and TE interrupt, the board-side PMIC element through the family unit's
// panel bus (and the failure without one, everything undone), a link that never comes ready, suspend and resume, a layout of the
// panel and an HDMI monitor on two pipes, and present() after a panic take-over.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklBxtDsi.hpp"
#include "FakeIntelDisplaySklDevice.hpp"
#include "FakeIntelDisplaySklDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeDsiPanelOptions;
using drivertest::FakeIntelDisplaySklDevice;
using drivertest::FakeIntelDisplaySklDsi;
using drivertest::FakeIntelDisplaySklHost;
using drivertest::RegisterModel;
using hardware::ConnectorInfo;
using hardware::ConnectorType;
using hardware::PanelLightStatus;
using hardware::ScanoutPlacement;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kEnable = 1u << 31;
constexpr uint32_t kTransconfDsi0 = 0x7B008, kShotplugCtlDdi = 0xC4030, kDpll0 = 0x46010, kDpll1 = 0x46014;
constexpr uint8_t kDcsShortWrite = 0x05, kDcsShortWrite1 = 0x15, kDcsLongWrite = 0x39;

DisplayInfo icl() {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(0x8A52), 11, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}

struct PanelBus final : IIntelDisplaySklPanelBus {
  uint32_t gpios = 0, i2c = 0, pmics = 0;
  uint16_t pmic_address = 0;
  uint32_t pmic_reg = 0, pmic_value = 0, pmic_mask = 0;
  bool ok = true;
  bool gpio(uint8_t, uint8_t, bool) override { return ++gpios, ok; }
  bool i2c_write(uint8_t, uint16_t, uint8_t, ConstByteView) override { return ++i2c, ok; }
  bool pmic_update(uint16_t address, uint32_t reg, uint32_t value, uint32_t mask) override {
    ++pmics;
    pmic_address = uint16_t(address), pmic_reg = reg, pmic_value = value, pmic_mask = mask;
    return ok;
  }
};

struct Rig {
  FakeIntelDisplaySklDevice hw;
  RegisterModel& r = hw.r;
  FakeIntelDisplaySklDsi dsi{hw.r};
  FakeDriverTime time;
  FakeIntelDisplaySklHost host;
  DmaArena arena;
  PanelBus bus;
  bool with_bus = false;
  std::vector<uint8_t> vbt;
  explicit Rig(const FakeDsiPanelOptions& o = FakeDsiPanelOptions{}) : vbt(drivertest::dsi_panel_vbt(o)) {}
  IntelDisplaySklDeviceConfig config() {
    IntelDisplaySklDeviceConfig c;
    c.allocator = &arena;
    c.registers = &r;
    c.time = &time;
    c.info = icl();
    c.pch = PchType::Icp;
    c.host = &host;
    c.vbt = ConstByteView(vbt.data(), vbt.size());
    c.panel_bus = with_bus ? &bus : nullptr;
    return c;
  }
  uint32_t surface(uint8_t pipe) const { return uint32_t(r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kSurf, pipe, 0))); }
  bool transcoder_on() const { return (r.peek(kTransconfDsi0) & kEnable) != 0; }
  bool pll_on() const { return ((r.peek(kDpll0) | r.peek(kDpll1)) & kEnable) != 0; }
  bool reset_high() const { return (r.peek(kShotplugCtlDdi) & (1u << 2)) != 0; }   // HPD pin of DDI A, output data
  // A DCS write of `command` sent on DSI 0 (a short write's command is the header's first data byte, a long write's the payload's).
  bool dcs(uint8_t command) const {
    for (const FakeIntelDisplaySklDsi::Sent& s : dsi.sent) {
      if (s.dsi != 0) continue;
      const uint8_t type = s.data_type();
      if ((type == kDcsShortWrite || type == kDcsShortWrite1) && uint8_t(s.header >> 8) == command) return true;
      if (type == kDcsLongWrite && !s.payload.empty() && uint8_t(s.payload[0]) == command) return true;
    }
    return false;
  }
};

void test_cold_start() {
  Rig rig;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.connector_count() == 1);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.connected && info.type == ConnectorType::Internal && info.preferred_width == 1920 &&
        info.preferred_height == 1080);
  CHECK(info.name[0] == 'D' && info.name[1] == 'S' && info.name[2] == 'I' && info.name[3] == '-' && info.name[4] == '1');
  CHECK(dev.width() == 1920 && dev.height() == 1080);
  IntelDisplaySklDsiPanel* panel = dev.dsi_panel();
  CHECK(panel != nullptr && panel->active() && panel->plan().pipe == kPipeA && panel->plan().transcoder == kTranscoderDsi0);
  CHECK(panel != nullptr && panel->plan().drive == SklOutputKind::Dsi && panel->ports() == 1);
  if (panel == nullptr) return;
  CHECK(dev.pipe_connector(kPipeA) == 0);
  // 12.15.1: the DPLL, the link, the transcoder; the VBT's power-on GPIO (panel reset high on DDI A's HPD pin), init OTP (exit
  // sleep 0x11) and display on (0x29) as DCS short writes.
  CHECK(rig.pll_on() && rig.transcoder_on() && rig.reset_high());
  CHECK((rig.r.peek(kShotplugCtlDdi) & (1u << 3)) == 0);   // HPD detection of the pin off
  CHECK(rig.dcs(0x11) && rig.dcs(0x29) && !rig.dcs(0x28));
  // The pipe: plane 1 on the surface, the line time, PIPESRC.
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  CHECK(rig.r.peek(reg::WmLinetime(kPipeA)) != 0);
  CHECK(rig.r.peek(trans_reg(treg::kPipeSrc, kPipeA)) == ((1919u << 16) | 1079u));
  // IPanelOutput: the DSI panel is the built-in panel.
  CHECK(dev.has_panel_output() && dev.panel_lit() && dev.can_light_panel());
  CHECK(dev.mode_count() >= 1);
}

void test_release_and_light() {
  Rig rig;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  rig.dsi.sent.clear();
  dev.release_panel();
  CHECK(!dev.panel_lit() && !dev.dsi_panel()->active());
  // 12.15.1 disable: display off (0x28), the transcoder, the PLL, the VBT's power off (reset low).
  CHECK(rig.dcs(0x28) && !rig.transcoder_on() && !rig.pll_on() && !rig.reset_high());
  CHECK(rig.r.peek(reg::WmLinetime(kPipeA)) == 0);
  CHECK(dev.light_panel() == PanelLightStatus::Ok && dev.panel_lit() && rig.transcoder_on() && rig.pll_on() && rig.reset_high());
  // Lit twice: nothing changes.
  CHECK(dev.light_panel() == PanelLightStatus::Ok);
}

void test_link_never_ready() {
  Rig rig;
  rig.dsi.link_ready = false;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(!dev.initialize());
  CHECK(dev.last_error() == SklDisplayError::Output || dev.last_error() == SklDisplayError::NoDisplay);
  CHECK(dev.dsi_panel() != nullptr && !dev.dsi_panel()->active() && dev.dsi_panel()->failed_step() == DsiPanelStep::Engine);
  // Everything undone: no transcoder, no PLL, no plane.
  CHECK(!rig.transcoder_on() && !rig.pll_on() && rig.surface(kPipeA) == 0);
  CHECK(dev.pipe_connector(kPipeA) == ~0u);
}

void test_dcs_backlight() {
  FakeDsiPanelOptions o;
  o.dcs_backlight = true;
  Rig rig(o);
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  // 12.16.5 over DCS: WRITE_CONTROL_DISPLAY (0x53) with the backlight bit and the brightness (0x51).
  CHECK(rig.dcs(0x51) && rig.dcs(0x53));
  rig.dsi.sent.clear();
  dev.release_panel();
  CHECK(rig.dcs(0x53) && rig.dcs(0x28));
}

void test_command_mode() {
  FakeDsiPanelOptions o;
  o.command_mode = true;
  Rig rig(o);
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.dsi_panel()->active() && dev.dsi_panel()->command_mode());
  // Periodic frame updates on (DSI_CMD_FRMCTL bit 29).
  CHECK((rig.r.peek(0x6B034) & dsireg::kPeriodicFrameUpdate) != 0);
}

void test_pmic_element() {
  FakeDsiPanelOptions o;
  o.pmic_element = true;
  // Without the family unit's panel bus the PMIC element cannot run: the panel is not lit and nothing stays on.
  {
    Rig rig(o);
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(!dev.initialize());
    CHECK(!dev.dsi_panel()->active() && !rig.transcoder_on() && !rig.pll_on());
  }
  {
    Rig rig(o);
    rig.with_bus = true;
    IntelDisplaySklDisplayDevice dev(rig.config());
    CHECK(dev.initialize() && dev.dsi_panel()->active());
    CHECK(rig.bus.pmics == 1 && rig.bus.pmic_address == 0x1234 && rig.bus.pmic_reg == 0x12345678 && rig.bus.pmic_value == 1 &&
          rig.bus.pmic_mask == 0xFF);
  }
}

void test_suspend_resume() {
  Rig rig;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.suspend() == SuspendStatus::Ok);
  CHECK(!dev.dsi_panel()->active() && !rig.transcoder_on());
  rig.dsi.sent.clear();
  CHECK(dev.resume() == SuspendStatus::Ok);
  CHECK(dev.dsi_panel()->active() && rig.transcoder_on() && rig.dcs(0x29) && rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
}

void test_layout_with_hdmi() {
  FakeDsiPanelOptions o;
  o.hdmi_b = true;
  Rig rig(o);
  rig.hw.plug(2, drivertest::monitor_edid(true));
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.connector_count() == 2);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.type == ConnectorType::Internal);   // the panel first
  CHECK(dev.connector_info(1, &info) && info.connected && info.type == ConnectorType::Hdmi);
  // The panel left of the monitor on a 3840x1080 desktop: DSI on pipe A, HDMI on pipe B.
  ScanoutPlacement p[2];
  p[0].connector = 0, p[0].x = 0, p[0].y = 0, p[0].width = 1920, p[0].height = 1080;
  p[1].connector = 1, p[1].x = 1920, p[1].y = 0, p[1].width = 1920, p[1].height = 1080;
  CHECK(dev.apply_layout(p, 2, 3840, 1080));
  CHECK(dev.dsi_panel()->active() && dev.dsi_panel()->plan().pipe == kPipeA && dev.pipe_connector(kPipeA) == 0 && dev.pipe_connector(kPipeB) == 1);
  CHECK(rig.transcoder_on() && rig.surface(kPipeA) == uint32_t(rig.host.ggtt) && rig.surface(kPipeB) != 0);
  // Back to the panel alone.
  CHECK(dev.set_display_mode(0, 1920, 1080));
  CHECK(dev.dsi_panel()->active() && dev.pipe_connector(kPipeB) == ~0u);
}

// Broxton (12.15.2): the panel on MIPI A through the BXT DSI controller with its own DSI PLL, on pipe A.
struct BxtRig {
  FakeIntelDisplaySklDevice hw;
  RegisterModel& r = hw.r;
  drivertest::FakeIntelDisplaySklBxtDsi mipi{hw.r};
  PanelBus bus;   // every GPIO of a Broxton panel is a SoC GPIO (8.6.7)
  FakeDriverTime time;
  FakeIntelDisplaySklHost host;
  DmaArena arena;
  std::vector<uint8_t> vbt = drivertest::dsi_panel_vbt(FakeDsiPanelOptions{});
  uint32_t surface(uint8_t pipe) const { return uint32_t(r.peek(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kSurf, pipe, 0))); }
  IntelDisplaySklDeviceConfig config() {
    IntelDisplaySklDeviceConfig c;
    c.allocator = &arena;
    c.registers = &r;
    c.time = &time;
    DisplayInfo info;
    const bool ok = base_capabilities(identify_pci(0x5A84), 9, 0, Stepping{}, &info);
    CHECK(ok);
    info.reference_khz = 19200;
    c.info = info;
    c.pch = PchType::None;
    c.host = &host;
    c.vbt = ConstByteView(vbt.data(), vbt.size());
    c.panel_bus = &bus;
    return c;
  }
};

void test_broxton() {
  BxtRig rig;
  IntelDisplaySklDisplayDevice dev(rig.config());
  const bool ok = dev.initialize();
  CHECK(ok);
  IntelDisplaySklDsiPanel* panel = dev.dsi_panel();
  CHECK(panel != nullptr);
  if (!ok || panel == nullptr) {
    printf("Broxton: error %s, output %d, core %d, panel step %d, dsi %d\n", skl_display_error_name(dev.last_error()), int(dev.output_status()),
           int(dev.core_status()), panel != nullptr ? int(panel->failed_step()) : -1, panel != nullptr ? int(panel->dsi_status()) : -1);
    return;
  }
  CHECK(panel->active() && panel->plan().pipe == kPipeA && panel->ports() == 1 && panel->plan().port_clock == 0);
  CHECK((rig.r.peek(bxtdsi::kDsiPllEnable) & bxtdsi::kPllLocked) != 0);
  CHECK(!rig.mipi.sent.empty());   // the VBT's DCS writes went through the generic FIFOs
  CHECK(rig.bus.gpios == 1);       // the panel reset of the power-on sequence on the platform's GPIO controller
  CHECK(rig.r.peek(trans_reg(treg::kPipeSrc, kPipeA)) == ((1919u << 16) | 1079u));
  CHECK(rig.surface(kPipeA) == uint32_t(rig.host.ggtt));
  dev.release_panel();
  CHECK(!panel->active() && (rig.r.peek(bxtdsi::kDsiPllEnable) & bxtdsi::kPllLocked) == 0);
  CHECK(dev.light_panel() == PanelLightStatus::Ok && panel->active());
}

void test_present_after_panic() {
  Rig rig;
  IntelDisplaySklDisplayDevice dev(rig.config());
  CHECK(dev.initialize());
  CHECK(dev.fbc_enabled());
  rig.r.clear_log();
  dev.fill_rect(0, 0, 16, 16, 0x00FF0000);
  dev.present();
  CHECK(!rig.r.writes().empty());   // the compressed copy was nuked (under the device's lock)
  dev.take_over_for_panic();
  rig.r.clear_log();
  dev.fill_rect(0, 0, 16, 16, 0x0000FF00);
  dev.present();                    // after a panic: no lock, no register
  CHECK(rig.r.writes().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_cold_start();
  test_release_and_light();
  test_link_never_ready();
  test_dcs_backlight();
  test_command_mode();
  test_pmic_element();
  test_suspend_resume();
  test_layout_with_hdmi();
  test_present_after_panic();
  test_broxton();
  if (g_failed != 0) {
    printf("IntelDisplaySklDisplayDeviceDsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDisplayDeviceDsiTest: all passed\n");
  return 0;
}
