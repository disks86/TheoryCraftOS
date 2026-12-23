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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

bool maxwell_sensor(const NvMaxwellChip& chip) { return chip.therm == NvMaxwellTherm::Gm107 || chip.therm == NvMaxwellTherm::Gm200; }
bool fan_gm107(const NvMaxwellChip& chip) { return chip.therm == NvMaxwellTherm::Gm107; }

// The fuse word 0x1a8 says whether the internal sensor is calibrated (15). Ok when it reads 1, Unsupported otherwise.
NvMaxwellStatus sensor_fused(driver::IRegisterSpace& bar0) {
  const uint32_t fuse = bar0.read32(reg::kFuseSensorCalibrated);
  const NvMaxwellStatus read = nvmaxwell_check_read(fuse);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  return fuse == 1 ? NvMaxwellStatus::Ok : NvMaxwellStatus::Unsupported;
}

// TSENSE bits 16:3: a 14-bit two's complement value in 1/32 degrees C.
constexpr int32_t tsense_millicelsius(uint32_t value) {
  const int32_t field = static_cast<int32_t>((value >> 3) & 0x3fff);
  const int32_t signed_field = field - ((field & 0x2000) << 1);
  return signed_field * 1000 / 32;
}
static_assert(tsense_millicelsius(50u << 8) == 50'000);
static_assert(tsense_millicelsius(0x3fffu << 3) == -31);   // -1/32 degree
static_assert(tsense_millicelsius(((0x4000u - 40u * 32u) & 0x3fff) << 3) == -40'000);

// The gradual slowdown tables of 15 step 3: five 6-bit factors per word.
constexpr uint32_t factors(uint32_t f0, uint32_t f1, uint32_t f2, uint32_t f3, uint32_t f4) {
  return f0 | f1 << 6 | f2 << 12 | f3 << 18 | f4 << 24;
}
inline constexpr uint32_t kSlowByOneAndHalf = 0x1, kSlowBy2 = 0x2, kSlowBy4 = 0x6, kSlowBy8 = 0xe;
inline constexpr uint32_t kEvtSlowFactorShift = 8;
inline constexpr uint32_t kClkTimingGradSlowdown = 1u << 16;   // CLK_TIMING bit 16 (nvgpu hw_therm_gm20b.h, status file)
inline constexpr uint32_t kConfig2GradEnable = 1u << 31, kConfig2ExtendedFactor = 1u << 24;
inline constexpr uint32_t kGradDuration = 32, kGradDurationMask = 0x1ffff, kGradFeatureEnable = 1u << 0;
inline constexpr uint32_t kIdleFactorShift = 16, kIdleFactorMask = 0x3fu << 16;
inline constexpr uint32_t kGateIdleExpShift = 8, kGateIdleExpMask = 0x1fu << 8, kGateIdleMantShift = 13, kGateIdleMantMask = 0x7u << 13;

}  // namespace

NvMaxwellStatus nvmaxwell_temperature(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellTemperature* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (maxwell_sensor(chip)) {
    const NvMaxwellStatus fused = sensor_fused(bar0);
    if (fused != NvMaxwellStatus::Ok) return fused;
    const uint32_t value = bar0.read32(reg::kThermTempMaxwell);
    const NvMaxwellStatus read = nvmaxwell_check_read(value);
    if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
    if (value > 0xffffu) [[unlikely]] return NvMaxwellStatus::BadArgument;   // not a temperature in degrees: refuse rather than report it
    out->millicelsius = static_cast<int32_t>(value) * 1000;
    out->shadow = false;
    return NvMaxwellStatus::Ok;
  }
  if (chip.therm != NvMaxwellTherm::Gp100) return NvMaxwellStatus::Unsupported;
  const uint32_t value = bar0.read32(reg::kThermTsensePascal);
  const NvMaxwellStatus read = nvmaxwell_check_read(value);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  if ((value & (1u << 29)) == 0) return NvMaxwellStatus::Unsupported;   // no reading yet
  out->millicelsius = tsense_millicelsius(value);
  out->shadow = (value & (1u << 30)) != 0;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_therm_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!maxwell_sensor(chip)) return NvMaxwellStatus::Unsupported;
  const NvMaxwellStatus fused = sensor_fused(bar0);
  if (fused != NvMaxwellStatus::Ok) return fused;
  if (nvmaxwell_update(bar0, reg::kThermSensorCtrl0, 0x80008000u, 0x80000000u) != NvMaxwellStatus::Ok) [[unlikely]]
    return NvMaxwellStatus::DeviceLost;
  if (nvmaxwell_update(bar0, reg::kThermSensorCtrl1, 0x80000003u, 0) != NvMaxwellStatus::Ok) [[unlikely]]
    return NvMaxwellStatus::DeviceLost;
  time.delay_us(kThermSettleUs);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fan_tach_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t strap, const uint8_t* tach_line) {
  if (!fan_gm107(chip)) return NvMaxwellStatus::Unsupported;
  const uint32_t crystal_khz = nvmaxwell_crystal_khz(strap);
  if (tach_line && crystal_khz == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (nvmaxwell_update(bar0, reg::kFanTachCtrl, 0x3, 0x2) != NvMaxwellStatus::Ok) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  if (tach_line) {
    (void)bar0.update32(reg::kFanTachGpio, 0xff, *tach_line);
    bar0.write32(reg::kFanTachPeriod, crystal_khz * 1000);   // a one-second counting window
    (void)bar0.update32(reg::kFanTachCtrl, 0x1, 0x1);
  }
  (void)bar0.update32(reg::kFanTachCtrl, 0x2, 0);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fan_rpm(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t* rpm) {
  if (!rpm) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!fan_gm107(chip)) return NvMaxwellStatus::Unsupported;
  const uint32_t control = bar0.read32(reg::kFanTachCtrl);
  const NvMaxwellStatus read = nvmaxwell_check_read(control);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  if ((control & 0x1) == 0) return NvMaxwellStatus::Unsupported;   // no tachometer line: nothing counts
  const uint32_t count = bar0.read32(reg::kFanTachCount);
  const NvMaxwellStatus count_read = nvmaxwell_check_read(count);
  if (count_read != NvMaxwellStatus::Ok) [[unlikely]] return count_read;
  *rpm = (count & 0xffff) * 60 / 2;   // two pulses per revolution
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fan_pwm_get(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellFanPwm* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (!fan_gm107(chip)) return NvMaxwellStatus::Unsupported;
  const uint32_t divider = bar0.read32(reg::kFanPwmDivider), duty = bar0.read32(reg::kFanPwmDuty);
  NvMaxwellStatus read = nvmaxwell_check_read(divider);
  if (read == NvMaxwellStatus::Ok) read = nvmaxwell_check_read(duty);
  if (read != NvMaxwellStatus::Ok) [[unlikely]] return read;
  out->divider = divider & kFanPwmFieldMax;
  out->duty = duty & kFanPwmFieldMax;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_fan_pwm_set(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellFanPwm& pwm) {
  if (!fan_gm107(chip)) return NvMaxwellStatus::Unsupported;
  if (pwm.divider == 0 || pwm.divider > kFanPwmFieldMax || pwm.duty > pwm.divider) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (nvmaxwell_update(bar0, reg::kFanPwmDividerSet, kFanPwmFieldMax, pwm.divider) != NvMaxwellStatus::Ok) [[unlikely]]
    return NvMaxwellStatus::DeviceLost;
  bar0.write32(reg::kFanPwmDutySet, pwm.duty | 0x80000000u);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_therm_shutdown(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0) {
  if (chip.therm == NvMaxwellTherm::None) return NvMaxwellStatus::Unsupported;
  bar0.write32(reg::kThermIntrEnable, 0);
  bar0.write32(reg::kThermIntrStatus, 0xffffffffu);
  bar0.write32(reg::kPbusIntr, reg::kPbusIntrTherm);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_tegra_slowdown_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.tegra) return NvMaxwellStatus::Unsupported;
  bar0.write32(reg::kThermUseA, 0x7);
  static constexpr uint32_t kEventFactors[3] = {kSlowBy2, kSlowBy4, kSlowBy8};
  for (uint32_t event = 0; event < 3; ++event) bar0.write32(reg::kThermEvtExtTherm + 4 * event, kEventFactors[event] << kEvtSlowFactorShift);
  bar0.write32(reg::kThermGradSteppingTable, factors(kSlowByOneAndHalf, kSlowBy2, kSlowBy4, kSlowBy8, kSlowBy8));
  bar0.write32(reg::kThermGradSteppingTable + 4, factors(kSlowBy8, kSlowBy8, kSlowBy8, kSlowBy8, kSlowBy8));
  if (nvmaxwell_update(bar0, reg::kThermClkTiming0, kClkTimingGradSlowdown, kClkTimingGradSlowdown) != NvMaxwellStatus::Ok) [[unlikely]]
    return NvMaxwellStatus::DeviceLost;
  (void)bar0.update32(reg::kThermConfig2, kConfig2GradEnable | kConfig2ExtendedFactor, kConfig2GradEnable | kConfig2ExtendedFactor);
  bar0.write32(reg::kThermGradStepping1, kGradDuration & kGradDurationMask);
  (void)bar0.update32(reg::kThermGradStepping0, kGradFeatureEnable, kGradFeatureEnable);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_set_idle_slowdown(driver::IRegisterSpace& bar0, uint32_t clock, uint32_t factor) {
  if (clock >= kMaxSlowdownClocks || factor > 0x3f) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (nvmaxwell_update(bar0, reg::kThermClkSlowdown + 4 * clock, kIdleFactorMask, factor << kIdleFactorShift) != NvMaxwellStatus::Ok) [[unlikely]]
    return NvMaxwellStatus::DeviceLost;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_engine_idle_filters(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, ArrayView<const uint8_t> engine_ids) {
  uint32_t exponent = 0, mantissa = 0;
  if (chip.id == NvMaxwellChipId::Gm20b || chip.id == NvMaxwellChipId::Gp10b) {
    exponent = 9;
    mantissa = 2;
  } else if (chip.id == NvMaxwellChipId::Gp106) {
    exponent = 2;
    mantissa = 1;
  } else {
    return NvMaxwellStatus::Unsupported;
  }
  for (const uint8_t engine : engine_ids) {
    if (engine > kMaxEngineId) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  for (const uint8_t engine : engine_ids) {
    if (nvmaxwell_update(bar0, reg::kThermGateCtrl + 4u * engine, kGateIdleExpMask | kGateIdleMantMask,
                         exponent << kGateIdleExpShift | mantissa << kGateIdleMantShift) != NvMaxwellStatus::Ok) [[unlikely]]
      return NvMaxwellStatus::DeviceLost;
  }
  bar0.write32(reg::kThermFecsIdleFilter, 0);
  bar0.write32(reg::kThermHubmmuIdleFilter, 0);
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
