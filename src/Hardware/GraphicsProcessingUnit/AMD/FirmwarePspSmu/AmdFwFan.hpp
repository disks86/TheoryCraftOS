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

// Fan modes of docs/Hardware/AMD/FirmwarePspSmu.md section 15.5 on swsmu chips: automatic = the SMU's FAN_CONTROL feature enabled; manual =
// that feature disabled; "none" = 100 % PWM. A manual PWM or RPM disables FAN_CONTROL first, then programs the THM registers (AmdFwThermal).
// The 0 RPM read-back rule before Sienna Cichlid (the registers do not show it; report 0 when the user set 0) is kept here as well.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"

namespace hardware::amd_fw {

enum class FanMode : uint8_t { None /* 100 % PWM */, Manual, Automatic };

enum class FanStatus : uint8_t {
  Ok,
  SmuFailed,       // the FAN_CONTROL message failed (`smu` holds why)
  NotSupported,    // the back end has no FAN_CONTROL feature, or the THM version lacks the registers
  NoRegister,
  BadArgument,
  NoDuty100,
};

struct FanResult {
  FanStatus status = FanStatus::Ok;
  SmuStatus smu = SmuStatus::Ok;
};

class AmdFwFan {
 public:
  AmdFwFan(AmdFwSmuControl& control, AmdFwThermal& thermal);

  [[nodiscard]] FanResult set_mode(FanMode mode);
  FanMode mode() const { return mode_; }
  [[nodiscard]] FanResult set_pwm(uint32_t pwm);   // 0 .. 255, manual
  [[nodiscard]] FanResult set_rpm(uint32_t rpm);   // static RPM, manual
  [[nodiscard]] FanResult read_pwm(uint32_t* pwm);
  // The current RPM; before Sienna Cichlid a user-set 0 is reported as 0.
  [[nodiscard]] FanResult read_rpm(uint32_t* rpm);

  // The readings of 15.5 with the metrics table: from Sienna Cichlid on (Sienna Cichlid class, 13.0.0, 13.0.7, 14.0.2) the RPM always
  // comes from the metrics copy; on Navi 1x and Arcturus in automatic mode from the metrics, in the manual modes from the registers (with
  // the 0 RPM rule); elsewhere from the registers. The PWM comes from the metrics (percent, scaled to 255) on 13.0.0, 13.0.7 and 14.0.2,
  // from the registers elsewhere. `reader` must be initialised for this back end; `metrics` is the SmuMetricsCache copy.
  [[nodiscard]] FanResult read_rpm(const AmdFwMetricsReader& reader, ConstByteView metrics, uint32_t* rpm);
  [[nodiscard]] FanResult read_pwm(const AmdFwMetricsReader& reader, ConstByteView metrics, uint32_t* pwm);

  // MP1 11 before Sienna Cichlid (Navi 1x, Arcturus): 0 RPM is not visible in the registers.
  static bool rpm_zero_unreliable(swsmu::Backend backend);
  // From Sienna Cichlid on the firmware's RPM is always trusted.
  static bool rpm_from_metrics(swsmu::Backend backend);

 private:
  [[nodiscard]] FanResult fan_control(bool enable);
  static FanResult from_thermal(ThermalStatus status);
  [[nodiscard]] static FanResult from_metrics(const AmdFwMetricsReader& reader, ConstByteView metrics, MetricsSensor sensor, uint32_t* value);

  AmdFwSmuControl& control_;
  AmdFwThermal& thermal_;
  FanMode mode_ = FanMode::Automatic;
  bool user_zero_rpm_ = false;
};

}  // namespace hardware::amd_fw
