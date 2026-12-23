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

// The display device on Valleyview with an eDP panel on DP port C (DisplayLegacy.md sections 7.7, 12.2, 12.6, 12.16, 12.17): the panel
// power sequencer picked for the port (pipe A's when nothing is bound, the one the firmware bound, the pipe the firmware runs the port
// on), its delays and port select programmed and the kick that latches the port (the temporary 1.62 GHz PLL, the three port writes)
// before the AUX of the detection; the panel lit on that sequencer's pipe with the panel on, the link trained and the Valleyview PWM;
// the kick again after a resume while the panel is dark; and a kick whose PLL never locks, which leaves the panel undriven.
//
// Model (on top of FakeIntelDisplayLegacyMachine.hpp, whose fixed-address models do not reach the Valleyview display block): the Punit
// wells follow their requests (FakeIntelDisplayLegacyRig.hpp), the CCK gives a 1600 MHz VCO, CDCLK 266667 kHz and a 200 MHz reference,
// TRANSCONF state follows its enable bit, the frame counter steps once per read while the transcoder runs, DPLL_LOCK_VLV follows the VCO
// enable (unless `nolock`), PP_STATUS of both sequencers reports on and idle while PP_CONTROL has power on (Valleyview has no DDR DVFS
// handshake). Every status follows at once (the model's assumption).
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include "FakeIntelDisplayLegacyMachine.hpp"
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

constexpr uint32_t kDpC = 0x1E4200;         // VLV_DP_C
constexpr uint32_t kHdmiB = 0x1E1140;       // VLV_HDMIB
constexpr uint32_t kAuxC = 0x1E4210;        // VLV_DP_AUX_CH_CTL(C)
constexpr uint8_t kPinHdmiB = 5;            // GMBUS_PIN_DPB

struct VlvMachine {
  FakeDisplayMachine m{Platform::Valleyview, Pch::None, true};
  bool nolock = false;

  VlvMachine() {
    Rig& rig = m.rig;
    rig.model_punit();
    rig.boxes.set_iosf(0x04, 0x61, 0xFFFFFFFFu);   // every well power gated
    rig.boxes.set_iosf(0x14, 0x08, 1);             // VCO 1600 MHz
    rig.boxes.set_iosf(0x14, 0x6B, 11u << 8 | 11); // CDCLK 266667
    rig.boxes.set_iosf(0x14, 0x6C, 15u << 8);      // reference 200000
    for (uint8_t pipe = 0; pipe < 2; ++pipe) {
      const uint32_t conf = rig.io.address(reg::kTransconf, pipe);
      rig.mmio.define(conf).read_only(0x40000000u).on_write([&rig, conf](uint64_t v) {
        rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | ((v & 0x80000000u) ? 0x40000000u : 0u));
      });
      const uint32_t frame = rig.io.address(reg::kPipeFrmcountG4x, pipe);
      rig.mmio.define(frame).on_read([&rig, conf](uint64_t v) -> uint64_t { return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v; });
      const uint32_t dpll = rig.io.address(reg::kDpll, pipe);
      rig.mmio.define(dpll).on_write([this, &rig, dpll](uint64_t v) {
        const bool lock = (v & reg::kDpllVcoEnable) && !nolock;
        rig.mmio.poke(dpll, lock ? (v | reg::kDpllLockVlv) : (v & ~uint64_t{reg::kDpllLockVlv}));
      });
      const uint32_t control = rig.io.address(reg::kPpControl, pipe), status = rig.io.address(reg::kPpStatus, pipe);
      rig.mmio.define(control).on_write([&rig, status](uint64_t v) {
        const uint32_t on = reg::kPpOn | reg::kPpSequenceNone | reg::kPpSequenceStateOnIdle;
        rig.mmio.poke(status, (v & 1u) ? on : 0u);
      });
    }
    m.strap(kDpC, reg::kDpDetected);
  }

  // The eDP panel's sink on AUX C.
  FakeAuxSink& panel() { return m.attach_dp(2, 2, machine_edid(panel_mode(), false)); }

  VbtInfo vbt(bool hdmi_b = false) {
    VbtInfo v = vbt_defaults(Platform::Valleyview);
    v.children[0].handle = 0x100;
    v.children[0].device_type = static_cast<uint16_t>(vbt::kDeviceTypeEdp);
    v.children[0].dvo_port = static_cast<uint8_t>(vbt::kDvoPortDpc);
    v.child_count = 1;
    if (hdmi_b) {
      v.children[1].handle = 0x200;
      v.children[1].device_type = static_cast<uint16_t>(vbt::kDeviceTypeHdmi);
      v.children[1].dvo_port = static_cast<uint8_t>(vbt::kDvoPortHdmib);
      v.child_count = 2;
    }
    v.backlight.present = true;
    v.backlight.pwm_hz = 200;
    v.backlight.min_level = 0;
    return v;
  }

  uint32_t peek(const reg::Reg& r, uint32_t index = 0) const { return static_cast<uint32_t>(m.rig.mmio.peek(m.rig.io.address(r, index))); }
  // The writes to DP_C that set DP_PORT_EN.
  size_t port_on_writes() const {
    size_t n = 0;
    for (uint64_t v : m.rig.mmio.writes_to(kDpC)) n += (v & reg::kDpPortEn) != 0;
    return n;
  }
};

// The writes to DP_C before the first write to AUX C's control register (the first AUX transaction of the detection).
size_t port_written_before_aux(const VlvMachine& v) {
  size_t n = 0;
  for (const auto& w : v.m.rig.mmio.writes()) {
    if (w.offset == kAuxC) break;
    n += w.offset == kDpC;
  }
  return n;
}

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
  printf("%s: %s engine %s panel %s mode set %s plan %s\n", what, legacy_display_error_name(d.last_error()),
         display_status_name(d.engine_status()), display_status_name(d.panel_status()), display_status_name(d.mode_set_status()),
         pipe_plan_check_name(d.plan_check()));
  for (const OutputInfo& o : d.outputs().view()) printf("  output kind %u port %u ddc %u aux %u\n", unsigned(o.kind), o.port, o.ddc_pin, o.aux_port);
  for (uint32_t i = 0; i < d.connector_count(); ++i) {
    ConnectorInfo info;
    if (d.connector_info(i, &info)) printf("  connector %s connected %d preferred %ux%u\n", info.name, info.connected, info.preferred_width, info.preferred_height);
  }
}

}  // namespace

// Nothing bound yet: pipe A's sequencer, programmed with the eDP delays and port C, kicked before the detection, the panel lit on pipe A.
static void test_bind_and_light() {
  VlvMachine v;
  FakeAuxSink& sink = v.panel();
  VbtInfo vbt = v.vbt(true);
  v.m.strap(kHdmiB, reg::kSdvoDetected);
  v.m.plug(kPinHdmiB, machine_edid(hd(), true));
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.m.config(&vbt));
  const bool ok = device->initialize();
  if (!ok) dump("vlv edp", *device);
  CHECK(ok);
  setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(device->panel_status() == DisplayStatus::Ok && device->edp_pps_pipe().has_value() && device->edp_pps_pipe().value() == 0);
  // Section 12.16: the port select names port C (2), the divider holds 100 * 200 MHz / 2 - 1, the delays are the eDP limits (the VBT
  // and the registers are 0).
  CHECK(reg::kPanelPortSelectMask.take(v.peek(reg::kPpOnDelays, 0)) == 2);
  CHECK(reg::kPpReferenceDividerMask.take(v.peek(reg::kPpDivisor, 0)) == 9999);
  CHECK(reg::kPanelPowerUpDelayMask.take(v.peek(reg::kPpOnDelays, 0)) == kEdpSpecDelays.power_up);
  CHECK(reg::kPanelPortSelectMask.take(v.peek(reg::kPpOnDelays, 1)) == 0);   // the other sequencer is not touched
  // The kick: the port written with DP_PORT_EN and pipe A, then without, before the panel's AUX was used; then the mode set lit it.
  const auto writes = v.m.rig.mmio.writes_to(kDpC);
  CHECK(writes.size() >= 3);
  if (writes.size() >= 3) {
    CHECK((writes[0] & reg::kDpPortEn) == 0 && (writes[1] & reg::kDpPortEn) != 0 && (writes[2] & reg::kDpPortEn) == 0);
    CHECK((writes[1] & reg::kDpLinkTrainPat1) == reg::kDpLinkTrainPat1 && (writes[1] & reg::kDpPipeSelMask) == 0);
    CHECK((writes[1] & reg::kDpDetected) != 0);
  }
  CHECK(port_written_before_aux(v) == 3);   // the kick came before the first AUX transaction
  // The temporary PLL went off again after the kick (the mode set's own PLL came on later).
  // In write order: the PLL on before the kick's DP_PORT_EN write, off again after the kick's last port write.
  {
    const uint64_t dpll = v.m.rig.io.address(reg::kDpll, 0);
    int stage = 0;   // 0 before the PLL came on, 1 PLL on, 2 kick done (three port writes), 3 PLL off again
    uint32_t port_writes = 0;
    for (const auto& w : v.m.rig.mmio.writes()) {
      if (w.offset == dpll && stage == 0 && (w.value & reg::kDpllVcoEnable) != 0) stage = 1;
      else if (w.offset == kDpC && stage == 1 && ++port_writes == 3) stage = 2;
      else if (w.offset == dpll && stage == 2 && (w.value & reg::kDpllVcoEnable) == 0) stage = 3;
    }
    CHECK(stage == 3);
  }
  // Lit: the eDP panel is the primary output on pipe A, the panel powered through sequencer 0, the link trained on two lanes.
  const int32_t edp = connector_named(*device, "eDP-1");
  CHECK(edp >= 0 && device->primary_connector() == static_cast<uint32_t>(edp) && device->primary_pipe() == 0);
  CHECK(device->width() == 1366 && device->height() == 768);
  CHECK((v.peek(reg::kTransconf, 0) & reg::kTransconfEnable) != 0);
  CHECK((v.m.rig.mmio.peek(kDpC) & reg::kDpPortEn) != 0);
  CHECK((v.peek(reg::kPpControl, 0) & 1u) != 0 && (v.peek(reg::kPpControl, 1) & 1u) == 0);
  CHECK(sink.dpcd(0x101) == (0x80 | 2));
  // The Valleyview PWM of pipe A (12.17): 25 MHz / 16 / 200 Hz = 7812 levels, enabled at the maximum.
  IBacklight* backlight = device->backlight();
  CHECK(backlight != nullptr && device->brightness_range().max == 7812);
  CHECK((v.peek(reg::kVlvBlcPwmCtl2, 0) & reg::kBlmPwmEnable) != 0 && (v.peek(reg::kVlvBlcPwmCtl, 0) & 0xFFFFu) == 7812);
  CHECK(backlight->set_percent(50) && (v.peek(reg::kVlvBlcPwmCtl, 0) & 0xFFFFu) == 3906);
  CHECK(v.m.rig.mmio.violations().empty());

  // Suspend and resume with the panel on the screen: the mode set's port enable latches the sequencer, no kick (the port is on).
  CHECK(device->suspend() == DisplayStatus::Ok);
  const size_t before = v.port_on_writes();
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK((v.m.rig.mmio.peek(kDpC) & reg::kDpPortEn) != 0 && (v.peek(reg::kPpControl, 0) & 1u) != 0);
  CHECK(v.port_on_writes() >= before + 1);
  CHECK(reg::kPanelPortSelectMask.take(v.peek(reg::kPpOnDelays, 0)) == 2);   // written back by the engine

  // The picture moves to HDMI B: the panel goes dark and its port off.
  const int32_t hdmi = connector_named(*device, "HDMI-1");
  CHECK(hdmi >= 0 && device->connected(static_cast<uint32_t>(hdmi)));
  CHECK(device->set_display_mode(static_cast<uint32_t>(hdmi), 1920, 1080));
  CHECK((v.m.rig.mmio.peek(kDpC) & reg::kDpPortEn) == 0 && (v.peek(reg::kPpControl, 0) & 1u) == 0);
  CHECK((v.m.rig.mmio.peek(kHdmiB) & reg::kSdvoEnable) != 0);
  // Suspend and resume while the panel is dark: the sequencer is kicked again (a DP_PORT_EN write with the port left off).
  CHECK(device->suspend() == DisplayStatus::Ok);
  const size_t dark = v.port_on_writes();
  CHECK(device->resume() == DisplayStatus::Ok);
  CHECK(v.port_on_writes() == dark + 1 && (v.m.rig.mmio.peek(kDpC) & reg::kDpPortEn) == 0);
  // And back to the panel on its pipe.
  CHECK(device->set_display_mode(static_cast<uint32_t>(edp), 1366, 768) && device->primary_pipe() == 0);
  CHECK((v.m.rig.mmio.peek(kDpC) & reg::kDpPortEn) != 0 && (v.peek(reg::kPpControl, 0) & 1u) != 0);
  CHECK(v.m.rig.mmio.violations().empty());
  device->shutdown();
}

// The firmware bound sequencer 1 (pipe B) to port C: that one is used, and the panel runs on pipe B.
static void test_firmware_binding() {
  VlvMachine v;
  v.panel();
  v.m.rig.mmio.poke(v.m.rig.io.address(reg::kPpOnDelays, 1), reg::kPanelPortSelectMask.place(2) | reg::kPanelPowerUpDelayMask.place(2500));
  VbtInfo vbt = v.vbt();
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.m.config(&vbt));
  const bool ok = device->initialize();
  if (!ok) dump("vlv firmware binding", *device);
  CHECK(ok);
  CHECK(device->edp_pps_pipe().has_value() && device->edp_pps_pipe().value() == 1 && device->primary_pipe() == 1);
  // The larger of the register's and the specification's power-up delay (12.16), on sequencer 1; sequencer 0 untouched.
  CHECK(reg::kPanelPowerUpDelayMask.take(v.peek(reg::kPpOnDelays, 1)) == 2500 && v.peek(reg::kPpOnDelays, 0) == 0);
  const auto writes = v.m.rig.mmio.writes_to(kDpC);
  CHECK(writes.size() >= 2 && (writes[1 % (writes.size() | 1)] & reg::kDpPortEn) != 0 &&
        (writes[1 % (writes.size() | 1)] & reg::kDpPipeSelMask) != 0);   // kicked with pipe B
  CHECK((v.peek(reg::kTransconf, 1) & reg::kTransconfEnable) != 0 && (v.peek(reg::kTransconf, 0) & reg::kTransconfEnable) == 0);
  CHECK((v.peek(reg::kPpControl, 1) & 1u) != 0 && (v.peek(reg::kPpControl, 0) & 1u) == 0);
  // The PWM of pipe B.
  CHECK((v.peek(reg::kVlvBlcPwmCtl2, 1) & reg::kBlmPwmEnable) != 0);
  CHECK(v.m.rig.mmio.violations().empty());
  device->shutdown();
}

// The firmware runs the port on pipe B (DP_PORT_EN set, pipe select B): no kick (the sequencer is latched already), pipe B's sequencer.
static void test_firmware_lit_port() {
  VlvMachine v;
  v.panel();
  v.m.rig.mmio.poke(kDpC, reg::kDpDetected | reg::kDpPortEn | reg::kDpPipeSelMask);
  VbtInfo vbt = v.vbt();
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.m.config(&vbt));
  (void)device->initialize();
  CHECK(device->panel_status() == DisplayStatus::Ok && device->edp_pps_pipe().has_value() && device->edp_pps_pipe().value() == 1);
  CHECK(reg::kPanelPortSelectMask.take(v.peek(reg::kPpOnDelays, 1)) == 2);
  // No kick: the port is not written before the panel's AUX is first used (only the mode set writes it, after the detection).
  CHECK(port_written_before_aux(v) == 0);
  CHECK(device->primary_pipe() == 1 && (v.m.rig.mmio.peek(kDpC) & reg::kDpPortEn) != 0);
  device->shutdown();
}

// The kick's temporary PLL never locks: the binding fails (Timeout), the eDP connector is not driven, nothing else to show.
static void test_kick_fails() {
  VlvMachine v;
  v.nolock = true;
  v.panel();
  VbtInfo vbt = v.vbt();
  auto device = std::make_unique<IntelDisplayLegacyDisplayDevice>(v.m.config(&vbt));
  CHECK(!device->initialize());
  CHECK(device->panel_status() == DisplayStatus::Timeout && !device->edp_pps_pipe().has_value());
  CHECK(device->last_error() == LegacyDisplayError::NoDisplay);
  const int32_t edp = connector_named(*device, "eDP-1");
  CHECK(edp >= 0 && !device->connected(static_cast<uint32_t>(edp)));
  CHECK(v.m.rig.mmio.writes_to(kDpC).empty());   // the port was never written
  CHECK(device->backlight() == nullptr);
}

int main() {
  test_bind_and_light();
  test_firmware_binding();
  test_firmware_lit_port();
  test_kick_fails();
  if (g_failed == 0) printf("IntelDisplayLegacyDisplayDeviceVlvTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
