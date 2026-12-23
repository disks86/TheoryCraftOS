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

// The DSI panel backlights (DisplayLegacy.md section 12.22.3): the Crystal Cove PMIC PWM (the divider and duty from a 6 MHz base
// clock in 256 steps, worked out by hand; the first enable, a period change while on, the disable), the LPSS PWM (the base unit at
// 25 MHz and 19.2 MHz, the on-time divider, the software-update handshake, a pending update and one that never completes), the DCS
// backlight (WRITE_CONTROL_DISPLAY from the panel's current value, CABC, 8- and 16-bit brightness, both ports of a dual link, a panel
// that does not answer), the choice by the VBT control type, and the panel backlight's levels (the VBT minimum, active-low, clamps).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyDsi.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiPll.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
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

class FakePmic final : public IDsiPmic {
 public:
  explicit FakePmic(PmicKind kind) : kind_(kind) {}
  PmicKind kind() const override { return kind_; }
  DisplayStatus read(uint16_t reg, uint8_t* value) override {
    *value = regs[reg & 0xFF];
    return DisplayStatus::Ok;
  }
  DisplayStatus write(uint16_t reg, uint8_t value) override {
    writes.push_back({reg, value});
    regs[reg & 0xFF] = value;
    return fail_writes ? DisplayStatus::LinkFailed : DisplayStatus::Ok;
  }
  DisplayStatus acquire_punit_bus() override { return DisplayStatus::Ok; }
  void release_punit_bus() override {}
  uint8_t regs[256] = {};
  std::vector<std::pair<uint16_t, uint8_t>> writes;
  bool fail_writes = false;

 private:
  PmicKind kind_;
};

// The LPSS PWM_CTRL register: the software-update bit clears on the next read unless `stuck`.
class FakeLpss final : public driver::IRegisterSpace {
 public:
  uint64_t read(uint64_t, uint8_t) override {
    const uint32_t v = value;
    if (!stuck) value &= ~lpss_pwm::kSoftwareUpdate;
    return v;
  }
  void write(uint64_t, uint8_t, uint64_t v) override {
    value = static_cast<uint32_t>(v);
    log.push_back(value);
  }
  uint64_t length() const override { return 4; }
  uint32_t value = 0;
  bool stuck = false;
  std::vector<uint32_t> log;
};

}  // namespace

static void test_pmic_pwm() {
  // 6 MHz / 256 = 23437.5 Hz per divider step: 200 Hz -> 117.19 -> divider 116; the longest period is divider 127 (5461334 ns).
  CHECK(crc_pwm_divider(5000000).value_or(0xFF) == 116);
  CHECK(crc_pwm_divider(kCrcPwmMaxPeriodNs).value_or(0xFF) == 127);
  CHECK(!crc_pwm_divider(kCrcPwmMaxPeriodNs + 1).has_value() && !crc_pwm_divider(0).has_value());
  CHECK(crc_pwm_divider(10000).value_or(0xFF) == 0);   // 0.23 clocks: divider 0
  CHECK(crc_pwm_duty(2500000, 5000000) == 127 && crc_pwm_duty(5000000, 5000000) == 255 && crc_pwm_duty(9000000, 5000000) == 255);
  CHECK(crc_pwm_duty(0, 5000000) == 0 && crc_pwm_duty(1, 0) == 0);

  FakePmic pmic(PmicKind::CrystalCove);
  DsiPmicPwm pwm(pmic);
  // First enable: duty, then divider with the output enable, then BACKLIGHT_EN.
  CHECK(pwm.apply(5000000, 2500000) == DisplayStatus::Ok && pwm.enabled());
  CHECK((pmic.writes == std::vector<std::pair<uint16_t, uint8_t>>{{0x4E, 127}, {0x4B, 0x80 | 116}, {0x51, 1}}));
  // Same period: the duty only.
  pmic.writes.clear();
  CHECK(pwm.apply(5000000, 5000000) == DisplayStatus::Ok && (pmic.writes == std::vector<std::pair<uint16_t, uint8_t>>{{0x4E, 255}}));
  // A new period while on: the divider goes through 0.
  pmic.writes.clear();
  CHECK(pwm.apply(2500000, 0) == DisplayStatus::Ok);
  CHECK((pmic.writes == std::vector<std::pair<uint16_t, uint8_t>>{{0x4E, 0}, {0x4B, 0}, {0x4B, 0x80 | 57}}));
  // Disable: BACKLIGHT_EN off, then the divider without the output enable.
  pmic.writes.clear();
  CHECK(pwm.disable() == DisplayStatus::Ok && !pwm.enabled());
  CHECK((pmic.writes == std::vector<std::pair<uint16_t, uint8_t>>{{0x51, 0}, {0x4B, 57}}));
  CHECK(pwm.apply(kCrcPwmMaxPeriodNs + 1, 0) == DisplayStatus::InvalidArgument);
  pmic.fail_writes = true;
  CHECK(pwm.apply(5000000, 0) == DisplayStatus::LinkFailed && !pwm.enabled());
  FakePmic axp(PmicKind::Axp288);
  DsiPmicPwm other(axp);
  CHECK(other.apply(5000000, 0) == DisplayStatus::NotAvailable && other.disable() == DisplayStatus::NotAvailable && axp.writes.empty());
}

static void test_lpss_pwm() {
  // base_unit = round(f * 65536 / clock): 25 kHz at 25 MHz -> 65.536 -> 66; at 19.2 MHz -> 85.33 -> 85; 200 Hz -> 0.52 -> 1.
  CHECK(lpss_pwm_base_unit(25000, lpss_pwm::kValleyviewClockHz) == 66);
  CHECK(lpss_pwm_base_unit(25000, lpss_pwm::kCherryviewClockHz) == 85);
  CHECK(lpss_pwm_base_unit(200, lpss_pwm::kValleyviewClockHz) == 1 && lpss_pwm_base_unit(1, lpss_pwm::kValleyviewClockHz) == 1);
  CHECK(lpss_pwm_base_unit(100000000, lpss_pwm::kValleyviewClockHz) == 65535 && lpss_pwm_base_unit(5, 0) == 1);
  CHECK(lpss_pwm_on_time_divider(20000, 40000) == 128 && lpss_pwm_on_time_divider(40000, 40000) == 0);
  CHECK(lpss_pwm_on_time_divider(0, 40000) == 255 && lpss_pwm_on_time_divider(1, 0) == 255);

  FakeDriverTime time;
  FakeLpss reg;
  reg.value = 0x00000000u;
  DsiLpssPwm pwm(reg, time, Platform::Valleyview);
  // 25 kHz (period 40000 ns), 50 %: value, value | update, then the enable.
  CHECK(pwm.apply(40000, 20000) == DisplayStatus::Ok);
  const uint32_t value = 66u << 8 | 128u;
  CHECK(reg.log.size() == 3 && reg.log[0] == value && reg.log[1] == (value | lpss_pwm::kSoftwareUpdate));
  CHECK((reg.log[2] & lpss_pwm::kEnable) != 0 && (reg.value & 0xFFFFFFu) == value);
  // Cherryview's clock.
  FakeLpss chv_reg;
  DsiLpssPwm chv(chv_reg, time, Platform::Cherryview);
  CHECK(chv.apply(40000, 40000) == DisplayStatus::Ok && (chv_reg.value & 0xFFFFFFu) == 85u << 8);
  // An update still pending: refused before any write.
  reg.log.clear();
  reg.value |= lpss_pwm::kSoftwareUpdate;
  reg.stuck = true;
  CHECK(pwm.apply(40000, 0) == DisplayStatus::WrongState && reg.log.empty());
  // An update that never completes: Timeout after 500 ms of polls.
  reg.value &= ~lpss_pwm::kSoftwareUpdate;
  const uint64_t before = time.now_us();
  CHECK(pwm.apply(40000, 0) == DisplayStatus::Timeout && time.now_us() - before >= lpss_pwm::kUpdateTimeoutUs);
  reg.stuck = false;
  reg.value &= ~lpss_pwm::kSoftwareUpdate;
  pwm.disable();
  CHECK((reg.value & lpss_pwm::kEnable) == 0);
  CHECK(pwm.apply(0, 0) == DisplayStatus::InvalidArgument);
  DsiLpssPwm hsw(reg, time, Platform::Haswell);
  CHECK(hsw.apply(40000, 0) == DisplayStatus::WrongPlatform);
}

static void test_dcs() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  FakeDsiController ctl(rig);
  DsiPacketFifo fifo(rig.io);
  // 8 bits, port A, CABC on port A: GET_CONTROL_DISPLAY, WRITE_CONTROL_DISPLAY with BCTRL|DD|BL, CABC medium, the level (HS).
  ctl.control_display = 0x01;
  DsiDcsBacklight dcs(fifo, kDsiPortA, kDsiPortA, 8);
  CHECK(dcs.max_level() == 255);
  CHECK(dcs.enable(300) == DisplayStatus::Ok);
  CHECK(ctl.packets.size() == 4);
  if (ctl.packets.size() == 4) {
    CHECK(ctl.packets[0].type() == 0x06 && ctl.packets[0].header[1] == 0x54);
    CHECK(ctl.packets[1].type() == 0x15 && ctl.packets[1].header[1] == 0x53 && ctl.packets[1].header[2] == (0x01 | 0x20 | 0x08 | 0x04) && !ctl.packets[1].hs);
    CHECK(ctl.packets[2].type() == 0x15 && ctl.packets[2].header[1] == 0x55 && ctl.packets[2].header[2] == 2);
    CHECK(ctl.packets[3].type() == 0x15 && ctl.packets[3].header[1] == 0x51 && ctl.packets[3].header[2] == 255 && ctl.packets[3].hs);
  }
  // Disable: level 0, CABC off, the control bits cleared (the panel's other bits kept).
  ctl.packets.clear();
  ctl.control_display = 0x2D;
  CHECK(dcs.disable() == DisplayStatus::Ok && ctl.packets.size() == 4);
  if (ctl.packets.size() == 4) {
    CHECK(ctl.packets[0].header[1] == 0x51 && ctl.packets[0].header[2] == 0);
    CHECK(ctl.packets[1].header[1] == 0x55 && ctl.packets[1].header[2] == 0);
    CHECK(ctl.packets[3].header[1] == 0x53 && ctl.packets[3].header[2] == 0x01);
  }
  ctl.brightness = 0x7B;
  uint32_t level = 0;
  CHECK(dcs.read_level(&level) == DisplayStatus::Ok && level == 0x7B);

  // 16 bits on a dual link (backlight on both ports, no CABC): the level as a long write, most significant byte first.
  ctl.packets.clear();
  DsiDcsBacklight wide(fifo, kDsiPortA | kDsiPortC, 0, 16);
  CHECK(wide.max_level() == 65535);
  CHECK(wide.set_level(0x1234) == DisplayStatus::Ok && ctl.packets.size() == 2);
  if (ctl.packets.size() == 2) {
    CHECK(ctl.packets[0].port == 0 && ctl.packets[1].port == 1 && ctl.packets[0].type() == 0x39);
    CHECK((ctl.packets[0].payload == std::vector<uint8_t>{0x51, 0x12, 0x34}));
  }
  ctl.brightness = 0x0456;
  CHECK(wide.read_level(&level) == DisplayStatus::Ok && level == 0x0456);
  CHECK(DsiDcsBacklight(fifo, kDsiPortA, 0, 10).max_level() == 1023 && DsiDcsBacklight(fifo, kDsiPortA, 0, 17).max_level() == 255);
  // A panel that does not answer the read: the control write is skipped, the level still goes out, the timeout is returned.
  ctl.packets.clear();
  ctl.read_never_answers = true;
  CHECK(dcs.enable(10) == DisplayStatus::Timeout);
  CHECK(!ctl.packets.empty() && ctl.packets.back().header[1] == 0x51 && ctl.packets.back().header[2] == 10);
  CHECK(dcs.read_level(&level) == DisplayStatus::Timeout);
  ctl.read_never_answers = false;
}

static void test_kind_and_panel() {
  CHECK(dsi_backlight_kind(190, 0) == DsiBacklightKind::DisplayPwm);
  CHECK(dsi_backlight_kind(191, 0) == DsiBacklightKind::PmicPwm && dsi_backlight_kind(191, 1) == DsiBacklightKind::LpssPwm);
  CHECK(dsi_backlight_kind(236, 2) == DsiBacklightKind::DisplayPwm && dsi_backlight_kind(236, 3) == DsiBacklightKind::Dcs);
  CHECK(dsi_backlight_kind(236, 7) == DsiBacklightKind::DisplayPwm);

  // PMIC PWM at 200 Hz, VBT minimum 51/255 = 20 %, active low.
  FakePmic pmic(PmicKind::CrystalCove);
  DsiPmicPwm pwm(pmic);
  DsiPanelBacklightSetup setup;
  setup.kind = DsiBacklightKind::PmicPwm;
  setup.pwm_hz = 200;
  setup.min_level_255 = 51;
  setup.active_low = true;
  setup.pmic = &pwm;
  DsiPanelBacklight panel(setup);
  CHECK(panel.min_level() == 20 && panel.max_level() == 100 && panel.level() == 100);
  // Off: a level is kept, nothing written.
  CHECK(panel.set_level(5) == DisplayStatus::Ok && panel.level() == 20 && pmic.writes.empty());
  // On at 20 %: active low gives 80 % duty = 4000000 ns of 5000000 -> 204.
  CHECK(panel.on() == DisplayStatus::Ok && panel.is_on() && pmic.regs[0x4E] == 204 && pmic.regs[0x51] == 1);
  CHECK(panel.set_level(200) == DisplayStatus::Ok && panel.level() == 100 && pmic.regs[0x4E] == 0);
  CHECK(panel.off() == DisplayStatus::Ok && !panel.is_on() && pmic.regs[0x51] == 0);

  // LPSS without its provider; DCS through the FIFO.
  DsiPanelBacklightSetup lpss;
  lpss.kind = DsiBacklightKind::LpssPwm;
  DsiPanelBacklight no_lpss(lpss);
  CHECK(no_lpss.on() == DisplayStatus::NotAvailable && !no_lpss.is_on() && no_lpss.off() == DisplayStatus::NotAvailable);
  Rig rig(Platform::Cherryview, Pch::None, true);
  FakeDsiController ctl(rig);
  DsiPacketFifo fifo(rig.io);
  DsiDcsBacklight dcs(fifo, kDsiPortC, 0, 8);
  DsiPanelBacklightSetup d;
  d.kind = DsiBacklightKind::Dcs;
  d.dcs = &dcs;
  DsiPanelBacklight dcs_panel(d);
  CHECK(dcs_panel.max_level() == 255 && dcs_panel.on() == DisplayStatus::Ok);
  CHECK(dcs_panel.set_level(128) == DisplayStatus::Ok && ctl.packets.back().port == 1 && ctl.packets.back().header[2] == 128);
  CHECK(dcs_panel.off() == DisplayStatus::Ok);
  DsiPanelBacklightSetup display;
  DsiPanelBacklight no_display(display);
  CHECK(no_display.on() == DisplayStatus::NotAvailable && no_display.max_level() == 0);
}

int main() {
  test_pmic_pwm();
  test_lpss_pwm();
  test_dcs();
  test_kind_and_panel();
  if (g_failed == 0) printf("IntelDisplayLegacyDsiBacklightTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
