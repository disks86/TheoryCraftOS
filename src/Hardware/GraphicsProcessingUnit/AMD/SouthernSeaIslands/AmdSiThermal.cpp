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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiThermal.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;
namespace msg = smc::msg;
namespace sift = smc::si::PP_SIslands_FanTable;
namespace cift = smc::ci::SMU7_Discrete_FanTable;

// The fields sit at the same bits in both generations (Dpm.md 4.11 table); the GFX6 names serve both.
static_assert(g6::kCgThermalInt_DigThermInthMask == g7::kCgThermalInt_CiDigThermInthMask);
static_assert(g6::kCgThermalInt_DigThermIntlMask == g7::kCgThermalInt_CiDigThermIntlMask);
static_assert(g6::kCgThermalStatus_FdoPwmDuty.mask() == g7::kCgThermalStatus_FdoPwmDuty.mask());
static_assert(g6::kCgMultThermalCtrl_TempSel.mask() == g7::kCgMultThermalCtrl_TempSel.mask());
static_assert(g6::kCgFdoCtrl2_FdoPwmMode.mask() == g7::kCgFdoCtrl2_FdoPwmMode.mask());
static_assert(g6::kCgFdoCtrl2_TachPwmRespRate.mask() == g7::kCgFdoCtrl2_TachPwmRespRate.mask());
static_assert(g6::kCgTachCtrl_EdgePerRev.mask() == g7::kCgTachCtrl_EdgePerRev.mask());
static_assert(g6::kCgTachCtrl_TargetPeriodMask == g7::kCgTachCtrl_TargetPeriodMask);
static_assert(sift::kSize == kFanTableBytes && cift::kSize == kFanTableBytes);

constexpr driver::RegisterField kInth{8, 8}, kIntl{16, 8}, kDigThermDpm{14, 8}, kStaticDuty{0, 8}, kDuty100{0, 8}, kTmin{0, 8};
constexpr driver::RegisterField kTargetPeriod{3, 29};
static_assert(kInth.mask() == g6::kCgThermalInt_DigThermInthMask && kIntl.mask() == g6::kCgThermalInt_DigThermIntlMask);
static_assert(kDigThermDpm.mask() == g6::kCgThermalCtrl_DigThermDpmMask);
static_assert(kStaticDuty.mask() == g6::kCgFdoCtrl0_FdoStaticDutyMask && kDuty100.mask() == g6::kCgFdoCtrl1_FmaxDuty100Mask);
static_assert(kTmin.mask() == g6::kCgFdoCtrl2_TminMask && kTargetPeriod.mask() == g6::kCgTachCtrl_TargetPeriodMask);

void put_be16(ByteView out, uint32_t at, uint32_t value) {
  out[at] = static_cast<uint8_t>(value >> 8);
  out[at + 1] = static_cast<uint8_t>(value);
}
void put_be32(ByteView out, uint32_t at, uint32_t value) {
  put_be16(out, at, value >> 16);
  put_be16(out, at + 2, value);
}

// (50 + 16 * duty100 * pwm_diff / t_diff) / 100 with the 16-bit differences of the table fields.
uint16_t slope(uint32_t duty100, uint16_t pwm_high, uint16_t pwm_low, uint16_t t_high, uint16_t t_low) {
  const uint32_t pwm_diff = static_cast<uint16_t>(pwm_high - pwm_low);
  const uint32_t t_diff = static_cast<uint16_t>(t_high - t_low);
  return static_cast<uint16_t>((50 + (uint64_t{16} * duty100 * pwm_diff) / t_diff) / 100);
}

int32_t clamp_milli(int32_t value, int32_t low, int32_t high) { return value < low ? low : value > high ? high : value; }

}  // namespace

const char* thermal_status_name(ThermalStatus status) {
  switch (status) {
    case ThermalStatus::Ok: return "ok";
    case ThermalStatus::NotDiscrete: return "not a discrete part";
    case ThermalStatus::BadTable: return "unreadable fan table";
    case ThermalStatus::BadFanTable: return "fan table not buildable";
    case ThermalStatus::BadRange: return "bad temperature range";
    case ThermalStatus::NoFan: return "no fan";
    case ThermalStatus::NoDuty: return "FMAX_DUTY100 is 0";
    case ThermalStatus::SmcControlsFan: return "the SMC controls the fan";
    case ThermalStatus::BadPercent: return "fan speed above 100 %";
    case ThermalStatus::BadMode: return "bad fan mode";
    case ThermalStatus::BadRpm: return "bad fan RPM";
    case ThermalStatus::NoXclk: return "no reference clock";
    case ThermalStatus::NoTach: return "no tachometer period";
    case ThermalStatus::SmcFailed: return "SMC failed";
  }
  return "unknown";
}

ThermalStatus fan_parameters_from_powerplay(const amd_atom::AmdAtomPowerPlay& powerplay, FanParameters* out) {
  FanParameters fan;
  const amd_atom::AtomThermalController& thermal = powerplay.header().thermal;
  fan.no_fan = !thermal.has_fan();
  fan.pulses_per_revolution = thermal.tach_pulses_per_revolution();
  amd_atom::AtomFanTable table;
  const amd_atom::AtomError e = powerplay.fan_table(&table);
  if (e == amd_atom::AtomError::TableMissing) {
    *out = fan;
    return ThermalStatus::Ok;
  }
  if (e != amd_atom::AtomError::None) [[unlikely]] {
    return ThermalStatus::BadTable;
  }
  fan.ucode_fan_control = true;
  fan.t_hyst = table.t_hyst;
  fan.t_min = table.t_min;
  fan.t_med = table.t_med;
  fan.t_high = table.t_high;
  fan.pwm_min = table.pwm_min;
  fan.pwm_med = table.pwm_med;
  fan.pwm_high = table.pwm_high;
  fan.t_max = table.format >= 2 ? table.t_max : kFanTMaxDefault;
  fan.cycle_delay = kFanCycleDelay;
  if (table.format >= 3) {
    fan.control_mode = table.control_mode;
    fan.pwm_max = table.pwm_max;
    fan.output_sensitivity = table.output_sensitivity;
  }
  *out = fan;
  return ThermalStatus::Ok;
}

ThermalStatus compute_fan_table(const FanParameters& fan, uint32_t duty100, uint32_t xclk_10khz, uint32_t temp_sel, FanTable* out) {
  if ((duty100 == 0) | (fan.t_med == fan.t_min) | (fan.t_high == fan.t_med)) [[unlikely]] {
    return ThermalStatus::BadFanTable;
  }
  const uint64_t refresh = uint64_t{fan.cycle_delay} * xclk_10khz / 1600;
  if (refresh > 0xFFFFFFFFull) [[unlikely]] {
    return ThermalStatus::BadFanTable;
  }
  FanTable t;
  t.fdo_mode = static_cast<uint16_t>(smc::msg::kFDO_MODE_HARDWARE);
  t.fdo_min = static_cast<uint16_t>(uint64_t{fan.pwm_min} * duty100 / 10000);
  t.slope1 = slope(duty100, fan.pwm_med, fan.pwm_min, fan.t_med, fan.t_min);
  t.slope2 = slope(duty100, fan.pwm_high, fan.pwm_med, fan.t_high, fan.t_med);
  t.temp_min = static_cast<uint16_t>((50 + uint32_t{fan.t_min}) / 100);
  t.temp_med = static_cast<uint16_t>((50 + uint32_t{fan.t_med}) / 100);
  t.temp_max = static_cast<uint16_t>((50 + uint32_t{fan.t_max}) / 100);
  t.hys_down = fan.t_hyst;
  t.hys_up = 1;
  t.hys_slope = 1;
  t.temp_resp_lim = kFanTempRespLim;
  t.refresh_period = static_cast<uint32_t>(refresh);
  t.fdo_max = static_cast<uint16_t>(duty100);
  t.temp_src = static_cast<uint8_t>(temp_sel);
  *out = t;
  return ThermalStatus::Ok;
}

void encode_fan_table(Generation generation, const FanTable& t, ByteView out) {
  out.first(kFanTableBytes).fill(0);
  if (generation == Generation::Gfx6) {
    out[sift::kFdo_mode] = static_cast<uint8_t>(t.fdo_mode);
    put_be16(out, sift::kTemp_min, t.temp_min);
    put_be16(out, sift::kTemp_med, t.temp_med);
    put_be16(out, sift::kTemp_max, t.temp_max);
    put_be16(out, sift::kSlope1, t.slope1);
    put_be16(out, sift::kSlope2, t.slope2);
    put_be16(out, sift::kFdo_min, t.fdo_min);
    put_be16(out, sift::kHys_up, t.hys_up);
    put_be16(out, sift::kHys_down, t.hys_down);
    put_be16(out, sift::kHys_slope, t.hys_slope);
    put_be16(out, sift::kTemp_resp_lim, t.temp_resp_lim);
    put_be32(out, sift::kRefresh_period, t.refresh_period);
    put_be16(out, sift::kFdo_max, t.fdo_max);
    out[sift::kTemp_src] = t.temp_src;
    return;
  }
  put_be16(out, cift::kFdoMode, t.fdo_mode);
  put_be16(out, cift::kTempMin, t.temp_min);
  put_be16(out, cift::kTempMed, t.temp_med);
  put_be16(out, cift::kTempMax, t.temp_max);
  put_be16(out, cift::kSlope1, t.slope1);
  put_be16(out, cift::kSlope2, t.slope2);
  put_be16(out, cift::kFdoMin, t.fdo_min);
  put_be16(out, cift::kHystUp, t.hys_up);
  put_be16(out, cift::kHystDown, t.hys_down);
  put_be16(out, cift::kHystSlope, t.hys_slope);
  put_be16(out, cift::kTempRespLim, t.temp_resp_lim);
  put_be32(out, cift::kRefreshPeriod, t.refresh_period);
  put_be16(out, cift::kFdoMax, t.fdo_max);
  out[cift::kTempSrc] = t.temp_src;
}

AmdSiThermal::AmdSiThermal(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip)
    : access_(access), smc_(smc), generation_(chip_info(chip).generation), apu_(chip_info(chip).apu) {
  if (generation_ == Generation::Gfx6) {
    regs_ = {g6::kCgThermalCtrl, g6::kCgThermalStatus, g6::kCgThermalInt, g6::kCgMultThermalCtrl, g6::kCgFdoCtrl0,
             g6::kCgFdoCtrl1,    g6::kCgFdoCtrl2,      g6::kCgTachCtrl,   g6::kCgTachStatus};
  } else {
    regs_ = {g7::kCgThermalCtrl, g7::kCgThermalStatus, g7::kCgThermalInt, g7::kCgMultThermalCtrl, g7::kCgFdoCtrl0,
             g7::kCgFdoCtrl1,    g7::kCgFdoCtrl2,      g7::kCgTachCtrl,   g7::kCgTachStatus};
  }
}

uint32_t AmdSiThermal::read(uint32_t reg) {
  return generation_ == Generation::Gfx6 ? access_.read(reg) : access_.smc_read(reg);
}

void AmdSiThermal::update(uint32_t reg, uint32_t mask, uint32_t value) {
  if (generation_ == Generation::Gfx6) {
    (void)access_.update(reg, mask, value);
  } else {
    (void)access_.smc_update(reg, mask, value);
  }
}

ThermalStatus AmdSiThermal::send(uint32_t message) {
  return smc_.send(message) == SmcStatus::Ok ? ThermalStatus::Ok : ThermalStatus::SmcFailed;
}

ThermalStatus AmdSiThermal::send(uint32_t message, uint32_t argument) {
  return smc_.send(message, argument) == SmcStatus::Ok ? ThermalStatus::Ok : ThermalStatus::SmcFailed;
}

uint32_t AmdSiThermal::duty100() { return kDuty100.take(read(regs_.fdo_ctrl1)); }

ThermalStatus AmdSiThermal::set_range_locked(int32_t low_milli, int32_t high_milli) {
  const int32_t low = clamp_milli(low_milli, 0, 255000);
  const int32_t high = clamp_milli(high_milli, 0, 255000);
  if (high < low) [[unlikely]] {
    return ThermalStatus::BadRange;
  }
  const uint32_t high_c = static_cast<uint32_t>(high / 1000), low_c = static_cast<uint32_t>(low / 1000);
  update(regs_.thermal_int, kInth.mask() | kIntl.mask(), kInth.place(high_c) | kIntl.place(low_c));
  if (generation_ == Generation::Gfx6) update(regs_.thermal_ctrl, kDigThermDpm.mask(), kDigThermDpm.place(high_c));
  low_milli_ = low;
  high_milli_ = high;
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::alert_locked(bool enable) {
  const uint32_t masks = g6::kCgThermalInt_ThermIntMaskHigh.mask() | g6::kCgThermalInt_ThermIntMaskLow.mask();
  if (enable) {
    update(regs_.thermal_int, masks, 0);
    return send(generation_ == Generation::Gfx6 ? msg::kEnableThermalInterrupt : msg::kThermal_Cntl_Enable);
  }
  update(regs_.thermal_int, masks, masks);
  // 5.11: GFX7 tells the SMC; 4.11 names no message for turning the GFX6 alert off.
  if (generation_ == Generation::Gfx7) return send(msg::kThermal_Cntl_Disable);
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::halt_smc() {
  const ThermalStatus s = send(msg::kHalt);
  if (s != ThermalStatus::Ok) [[unlikely]] return s;
  return smc_.wait_idle() ? ThermalStatus::Ok : ThermalStatus::SmcFailed;
}

ThermalStatus AmdSiThermal::resume_smc() {
  const ThermalStatus s = send(msg::kPPSMC_FlushDataCache);
  if (s != ThermalStatus::Ok) [[unlikely]] return s;
  return send(msg::kResume);
}

ThermalStatus AmdSiThermal::setup_fan_table() {
  uint32_t start = 0;
  const SmcStatus where = generation_ == Generation::Gfx6 ? smc_.header_address(SmcHeaderField::FanTable, &start)
                                                         : smc_.smu7_header_word(Smu7HeaderField::FanTable, &start);
  FanTable table;
  if (where != SmcStatus::Ok || start == 0 ||
      compute_fan_table(fan_, duty100(), xclk_10khz_, g6::kCgMultThermalCtrl_TempSel.take(read(regs_.mult_thermal_ctrl)), &table) !=
          ThermalStatus::Ok) [[unlikely]] {
    ucode_fan_control_ = false;
    return ThermalStatus::Ok;
  }
  uint8_t bytes[kFanTableBytes];
  encode_fan_table(generation_, table, ByteView(bytes, kFanTableBytes));
  if (smc_.write_ram(start, ConstByteView(bytes, kFanTableBytes)) != SmcStatus::Ok) [[unlikely]] {
    ucode_fan_control_ = false;
  }
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::start_smc_fan_control() {
  if (!ucode_fan_control_) return ThermalStatus::Ok;
  ThermalStatus s = ThermalStatus::Ok;
  if (generation_ == Generation::Gfx6) {
    s = send(msg::kPPSMC_StartFanControl);
  } else if (fan_.fuzzy) {
    s = send(msg::kPPSMC_StartFanControl, kFanControlFuzzy);
    if (s == ThermalStatus::Ok) s = send(msg::kSetFanPwmMax, fan_.pwm_max);
  } else {
    s = send(msg::kPPSMC_StartFanControl, kFanControlTable);
  }
  if (s != ThermalStatus::Ok) [[unlikely]] return s;
  smc_controls_fan_ = true;
  set_static_mode(kFdoPwmModeStatic);
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::stop_smc_fan_control() {
  const ThermalStatus s = send(msg::kPPSMC_StopFanControl);
  if (s != ThermalStatus::Ok) [[unlikely]] return s;
  smc_controls_fan_ = false;
  return ThermalStatus::Ok;
}

void AmdSiThermal::set_static_mode(uint32_t mode) {
  if (default_mode_) {
    const uint32_t ctrl2 = read(regs_.fdo_ctrl2);
    saved_mode_ = g6::kCgFdoCtrl2_FdoPwmMode.take(ctrl2);
    saved_tmin_ = kTmin.take(ctrl2);
    default_mode_ = false;
  }
  update(regs_.fdo_ctrl2, kTmin.mask(), 0);
  update(regs_.fdo_ctrl2, g6::kCgFdoCtrl2_FdoPwmMode.mask(), g6::kCgFdoCtrl2_FdoPwmMode.place(mode));
}

void AmdSiThermal::set_default_mode() {
  if (default_mode_) return;
  update(regs_.fdo_ctrl2, g6::kCgFdoCtrl2_FdoPwmMode.mask(), g6::kCgFdoCtrl2_FdoPwmMode.place(saved_mode_));
  update(regs_.fdo_ctrl2, kTmin.mask(), kTmin.place(saved_tmin_));
  default_mode_ = true;
}

ThermalStatus AmdSiThermal::start(const FanParameters& fan, uint32_t xclk_10khz) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  fan_ = fan;
  xclk_10khz_ = xclk_10khz;
  ucode_fan_control_ = fan.ucode_fan_control && !fan.no_fan;
  // Step 1: the tachometer.
  if (fan.pulses_per_revolution != 0) {
    update(regs_.tach_ctrl, g6::kCgTachCtrl_EdgePerRev.mask(), g6::kCgTachCtrl_EdgePerRev.place(fan.pulses_per_revolution - 1u));
  }
  update(regs_.fdo_ctrl2, g6::kCgFdoCtrl2_TachPwmRespRate.mask(), g6::kCgFdoCtrl2_TachPwmRespRate.place(kTachPwmRespRate));
  // Steps 2 and 3: the range and the alert.
  ThermalStatus s = set_range_locked(kThermalRangeMinMilli, kThermalRangeMaxMilli);
  if (s == ThermalStatus::Ok) s = alert_locked(true);
  if (s != ThermalStatus::Ok) [[unlikely]] return s;
  if (!ucode_fan_control_) return ThermalStatus::Ok;
  // Step 4: the fan table (GFX6 with the SMC halted; 5.11: GFX7 without).
  if (generation_ == Generation::Gfx6) {
    s = halt_smc();
    if (s == ThermalStatus::Ok) s = setup_fan_table();
    if (s == ThermalStatus::Ok) s = resume_smc();
  } else {
    s = setup_fan_table();
  }
  if (s != ThermalStatus::Ok) [[unlikely]] return s;
  // Step 5.
  return start_smc_fan_control();
}

ThermalStatus AmdSiThermal::stop() {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  ThermalStatus first = ThermalStatus::Ok;
  if (smc_controls_fan_) first = stop_smc_fan_control();
  if (!fan_.no_fan) set_default_mode();
  const ThermalStatus s = alert_locked(false);
  return first != ThermalStatus::Ok ? first : s;
}

ThermalStatus AmdSiThermal::set_temperature_range(int32_t low_milli, int32_t high_milli) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  return set_range_locked(low_milli, high_milli);
}

ThermalStatus AmdSiThermal::enable_alert(bool enable) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  return alert_locked(enable);
}

ThermalStatus AmdSiThermal::fan_speed_percent(uint32_t* percent) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  if (fan_.no_fan) [[unlikely]] return ThermalStatus::NoFan;
  const uint32_t d100 = duty100();
  if (d100 == 0) [[unlikely]] return ThermalStatus::NoDuty;
  const uint32_t duty = g6::kCgThermalStatus_FdoPwmDuty.take(read(regs_.thermal_status));
  const uint32_t value = duty * 100 / d100;
  *percent = value > 100 ? 100 : value;
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::set_fan_speed_percent(uint32_t percent) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  if (fan_.no_fan) [[unlikely]] return ThermalStatus::NoFan;
  if (smc_controls_fan_) [[unlikely]] return ThermalStatus::SmcControlsFan;
  if (percent > 100) [[unlikely]] return ThermalStatus::BadPercent;
  const uint32_t d100 = duty100();
  if (d100 == 0) [[unlikely]] return ThermalStatus::NoDuty;
  update(regs_.fdo_ctrl0, kStaticDuty.mask(), kStaticDuty.place(percent * d100 / 100));
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::set_fan_control_mode(uint32_t mode) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  if (mode > kFdoPwmModeMax) [[unlikely]] return ThermalStatus::BadMode;
  if (mode != 0) {
    if (smc_controls_fan_) {
      const ThermalStatus s = stop_smc_fan_control();
      if (s != ThermalStatus::Ok) [[unlikely]] return s;
    }
    set_static_mode(mode);
    return ThermalStatus::Ok;
  }
  if (ucode_fan_control_) return start_smc_fan_control();
  set_default_mode();
  return ThermalStatus::Ok;
}

uint32_t AmdSiThermal::fan_control_mode() {
  if (apu_) return 0;
  kernel::ScopedMutex lock(mutex_);
  if (smc_controls_fan_) return 0;
  return g6::kCgFdoCtrl2_FdoPwmMode.take(read(regs_.fdo_ctrl2));
}

ThermalStatus AmdSiThermal::fan_speed_rpm(uint32_t* rpm) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  if (fan_.no_fan) [[unlikely]] return ThermalStatus::NoFan;
  if (xclk_10khz_ == 0) [[unlikely]] return ThermalStatus::NoXclk;
  const uint32_t period = read(regs_.tach_status);
  if (period == 0) [[unlikely]] return ThermalStatus::NoTach;
  const uint64_t value = uint64_t{60} * xclk_10khz_ * 10000 / period;
  *rpm = value > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(value);
  return ThermalStatus::Ok;
}

ThermalStatus AmdSiThermal::set_fan_speed_rpm(uint32_t rpm) {
  if (apu_) [[unlikely]] return ThermalStatus::NotDiscrete;
  kernel::ScopedMutex lock(mutex_);
  if (fan_.no_fan) [[unlikely]] return ThermalStatus::NoFan;
  if (smc_controls_fan_) [[unlikely]] return ThermalStatus::SmcControlsFan;
  if (xclk_10khz_ == 0) [[unlikely]] return ThermalStatus::NoXclk;
  if (rpm == 0) [[unlikely]] return ThermalStatus::BadRpm;
  const uint64_t period = uint64_t{60} * xclk_10khz_ * 10000 / (uint64_t{8} * rpm);
  if ((period == 0) | (period > (kTargetPeriod.mask() >> kTargetPeriod.shift))) [[unlikely]] return ThermalStatus::BadRpm;
  update(regs_.tach_ctrl, kTargetPeriod.mask(), kTargetPeriod.place(static_cast<uint32_t>(period)));
  set_static_mode(kFdoPwmModeStaticRpm);
  return ThermalStatus::Ok;
}

}  // namespace hardware::amd_si
