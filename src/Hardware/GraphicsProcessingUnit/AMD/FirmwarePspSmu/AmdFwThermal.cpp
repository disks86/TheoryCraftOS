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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMp15Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"

namespace hardware::amd_fw {

namespace {

using thm::kNone;

// THM 10.0 (Raven): temperature and interrupt registers, CG_MULT_THERMAL_STATUS at 0x5A (section 5.5 note).
constexpr thm::ThmLayout kThm10_0{0x00, 0x0A, 0x0B, 0x5A, kNone, kNone, kNone, kNone, kNone, kNone, kNone};
// THM 15.0.0: THM_TCON_CUR_TMP 0x00 and CG_MULT_THERMAL_STATUS 0x08.
constexpr thm::ThmLayout kThm15_0_0{0x00, kNone, kNone, 0x08, kNone, kNone, kNone, kNone, kNone, kNone, kNone};

// The reference clock in 10 kHz units times 60 s times 10000 (15.5).
constexpr uint64_t kFanPeriodConstant = 60ull * 2500 * 10000;

constexpr uint32_t field(uint32_t value, uint32_t mask, uint32_t shift) { return (value & mask) >> shift; }
constexpr uint32_t place(uint32_t value, uint32_t mask, uint32_t shift) { return (value << shift) & mask; }

}  // namespace

const thm::ThmLayout* thm_layout(IpVersion v) {
  if (v.major == 9 && v.minor == 0) return &thm::kThm9_0;
  if (v.major == 10 && v.minor == 0) return &kThm10_0;
  if (v.is(11, 0, 2)) return &thm::kThm11_0_2;
  if (v.is(13, 0, 2)) return &thm::kThm13_0_2;
  if (v.is(14, 0, 2)) return &thm::kThm14_0_2;
  if (v.is(15, 0, 0)) return &kThm15_0_0;
  return nullptr;
}

bool AmdFwThermal::offset_of(uint32_t reg, uint64_t* out) {
  return register_offset(device_, RegisterName{Ip::Thm, 0, reg}, out, instance_);
}

ThermalStatus AmdFwThermal::enable_interrupts(int32_t range_min_c, int32_t shutdown_c) {
  if (layout_.thm_thermal_int_ctrl == kNone || layout_.thm_thermal_int_ena == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t ctrl_at = 0, ena_at = 0;
  if (!offset_of(layout_.thm_thermal_int_ctrl, &ctrl_at) || !offset_of(layout_.thm_thermal_int_ena, &ena_at)) [[unlikely]]
    return ThermalStatus::NoRegister;
  const uint32_t low = static_cast<uint32_t>(range_min_c > 0 ? range_min_c : 0) & 0xFF;
  const uint32_t high = static_cast<uint32_t>(shutdown_c < 255 ? (shutdown_c > 0 ? shutdown_c : 0) : 255);
  driver::IRegisterSpace& r = device_.registers();
  using namespace thm;
  uint32_t ctrl = r.read32(ctrl_at);
  ctrl = (ctrl & ~kThmThermalIntCtrlMaxIhCreditMask) | place(5, kThmThermalIntCtrlMaxIhCreditMask, kThmThermalIntCtrlMaxIhCreditShift);
  ctrl |= kThmThermalIntCtrlThermIhHwEnaMask;
  ctrl &= ~(kThmThermalIntCtrlThermInthMaskMask | kThmThermalIntCtrlThermIntlMaskMask | kThmThermalIntCtrlThermTriggerMaskMask);
  ctrl = (ctrl & ~kThmThermalIntCtrlDigThermInthMask) | place(high, kThmThermalIntCtrlDigThermInthMask, kThmThermalIntCtrlDigThermInthShift);
  ctrl = (ctrl & ~kThmThermalIntCtrlDigThermIntlMask) | place(low, kThmThermalIntCtrlDigThermIntlMask, kThmThermalIntCtrlDigThermIntlShift);
  r.write32(ctrl_at, ctrl);
  r.write32(ena_at, kThmThermalIntEnaThermInthClrMask | kThmThermalIntEnaThermIntlClrMask | kThmThermalIntEnaThermTriggerClrMask);
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwThermal::disable_interrupts() {
  if (layout_.thm_thermal_int_ctrl == kNone || layout_.thm_thermal_int_ena == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t ctrl_at = 0, ena_at = 0;
  if (!offset_of(layout_.thm_thermal_int_ctrl, &ctrl_at) || !offset_of(layout_.thm_thermal_int_ena, &ena_at)) [[unlikely]]
    return ThermalStatus::NoRegister;
  const uint32_t masks = thm::kThmThermalIntCtrlThermInthMaskMask | thm::kThmThermalIntCtrlThermIntlMaskMask;
  device_.registers().update32(ctrl_at, masks, masks);
  device_.registers().write32(ena_at, 0);
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwThermal::set_high_threshold(int32_t celsius) {
  if (layout_.thm_thermal_int_ctrl == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t ctrl_at = 0;
  if (!offset_of(layout_.thm_thermal_int_ctrl, &ctrl_at)) [[unlikely]] return ThermalStatus::NoRegister;
  const uint32_t high = static_cast<uint32_t>(celsius < 255 ? (celsius > 0 ? celsius : 0) : 255);
  device_.registers().update32(ctrl_at, thm::kThmThermalIntCtrlDigThermInthMask, high << thm::kThmThermalIntCtrlDigThermInthShift);
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwThermal::ctf_temperature(uint32_t* celsius) {
  if (layout_.cg_mult_thermal_status == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t at = 0;
  if (!offset_of(layout_.cg_mult_thermal_status, &at)) [[unlikely]] return ThermalStatus::NoRegister;
  *celsius = field(device_.registers().read32(at), thm::kCgMultThermalStatusCtfTempMask, thm::kCgMultThermalStatusCtfTempShift);
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwThermal::set_pwm(uint32_t pwm) {
  if (pwm > 255) [[unlikely]] return ThermalStatus::BadArgument;
  if (layout_.cg_fdo_ctrl0 == kNone || layout_.cg_fdo_ctrl1 == kNone || layout_.cg_fdo_ctrl2 == kNone) [[unlikely]]
    return ThermalStatus::NotSupported;
  uint64_t c0 = 0, c1 = 0, c2 = 0;
  if (!offset_of(layout_.cg_fdo_ctrl0, &c0) || !offset_of(layout_.cg_fdo_ctrl1, &c1) || !offset_of(layout_.cg_fdo_ctrl2, &c2)) [[unlikely]]
    return ThermalStatus::NoRegister;
  driver::IRegisterSpace& r = device_.registers();
  const uint32_t duty100 = field(r.read32(c1), thm::kCgFdoCtrl1FmaxDuty100Mask, thm::kCgFdoCtrl1FmaxDuty100Shift);
  if (duty100 == 0) [[unlikely]] return ThermalStatus::NoDuty100;
  const uint32_t duty = pwm * duty100 / 255;
  r.update32(c0, thm::kCgFdoCtrl0FdoStaticDutyMask, place(duty, thm::kCgFdoCtrl0FdoStaticDutyMask, thm::kCgFdoCtrl0FdoStaticDutyShift));
  r.update32(c2, thm::kCgFdoCtrl2TminMask, 0);
  r.update32(c2, thm::kCgFdoCtrl2FdoPwmModeMask,
             place(static_cast<uint32_t>(FanPwmMode::Static), thm::kCgFdoCtrl2FdoPwmModeMask, thm::kCgFdoCtrl2FdoPwmModeShift));
  return ThermalStatus::Ok;
}

bool fan_target_period(uint32_t rpm, uint32_t* period) {
  constexpr uint64_t kMaxRpm = (1ull << 32) / 8;
  if (rpm == 0 || rpm > kMaxRpm) [[unlikely]] return false;
  *period = static_cast<uint32_t>(kFanPeriodConstant / (8ull * rpm));
  return true;
}

uint32_t fan_rpm_of_period(uint32_t period) { return period == 0 ? 0 : static_cast<uint32_t>(kFanPeriodConstant / period); }

ThermalStatus AmdFwThermal::set_rpm(uint32_t rpm) {
  uint32_t period = 0;
  if (!fan_target_period(rpm, &period)) [[unlikely]] return ThermalStatus::BadArgument;
  if (layout_.cg_tach_ctrl == kNone || layout_.cg_fdo_ctrl2 == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t tach = 0, c2 = 0;
  if (!offset_of(layout_.cg_tach_ctrl, &tach) || !offset_of(layout_.cg_fdo_ctrl2, &c2)) [[unlikely]] return ThermalStatus::NoRegister;
  driver::IRegisterSpace& r = device_.registers();
  r.update32(tach, thm::kCgTachCtrlTargetPeriodMask, place(period, thm::kCgTachCtrlTargetPeriodMask, thm::kCgTachCtrlTargetPeriodShift));
  r.update32(c2, thm::kCgFdoCtrl2FdoPwmModeMask,
             place(static_cast<uint32_t>(FanPwmMode::StaticRpm), thm::kCgFdoCtrl2FdoPwmModeMask, thm::kCgFdoCtrl2FdoPwmModeShift));
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwThermal::read_pwm(uint32_t* pwm) {
  if (layout_.cg_thermal_status == kNone || layout_.cg_fdo_ctrl1 == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t status = 0, c1 = 0;
  if (!offset_of(layout_.cg_thermal_status, &status) || !offset_of(layout_.cg_fdo_ctrl1, &c1)) [[unlikely]] return ThermalStatus::NoRegister;
  driver::IRegisterSpace& r = device_.registers();
  const uint32_t duty100 = field(r.read32(c1), thm::kCgFdoCtrl1FmaxDuty100Mask, thm::kCgFdoCtrl1FmaxDuty100Shift);
  if (duty100 == 0) [[unlikely]] return ThermalStatus::NoDuty100;
  const uint32_t duty = field(r.read32(status), thm::kCgThermalStatusFdoPwmDutyMask, thm::kCgThermalStatusFdoPwmDutyShift);
  const uint32_t value = duty * 255 / duty100;
  *pwm = value < 255 ? value : 255;
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwThermal::read_rpm(uint32_t* rpm) {
  if (layout_.cg_tach_status == kNone) [[unlikely]] return ThermalStatus::NotSupported;
  uint64_t at = 0;
  if (!offset_of(layout_.cg_tach_status, &at)) [[unlikely]] return ThermalStatus::NoRegister;
  *rpm = fan_rpm_of_period(device_.registers().read32(at));
  return ThermalStatus::Ok;
}

uint32_t smu7_ctf_temperature(AmdFwSmc& smc) {
  const uint32_t ctf = field(smc.read(smu7::kCgMultThermalStatus), smu7::kCgMultThermalStatusCtfTempMask, smu7::kCgMultThermalStatusCtfTempShift);
  // "Bit 9 of the field set means below range" (15.4). The field is 9 bits wide (17:9), so its value never has bit 9: the test is kept as the
  // document states it and cannot fire with the generated mask (status file, open gaps).
  return (ctf & (1u << 9)) ? 255 : (ctf & 0x1FF);
}

uint32_t vddgfx_millivolts(uint32_t tel_plane0) {
  const int32_t vid = static_cast<int32_t>((tel_plane0 >> 16) & 0xFF);
  const int32_t mv = (6200 - 25 * vid) / 4;
  return static_cast<uint32_t>(mv > 0 ? mv : 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ MP1

Mp1Event decode_mp1_context(uint32_t context_id) {
  Mp1Event e;
  switch (context_id) {
    case 3: e = Mp1Event{Mp1Action::ReenableAcDc, true, true}; break;
    case 4: e = Mp1Event{Mp1Action::ReenableAcDc, false, true}; break;
    case 8: e = Mp1Event{Mp1Action::LowerThreshold, false, true}; break;
    case 9: e = Mp1Event{Mp1Action::RestoreThreshold, false, true}; break;
    case 2: case 5: case 6: case 7: e = Mp1Event{Mp1Action::None, false, true}; break;
    default: break;
  }
  return e;
}

bool mp1_interrupt_registers(IpVersion mp1, RegisterName* sw_int, RegisterName* sw_int_ctrl) {
  if (mp1.is(13, 0, 0)) {
    *sw_int = RegisterName{Ip::Mp1, 0, 0x2C2};
    *sw_int_ctrl = RegisterName{Ip::Mp1, 0, 0x2C3};
    return true;
  }
  const Mp15Register* a = nullptr;
  const Mp15Register* b = nullptr;
  if (mp1.is(15, 0, 8)) {
    a = &mp15_0_8::kMp1SmnIhSwInt;
    b = &mp15_0_8::kMp1SmnIhSwIntCtrl;
  } else if (mp1.is(15, 0, 3)) {
    a = &mp15_0_3::kMp1SmnIhSwInt;
    b = &mp15_0_3::kMp1SmnIhSwIntCtrl;
  } else if (mp1.is(15, 0, 0) || mp1.is(15, 0, 5) || mp1.is(15, 0, 9)) {
    a = &mp15_0_0::kMp1SmnIhSwInt;
    b = &mp15_0_0::kMp1SmnIhSwIntCtrl;
  } else {
    return false;
  }
  *sw_int = RegisterName{Ip::Mp1, a->segment, a->offset};
  *sw_int_ctrl = RegisterName{Ip::Mp1, b->segment, b->offset};
  return true;
}

bool AmdFwMp1Interrupt::resolve(uint64_t* sw_int, uint64_t* ctrl) {
  RegisterName a, b;
  if (!mp1_interrupt_registers(mp1_, &a, &b)) [[unlikely]] return false;
  return register_offset(device_, a, sw_int) && register_offset(device_, b, ctrl);
}

namespace {
constexpr uint32_t kSwIntIdMask = 0xFF, kSwIntValid = 1u << 8, kCtrlIntMask = 1u << 0, kCtrlIntAck = 1u << 8;
constexpr uint32_t kMp1InterruptId = 0xFE;
}  // namespace

ThermalStatus AmdFwMp1Interrupt::enable() {
  uint64_t sw = 0, ctrl = 0;
  RegisterName a, b;
  if (!mp1_interrupt_registers(mp1_, &a, &b)) [[unlikely]] return ThermalStatus::NotSupported;
  if (!resolve(&sw, &ctrl)) [[unlikely]] return ThermalStatus::NoRegister;
  device_.registers().update32(sw, kSwIntIdMask | kSwIntValid, kMp1InterruptId);
  device_.registers().update32(ctrl, kCtrlIntMask, 0);
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwMp1Interrupt::disable() {
  uint64_t sw = 0, ctrl = 0;
  RegisterName a, b;
  if (!mp1_interrupt_registers(mp1_, &a, &b)) [[unlikely]] return ThermalStatus::NotSupported;
  if (!resolve(&sw, &ctrl)) [[unlikely]] return ThermalStatus::NoRegister;
  device_.registers().update32(ctrl, kCtrlIntMask, kCtrlIntMask);
  return ThermalStatus::Ok;
}

ThermalStatus AmdFwMp1Interrupt::ack() {
  uint64_t sw = 0, ctrl = 0;
  RegisterName a, b;
  if (!mp1_interrupt_registers(mp1_, &a, &b)) [[unlikely]] return ThermalStatus::NotSupported;
  if (!resolve(&sw, &ctrl)) [[unlikely]] return ThermalStatus::NoRegister;
  device_.registers().update32(ctrl, kCtrlIntAck, kCtrlIntAck);
  return ThermalStatus::Ok;
}

CtfDecision software_ctf_check(driver::ITimeSource& time, IHotspotSensor& sensor, int32_t shutdown_c) {
  time.delay_us(kSoftwareCtfDelayUs);
  int32_t milli = 0;
  // No reading: the temperature cannot be shown to be safe, so the event is not dropped (the unit's decision; see the status file).
  if (!sensor.hotspot_millidegrees(&milli)) [[unlikely]] return CtfDecision::PowerOff;
  return milli / 1000 < shutdown_c ? CtfDecision::Spike : CtfDecision::PowerOff;
}

}  // namespace hardware::amd_fw
