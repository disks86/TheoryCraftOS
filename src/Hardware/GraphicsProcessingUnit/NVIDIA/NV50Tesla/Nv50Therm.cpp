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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Therm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"

namespace hardware::nv_nv50 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kAlarmBitsAll = 0x3ff;

// The thresholds of 15.4 and their 0x20100 bits, in the order the handler visits them.
struct Threshold {
  uint32_t bit;
  uint32_t reg;
  nv_vbios::NvVbiosThreshold nv_vbios::NvVbiosThermalSensor::*field;
};
constexpr Threshold kEmulated[] = {
    {kAlarmDownClock, kThermDownClock, &nv_vbios::NvVbiosThermalSensor::down_clock},
    {kAlarmFanBoost, kThermFanBoost, &nv_vbios::NvVbiosThermalSensor::fan_boost},
    {kAlarmCritical, kThermCritical, &nv_vbios::NvVbiosThermalSensor::critical},
};

uint32_t threshold_value(int32_t celsius) { return celsius < 0 ? 0 : static_cast<uint32_t>(celsius); }

}  // namespace

const char* nv50_therm_status_name(Nv50ThermStatus status) {
  switch (status) {
    case Nv50ThermStatus::Ok: return "ok";
    case Nv50ThermStatus::NoSensor: return "PTHERM: no usable temperature sensor";
    case Nv50ThermStatus::NoFan: return "PTHERM: no PWM fan";
    case Nv50ThermStatus::Unsupported: return "PTHERM: not on this chip";
    case Nv50ThermStatus::BadArgument: return "PTHERM: bad argument";
    case Nv50ThermStatus::DeviceLost: return "PTHERM: device does not answer";
  }
  return "?";
}

Nv50ThermStatus Nv50Therm::start(uint32_t crystal_khz, const nv_vbios::NvVbiosThermalSensor& sensor, const Nv50FanConfig& fan) {
  crystal_khz_ = crystal_khz;
  sensor_ = sensor;
  fan_ = fan;
  state_ = Nv50ThermState{};
  started_ = true;
  alarms_ = false;
  if (bar0_.read32(kBoot0) == kAllOnes) [[unlikely]] return Nv50ThermStatus::DeviceLost;
  if (chip_.thermal == Nv50Thermal::G80) {
    bar0_.clear_bits32(kThermG80Control, 1u << 30);
    time_.delay_us(kSensorSettleUs);
    state_.sensor = sensor_.calibrated();
    return state_.sensor ? Nv50ThermStatus::Ok : Nv50ThermStatus::NoSensor;
  }
  // G84 and later: the sensor exists only when fuse 0x1a8 reads 1 (16).
  const uint32_t enable = bar0_.read32(kFuseEnable);
  bar0_.write32(kFuseEnable, enable | kFuseEnableBit);
  const uint32_t fuse = bar0_.read32(kFuseWindow + kFuseThermal);
  bar0_.write32(kFuseEnable, enable);
  if (fuse != 1) [[unlikely]] return Nv50ThermStatus::NoSensor;
  bar0_.update32(kThermG84Control0, 0x80008000u, 0x80000000u);
  bar0_.update32(kThermG84Control1, 0x80000003u, 0);
  time_.delay_us(kSensorSettleUs);
  state_.sensor = true;
  if (chip_.thermal == Nv50Thermal::G84) program_alarms();
  return Nv50ThermStatus::Ok;
}

void Nv50Therm::program_alarms() {
  // 15.4: both directions of all five thresholds, then the four the VBIOS gives (0x20418 is left alone).
  bar0_.write32(kThermAlarmEnable, kAlarmBitsAll);
  bar0_.write32(kThermShutdown, threshold_value(sensor_.shutdown.celsius));
  bar0_.write32(kThermShutdownHysteresis, sensor_.shutdown.hysteresis);
  bar0_.write32(kThermCritical, threshold_value(sensor_.critical.celsius));
  bar0_.write32(kThermFanBoost, threshold_value(sensor_.fan_boost.celsius));
  bar0_.write32(kThermDownClock, threshold_value(sensor_.down_clock.celsius));
  bar0_.write32(kThermAlarmStatus, kAllOnes);
  alarms_ = true;
}

void Nv50Therm::stop() {
  if (!started_) return;
  started_ = false;
  if (chip_.thermal == Nv50Thermal::G80) return;
  bar0_.write32(kThermAlarmEnable, 0);
  bar0_.write32(kThermAlarmStatus, kAllOnes);
  alarms_ = false;
}

Nv50ThermStatus Nv50Therm::temperature(int32_t* celsius) {
  if (celsius == nullptr) [[unlikely]] return Nv50ThermStatus::BadArgument;
  if (!state_.sensor) [[unlikely]] return Nv50ThermStatus::NoSensor;
  if (chip_.thermal == Nv50Thermal::G80) {
    const uint32_t raw = bar0_.read32(kThermG80Raw);
    if (raw == kAllOnes) [[unlikely]] return Nv50ThermStatus::DeviceLost;
    int32_t c = 0;
    if (!nv_vbios::sensor_temperature(sensor_, static_cast<int32_t>(raw & 0x3fff), &c)) [[unlikely]] return Nv50ThermStatus::NoSensor;
    state_.last_celsius = c;
    *celsius = c;
    return Nv50ThermStatus::Ok;
  }
  const uint32_t value = bar0_.read32(kThermTemperature);
  if (value == kAllOnes) [[unlikely]] return Nv50ThermStatus::DeviceLost;
  // 15.4: the register holds the temperature in degrees C as it is (no field to mask).
  if (value > static_cast<uint32_t>(INT32_MAX)) [[unlikely]] return Nv50ThermStatus::NoSensor;
  state_.last_celsius = static_cast<int32_t>(value);
  *celsius = state_.last_celsius;
  return Nv50ThermStatus::Ok;
}

void Nv50Therm::hysteresis(uint32_t status, uint32_t bit, uint32_t reg, const nv_vbios::NvVbiosThreshold& threshold) {
  if ((status & bit) == 0) return;
  const uint32_t alarm = threshold_value(threshold.celsius);
  if (bar0_.read32(reg) == alarm) {
    // Fired going up: the threshold moves down by the hysteresis, so the next interrupt is the way back.
    bar0_.write32(reg, threshold.celsius > threshold.hysteresis ? alarm - threshold.hysteresis : 0);
    state_.active |= bit;
  } else {
    // Fired going down: the alarm temperature again.
    bar0_.write32(reg, alarm);
    state_.active &= ~bit;
  }
}

void Nv50Therm::thermal_alarm() {
  if (!alarms_) return;
  const uint32_t status = bar0_.read32(kThermAlarmStatus);
  if (status == kAllOnes) [[unlikely]] return;
  const uint32_t pending = status & kAlarmBitsAll;
  if (pending == 0) return;
  ++state_.interrupts;
  int32_t celsius = 0;
  (void)temperature(&celsius);
  for (const Threshold& t : kEmulated) hysteresis(pending, t.bit, t.reg, sensor_.*(t.field));
  if (pending & kAlarmShutdown) {
    // The shutdown threshold has its own hysteresis register: only the direction is recorded.
    if (state_.last_celsius >= sensor_.shutdown.celsius) {
      state_.active |= kAlarmShutdown;
      ++state_.shutdown_events;
    } else {
      state_.active &= ~kAlarmShutdown;
    }
  }
  bar0_.write32(kThermAlarmStatus, kAllOnes);
}

void Nv50Therm::compare(int32_t celsius) {
  struct Entry {
    uint32_t bit;
    const nv_vbios::NvVbiosThreshold* threshold;
  };
  const Entry entries[] = {{kAlarmDownClock, &sensor_.down_clock},
                           {kAlarmFanBoost, &sensor_.fan_boost},
                           {kAlarmCritical, &sensor_.critical},
                           {kAlarmShutdown, &sensor_.shutdown}};
  for (const Entry& e : entries) {
    const bool was = (state_.active & e.bit) != 0;
    if (!was && celsius >= e.threshold->celsius) {
      state_.active |= e.bit;
      if (e.bit == kAlarmShutdown) ++state_.shutdown_events;
    } else if (was && celsius < e.threshold->celsius - static_cast<int32_t>(e.threshold->hysteresis)) {
      state_.active &= ~e.bit;
    }
  }
}

Nv50ThermStatus Nv50Therm::poll() {
  int32_t celsius = 0;
  const Nv50ThermStatus status = temperature(&celsius);
  if (status != Nv50ThermStatus::Ok) [[unlikely]] return status;
  if (chip_.thermal == Nv50Thermal::Gt215) compare(celsius);
  return Nv50ThermStatus::Ok;
}

// ---- Fan ----

bool Nv50Therm::pwm_of(uint8_t line, Pwm* out) const {
  switch (line) {
    case 4: *out = {kFanControlLow, 4, 0}; return true;
    case 9: *out = {kFanControlLow, 9, 1}; return true;
    case 16: *out = {kFanControlHigh, 0, 0}; return true;
    default: return false;
  }
}

uint32_t Nv50Therm::pwm_clock_hz() {
  const uint64_t crystal_hz = uint64_t{crystal_khz_} * 1000;
  if (chip_.chipset > 0x50 && chip_.chipset < 0x94) {
    const uint32_t shift = bar0_.read32(kPwmClockShift) & 0xff;
    if (shift >= 32) return 0;
    if (bar0_.read32(kClkMaster) & (1u << 23)) return static_cast<uint32_t>((uint64_t{100000000} >> shift) * 10 / 24);
    return static_cast<uint32_t>((crystal_hz >> shift) / 20);
  }
  return static_cast<uint32_t>(crystal_hz / 20);
}

Nv50ThermStatus Nv50Therm::set_fan_percent(uint32_t percent) {
  if (percent > 100) [[unlikely]] return Nv50ThermStatus::BadArgument;
  Pwm pwm;
  if (!fan_.present || !pwm_of(fan_.line, &pwm)) [[unlikely]] return Nv50ThermStatus::NoFan;
  if (bar0_.read32(kBoot0) == kAllOnes) [[unlikely]] return Nv50ThermStatus::DeviceLost;
  uint32_t divisor = 0;
  if (fan_.pwm_hz != 0) {
    divisor = pwm_clock_hz() / fan_.pwm_hz;
  } else {
    divisor = bar0_.read32(kPwmDivisor + pwm.index * 8);   // the VBIOS's own setting
  }
  uint32_t duty = 0;
  if (divisor == 0 || !nv_vbios::fan_pwm_duty(divisor, percent, fan_.inverted, &duty)) [[unlikely]] return Nv50ThermStatus::NoFan;
  // Route the line to its PWM (15.4: mask(ctrl, 0x00010001 << line, 1 << line)), then divisor and duty.
  bar0_.update32(pwm.control, 0x00010001u << pwm.shift, 1u << pwm.shift);
  bar0_.write32(kPwmDivisor + pwm.index * 8, divisor);
  bar0_.write32(kPwmDuty + pwm.index * 8, 0x80000000u | duty);
  return Nv50ThermStatus::Ok;
}

Nv50ThermStatus Nv50Therm::fan_percent(uint32_t* percent) {
  if (percent == nullptr) [[unlikely]] return Nv50ThermStatus::BadArgument;
  Pwm pwm;
  if (!fan_.present || !pwm_of(fan_.line, &pwm)) [[unlikely]] return Nv50ThermStatus::NoFan;
  const uint32_t divisor = bar0_.read32(kPwmDivisor + pwm.index * 8);
  const uint32_t duty = bar0_.read32(kPwmDuty + pwm.index * 8);
  if (divisor == kAllOnes && duty == kAllOnes) [[unlikely]] return Nv50ThermStatus::DeviceLost;
  if (!nv_vbios::fan_pwm_percent(divisor, duty & 0x7fffffffu, fan_.inverted, percent)) [[unlikely]] return Nv50ThermStatus::NoFan;
  return Nv50ThermStatus::Ok;
}

Nv50ThermStatus Nv50Therm::start_tachometer() {
  if (!chip_.fan_tachometer) [[unlikely]] return Nv50ThermStatus::Unsupported;
  if (!fan_.tach || fan_.tach_line > 31) [[unlikely]] return Nv50ThermStatus::NoFan;
  // 15.4: reset (bits 1:0 = 2), a window of one second in crystal cycles, the line, then run (bit 0 set, bit 1 clear).
  bar0_.update32(kTachControl, 0x3u, 0x2u);
  bar0_.write32(kTachWindow, crystal_khz_ * 1000);
  bar0_.update32(kTachControl, 0x001f0000u, uint32_t{fan_.tach_line} << 16);
  bar0_.update32(kTachControl, 0x3u, 0x1u);
  return Nv50ThermStatus::Ok;
}

Nv50ThermStatus Nv50Therm::tachometer_pulses(uint32_t* pulses) {
  if (pulses == nullptr) [[unlikely]] return Nv50ThermStatus::BadArgument;
  if (!chip_.fan_tachometer) [[unlikely]] return Nv50ThermStatus::Unsupported;
  if (!fan_.tach) [[unlikely]] return Nv50ThermStatus::NoFan;
  const uint32_t count = bar0_.read32(kTachCount);
  if (count == kAllOnes) [[unlikely]] return Nv50ThermStatus::DeviceLost;
  *pulses = count & 0xffff;
  return Nv50ThermStatus::Ok;
}

}  // namespace hardware::nv_nv50
