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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kSensorControl = 0x020008, kSensorConfig = 0x02000c, kTemperature = 0x020400;
constexpr uint32_t kSensorSettleUs = 20'000;
constexpr uint32_t kTachControl = 0x00e720, kTachPeriod = 0x00e724, kTachCount = 0x00e728, kTachLineGf119 = 0x00d79c;
constexpr uint32_t kPwmControlLow = 0x00e100, kPwmControlHigh = 0x00e28c;
constexpr uint32_t kPwmDivider = 0x00e114, kPwmDuty = 0x00e118, kPwmStride = 8, kPwmLatch = 0x80000000u;
constexpr uint32_t kPthermDivider = 0x0200d8, kPthermDuty = 0x0200dc, kPthermLatch = 0x40000000u, kPthermMask = 0x1fffu;
constexpr uint32_t kGpioLineGf119 = 0x00d610;

bool gf119_form(const NvFermiChip& chip) { return chip.therm == NvFermiThermImpl::Gf119; }

}  // namespace

nv_vbios::NvVbiosGpioGeneration nvf_gpio_generation(const NvFermiChip& chip) {
  return chip.gpio == NvFermiGpioImpl::Gf119 ? nv_vbios::NvVbiosGpioGeneration::Gf119 : nv_vbios::NvVbiosGpioGeneration::G94;
}

NvFermiStatus nvf_therm_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiThermState* state) {
  bool calibrated = false;
  const NvFermiStatus status = nvf_thermal_calibrated(bar0, &calibrated);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  state->calibrated = calibrated;
  if (!calibrated) return NvFermiStatus::Ok;
  bar0.update32(kSensorControl, 0x80008000u, 0x80000000u);
  bar0.update32(kSensorConfig, 0x80000003u, 0);
  time.delay_us(kSensorSettleUs);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_therm_temperature(driver::IRegisterSpace& bar0, const NvFermiThermState& state, uint32_t* celsius) {
  if (!state.calibrated) [[unlikely]] return NvFermiStatus::Unsupported;
  const uint32_t value = bar0.read32(kTemperature);
  if (value == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  *celsius = value;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_fan_tach_start(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint8_t line) {
  if (line >= kNvfGpioLines || crystal_khz == 0 || crystal_khz > 0xffffffffu / 1000u) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.update32(kTachControl, 3, 2);
  bar0.write32(kTachPeriod, crystal_khz * 1000u);
  if (gf119_form(chip)) {
    bar0.update32(kTachLineGf119, 0xff, line);
  } else {
    bar0.update32(kTachControl, 0x001f0000u, uint32_t{line} << 16);
  }
  bar0.update32(kTachControl, 1, 1);
  bar0.update32(kTachControl, 2, 0);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_fan_rpm(driver::IRegisterSpace& bar0, uint32_t* rpm) {
  const uint32_t control = bar0.read32(kTachControl);
  if (control == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  if ((control & 1u) == 0) [[unlikely]] return NvFermiStatus::Unsupported;
  *rpm = (bar0.read32(kTachCount) & 0xffffu) * 60u / 2u;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_fan_pwm_attach(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint8_t line, NvFermiFanPwm* out) {
  if (line >= kNvfGpioLines) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiFanPwm pwm;
  pwm.line = line;
  if (gf119_form(chip)) {
    const uint32_t control_reg = kGpioLineGf119 + 4u * line;
    const uint32_t control = bar0.read32(control_reg);
    if (control == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
    if (((control >> 6) & 3u) > 1) [[unlikely]] return NvFermiStatus::Unsupported;
    switch (control & 0x1fu) {
      case 0x19: pwm.index = NvFermiPwmIndex::Pwm1; break;
      case 0x1c: pwm.index = NvFermiPwmIndex::Pwm0; break;
      case 0x00:
      case 0x1e: pwm.index = NvFermiPwmIndex::Ptherm; break;
      default: return NvFermiStatus::Unsupported;
    }
    if (pwm.index != NvFermiPwmIndex::Ptherm) bar0.update32(control_reg, 0xc0, 0x40);
  } else {
    uint32_t control_reg = kPwmControlLow;
    switch (line) {
      case 4: pwm.index = NvFermiPwmIndex::Pwm0; break;
      case 9: pwm.index = NvFermiPwmIndex::Pwm1; break;
      case 16:
        pwm.index = NvFermiPwmIndex::Pwm0;
        control_reg = kPwmControlHigh;
        break;
      default: return NvFermiStatus::Unsupported;
    }
    const uint32_t bit = line & 15u;
    bar0.update32(control_reg, 0x00010001u << bit, 1u << bit);
  }
  *out = pwm;
  return NvFermiStatus::Ok;
}

uint32_t nvf_fan_pwm_clock_hz(uint32_t crystal_khz, NvFermiPwmIndex index) {
  const uint64_t hz = uint64_t{crystal_khz} * 1000u;
  return static_cast<uint32_t>(index == NvFermiPwmIndex::Ptherm ? hz / 10u : hz / 20u);
}

uint32_t nvf_fan_pwm_max_divider(NvFermiPwmIndex index) { return index == NvFermiPwmIndex::Ptherm ? kPthermMask : ~kPwmLatch; }

NvFermiStatus nvf_fan_pwm_set(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t divider, uint32_t duty) {
  if (divider == 0 || divider > nvf_fan_pwm_max_divider(pwm.index) || duty > divider) [[unlikely]] return NvFermiStatus::BadArgument;
  if (pwm.index == NvFermiPwmIndex::Ptherm) {
    bar0.update32(kPthermDivider, kPthermMask, divider);
    bar0.write32(kPthermDuty, duty | kPthermLatch);
  } else {
    const uint32_t i = static_cast<uint32_t>(pwm.index);
    bar0.write32(kPwmDivider + i * kPwmStride, divider);
    bar0.write32(kPwmDuty + i * kPwmStride, duty | kPwmLatch);
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_fan_pwm_get(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t* divider, uint32_t* duty) {
  uint32_t d = 0, u = 0;
  if (pwm.index == NvFermiPwmIndex::Ptherm) {
    d = bar0.read32(kPthermDivider);
    u = bar0.read32(kPthermDuty);
    if (d == 0xffffffffu && u == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
    d &= kPthermMask;
    u &= kPthermMask;
  } else {
    const uint32_t i = static_cast<uint32_t>(pwm.index);
    d = bar0.read32(kPwmDivider + i * kPwmStride);
    u = bar0.read32(kPwmDuty + i * kPwmStride);
    if (d == 0xffffffffu && u == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
    d &= ~kPwmLatch;
    u &= ~kPwmLatch;
  }
  *divider = d;
  *duty = u;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_fan_set_percent(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t crystal_khz, uint32_t frequency_hz,
                                  uint32_t percent) {
  if (frequency_hz == 0 || percent > 100) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t divider = nvf_fan_pwm_clock_hz(crystal_khz, pwm.index) / frequency_hz;
  if (divider == 0 || divider > nvf_fan_pwm_max_divider(pwm.index)) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t duty = static_cast<uint32_t>(uint64_t{divider} * percent / 100u);
  return nvf_fan_pwm_set(bar0, pwm, divider, duty);
}

NvFermiStatus nvf_fan_get_percent(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t* percent) {
  uint32_t divider = 0, duty = 0;
  const NvFermiStatus status = nvf_fan_pwm_get(bar0, pwm, &divider, &duty);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  if (divider == 0) [[unlikely]] return NvFermiStatus::DeviceError;
  const uint64_t value = uint64_t{duty} * 100u / divider;
  *percent = static_cast<uint32_t>(value > 100 ? 100 : value);
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
