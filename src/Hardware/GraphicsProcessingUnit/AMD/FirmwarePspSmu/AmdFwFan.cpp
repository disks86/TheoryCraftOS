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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwFan.hpp"

namespace hardware::amd_fw {

namespace {
constexpr uint32_t kFullPwm = 255;
}

AmdFwFan::AmdFwFan(AmdFwSmuControl& control, AmdFwThermal& thermal) : control_(control), thermal_(thermal) {}

bool AmdFwFan::rpm_zero_unreliable(swsmu::Backend backend) {
  return backend == swsmu::Backend::Navi10 || backend == swsmu::Backend::Arcturus;
}

bool AmdFwFan::rpm_from_metrics(swsmu::Backend backend) {
  return backend == swsmu::Backend::SiennaCichlid || backend == swsmu::Backend::Smu13_0_0 || backend == swsmu::Backend::Smu13_0_7 ||
         backend == swsmu::Backend::Smu14_0_2;
}

FanResult AmdFwFan::from_metrics(const AmdFwMetricsReader& reader, ConstByteView metrics, MetricsSensor sensor, uint32_t* value) {
  FanResult r;
  r.smu = reader.read(metrics, sensor, value);
  if (r.smu == SmuStatus::NotSupported) [[unlikely]] {
    r.status = FanStatus::NotSupported;
  } else if (r.smu != SmuStatus::Ok) [[unlikely]] {
    r.status = FanStatus::BadArgument;
  }
  return r;
}

FanResult AmdFwFan::from_thermal(ThermalStatus status) {
  FanResult r;
  switch (status) {
    case ThermalStatus::Ok: r.status = FanStatus::Ok; break;
    case ThermalStatus::NotSupported: r.status = FanStatus::NotSupported; break;
    case ThermalStatus::NoRegister: r.status = FanStatus::NoRegister; break;
    case ThermalStatus::BadArgument: r.status = FanStatus::BadArgument; break;
    case ThermalStatus::NoDuty100: r.status = FanStatus::NoDuty100; break;
  }
  return r;
}

FanResult AmdFwFan::fan_control(bool enable) {
  FanResult r;
  uint8_t bit = 0;
  if (!control_.feature_bit(swsmu::Feature::FanControl, &bit)) [[unlikely]] {
    r.status = FanStatus::NotSupported;
    return r;
  }
  r.smu = control_.set_feature(swsmu::Feature::FanControl, enable);
  if (r.smu != SmuStatus::Ok) [[unlikely]] r.status = FanStatus::SmuFailed;
  return r;
}

FanResult AmdFwFan::set_mode(FanMode mode) {
  FanResult r;
  switch (mode) {
    case FanMode::Automatic:
      r = fan_control(true);
      break;
    case FanMode::Manual:
      r = fan_control(false);
      break;
    case FanMode::None:
      r = set_pwm(kFullPwm);
      break;
  }
  if (r.status == FanStatus::Ok) {
    mode_ = mode;
    if (mode != FanMode::Manual) user_zero_rpm_ = false;
  }
  return r;
}

FanResult AmdFwFan::set_pwm(uint32_t pwm) {
  if (pwm > kFullPwm) [[unlikely]] return from_thermal(ThermalStatus::BadArgument);
  FanResult r = fan_control(false);
  if (r.status != FanStatus::Ok) [[unlikely]] return r;
  r = from_thermal(thermal_.set_pwm(pwm));
  if (r.status == FanStatus::Ok) {
    mode_ = FanMode::Manual;
    user_zero_rpm_ = pwm == 0;
  }
  return r;
}

FanResult AmdFwFan::set_rpm(uint32_t rpm) {
  uint32_t period = 0;
  if (!fan_target_period(rpm, &period)) [[unlikely]] return from_thermal(ThermalStatus::BadArgument);
  FanResult r = fan_control(false);
  if (r.status != FanStatus::Ok) [[unlikely]] return r;
  r = from_thermal(thermal_.set_rpm(rpm));
  if (r.status == FanStatus::Ok) {
    mode_ = FanMode::Manual;
    user_zero_rpm_ = false;
  }
  return r;
}

FanResult AmdFwFan::read_pwm(uint32_t* pwm) { return from_thermal(thermal_.read_pwm(pwm)); }

FanResult AmdFwFan::read_rpm(uint32_t* rpm) {
  if (user_zero_rpm_ && mode_ == FanMode::Manual && rpm_zero_unreliable(control_.backend())) {
    *rpm = 0;
    return FanResult{};
  }
  return from_thermal(thermal_.read_rpm(rpm));
}

FanResult AmdFwFan::read_rpm(const AmdFwMetricsReader& reader, ConstByteView metrics, uint32_t* rpm) {
  const swsmu::Backend backend = control_.backend();
  if (!reader.ready() || reader.backend() != backend) [[unlikely]] return from_thermal(ThermalStatus::BadArgument);
  if (rpm_from_metrics(backend) || (rpm_zero_unreliable(backend) && mode_ == FanMode::Automatic)) {
    return from_metrics(reader, metrics, MetricsSensor::FanRpm, rpm);
  }
  return read_rpm(rpm);
}

FanResult AmdFwFan::read_pwm(const AmdFwMetricsReader& reader, ConstByteView metrics, uint32_t* pwm) {
  if (!reader.ready() || reader.backend() != control_.backend()) [[unlikely]] return from_thermal(ThermalStatus::BadArgument);
  if (reader.reports(MetricsSensor::FanPwm)) return from_metrics(reader, metrics, MetricsSensor::FanPwm, pwm);
  return read_pwm(pwm);
}

}  // namespace hardware::amd_fw
