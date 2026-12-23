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

// The eDP panel of DisplayCore.md 12.10 against FakeAmdDisplayPanel and FakeAmdDisplayDmcu: the register places per spelling (LVTMA_ on
// DCE and DCN 1.0, PANEL_PWRSEQ{n}/BL_PWM{n} on DCN 3.0.1, PWRSEQ{n}_ on DCN 3.1, none on DCN 4.2), the sequencer state, the HPD waits
// with T12 and the OLED delays, the PWM init (defaults per version, save, restore), taking control, the duty arithmetic and the locked
// level change with its update wait and timeout, the ABM register init and the DMCU backlight with the BIOS scratch copy; then the DMUB
// ABM, PANEL_CNTL and LVTMA_CONTROL commands byte by byte, their refusals and the reply parsers with truncation and bit flips.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdDisplayDmcu.hpp"
#include "FakeAmdDisplayPanel.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPanelCommands.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

constexpr uint64_t kScratch2 = 0x5C9u * 4 + 8;   // BIOS_SCRATCH_0 of the legacy amdgpu images, register 2

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity polaris() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 80, 0x67DF); }
AmdDisplayIdentity raven() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Rv), 1, 0x15DD); }

struct Rig {
  RegisterModel mmio{"dc", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayPanel fake;
  AmdDisplayPanel panel;
  explicit Rig(AmdDisplayIdentity id, AmdPanelConfig config = with_scratch())
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), fake(mmio, map, time, config.pwrseq),
        panel(map, time, id, config) {}
  static AmdPanelConfig with_scratch() {
    AmdPanelConfig c;
    c.has_bios_scratch2 = true;
    c.bios_scratch2_offset = kScratch2;
    return c;
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t reg(R r, uint32_t instance = 0) const { return uint32_t(mmio.peek(at(r, instance))); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(reg(kAmdDisplayFieldRegister[uint32_t(f)], instance)); }
  void set(Fd f, uint32_t value, uint32_t instance = 0) {
    const driver::RegisterField place = map.field(f);
    const uint64_t offset = at(kAmdDisplayFieldRegister[uint32_t(f)], instance);
    mmio.poke(offset, (mmio.peek(offset) & ~uint64_t(place.mask())) | place.place(value));
  }
};

void test_register_places() {
  Rig raven_rig(raven());
  const uint64_t seg2 = raven_rig.map.segments().base[2];
  CHECK(raven_rig.at(R::BlPwmCntl) == (seg2 + 0x2888) * 4 && raven_rig.at(R::BlPwmCntl2) == (seg2 + 0x2889) * 4);
  CHECK(raven_rig.at(R::BlPwmPeriodCntl) == (seg2 + 0x288A) * 4 && raven_rig.at(R::BlPwmGrp1RegLock) == (seg2 + 0x288B) * 4);
  CHECK(raven_rig.at(R::PanelPwrseqCntl) == (seg2 + 0x2883) * 4 && raven_rig.at(R::PanelPwrseqState) == (seg2 + 0x2884) * 4);
  CHECK(raven_rig.map.field(Fd::PanelPwrseqCntl_PanelBlon).shift == 24 && raven_rig.map.field(Fd::PanelPwrseqState_PanelPwrseqTargetStateR).bits == 1);
  CHECK(raven_rig.map.field(Fd::BlPwmCntl2_BlPwmOverridePanelPwrseqEn).shift == 31);   // spelled _LVTMA_ in the companion
  // DCN 3.0.1: two sequencers, 0x23 dwords apart.
  Rig vangogh(ip(3, 0, 1));
  const uint64_t vseg2 = vangogh.map.segments().base[2];
  CHECK(vangogh.at(R::BlPwmCntl, 1) == (vseg2 + 0x2888 + 0x23) * 4 && vangogh.at(R::PanelPwrseqState, 1) == (vseg2 + 0x2884 + 0x23) * 4);
  CHECK(vangogh.at(R::PanelPwrseqCntl, 1) == (vseg2 + 0x28A6) * 4 && !vangogh.map.has(R::BlPwmCntl2));
  // DCN 3.1: PWRSEQ{n}_ backlight registers 0x6C apart, no sequencer state or reference divider.
  Rig yellow(ip(3, 1, 2));
  const uint64_t yseg2 = yellow.map.segments().base[2];
  CHECK(yellow.at(R::BlPwmCntl, 1) == (yseg2 + 0x2F19 + 0x6C) * 4 && yellow.at(R::BlPwmGrp1RegLock, 0) == (yseg2 + 0x2F1C) * 4);
  CHECK(!yellow.map.has(R::PanelPwrseqState) && !yellow.map.has(R::PanelPwrseqRefDiv));
  // ABM: one per OPP on DCN 3.0 (SEG3), one on DCE (absolute).
  Rig navi21(ip(3, 0, 0));
  CHECK(navi21.map.instance_count(R::DcAbm1HgSampleRate) == 6);
  CHECK(navi21.at(R::Bl1PwmUserLevel, 2) == (navi21.map.segments().base[3] + 0x0E7B + 2 * 0x41) * 4);
  Rig dce(polaris());
  CHECK(dce.map.instance_count(R::Bl1PwmUserLevel) == 1 && dce.map.field(Fd::DcAbm1HgSampleRate_Abm1HgSampleRateCountEn).bits == 1);
  // DCN 4.2 lists no backlight PWM.
  Rig dcn42(ip(4, 2, 0));
  CHECK(!dcn42.map.has(R::BlPwmCntl));
}

void test_duty_arithmetic() {
  uint32_t duty = 0;
  CHECK(amd_backlight_duty(0x8000, 0x0FA0, 12, &duty) == S::Ok && duty == 0x7D00);
  CHECK(amd_backlight_duty(kAmdBacklightFull, 0xFFFF, 0, &duty) == S::Ok && duty == 0xFFFF);   // bitcnt 0 = 16
  CHECK(amd_backlight_duty(1, 0x8000, 16, &duty) == S::Ok && duty == 1);                       // half rounds up
  CHECK(amd_backlight_duty(1, 0x7FFF, 16, &duty) == S::Ok && duty == 0);
  CHECK(amd_backlight_duty(kAmdBacklightFull, 0xFFFF, 12, &duty) == S::Ok && duty == 0xFFFF);  // held to 16 bits
  CHECK(amd_backlight_duty(0, 0xFFFF, 16, &duty) == S::Ok && duty == 0);
  CHECK(amd_backlight_duty(kAmdBacklightFull + 1, 0x0FA0, 12, &duty) == S::BadArgument);
  CHECK(amd_backlight_duty(0x8000, 0x0FA0, 17, &duty) == S::BadArgument);
  CHECK(amd_backlight_level_from_duty(0x7D00, 0x0FA0, 12) == 0x8000);
  CHECK(amd_backlight_level_from_duty(0xFFFF, 0xFFFF, 0) == kAmdBacklightFull);
  CHECK(amd_backlight_level_from_duty(0x1234, 0, 16) == 0);
  CHECK(amd_backlight_bios_level(kAmdBacklightFull) == 0xFF && amd_backlight_bios_level(0x8000) == 0x80 && amd_backlight_bios_level(0xFFFF) == 0xFF);
}

void test_sequencer_state() {
  Rig rig(polaris());
  bool on = true;
  CHECK(rig.panel.powered(&on) == S::Ok && !on);
  rig.set(Fd::PanelPwrseqCntl_PanelDigon, 1);
  CHECK(rig.panel.powered(&on) == S::Ok && !on);   // DIGON without its override does not count
  rig.set(Fd::PanelPwrseqCntl_PanelDigonOvrd, 1);
  CHECK(rig.panel.powered(&on) == S::Ok && on);
  rig.set(Fd::PanelPwrseqCntl_PanelDigon, 0);
  rig.set(Fd::PanelPwrseqState_PanelPwrseqTargetStateR, 1);
  CHECK(rig.panel.powered(&on) == S::Ok && on);

  CHECK(rig.panel.backlight_on(&on) == S::Ok && !on);
  rig.set(Fd::PanelPwrseqCntl_PanelPwrseqTargetState, 1);
  CHECK(rig.panel.backlight_on(&on) == S::Ok && on);
  rig.set(Fd::PanelPwrseqCntl_PanelBlonOvrd, 1);   // the override makes BLON the answer
  CHECK(rig.panel.backlight_on(&on) == S::Ok && !on);
  rig.set(Fd::PanelPwrseqCntl_PanelBlon, 1);
  CHECK(rig.panel.backlight_on(&on) == S::Ok && on);

  Rig yellow(ip(3, 1, 2));   // the DMUB's PANEL_CNTL answers there
  CHECK(yellow.panel.powered(&on) == S::MissingRegister && yellow.panel.backlight_on(&on) == S::MissingRegister);
}

void test_power_waits() {
  Rig rig(raven());
  AmdDisplayHpd hpd(rig.map);
  const uint64_t sense = rig.at(R::DcHpdIntStatus, 0);
  const driver::RegisterField sense_field = rig.map.field(Fd::DcHpdIntStatus_DcHpdSense);
  CHECK(sense != ~uint64_t{0} && sense_field.bits == 1);
  // Power on: HPD asserts after 120 ms; the wait polls every 10 ms.
  rig.time.at(120000, [&] { rig.mmio.poke_bits(sense, sense_field.mask()); });
  uint64_t start = rig.time.now_us();
  CHECK(rig.panel.wait_hpd_after_power(hpd, 0, true) == S::Ok);
  uint64_t took = rig.time.now_us() - start;
  CHECK(took >= 120000 && took <= 130000);
  // Power off: HPD drops after 200 ms; T12 then holds the next power on until 500 ms after the off.
  rig.time.at(200000, [&] { rig.mmio.poke_bits(sense, 0, sense_field.mask()); });
  const uint64_t off_at = rig.time.now_us();
  CHECK(rig.panel.wait_hpd_after_power(hpd, 0, false) == S::Ok);
  rig.panel.wait_before_power_on();
  CHECK(rig.time.now_us() - off_at == kAmdEdpT12Us);
  rig.panel.wait_before_power_on();   // already past T12: no further wait
  CHECK(rig.time.now_us() - off_at == kAmdEdpT12Us);
  // A panel that never asserts: Timeout at 300 ms; one that never drops: Timeout at 500 ms.
  start = rig.time.now_us();
  CHECK(rig.panel.wait_hpd_after_power(hpd, 0, true) == S::Timeout);
  took = rig.time.now_us() - start;
  CHECK(took >= kAmdEdpHpdOnTimeoutUs && took < kAmdEdpHpdOnTimeoutUs + kAmdEdpHpdPollIntervalUs);
  rig.mmio.poke_bits(sense, sense_field.mask());
  start = rig.time.now_us();
  CHECK(rig.panel.wait_hpd_after_power(hpd, 0, false) == S::Timeout);
  took = rig.time.now_us() - start;
  CHECK(took >= kAmdEdpHpdOffTimeoutUs && took < kAmdEdpHpdOffTimeoutUs + kAmdEdpHpdPollIntervalUs);
  // T12 counts from that off too (the timeout path still powered the panel off).
  rig.panel.wait_before_power_on();
  CHECK(rig.time.now_us() - start == kAmdEdpT12Us);
  // A pin the version does not have.
  CHECK(rig.panel.wait_hpd_after_power(hpd, 9, true) == S::MissingRegister);

  // No power off seen: no wait. The OLED delays only for OLED panels.
  Rig fresh(raven());
  start = fresh.time.now_us();
  fresh.panel.wait_before_power_on();
  fresh.panel.wait_oled_after_t7();
  fresh.panel.wait_oled_before_t11();
  CHECK(fresh.time.now_us() == start);
  AmdPanelConfig oled_config;
  oled_config.oled = true;
  Rig oled(raven(), oled_config);
  start = oled.time.now_us();
  oled.panel.wait_oled_after_t7();
  CHECK(oled.time.now_us() - start == kAmdEdpOledAfterT7Us);
  oled.panel.wait_oled_before_t11();
  CHECK(oled.time.now_us() - start == kAmdEdpOledAfterT7Us + kAmdEdpOledBeforeT11Us);
  oled.panel.note_power_off();
  oled.time.advance(100000);
  start = oled.time.now_us();
  oled.panel.wait_before_power_on();
  CHECK(oled.time.now_us() - start == kAmdEdpT12Us - 100000);
}

void test_pwm_init() {
  // VBIOS left the PWM unset: the DCE-style defaults.
  Rig rig(raven());
  AmdPanelPwmInit what = AmdPanelPwmInit::Restored;
  CHECK(rig.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::Defaulted);
  CHECK(rig.reg(R::BlPwmCntl) == kAmdBlPwmCntlDefaultDce && rig.reg(R::BlPwmPeriodCntl) == kAmdBlPwmPeriodCntlDefault && !rig.panel.saved());
  // A duty of 1 also counts as unset.
  Rig one(raven());
  one.mmio.poke(one.at(R::BlPwmCntl), 0x80000001);
  CHECK(one.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::Defaulted);
  // DCN 3.0.1 panel control.
  Rig vangogh(ip(3, 0, 1));
  CHECK(vangogh.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::Defaulted && vangogh.reg(R::BlPwmCntl) == kAmdBlPwmCntlDefaultDcn301);
  // DCN 3.1: no register default.
  Rig yellow(ip(3, 1, 2));
  CHECK(yellow.panel.init_backlight(&what) == S::NotSupported && yellow.reg(R::BlPwmCntl) == 0);

  // VBIOS programmed it: save the four values, then restore them after the VBIOS cleared the period (resume).
  Rig vbios(raven());
  vbios.mmio.poke(vbios.at(R::BlPwmCntl), 0x80001234);
  vbios.mmio.poke(vbios.at(R::BlPwmCntl2), 0x40000010);
  vbios.mmio.poke(vbios.at(R::BlPwmPeriodCntl), 0x000E3FFF);
  vbios.set(Fd::PanelPwrseqRefDiv_BlPwmRefDiv, 0x1F4);
  vbios.set(Fd::PanelPwrseqRefDiv_PanelPwrseqRefDiv, 0x77);
  const uint64_t writes_before = vbios.mmio.write_count();
  CHECK(vbios.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::SavedFromVbios && vbios.panel.saved());
  CHECK(vbios.mmio.write_count() == writes_before);   // saving writes nothing
  CHECK(vbios.panel.saved_values().cntl == 0x80001234 && vbios.panel.saved_values().cntl2 == 0x40000010);
  CHECK(vbios.panel.saved_values().period_cntl == 0x000E3FFF && vbios.panel.saved_values().ref_div == 0x1F4);
  vbios.mmio.poke(vbios.at(R::BlPwmPeriodCntl), 0);
  vbios.mmio.poke(vbios.at(R::BlPwmCntl), 0);
  vbios.set(Fd::PanelPwrseqRefDiv_BlPwmRefDiv, 0);
  CHECK(vbios.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::Restored);
  CHECK(vbios.reg(R::BlPwmCntl) == 0x80001234 && vbios.reg(R::BlPwmCntl2) == 0x40000010 && vbios.reg(R::BlPwmPeriodCntl) == 0x000E3FFF);
  CHECK(vbios.get(Fd::PanelPwrseqRefDiv_BlPwmRefDiv) == 0x1F4 && vbios.get(Fd::PanelPwrseqRefDiv_PanelPwrseqRefDiv) == 0x77);
  uint32_t divider = 0;
  CHECK(vbios.panel.pwm_reference_divider(&divider) == S::Ok && divider == 0x1F4);

  // DCN 3.1 saves and restores without a reference divider (the version has none); sequencer 1.
  AmdPanelConfig second;
  second.pwrseq = 1;
  Rig yc(ip(3, 1, 2), second);
  yc.mmio.poke(yc.at(R::BlPwmCntl, 1), 0x80004000);
  yc.mmio.poke(yc.at(R::BlPwmPeriodCntl, 1), 0x00008000);
  CHECK(yc.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::SavedFromVbios);
  yc.mmio.poke(yc.at(R::BlPwmPeriodCntl, 1), 0);
  CHECK(yc.panel.init_backlight(&what) == S::Ok && what == AmdPanelPwmInit::Restored && yc.reg(R::BlPwmPeriodCntl, 1) == 0x00008000);
  CHECK(yc.reg(R::BlPwmPeriodCntl, 0) == 0);   // sequencer 0 untouched
  CHECK(yc.panel.pwm_reference_divider(&divider) == S::MissingRegister);

  Rig dcn42(ip(4, 2, 0));
  CHECK(dcn42.panel.init_backlight(&what) == S::MissingRegister);
}

void test_take_control_and_level() {
  Rig rig(raven());
  rig.mmio.poke(kScratch2, 0x00010000);   // the DPMS bit stays
  rig.mmio.poke(rig.at(R::BlPwmGrp1RegLock), 1);
  CHECK(rig.panel.take_control() == S::Ok);
  CHECK(rig.mmio.peek(kScratch2) == (0x00010000 | kAmdBiosScratch2BrightEnable));
  CHECK(rig.get(Fd::BlPwmCntl_BlPwmEn) == 1 && rig.get(Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock) == 0);

  rig.mmio.poke(rig.at(R::BlPwmPeriodCntl), kAmdBlPwmPeriodCntlDefault);   // period 0x0FA0, 12 bits
  const uint32_t unlocked = rig.fake.unlocked_duty_writes;
  const uint64_t start = rig.time.now_us();
  CHECK(rig.panel.set_level(0x8000) == S::Ok);
  CHECK(rig.get(Fd::BlPwmCntl_BlActiveIntFracCnt) == 0x7D00 && rig.fake.duty_applied == 0x7D00);
  CHECK(rig.fake.unlocked_duty_writes == unlocked);
  CHECK(rig.get(Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock) == 0 && rig.get(Fd::BlPwmGrp1RegLock_BlPwmGrp1IgnoreMasterLockEn) == 1);
  CHECK(rig.time.now_us() - start >= rig.fake.update_delay_us);
  CHECK(rig.get(Fd::BlPwmCntl_BlPwmEn) == 1);   // the duty write keeps the enable
  uint32_t level = 0;
  CHECK(rig.panel.level(&level) == S::Ok && level == 0x8000);
  CHECK(rig.panel.set_level(kAmdBacklightFull) == S::Ok && rig.fake.duty_applied == 0xFA00);
  CHECK(rig.panel.set_level(kAmdBacklightFull + 1) == S::BadArgument && rig.fake.duty_applied == 0xFA00);
  CHECK(rig.mmio.peek(kScratch2) == (0x00010000 | kAmdBiosScratch2BrightEnable));   // the register path leaves the VBIOS level alone

  // The update never completes: Timeout after 10 ms, and the group is not left locked.
  rig.fake.stuck = true;
  const uint64_t stuck_start = rig.time.now_us();
  CHECK(rig.panel.set_level(0x4000) == S::Timeout);
  CHECK(rig.time.now_us() - stuck_start >= kAmdBlPwmUpdateTimeoutUs && rig.get(Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock) == 0);

  // Without a BIOS scratch register only the PWM is taken.
  Rig plain(raven(), AmdPanelConfig{});
  CHECK(plain.panel.take_control() == S::Ok && plain.mmio.peek(kScratch2) == 0 && plain.get(Fd::BlPwmCntl_BlPwmEn) == 1);

  // DCN 3.1 sequencer 1 with a 16-bit period.
  AmdPanelConfig second;
  second.pwrseq = 1;
  Rig yc(ip(3, 1, 2), second);
  yc.mmio.poke(yc.at(R::BlPwmPeriodCntl, 1), 0x0000FFFF);
  CHECK(yc.panel.set_level(0xC000) == S::Ok && yc.get(Fd::BlPwmCntl_BlActiveIntFracCnt, 1) == 0xBFFF && yc.fake.duty_applied == 0xBFFF);
  CHECK(yc.reg(R::BlPwmCntl, 0) == 0);

  Rig dcn42(ip(4, 2, 0));
  CHECK(dcn42.panel.set_level(0x8000) == S::MissingRegister && dcn42.panel.take_control() == S::MissingRegister);
  CHECK(dcn42.panel.level(&level) == S::MissingRegister);
}

void test_abm_init() {
  for (const AmdDisplayIdentity id : {polaris(), ip(3, 0, 0)}) {
    AmdPanelConfig config = Rig::with_scratch();
    config.abm = amd_display_is_dcn(id.version) ? 2 : 0;
    Rig rig(id, config);
    const uint32_t a = config.abm;
    rig.mmio.poke(rig.at(R::DcAbm1HgMiscCtrl, a), 0xFFFFFFFF);
    CHECK(rig.panel.abm_init(0x1234, 0xC000) == S::Ok);
    CHECK(rig.mmio.writes_to(rig.at(R::DcAbm1HgSampleRate, a)) == (std::vector<uint64_t>{0x103, 0x101}));
    CHECK(rig.mmio.writes_to(rig.at(R::DcAbm1LsSampleRate, a)) == (std::vector<uint64_t>{0x103, 0x101}));
    CHECK(rig.mmio.writes_to(rig.at(R::Bl1PwmBlUpdateSampleRate, a)) == (std::vector<uint64_t>{0x101}));
    CHECK(rig.get(Fd::DcAbm1HgMiscCtrl_Abm1HgNumOfBinsSel, a) == 0 && rig.get(Fd::DcAbm1HgMiscCtrl_Abm1HgVmaxSel, a) == 1);
    CHECK(rig.get(Fd::DcAbm1HgMiscCtrl_Abm1HgBinBitwidthSizeSel, a) == 0);
    CHECK(rig.get(Fd::DcAbm1HgMiscCtrl_Abm1HgFineModeBinSel, a) == 1);   // fields 12.10.3 does not name keep their value
    CHECK(rig.get(Fd::DcAbm1IpcscCoeffSel_Abm1IpcscCoeffSelR, a) == 2 && rig.get(Fd::DcAbm1IpcscCoeffSel_Abm1IpcscCoeffSelG, a) == 4);
    CHECK(rig.get(Fd::DcAbm1IpcscCoeffSel_Abm1IpcscCoeffSelB, a) == 2);
    CHECK(rig.get(Fd::Bl1PwmCurrentAbmLevel_Bl1PwmCurrentAbmLevel, a) == 0x1234 && rig.get(Fd::Bl1PwmTargetAbmLevel_Bl1PwmTargetAbmLevel, a) == 0x1234);
    CHECK(rig.get(Fd::Bl1PwmUserLevel_Bl1PwmUserLevel, a) == 0xC000);
    CHECK(rig.get(Fd::DcAbm1LsMinMaxPixelValueThres_Abm1LsMinPixelValueThres, a) == 0);
    CHECK(rig.get(Fd::DcAbm1LsMinMaxPixelValueThres_Abm1LsMaxPixelValueThres, a) == 1000);
    CHECK(rig.get(Fd::DcAbm1HglsRegReadProgress_Abm1HgRegReadMissedFrameClear, a) == 1);
    CHECK(rig.get(Fd::DcAbm1HglsRegReadProgress_Abm1LsRegReadMissedFrameClear, a) == 1);
    CHECK(rig.get(Fd::DcAbm1HglsRegReadProgress_Abm1BlRegReadMissedFrameClear, a) == 1);
    CHECK(rig.panel.abm_init(0x1234, kAmdBacklightFull + 1) == S::BadArgument);
    CHECK(rig.panel.abm_init(0x20000, 0x8000) == S::BadArgument);   // the ABM level fields are 17 bits
  }
  AmdPanelConfig bad;
  bad.abm = 7;
  Rig missing(ip(3, 0, 0), bad);
  CHECK(missing.panel.abm_init(0x1234, 0x8000) == S::MissingRegister && missing.mmio.write_count() == 0);
}

void test_dmcu_backlight() {
  Rig rig(polaris());
  FakeAmdDisplayDmcu dmcu_fake(rig.mmio, rig.map, rig.time, 2);
  AmdDisplayDmcu dmcu(rig.map, rig.time, rig.identity);
  CHECK(dmcu.init(0, false) == S::Ok);
  rig.mmio.poke(kScratch2, 0xFFFF00FF);
  CHECK(rig.panel.abm_set_backlight(dmcu, 0x8000, 50) == S::Ok);
  CHECK(rig.get(Fd::Bl1PwmUserLevel_Bl1PwmUserLevel) == 0x8000);
  CHECK(!dmcu_fake.commands.empty() && dmcu_fake.commands.back().byte0 == 0x67 && dmcu_fake.commands.back().data1 == 50);
  CHECK(rig.mmio.peek(kScratch2) == 0xFFFF80FF);
  CHECK(rig.panel.abm_set_backlight(dmcu, kAmdBacklightFull, 0) == S::Ok && rig.mmio.peek(kScratch2) == 0xFFFFFFFF);
  CHECK(rig.get(Fd::Bl1PwmUserLevel_Bl1PwmUserLevel) == kAmdBacklightFull);
  const size_t sent = dmcu_fake.commands.size();
  CHECK(rig.panel.abm_set_backlight(dmcu, kAmdBacklightFull + 1, 0) == S::BadArgument && dmcu_fake.commands.size() == sent);
  // A DMCU that never takes the command: the failure is passed up and the VBIOS level is not changed.
  dmcu_fake.hang = true;
  CHECK(rig.panel.abm_set_backlight(dmcu, 0x4000, 0) == S::Timeout && rig.mmio.peek(kScratch2) == 0xFFFFFFFF);
  // A DMCU that was never initialised is refused.
  Rig cold(polaris());
  FakeAmdDisplayDmcu cold_fake(cold.mmio, cold.map, cold.time, 2);
  AmdDisplayDmcu cold_dmcu(cold.map, cold.time, cold.identity);
  CHECK(cold.panel.abm_set_backlight(cold_dmcu, 0x8000, 0) == S::Failed && cold_fake.commands.empty() && cold.mmio.peek(kScratch2) == 0);
  CHECK(cold.get(Fd::Bl1PwmUserLevel_Bl1PwmUserLevel) == 0);
}

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

void test_dmub_abm_commands() {
  uint8_t slot[64];
  ByteView view(slot, sizeof slot);
  DmubAbmSetPipe pipe;
  pipe.otg_instance = 3;
  pipe.panel_instance = 1;
  pipe.ramping_boundary = 0xFF;
  pipe.pwrseq_instance = 1;
  CHECK(dmub_build_abm_set_pipe(view, pipe));
  CHECK(le32(slot) == (66u | 1u << 8 | 8u << 24) && slot[4] == 3 && slot[5] == 1 && slot[6] == 1 && slot[7] == 0xFF && slot[8] == 1);
  for (uint32_t i = 9; i < 64; ++i) CHECK(slot[i] == 0);
  pipe.option = DmubAbmPipeOption::ImmediatelyDisable;
  CHECK(dmub_build_abm_set_pipe(view, pipe) && slot[6] == 255);
  pipe.option = DmubAbmPipeOption(7);
  CHECK(!dmub_build_abm_set_pipe(view, pipe));

  DmubAbmSetBacklight bl;
  bl.frame_ramp = 0x00010000;
  bl.user_level = 0x8000;
  bl.panel_mask = 0x2;
  bl.aux_instance = 4;
  bl.control = DmubBacklightControl::VesaAux;
  bl.min_luminance = 5000;
  bl.max_luminance = 400000;
  bl.min_backlight_pwm = 1;
  bl.max_backlight_pwm = 0xFFFF;
  CHECK(dmub_build_abm_set_backlight(view, bl));
  CHECK(le32(slot) == (66u | 2u << 8 | 32u << 24) && le32(slot + 4) == 0x00010000 && le32(slot + 8) == 0x8000);
  CHECK(slot[12] == 1 && slot[13] == 2 && slot[14] == 4 && slot[15] == 0 && le32(slot + 16) == 1);
  CHECK(le32(slot + 20) == 5000 && le32(slot + 24) == 400000 && le32(slot + 28) == 1 && le32(slot + 32) == 0xFFFF && slot[36] == 0);
  DmubAbmSetBacklight bad = bl;
  bad.panel_mask = 0;
  CHECK(!dmub_build_abm_set_backlight(view, bad));
  bad = bl;
  bad.user_level = 0x10001;
  CHECK(!dmub_build_abm_set_backlight(view, bad));
  bad = bl;
  bad.control = DmubBacklightControl(3);
  CHECK(!dmub_build_abm_set_backlight(view, bad));
  bad = bl;
  bad.min_luminance = bad.max_luminance + 1;
  CHECK(!dmub_build_abm_set_backlight(view, bad));

  CHECK(dmub_build_abm_set_level(view, 3, 1) && le32(slot) == (66u | 3u << 8 | 8u << 24) && le32(slot + 4) == 3 && slot[8] == 1 && slot[9] == 1);
  CHECK(dmub_build_abm_set_ambient_level(view, 250, 3) && slot[1] == 4 && le32(slot + 4) == 250 && slot[9] == 3);
  CHECK(dmub_build_abm_set_pwm_frac(view, true, 1) && slot[1] == 5 && le32(slot + 4) == 1);
  CHECK(dmub_build_abm_set_event(view, 0x11223344, true, 1) && slot[1] == 9 && le32(slot + 4) == 0x11223344 && slot[8] == 1 && slot[9] == 1);
  CHECK(!dmub_build_abm_set_level(view, 3, 0) && !dmub_build_abm_set_event(view, 0, false, 0));
  CHECK(dmub_build_abm_pause(view, 1, 2, true) && le32(slot) == (66u | 6u << 8 | 4u << 24) && slot[4] == 1 && slot[5] == 2 && slot[6] == 1);
  CHECK(!dmub_build_abm_pause(view, 0, 2, true));
  CHECK(dmub_build_abm_init_config(view, 0x0000008012345600ull, kDmubAbmConfigTableBytes, 1));
  CHECK(le32(slot) == (66u | 0u << 8 | 14u << 24) && le32(slot + 4) == 0x12345600 && le32(slot + 8) == 0x80);
  CHECK(slot[12] == 248 && slot[13] == 0 && slot[14] == 1 && slot[15] == 1);
  CHECK(!dmub_build_abm_init_config(view, 0, kDmubAbmConfigTableBytes, 1) && !dmub_build_abm_init_config(view, 0x1000, 247, 1));
  CHECK(!dmub_build_abm_init_config(view, 0x1000, kDmubAbmConfigTableBytes, 0));
  CHECK(dmub_build_abm_query_caps(view, 2) && le32(slot) == (66u | 8u << 8 | 32u << 24) && slot[4] == 2);
  // A short slot is refused before anything is written.
  uint8_t short_slot[63] = {};
  CHECK(!dmub_build_abm_set_level(ByteView(short_slot, sizeof short_slot), 1, 1) && short_slot[0] == 0);
  CHECK(!dmub_build_abm_set_pipe(ByteView(short_slot, sizeof short_slot), DmubAbmSetPipe{}));
}

void test_dmub_abm_caps_parse() {
  uint8_t reply[64] = {};
  reply[0] = 66;
  reply[1] = 8;
  const uint8_t sw[16] = {64, 16, 0, 0, 0, 1, 15, 0, 1, 3, 12, 0, 0, 4, 12, 0};
  const uint8_t hw[16] = {32, 5, 0, 0, 0, 0, 16, 0, 0, 2, 14, 0, 1, 1, 10, 0};
  for (uint32_t i = 0; i < 16; ++i) reply[4 + i] = sw[i], reply[20 + i] = hw[i];
  DmubAbmCaps s, h;
  CHECK(dmub_parse_abm_caps(ConstByteView(reply, sizeof reply), &s, &h));
  CHECK(s.num_hg_bins == 64 && s.num_ace_segments == 16 && !s.ace_thresholds.sign && s.ace_thresholds.integer_bits == 1);
  CHECK(s.ace_thresholds.fraction_bits == 15 && s.ace_offsets.sign && s.ace_offsets.integer_bits == 3 && s.ace_slopes.fraction_bits == 12);
  CHECK(h.num_hg_bins == 32 && h.num_ace_segments == 5 && h.ace_slopes.sign && h.ace_slopes.fraction_bits == 10);
  // Truncation at every length below the reply.
  for (uint32_t n = 0; n < 36; ++n) CHECK(!dmub_parse_abm_caps(ConstByteView(reply, n), &s, &h));
  // Every single-bit flip either still parses into a consistent value or is refused; flips of the type, sub-type and counts above 64
  // must be refused.
  for (uint32_t byte = 0; byte < 36; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      uint8_t flipped[64];
      for (uint32_t i = 0; i < 64; ++i) flipped[i] = reply[i];
      flipped[byte] ^= uint8_t(1u << bit);
      DmubAbmCaps fs, fh;
      const bool ok = dmub_parse_abm_caps(ConstByteView(flipped, sizeof flipped), &fs, &fh);
      if (byte < 2) CHECK(!ok);
      if (ok) {
        CHECK(fs.num_hg_bins <= kDmubAbmMaxHgBins && fs.num_ace_segments <= kDmubAbmMaxAceSegments);
        CHECK(fh.num_hg_bins <= kDmubAbmMaxHgBins && fh.num_ace_segments <= kDmubAbmMaxAceSegments);
        CHECK(uint32_t(fs.ace_thresholds.integer_bits) + fs.ace_thresholds.fraction_bits <= 32);
        CHECK(uint32_t(fh.ace_offsets.integer_bits) + fh.ace_offsets.fraction_bits <= 32);
      }
    }
  }
  reply[4] = 65;
  CHECK(!dmub_parse_abm_caps(ConstByteView(reply, sizeof reply), &s, &h));
  reply[4] = 64;
  reply[8] = 2;   // sign byte neither 0 nor 1
  CHECK(!dmub_parse_abm_caps(ConstByteView(reply, sizeof reply), &s, &h));
}

void test_dmub_panel_cntl_and_lvtma() {
  uint8_t slot[64];
  ByteView view(slot, sizeof slot);
  CHECK(dmub_build_panel_cntl(view, DmubPanelCntlCommand::QueryBacklightInfo, 1));
  CHECK(le32(slot) == (74u | 1u << 8 | 32u << 24) && le32(slot + 4) == 1);
  for (uint32_t i = 8; i < 64; ++i) CHECK(slot[i] == 0);
  CHECK(dmub_build_panel_cntl(view, DmubPanelCntlCommand::HwInit, 0) && slot[1] == 0);
  CHECK(!dmub_build_panel_cntl(view, DmubPanelCntlCommand(2), 0));

  uint8_t reply[64] = {};
  reply[0] = 74;
  reply[1] = 1;
  const uint32_t words[] = {1, 0x8000, 0x80007D00, 0x000C0FA0, 0x01F40077};
  for (uint32_t w = 0; w < 5; ++w)
    for (uint32_t b = 0; b < 4; ++b) reply[4 + w * 4 + b] = uint8_t(words[w] >> (8 * b));
  reply[24] = 0x3;
  reply[28] = 0x0D;
  DmubPanelInfo info;
  CHECK(dmub_parse_panel_cntl(ConstByteView(reply, sizeof reply), &info));
  CHECK(info.pwrseq_instance == 1 && info.current_backlight == 0x8000 && info.bl_pwm_cntl == 0x80007D00);
  CHECK(info.bl_pwm_period_cntl == 0x000C0FA0 && info.bl_pwm_ref_div1 == 0x01F40077 && info.backlight_on && info.powered_on);
  CHECK(info.bl_pwm_ref_div2 == 0x0D);
  reply[24] = 0x2;
  CHECK(dmub_parse_panel_cntl(ConstByteView(reply, sizeof reply), &info) && !info.backlight_on && info.powered_on);
  for (uint32_t n = 0; n < 36; ++n) CHECK(!dmub_parse_panel_cntl(ConstByteView(reply, n), &info));
  for (uint32_t byte = 0; byte < 2; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      uint8_t flipped[64];
      for (uint32_t i = 0; i < 64; ++i) flipped[i] = reply[i];
      flipped[byte] ^= uint8_t(1u << bit);
      // Type flips are refused; a sub-type flip to 0 (HW_INIT) is another valid reply, any other is refused.
      const bool ok = dmub_parse_panel_cntl(ConstByteView(flipped, sizeof flipped), &info);
      CHECK(ok == (byte == 1 && flipped[1] == 0));
    }
  }
  // The data bytes carry any value: a flip anywhere there still parses and changes only its own field.
  for (uint32_t byte = 4; byte < 36; ++byte) {
    uint8_t flipped[64];
    for (uint32_t i = 0; i < 64; ++i) flipped[i] = reply[i];
    flipped[byte] ^= 0x80;
    CHECK(dmub_parse_panel_cntl(ConstByteView(flipped, sizeof flipped), &info));
  }

  CHECK(dmub_build_lvtma_control(view, DmubLvtmaAction::PowerOn, false, 1));
  CHECK(le32(slot) == (128u | 15u << 8 | 8u << 24) && slot[4] == 12 && slot[5] == 0 && slot[6] == 0 && slot[7] == 0 && slot[8] == 1);
  CHECK(dmub_build_lvtma_control(view, DmubLvtmaAction::BacklightOff, true, 0) && slot[4] == 2 && slot[5] == 1 && slot[8] == 0);
  CHECK(!dmub_build_lvtma_control(view, DmubLvtmaAction(4), false, 0));
}

}  // namespace

int main() {
  test_register_places();
  test_duty_arithmetic();
  test_sequencer_state();
  test_power_waits();
  test_pwm_init();
  test_take_control_and_level();
  test_abm_init();
  test_dmcu_backlight();
  test_dmub_abm_commands();
  test_dmub_abm_caps_parse();
  test_dmub_panel_cntl_and_lvtma();
  if (g_failed != 0) {
    printf("AmdDisplayPanelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayPanelTest: all passed\n");
  return 0;
}
