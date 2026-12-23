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

// The display device on Valleyview with a MIPI DSI panel on port A (DisplayLegacy.md sections 12.22 to 12.22.4, 7.5, 8): the panel's
// configuration from block 52 and its sequences from block 53 of the VBT image, the DSI connector connected at the VBT panel mode, lit
// on pipe A through the DSI output (the DSI PLL in the CCK, the port, the init-OTP and display-on sequences as DCS packets), the CDCLK
// raised from 266667 to 320000 first (the Valleyview DSI minimum: Punit guarantee level 2), the PMIC PWM backlight of block 43 (Crystal
// Cove duty, divider, enable) as the device's brightness; suspend and resume; the panel beside an HDMI monitor in a layout of two pipes;
// the picture moved to HDMI (the display-off sequence, the backlight off) and back. Failures: a VBT image without block 52 (the DSI
// output is not driven), block 53 that does not parse (not driven), a DSI PLL that never locks (the mode set fails, nothing stays lit).
//
// Model (on top of FakeIntelDisplayLegacyMachine.hpp and FakeIntelDisplayLegacyDsi.hpp): as IntelDisplayLegacyDisplayDeviceVlvTest
// (TRANSCONF state, frame counter, DPLL lock) plus one IOSF hook for the Punit wells, the Punit DSPSSPM pipe and frequency status fields
// (the status follows the request at once) and the CCK DSI PLL lock (the FakeDsiController hook is replaced by this one, which keeps its
// behaviour). A Crystal Cove PMIC that records its register writes.
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "FakeIntelDisplayLegacyDsi.hpp"
#include "FakeIntelDisplayLegacyMachine.hpp"
#include "FakeIntelDisplayLegacyVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"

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

intel_display_legacy::DisplayMode panel_mode() {
  intel_display_legacy::DisplayMode m;
  m.clock_khz = 150000;
  m.hdisplay = 1200;
  m.hsync_start = 1300;
  m.hsync_end = 1310;
  m.htotal = 1350;
  m.vdisplay = 1920;
  m.vsync_start = 1930;
  m.vsync_end = 1932;
  m.vtotal = 1950;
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

constexpr uint32_t kHdmiB = 0x1E1140;       // VLV_HDMIB
constexpr uint8_t kPinHdmiB = 5;            // GMBUS_PIN_DPB
constexpr uint32_t kPortCtrlA = 0x1E1190;   // MIPI_PORT_CTRL(A)
constexpr uint8_t kPanel = 1;               // the VBT panel type

class FakePmic final : public IDsiPmic {
 public:
  PmicKind kind() const override { return PmicKind::CrystalCove; }
  DisplayStatus read(uint16_t reg, uint8_t* value) override {
    *value = regs[reg & 0xFF];
    return DisplayStatus::Ok;
  }
  DisplayStatus write(uint16_t reg, uint8_t value) override {
    writes.push_back({reg, value});
    regs[reg & 0xFF] = value;
    return DisplayStatus::Ok;
  }
  DisplayStatus acquire_punit_bus() override { return DisplayStatus::Ok; }
  void release_punit_bus() override {}
  uint8_t regs[256] = {};
  std::vector<std::pair<uint16_t, uint8_t>> writes;
};

// Block 52 with the panel's configuration: 4 lanes, RGB888, non-burst video with sync pulses, SoC board GPIOs (pwm_blc 1), EOT
// disabled, the D-PHY times and timers of IntelDisplayLegacyDsiTest; PPS 50/70/0/0/500 (100 us units).
VbtBlock mipi_config_block() {
  VbtBlock b{static_cast<uint8_t>(vbt::kBdbMipiConfig), {}};
  b.grow(822);
  const size_t c = kPanel * 122;
  b.put8(c + 2, 1u << 6);                       // video transfer mode 1 (non-burst, sync pulses), video mode
  b.put8(c + 3, 1u << 1 | 4u << 2);             // pwm_blc 1 (SoC), RGB888
  b.put8(c + 6, 3u << 2);                       // no dual link, 4 lanes
  b.put8(c + 24, 1u << 1);                      // EOT disabled
  b.put32(c + 30, 0xFFFFFF);                    // LP RX timeout
  b.put32(c + 34, 0x1F);                        // turnaround
  b.put32(c + 38, 0x1234);                      // device reset
  b.put32(c + 42, 0x7D0);                       // master init
  b.put32(c + 46, 0x820);                       // DBI BW
  b.put8(c + 94, 50);                           // tclk prepare
  b.put8(c + 97, 50);                           // tclk trail
  b.put16(c + 98, 300);                         // tclk prepare + clk zero
  b.put8(c + 104, 60);                          // ths prepare
  b.put16(c + 105, 200);                        // ths prepare + hs zero
  b.put8(c + 110, 60);                          // ths trail
  const size_t pps = 732 + kPanel * 10;
  b.put16(pps + 0, 50);
  b.put16(pps + 2, 70);
  b.put16(pps + 8, 500);
  return b;
}

// Block 53, version 3, one entry for the panel: init OTP (DCS 0x11, exit sleep), display on (DCS 0x29), display off (DCS 0x28); each a
// send-packet element (LP, DCS short write without parameter, type 0x05).
VbtBlock mipi_sequence_block(bool broken = false) {
  std::vector<uint8_t> entry;
  const std::pair<uint8_t, uint8_t> list[3] = {{2, 0x11}, {3, 0x29}, {4, 0x28}};
  for (const auto& s : list) {
    const std::vector<uint8_t> elements = {1, 5, 0x00, 0x05, 1, 0, s.second, 0};
    entry.push_back(s.first);
    entry.push_back(static_cast<uint8_t>(elements.size()));
    entry.push_back(0);
    entry.push_back(0);
    entry.push_back(0);
    entry.insert(entry.end(), elements.begin(), elements.end());
  }
  entry.push_back(0);
  if (broken) entry[0] = 0x7F;   // an unknown sequence ID
  std::vector<uint8_t> block = {3, 0, 0, 0, 0, kPanel, static_cast<uint8_t>(entry.size()), 0, 0, 0};
  block.insert(block.end(), entry.begin(), entry.end());
  block[1] = static_cast<uint8_t>(block.size() - 5);
  return VbtBlock{static_cast<uint8_t>(vbt::kBdbMipiSequence), block};
}

struct DsiMachine {
  FakeDisplayMachine m{Platform::Valleyview, Pch::None, true};
  FakeDsiController dsi{m.rig};
  FakeMemorySpace north{0x10000};
  FakePmic pmic;
  std::vector<uint8_t> image;
  VbtInfo info;
  bool dsi_pll_never_locks = false;

  explicit DsiMachine(bool with_config = true, bool broken_sequences = false) {
    Rig& rig = m.rig;
    rig.boxes.set_iosf(0x04, 0x61, 0xFFFFFFFFu);   // every well power gated
    rig.boxes.set_iosf(0x14, 0x08, 1);             // VCO 1600 MHz
    rig.boxes.set_iosf(0x14, 0x6B, 11u << 8 | 11); // CDCLK 266667
    rig.boxes.set_iosf(0x14, 0x6C, 15u << 8);      // reference 200000
    rig.boxes.on_iosf_write([this, &rig](uint8_t unit, uint32_t address, uint32_t value) {
      if (unit == 0x04 && address == 0x60) {
        rig.boxes.set_iosf(0x04, 0x61, value);
      } else if (unit == 0x04 && address == 0x36) {
        uint32_t next = value & 0x0000FFFFu;
        for (uint32_t pipe = 0; pipe < 3; ++pipe) next |= ((value >> (2 * pipe)) & 3u) << (2 * pipe + 16);
        next |= ((value >> 14) & 3u) << 30;   // DSPFREQSTAT follows DSPFREQGUAR
        rig.boxes.set_iosf(0x04, 0x36, next | (value & 0x3FC00000u));
      } else if (unit == 0x14 && address == 0x48) {
        const bool lock = (value & 0x80000000u) != 0 && !dsi_pll_never_locks;
        rig.boxes.set_iosf(0x14, 0x48, lock ? (value | 1u) : (value & ~1u));
      }
    });
    for (uint8_t pipe = 0; pipe < 2; ++pipe) {
      const uint32_t conf = rig.io.address(reg::kTransconf, pipe);
      rig.mmio.define(conf).read_only(0x40000000u).on_write([&rig, conf](uint64_t v) {
        rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
      });
      const uint32_t frame = rig.io.address(reg::kPipeFrmcountG4x, pipe);
      rig.mmio.define(frame).on_read([&rig, conf](uint64_t v) -> uint64_t { return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v; });
      const uint32_t dpll = rig.io.address(reg::kDpll, pipe);
      rig.mmio.define(dpll).on_write([&rig, dpll](uint64_t v) {
        rig.mmio.poke(dpll, (v & reg::kDpllVcoEnable) ? (v | reg::kDpllLockVlv) : (v & ~uint64_t{reg::kDpllLockVlv}));
      });
    }
    std::vector<VbtBlock> blocks;
    if (with_config) blocks.push_back(mipi_config_block());
    blocks.push_back(mipi_sequence_block(broken_sequences));
    image = build_vbt(200, blocks);

    info = vbt_defaults(Platform::Valleyview);
    info.from_vbt = true;
    info.bdb_version = 200;
    info.children[0].handle = 0x100;
    info.children[0].device_type = static_cast<uint16_t>(vbt::kDeviceTypeMipiOutput);
    info.children[0].dvo_port = static_cast<uint8_t>(vbt::kDvoPortMipia);
    info.children[1].handle = 0x200;
    info.children[1].device_type = static_cast<uint16_t>(vbt::kDeviceTypeHdmi);
    info.children[1].dvo_port = static_cast<uint8_t>(vbt::kDvoPortHdmib);
    info.child_count = 2;
    info.panel.type = kPanel;
    info.panel.has_mode = true;
    info.panel.fixed_mode = panel_mode();
    info.backlight.present = true;
    info.backlight.control_type = 0;   // PMIC PWM (12.22.3)
    info.backlight.pwm_hz = 200;
    info.backlight.min_level = 0;
    m.strap(kHdmiB, reg::kSdvoDetected);
    m.plug(kPinHdmiB, machine_edid(hd(), true));
    m.host.memory.resize(size_t{3120} * 4 * 1920);
  }

  DisplayDeviceConfig config() {
    DisplayDeviceConfig c = m.config(&info);
    c.vbt_image = ConstByteView(image.data(), image.size());
    c.dsi_pmic = &pmic;
    c.dsi_gpio.valleyview_north = &north;
    return c;
  }
  uint32_t peek(const reg::Reg& r, uint32_t index = 0) const { return static_cast<uint32_t>(m.rig.mmio.peek(m.rig.io.address(r, index))); }
  bool pipe_on(uint8_t pipe) const { return (peek(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0; }
  bool port_on() const { return (m.rig.mmio.peek(kPortCtrlA) & 0x80000000u) != 0; }
  // The DCS commands sent, in order.
  std::vector<uint8_t> dcs() const {
    std::vector<uint8_t> out;
    for (const DsiPacketRecord& p : dsi.packets) {
      if (p.type() == 0x05) out.push_back(p.header[1]);
    }
    return out;
  }
  uint8_t pmic_reg(uint16_t r) const { return pmic.regs[r & 0xFF]; }
};

int32_t connector_named(IntelDisplayLegacyDisplayDevice& d, const char* name) {
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (!d.connector_info(i, &info)) continue;
    if (std::string(info.name) == name) return static_cast<int32_t>(i);
  }
  return -1;
}

void dump(const char* what, IntelDisplayLegacyDisplayDevice& d) {
  printf("%s: %s engine %s mode set %s plan %s dsi %s/%s\n", what, legacy_display_error_name(d.last_error()),
         display_status_name(d.engine_status()), display_status_name(d.mode_set_status()), pipe_plan_check_name(d.plan_check()),
         dsi_config_status_name(d.dsi_config_status()), dsi_sequences_status_name(d.dsi_sequences_status()));
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (d.connector_info(i, &info)) printf("  connector %s connected %d preferred %ux%u\n", info.name, info.connected, info.preferred_width, info.preferred_height);
  }
}

}  // namespace

static void test_light_panel() {
  DsiMachine v;
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.config());
  const bool ok = device->initialize();
  if (!ok) dump("dsi", *device);
  CHECK(ok);
  if (!ok) return;
  CHECK(device->dsi_config_status() == DsiConfigStatus::Ok && device->dsi_sequences_status() == DsiSequencesStatus::Ok);
  const DsiConfig* config = device->dsi_config();
  CHECK(config != nullptr && config->ports == kDsiPortA && config->lanes == 4 && config->format == DsiPixelFormat::Rgb888);
  // The panel is the primary output, at the VBT mode, on pipe A (port A).
  const int32_t panel = connector_named(*device, "DSI-1");
  CHECK(panel >= 0 && device->primary_connector() == static_cast<uint32_t>(panel) && device->primary_pipe() == 0);
  ConnectorInfo info;
  CHECK(panel >= 0 && device->connector_info(static_cast<uint32_t>(panel), &info) && info.type == ConnectorType::Internal);
  CHECK(info.preferred_width == 1200 && info.preferred_height == 1920 && device->width() == 1200 && device->height() == 1920);
  CHECK(v.pipe_on(0) && !v.pipe_on(1) && v.port_on());
  // The CDCLK went to 320000 before the mode set (7.5): Punit guarantee level 2.
  CHECK(device->engine() != nullptr && device->engine()->clocks().cdclk_khz == 320000);
  CHECK(((v.m.rig.boxes.iosf(0x04, 0x36) >> 14) & 3u) == 2);
  // The DSI PLL is on and pipe A's DPLL was never enabled (only its reference clock bits, at the power-up of 7.7); the sequences ran:
  // exit sleep, then display on.
  CHECK((v.m.rig.boxes.iosf(0x14, 0x48) & 0x80000000u) != 0);
  bool dpll_on = false;
  for (uint64_t w : v.m.rig.mmio.writes_to(v.m.rig.io.address(reg::kDpll, 0))) dpll_on = dpll_on || (w & reg::kDpllVcoEnable) != 0;
  CHECK(!dpll_on);
  CHECK((v.dcs() == std::vector<uint8_t>{0x11, 0x29}));
  // The PMIC PWM backlight (Crystal Cove): enabled at the maximum, 100 percent.
  IBacklight* backlight = device->backlight();
  CHECK(backlight != nullptr && device->dsi_backlight_kind_in_use().has_value() &&
        device->dsi_backlight_kind_in_use().value() == DsiBacklightKind::PmicPwm);
  CHECK(device->brightness_range().max == 100 && v.pmic_reg(0x51) == 1 && v.pmic_reg(0x4E) == 255);
  CHECK(backlight != nullptr && backlight->set_percent(50) && v.pmic_reg(0x4E) == 127);

  // Suspend and resume: the panel lit again with its sequences, the level kept.
  CHECK(device->suspend() == DisplayStatus::Ok);
  CHECK(!v.port_on());
  v.dsi.packets.clear();
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK(v.pipe_on(0) && v.port_on());
  CHECK(v.dcs().size() >= 2 && v.dcs().back() == 0x29);
  CHECK(v.pmic_reg(0x51) == 1 && v.pmic_reg(0x4E) == 127);

  // The panel beside the HDMI monitor: the panel stays on pipe A (its port), HDMI B goes to pipe B.
  const int32_t hdmi = connector_named(*device, "HDMI-1");
  CHECK(hdmi >= 0 && device->connected(static_cast<uint32_t>(hdmi)));
  CHECK(device->supports_multiple_displays());
  const ScanoutPlacement layout[2] = {{static_cast<uint32_t>(hdmi), 0, 0, 1920, 1080}, {static_cast<uint32_t>(panel), 1920, 0, 1200, 1920}};
  const bool applied = device->apply_layout(layout, 2, 3120, 1920);
  if (!applied) dump("dsi layout", *device);
  CHECK(applied);
  CHECK(v.pipe_on(0) && v.pipe_on(1) && device->displays_lit() == 2);
  CHECK(device->pipe_connector(0).has_value() && device->pipe_connector(0).value() == static_cast<uint32_t>(panel));
  CHECK(device->pipe_connector(1).has_value() && device->pipe_connector(1).value() == static_cast<uint32_t>(hdmi));
  CHECK(device->pipe_x(0) == 1920 && device->primary_connector() == static_cast<uint32_t>(hdmi));
  CHECK((v.m.rig.mmio.peek(kHdmiB) & reg::kSdvoEnable) != 0 && v.port_on());

  // The picture moves to HDMI alone: the panel's display-off sequence, its backlight off, the port off.
  v.dsi.packets.clear();
  CHECK(device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080));
  CHECK(!v.port_on() && v.pmic_reg(0x51) == 0);
  CHECK(!v.dcs().empty() && v.dcs().front() == 0x28);
  // The level set while the panel is dark is applied when it lights again.
  CHECK(backlight != nullptr && backlight->set_percent(80));
  CHECK(device->set_display_mode(static_cast<uint32_t>(panel), 1200, 1920) && device->primary_pipe() == 0);
  CHECK(v.port_on() && v.pmic_reg(0x51) == 1 && v.pmic_reg(0x4E) == 204);
  CHECK(v.m.rig.mmio.violations().empty());
  device->shutdown();
}

static void test_without_block52() {
  DsiMachine v(false);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.config());
  CHECK(device->initialize());   // the HDMI monitor is lit instead
  CHECK(device->dsi_config_status() == DsiConfigStatus::NoConfig && device->dsi_config() == nullptr);
  const int32_t panel = connector_named(*device, "DSI-1");
  CHECK(panel >= 0 && !device->connected(static_cast<uint32_t>(panel)));
  CHECK(connector_named(*device, "HDMI-1") >= 0 && device->primary_connector() == static_cast<uint32_t>(connector_named(*device, "HDMI-1")));
  CHECK(v.dsi.packets.empty() && !v.port_on() && device->backlight() == nullptr);
}

static void test_broken_sequences() {
  DsiMachine v(true, true);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.config());
  CHECK(device->initialize());
  CHECK(device->dsi_config_status() == DsiConfigStatus::Ok && device->dsi_sequences_status() == DsiSequencesStatus::Malformed);
  const int32_t panel = connector_named(*device, "DSI-1");
  CHECK(panel >= 0 && !device->connected(static_cast<uint32_t>(panel)) && v.dsi.packets.empty() && !v.port_on());
}

static void test_pll_never_locks() {
  DsiMachine v;
  v.dsi_pll_never_locks = true;
  v.m.unplug(kPinHdmiB);   // no other monitor
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.config());
  CHECK(!device->initialize());
  CHECK(device->last_error() == LegacyDisplayError::ModeSet && device->mode_set_status() != DisplayStatus::Ok);
  CHECK(!v.pipe_on(0) && !v.port_on());
}

// The firmware left the panel on (port A device-ready, pipe A running): the DSI pipe is taken over through the output's own disable
// steps (the display-off sequence first), then lit again on pipe A from the VBT mode.
static void test_firmware_panel() {
  DsiMachine v;
  v.m.unplug(kPinHdmiB);
  Rig& rig = v.m.rig;
  rig.mmio.poke(FakeDsiController::reg(0, 0xB000), 1);   // MIPI_DEVICE_READY(A)
  rig.mmio.poke(kPortCtrlA, 0x80000000u);
  rig.mmio.poke(rig.io.address(reg::kPipesrc, 0), (1199u << 16) | 1919u);
  rig.mmio.poke(rig.io.address(reg::kTransconf, 0), 0xC0000000u);
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.config());
  const bool ok = device->initialize();
  if (!ok) dump("dsi firmware", *device);
  CHECK(ok);
  const int32_t panel = connector_named(*device, "DSI-1");
  CHECK(panel >= 0 && device->primary_connector() == static_cast<uint32_t>(panel) && device->primary_pipe() == 0);
  CHECK(v.pipe_on(0) && v.port_on());
  const std::vector<uint8_t> sent = v.dcs();
  CHECK(sent.size() >= 3 && sent.front() == 0x28 && sent.back() == 0x29);
}

int main() {
  test_light_panel();
  test_firmware_panel();
  test_without_block52();
  test_broken_sequences();
  test_pll_never_locks();
  if (g_failed) {
    printf("IntelDisplayLegacyDisplayDeviceDsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDisplayDeviceDsiTest: all passed\n");
  return 0;
}
