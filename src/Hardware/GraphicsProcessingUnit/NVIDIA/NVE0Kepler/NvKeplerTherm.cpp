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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint32_t kFuseSensorCalibrated = 0x1a8;
constexpr uint32_t kSensorSetupA = 0x020008;
constexpr uint32_t kSensorSetupB = 0x02000c;
constexpr uint32_t kTemperature = 0x020400;
constexpr uint32_t kThermCtrl0 = 0x020000;
constexpr uint32_t kThermIntr = 0x020100;
constexpr uint32_t kPbusIntr = 0x001100;
constexpr uint32_t kPbusThermBit = 0x00010000;

constexpr uint32_t kGpioLine = 0x00d610;
constexpr uint32_t kPwmDivider = 0x00e114;    // + n * 8
constexpr uint32_t kPwmDuty = 0x00e118;       // + n * 8
constexpr uint32_t kPwmLatch = 0x80000000u;
constexpr uint32_t kPthermPwmDivider = 0x0200d8;
constexpr uint32_t kPthermPwmDuty = 0x0200dc;
constexpr uint32_t kPthermPwmLatch = 0x40000000u;
constexpr uint32_t kPthermPwmMask = 0x1fff;

constexpr uint32_t kTachConfig = 0x00e720;
constexpr uint32_t kTachClock = 0x00e724;
constexpr uint32_t kTachCount = 0x00e728;
constexpr uint32_t kTachGpio = 0x00d79c;

constexpr uint32_t kVoltageDivider = 0x020340;
constexpr uint32_t kVoltageDuty = 0x020344;
constexpr uint32_t kVoltageLatch = 0x80000000u;
constexpr uint32_t kVoltagePwmReference = 27'648'000;

}  // namespace

NvKeplerStatus nvk_therm_sensor_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  const Optional<uint32_t> fuse = nvk_fuse_read(bar0, kFuseSensorCalibrated);
  if (!fuse.has_value() || fuse.value() == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  if (fuse.value() != 1) return NvKeplerStatus::Unsupported;   // an uncalibrated sensor: an ordinary board property
  bar0.update32(kSensorSetupA, 0x80008000u, 0x80000000u);
  bar0.update32(kSensorSetupB, 0x80000003u, 0);
  time.delay_us(kNvKeplerSensorSettleUs);
  return NvKeplerStatus::Ok;
}

Optional<uint32_t> nvk_therm_temperature(driver::IRegisterSpace& bar0) {
  const uint32_t value = bar0.read32(kTemperature);
  if (value == 0xffffffffu) [[unlikely]] return {};
  return value;
}

void nvk_therm_fini(driver::IRegisterSpace& bar0) {
  bar0.write32(kThermCtrl0, 0);
  bar0.write32(kThermIntr, 0xffffffffu);
  bar0.write32(kPbusIntr, kPbusThermBit);
}

Optional<NvKeplerPwm> nvk_fan_pwm_unit(driver::IRegisterSpace& bar0, uint32_t line) {
  if (line >= 32) [[unlikely]] return {};
  const uint32_t value = bar0.read32(kGpioLine + line * 4);
  if (value == 0xffffffffu) [[unlikely]] return {};
  switch (value & 0x1f) {
    case 0x1c: return NvKeplerPwm::Pwm0;
    case 0x19: return NvKeplerPwm::Pwm1;
    case 0x00:
    case 0x1e: return NvKeplerPwm::Ptherm;
    default: return {};
  }
}

NvKeplerStatus nvk_fan_pwm_enable(driver::IRegisterSpace& bar0, uint32_t line, NvKeplerPwm unit) {
  if (line >= 32) [[unlikely]] return NvKeplerStatus::BadArgument;
  if (unit != NvKeplerPwm::Ptherm) bar0.update32(kGpioLine + line * 4, 0xc0, 0x40);
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_pwm_set(driver::IRegisterSpace& bar0, NvKeplerPwm unit, uint32_t divider, uint32_t duty) {
  const uint32_t limit = unit == NvKeplerPwm::Ptherm ? kPthermPwmMask : 0x7fffffffu;
  if (divider == 0 || duty > divider || divider > limit) [[unlikely]] return NvKeplerStatus::BadArgument;
  if (unit == NvKeplerPwm::Ptherm) {
    bar0.update32(kPthermPwmDivider, kPthermPwmMask, divider);
    bar0.write32(kPthermPwmDuty, duty | kPthermPwmLatch);
  } else {
    const uint32_t n = unit == NvKeplerPwm::Pwm0 ? 0 : 1;
    bar0.write32(kPwmDivider + n * 8, divider);
    bar0.write32(kPwmDuty + n * 8, duty | kPwmLatch);
  }
  return NvKeplerStatus::Ok;
}

Optional<NvKeplerPwmValue> nvk_pwm_get(driver::IRegisterSpace& bar0, NvKeplerPwm unit) {
  uint32_t divider = 0, duty = 0;
  if (unit == NvKeplerPwm::Ptherm) {
    divider = bar0.read32(kPthermPwmDivider);
    duty = bar0.read32(kPthermPwmDuty);
    if (divider == 0xffffffffu || duty == 0xffffffffu) [[unlikely]] return {};
    divider &= kPthermPwmMask;
    duty &= kPthermPwmMask;
  } else {
    const uint32_t n = unit == NvKeplerPwm::Pwm0 ? 0 : 1;
    divider = bar0.read32(kPwmDivider + n * 8);
    duty = bar0.read32(kPwmDuty + n * 8);
    if (divider == 0xffffffffu || duty == 0xffffffffu) [[unlikely]] return {};
    duty &= ~kPwmLatch;
  }
  NvKeplerPwmValue value;
  value.divider = divider;
  value.duty = duty;
  return value;
}

NvKeplerStatus nvk_tach_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz, int32_t line) {
  if (line > 255) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.update32(kTachConfig, 0x3, 0x2);
  if (line >= 0) {
    bar0.update32(kTachGpio, 0xff, static_cast<uint32_t>(line));
    bar0.write32(kTachClock, crystal_khz * 1000u);
    bar0.set_bits32(kTachConfig, 0x1);
  }
  bar0.clear_bits32(kTachConfig, 0x2);
  return NvKeplerStatus::Ok;
}

Optional<uint32_t> nvk_tach_rpm(driver::IRegisterSpace& bar0) {
  const uint32_t config = bar0.read32(kTachConfig);
  if (config == 0xffffffffu || (config & 1) == 0) return {};
  const uint32_t count = bar0.read32(kTachCount);
  if (count == 0xffffffffu) [[unlikely]] return {};
  return (count & 0xffff) * 60u / 2u;
}

Optional<uint32_t> nvk_voltage_pwm_divider(const NvKeplerVoltagePwm& pwm) {
  if (pwm.frequency_hz == 0 || pwm.frequency_hz > kVoltagePwmReference) [[unlikely]] return {};
  return kVoltagePwmReference / pwm.frequency_hz;
}

Optional<uint32_t> nvk_voltage_pwm_duty(const NvKeplerVoltagePwm& pwm, uint32_t divider, uint32_t uv) {
  if (pwm.range_uv == 0 || divider == 0 || uv < pwm.base_uv || uv - pwm.base_uv > pwm.range_uv) [[unlikely]] return {};
  const uint64_t numerator = uint64_t{uv - pwm.base_uv} * divider;
  return static_cast<uint32_t>((numerator + pwm.range_uv - 1) / pwm.range_uv);
}

Optional<uint32_t> nvk_voltage_pwm_uv(const NvKeplerVoltagePwm& pwm, uint32_t divider, uint32_t duty) {
  if (divider == 0) [[unlikely]] return {};
  const uint64_t uv = uint64_t{pwm.base_uv} + uint64_t{pwm.range_uv} * duty / divider;
  if (uv > 0xffffffffu) [[unlikely]] return {};
  return static_cast<uint32_t>(uv);
}

NvKeplerStatus nvk_voltage_set(driver::IRegisterSpace& bar0, const NvKeplerVoltagePwm& pwm, uint32_t uv) {
  const Optional<uint32_t> divider = nvk_voltage_pwm_divider(pwm);
  if (!divider.has_value()) [[unlikely]] return NvKeplerStatus::BadArgument;
  const Optional<uint32_t> duty = nvk_voltage_pwm_duty(pwm, divider.value(), uv);
  if (!duty.has_value() || (duty.value() & kVoltageLatch) != 0) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.write32(kVoltageDivider, divider.value());
  bar0.write32(kVoltageDuty, kVoltageLatch | duty.value());
  return NvKeplerStatus::Ok;
}

Optional<uint32_t> nvk_voltage_get(driver::IRegisterSpace& bar0, const NvKeplerVoltagePwm& pwm) {
  const uint32_t divider = bar0.read32(kVoltageDivider);
  const uint32_t duty = bar0.read32(kVoltageDuty);
  if (divider == 0xffffffffu || duty == 0xffffffffu) [[unlikely]] return {};
  return nvk_voltage_pwm_uv(pwm, divider, duty & ~kVoltageLatch);
}

}  // namespace hardware::nv_kepler
