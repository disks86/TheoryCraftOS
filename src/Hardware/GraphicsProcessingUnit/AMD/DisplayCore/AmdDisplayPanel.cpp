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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPanel.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

constexpr uint32_t kDutyMax = 0xFFFF;                // BL_ACTIVE_INT_FRAC_CNT[15:0]
constexpr uint32_t kSampleRateReset = 0x103;         // count enable, reset the frame counter, one frame
constexpr uint32_t kSampleRateRun = 0x101;           // count enable, one frame
constexpr uint32_t kLsMaxPixelValue = 1000;

[[nodiscard]] constexpr uint32_t effective_bits(uint32_t bitcnt) { return bitcnt == 0 ? 16u : bitcnt; }

}  // namespace

AmdDisplayStatus amd_backlight_duty(uint32_t level_16_16, uint32_t period, uint32_t bitcnt, uint32_t* duty) {
  if (level_16_16 > kAmdBacklightFull || bitcnt > 16) [[unlikely]] return S::BadArgument;
  const uint32_t bits = effective_bits(bitcnt);
  // level <= 2^16 and period < 2^16: the product fits 33 bits; round half up before the shift.
  const uint64_t product = uint64_t(level_16_16) * period + (uint64_t{1} << (bits - 1));
  const uint64_t value = product >> bits;
  *duty = value > kDutyMax ? kDutyMax : uint32_t(value);
  return S::Ok;
}

uint32_t amd_backlight_level_from_duty(uint32_t duty, uint32_t period, uint32_t bitcnt) {
  if (period == 0) return 0;
  const uint32_t bits = effective_bits(bitcnt > 16 ? 16 : bitcnt);
  const uint64_t level = ((uint64_t(duty) << bits) + period / 2) / period;
  return level > kAmdBacklightFull ? kAmdBacklightFull : uint32_t(level);
}

AmdDisplayStatus AmdDisplayPanel::read(AmdDisplayReg reg, uint32_t instance, uint32_t* value) {
  return registers_.read(reg, instance, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayPanel::get(AmdDisplayField field, uint32_t instance, uint32_t* value) {
  if (!registers_.has_field(field)) [[unlikely]] return S::MissingRegister;
  return registers_.read_field(field, instance, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayPanel::powered(bool* on) {
  const uint32_t n = config_.pwrseq;
  uint32_t target = 0, digon = 0, digon_override = 0;
  S status = get(Fd::PanelPwrseqState_PanelPwrseqTargetStateR, n, &target);
  if (status != S::Ok) [[unlikely]] return status;
  if (target == 1) {
    *on = true;
    return S::Ok;
  }
  status = get(Fd::PanelPwrseqCntl_PanelDigon, n, &digon);
  if (status != S::Ok) [[unlikely]] return status;
  status = get(Fd::PanelPwrseqCntl_PanelDigonOvrd, n, &digon_override);
  if (status != S::Ok) [[unlikely]] return status;
  *on = digon != 0 && digon_override != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPanel::backlight_on(bool* on) {
  const uint32_t n = config_.pwrseq;
  uint32_t cntl = 0;
  const S status = read(R::PanelPwrseqCntl, n, &cntl);
  if (status != S::Ok) [[unlikely]] return status;
  const driver::RegisterField blon = registers_.field(Fd::PanelPwrseqCntl_PanelBlon);
  const driver::RegisterField blon_override = registers_.field(Fd::PanelPwrseqCntl_PanelBlonOvrd);
  const driver::RegisterField target = registers_.field(Fd::PanelPwrseqCntl_PanelPwrseqTargetState);
  if (blon.bits == 0 || blon_override.bits == 0 || target.bits == 0) [[unlikely]] return S::MissingRegister;
  *on = blon_override.take(cntl) != 0 ? blon.take(cntl) != 0 : target.take(cntl) != 0;
  return S::Ok;
}

void AmdDisplayPanel::wait_before_power_on() {
  if (!has_off_) return;
  const uint64_t now = time_.now_us();
  const uint64_t elapsed = now - last_off_us_;
  if (elapsed < kAmdEdpT12Us) time_.delay_us(kAmdEdpT12Us - elapsed);
}

AmdDisplayStatus AmdDisplayPanel::wait_hpd_after_power(AmdDisplayHpd& hpd, uint32_t pin, bool on) {
  if (!on) note_power_off();
  const uint64_t timeout = on ? kAmdEdpHpdOnTimeoutUs : kAmdEdpHpdOffTimeoutUs;
  const uint64_t start = time_.now_us();
  for (;;) {
    bool sense = false;
    const S status = hpd.raw_sense(pin, &sense);
    if (status != S::Ok) [[unlikely]] return status;
    if (sense == on) return S::Ok;
    if (time_.now_us() - start >= timeout) [[unlikely]] return S::Timeout;
    time_.delay_us(kAmdEdpHpdPollIntervalUs);
  }
}

void AmdDisplayPanel::wait_oled_after_t7() {
  if (config_.oled) time_.delay_us(kAmdEdpOledAfterT7Us);
}

void AmdDisplayPanel::wait_oled_before_t11() {
  if (config_.oled) time_.delay_us(kAmdEdpOledBeforeT11Us);
}

AmdDisplayStatus AmdDisplayPanel::write_pwm(const AmdPanelPwmValues& v) {
  const uint32_t n = config_.pwrseq;
  if (!registers_.write(R::BlPwmCntl, n, v.cntl)) [[unlikely]] return S::MissingRegister;
  // BL_PWM_CNTL2 is absent on DCN 3.0.1; the saved value is then 0 and nothing is written.
  if (registers_.has(R::BlPwmCntl2, n) && !registers_.write(R::BlPwmCntl2, n, v.cntl2)) [[unlikely]] return S::MissingRegister;
  if (!registers_.write(R::BlPwmPeriodCntl, n, v.period_cntl)) [[unlikely]] return S::MissingRegister;
  // DCN 3.1 to 3.1.6 and 3.5 to 3.6 list no PANEL_PWRSEQ_REF_DIV(1): there is no divider to restore.
  if (!registers_.has(R::PanelPwrseqRefDiv, n)) return S::Ok;
  return amd_update_field(registers_, Fd::PanelPwrseqRefDiv_BlPwmRefDiv, n, v.ref_div);
}

AmdDisplayStatus AmdDisplayPanel::init_backlight(AmdPanelPwmInit* what) {
  const uint32_t n = config_.pwrseq;
  if (!registers_.has(R::BlPwmCntl, n) || !registers_.has(R::BlPwmPeriodCntl, n)) [[unlikely]] return S::MissingRegister;
  if (saved_) {
    const S status = write_pwm(saved_values_);
    if (status != S::Ok) [[unlikely]] return status;
    if (what != nullptr) *what = AmdPanelPwmInit::Restored;
    return S::Ok;
  }
  uint32_t cntl = 0;
  S status = read(R::BlPwmCntl, n, &cntl);
  if (status != S::Ok) [[unlikely]] return status;
  const uint32_t duty = registers_.field(Fd::BlPwmCntl_BlActiveIntFracCnt).take(cntl);
  if (duty != 0 && duty != 1) {
    AmdPanelPwmValues v;
    v.cntl = cntl;
    if (registers_.has(R::BlPwmCntl2, n)) {
      status = read(R::BlPwmCntl2, n, &v.cntl2);
      if (status != S::Ok) [[unlikely]] return status;
    }
    status = read(R::BlPwmPeriodCntl, n, &v.period_cntl);
    if (status != S::Ok) [[unlikely]] return status;
    if (registers_.has(R::PanelPwrseqRefDiv, n)) {
      status = get(Fd::PanelPwrseqRefDiv_BlPwmRefDiv, n, &v.ref_div);
      if (status != S::Ok) [[unlikely]] return status;
    }
    saved_values_ = v;
    saved_ = true;
    if (what != nullptr) *what = AmdPanelPwmInit::SavedFromVbios;
    return S::Ok;
  }
  // The VBIOS left the PWM unset. From DCN 3.1 the panel control is the DMUB's (PANEL_CNTL HW_INIT) and 12.10.2 gives no default.
  const AmdDcnGroup group = amd_dcn_group(identity_.version);
  if (amd_dcn_at_least_31(group)) [[unlikely]] return S::NotSupported;
  const uint32_t default_cntl = identity_.version == AmdDisplayVersion::Dcn301 ? kAmdBlPwmCntlDefaultDcn301 : kAmdBlPwmCntlDefaultDce;
  if (!registers_.write(R::BlPwmCntl, n, default_cntl)) [[unlikely]] return S::MissingRegister;
  if (!registers_.write(R::BlPwmPeriodCntl, n, kAmdBlPwmPeriodCntlDefault)) [[unlikely]] return S::MissingRegister;
  if (what != nullptr) *what = AmdPanelPwmInit::Defaulted;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPanel::take_control() {
  const uint32_t n = config_.pwrseq;
  if (!registers_.has(R::BlPwmCntl, n) || !registers_.has(R::BlPwmGrp1RegLock, n)) [[unlikely]] return S::MissingRegister;
  if (config_.has_bios_scratch2) {
    driver::IRegisterSpace& mmio = registers_.mmio();
    const uint32_t scratch = mmio.read32(config_.bios_scratch2_offset);
    mmio.write32(config_.bios_scratch2_offset, scratch | kAmdBiosScratch2BrightEnable);
  }
  const S status = amd_update_field(registers_, Fd::BlPwmCntl_BlPwmEn, n, 1);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock, n, 0);
}

AmdDisplayStatus AmdDisplayPanel::set_level(uint32_t level_16_16) {
  const uint32_t n = config_.pwrseq;
  if (level_16_16 > kAmdBacklightFull) [[unlikely]] return S::BadArgument;
  uint32_t period = 0, bitcnt = 0;
  S status = get(Fd::BlPwmPeriodCntl_BlPwmPeriod, n, &period);
  if (status != S::Ok) [[unlikely]] return status;
  status = get(Fd::BlPwmPeriodCntl_BlPwmPeriodBitcnt, n, &bitcnt);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t duty = 0;
  status = amd_backlight_duty(level_16_16, period, bitcnt, &duty);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::BlPwmGrp1RegLock, n,
                      {{Fd::BlPwmGrp1RegLock_BlPwmGrp1IgnoreMasterLockEn, 1}, {Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock, 1}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::BlPwmCntl_BlActiveIntFracCnt, n, duty);
  // Unlock even when the duty write failed, so that the group is not left locked.
  const S unlock = amd_update_field(registers_, Fd::BlPwmGrp1RegLock_BlPwmGrp1RegLock, n, 0);
  if (status != S::Ok) [[unlikely]] return status;
  if (unlock != S::Ok) [[unlikely]] return unlock;
  return amd_poll(registers_, Fd::BlPwmGrp1RegLock_BlPwmGrp1RegUpdatePending, n, 0, time_, kAmdBlPwmUpdateTimeoutUs, kAmdBlPwmUpdateIntervalUs);
}

AmdDisplayStatus AmdDisplayPanel::level(uint32_t* level_16_16) {
  const uint32_t n = config_.pwrseq;
  uint32_t duty = 0, period = 0, bitcnt = 0;
  S status = get(Fd::BlPwmCntl_BlActiveIntFracCnt, n, &duty);
  if (status != S::Ok) [[unlikely]] return status;
  status = get(Fd::BlPwmPeriodCntl_BlPwmPeriod, n, &period);
  if (status != S::Ok) [[unlikely]] return status;
  status = get(Fd::BlPwmPeriodCntl_BlPwmPeriodBitcnt, n, &bitcnt);
  if (status != S::Ok) [[unlikely]] return status;
  *level_16_16 = amd_backlight_level_from_duty(duty, period, bitcnt);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPanel::pwm_reference_divider(uint32_t* divider) {
  return get(Fd::PanelPwrseqRefDiv_BlPwmRefDiv, config_.pwrseq, divider);
}

AmdDisplayStatus AmdDisplayPanel::abm_init(uint32_t current_backlight, uint32_t user_level) {
  const uint32_t a = config_.abm;
  if (user_level > kAmdBacklightFull) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::Bl1PwmCurrentAbmLevel_Bl1PwmCurrentAbmLevel, current_backlight) ||
      !amd_fits(registers_, Fd::Bl1PwmTargetAbmLevel_Bl1PwmTargetAbmLevel, current_backlight)) [[unlikely]] {
    return registers_.has_field(Fd::Bl1PwmCurrentAbmLevel_Bl1PwmCurrentAbmLevel) ? S::BadArgument : S::MissingRegister;
  }
  const R whole[] = {R::DcAbm1HgSampleRate, R::DcAbm1LsSampleRate, R::Bl1PwmBlUpdateSampleRate, R::DcAbm1HgMiscCtrl,
                     R::DcAbm1IpcscCoeffSel, R::Bl1PwmCurrentAbmLevel, R::Bl1PwmTargetAbmLevel, R::Bl1PwmUserLevel,
                     R::DcAbm1LsMinMaxPixelValueThres, R::DcAbm1HglsRegReadProgress};
  for (const R reg : whole) {
    if (!registers_.has(reg, a)) [[unlikely]] return S::MissingRegister;
  }
  if (!registers_.write(R::DcAbm1HgSampleRate, a, kSampleRateReset) || !registers_.write(R::DcAbm1HgSampleRate, a, kSampleRateRun) ||
      !registers_.write(R::DcAbm1LsSampleRate, a, kSampleRateReset) || !registers_.write(R::DcAbm1LsSampleRate, a, kSampleRateRun) ||
      !registers_.write(R::Bl1PwmBlUpdateSampleRate, a, kSampleRateRun)) [[unlikely]] {
    return S::MissingRegister;
  }
  S status = amd_update(registers_, R::DcAbm1HgMiscCtrl, a,
                        {{Fd::DcAbm1HgMiscCtrl_Abm1HgNumOfBinsSel, 0}, {Fd::DcAbm1HgMiscCtrl_Abm1HgVmaxSel, 1},
                         {Fd::DcAbm1HgMiscCtrl_Abm1HgBinBitwidthSizeSel, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::DcAbm1IpcscCoeffSel, a,
                      {{Fd::DcAbm1IpcscCoeffSel_Abm1IpcscCoeffSelR, 2}, {Fd::DcAbm1IpcscCoeffSel_Abm1IpcscCoeffSelG, 4},
                       {Fd::DcAbm1IpcscCoeffSel_Abm1IpcscCoeffSelB, 2}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::Bl1PwmCurrentAbmLevel_Bl1PwmCurrentAbmLevel, a, current_backlight);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::Bl1PwmTargetAbmLevel_Bl1PwmTargetAbmLevel, a, current_backlight);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::Bl1PwmUserLevel_Bl1PwmUserLevel, a, user_level);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::DcAbm1LsMinMaxPixelValueThres, a,
                      {{Fd::DcAbm1LsMinMaxPixelValueThres_Abm1LsMinPixelValueThres, 0},
                       {Fd::DcAbm1LsMinMaxPixelValueThres_Abm1LsMaxPixelValueThres, kLsMaxPixelValue}});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update(registers_, R::DcAbm1HglsRegReadProgress, a,
                    {{Fd::DcAbm1HglsRegReadProgress_Abm1HgRegReadMissedFrameClear, 1},
                     {Fd::DcAbm1HglsRegReadProgress_Abm1LsRegReadMissedFrameClear, 1},
                     {Fd::DcAbm1HglsRegReadProgress_Abm1BlRegReadMissedFrameClear, 1}});
}

void AmdDisplayPanel::store_bios_level(uint32_t level_16_16) {
  if (!config_.has_bios_scratch2) return;
  driver::IRegisterSpace& mmio = registers_.mmio();
  const uint32_t scratch = mmio.read32(config_.bios_scratch2_offset);
  const uint32_t value = (scratch & ~kAmdBiosScratch2BlLevelMask) | (amd_backlight_bios_level(level_16_16) << kAmdBiosScratch2BlLevelShift);
  mmio.write32(config_.bios_scratch2_offset, value);
}

AmdDisplayStatus AmdDisplayPanel::abm_set_backlight(AmdDisplayDmcu& dmcu, uint32_t level_16_16, uint32_t frame_ramp) {
  if (level_16_16 > kAmdBacklightFull) [[unlikely]] return S::BadArgument;
  // A DMCU that init() did not bring up would never apply the level: nothing is written then.
  if (!dmcu.running()) [[unlikely]] return S::Failed;
  S status = amd_update_field(registers_, Fd::Bl1PwmUserLevel_Bl1PwmUserLevel, config_.abm, level_16_16);
  if (status != S::Ok) [[unlikely]] return status;
  status = dmcu.backlight_set(frame_ramp);
  if (status != S::Ok) [[unlikely]] return status;
  store_bios_level(level_16_16);
  return S::Ok;
}

}  // namespace hardware::amd_display
