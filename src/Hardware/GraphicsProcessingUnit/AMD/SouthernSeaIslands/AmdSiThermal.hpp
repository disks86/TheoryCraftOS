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

// The fan and thermal controller of the discrete GFX6 and GFX7 parts (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.11 and 5.11): the
// fan inputs from the PowerPlay fan table, the SMC fan table (PP_SIslands_FanTable / SMU7_Discrete_FanTable of the Smc companion), the
// thermal controller start (tachometer, temperature range, alert, the fan table upload, SMC fan control), the static and default fan modes,
// and manual fan control in percent and RPM. The registers are MMIO on GFX6 and in the SMC space on GFX7 (the table of 4.11). The APUs'
// thermal range is AmdSiKvDpm's (Dpm.md 6.2).
//
// Facts the document leaves open, taken as the drivers do (status file, open gaps):
//   - "halt the SMC" (4.11 step 4) is PPSMC_MSG_Halt followed by the SMC idle wait of 8.4 (AmdSiSmc::wait_idle), and "resume" is
//     PPSMC_FlushDataCache followed by PPSMC_MSG_Resume;
//   - the 16-bit differences of the slope formulas wrap as the 16-bit table fields do, and a zero temperature difference refuses the
//     table (SMC fan control off) instead of dividing by zero;
//   - xclk is the 15.5 timer reference in 10 kHz units (AmdSiSmc::timer_reference_khz / 10);
//   - the static RPM mode (5) is used on both generations;
//   - a StartFanControl the SMC refuses leaves the fan in its default mode and the start reports SmcFailed.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPowerPlay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

inline constexpr uint32_t kFanCycleDelay = 100000;
inline constexpr uint16_t kFanTMaxDefault = 10900;               // before fan table format 2
inline constexpr uint16_t kFanOutputSensitivityDefault = 4836;
inline constexpr int32_t kThermalRangeMinMilli = 90000;           // what the drivers ask for
inline constexpr int32_t kThermalRangeMaxMilli = 120000;
inline constexpr uint32_t kTachPwmRespRate = 0x28;
inline constexpr uint32_t kFdoPwmModeStatic = 1;
inline constexpr uint32_t kFdoPwmModeStaticRpm = 5;
inline constexpr uint32_t kFdoPwmModeMax = 7;                     // FDO_PWM_MODE is 3 bits
inline constexpr uint32_t kFanControlFuzzy = 0;                   // 5.11 StartFanControl parameters
inline constexpr uint32_t kFanControlTable = 1;
inline constexpr uint32_t kFanTableBytes = 36;
inline constexpr uint16_t kFanTempRespLim = 5;

enum class ThermalStatus : uint8_t {
  Ok,
  NotDiscrete,     // an APU (AmdSiKvDpm owns their thermal range)
  BadTable,        // the PowerPlay fan table could not be read
  BadFanTable,     // duty100 0, a zero temperature step or a refresh period beyond 32 bits: no SMC fan table
  BadRange,        // a temperature range whose high end is below its low end
  NoFan,           // the board has no fan
  NoDuty,          // FMAX_DUTY100 reads 0
  SmcControlsFan,  // a manual setting while the SMC controls the fan
  BadPercent,      // above 100 %
  BadMode,         // a fan mode beyond FDO_PWM_MODE
  BadRpm,          // 0 RPM, or one whose target period is 0
  NoXclk,          // no timer reference clock given to start()
  NoTach,          // TACH_PERIOD reads 0
  SmcFailed,       // the SMC refused or did not answer a message
};
const char* thermal_status_name(ThermalStatus status);

// The fan inputs of 4.11 (r600_parse_extended_power_table) and the thermal controller's fan facts.
struct FanParameters {
  bool ucode_fan_control = false;   // a fan table was found: SMC ("ucode") fan control
  bool no_fan = false;              // ATOM_PP_FANPARAMETERS_NOFAN
  uint8_t pulses_per_revolution = 0;
  uint8_t t_hyst = 0;
  uint16_t t_min = 0, t_med = 0, t_high = 0, t_max = kFanTMaxDefault;   // 0.01 degree
  uint16_t pwm_min = 0, pwm_med = 0, pwm_high = 0;                        // 0.01 %
  uint32_t cycle_delay = kFanCycleDelay;
  uint8_t control_mode = 0;          // format 3+
  uint16_t pwm_max = 0;              // format 3+: the BIOS maximum fan PWM
  uint16_t output_sensitivity = kFanOutputSensitivityDefault;
  bool fuzzy = false;                // GFX7 fuzzy fan control (never set by radeon; 5.11)
};
// Ok with ucode_fan_control false when the table has no fan table (header before POWERPLAYTABLE3, or a zero offset); BadTable when the
// fan table is there but cannot be read.
[[nodiscard]] ThermalStatus fan_parameters_from_powerplay(const amd_atom::AmdAtomPowerPlay& powerplay, FanParameters* out);

// The SMC fan table of 4.11, as numbers (the 16-bit fields as the table stores them).
struct FanTable {
  uint16_t fdo_mode = 0;
  uint16_t temp_min = 0, temp_med = 0, temp_max = 0;
  uint16_t slope1 = 0, slope2 = 0, fdo_min = 0;
  uint16_t hys_up = 0, hys_down = 0, hys_slope = 0, temp_resp_lim = 0;
  uint32_t refresh_period = 0;
  uint16_t fdo_max = 0;
  uint8_t temp_src = 0;
};
// From the fan inputs, duty100 (CG_FDO_CTRL1.FMAX_DUTY100), xclk in 10 kHz and TEMP_SEL. BadFanTable (nothing written) for duty100 0,
// t_med == t_min, t_high == t_med or a refresh period that does not fit 32 bits.
[[nodiscard]] ThermalStatus compute_fan_table(const FanParameters& fan, uint32_t duty100, uint32_t xclk_10khz, uint32_t temp_sel, FanTable* out);
// The 36 bytes big-endian (GFX6 fdo_mode is one byte with padding, GFX7 FdoMode 16 bits); `out` must hold kFanTableBytes.
void encode_fan_table(Generation generation, const FanTable& table, ByteView out);

class AmdSiThermal {
 public:
  AmdSiThermal(AmdSiRegisterAccess& access, AmdSiSmc& smc, Chip chip);
  AmdSiThermal(const AmdSiThermal&) = delete;
  AmdSiThermal& operator=(const AmdSiThermal&) = delete;

  // 4.11 thermal controller start, after DPM has started: tachometer set-up, the 90..120 degree range, the alert, and with SMC fan control
  // the fan table (GFX6 with the SMC halted) and StartFanControl with the static mode. A fan table that cannot be built or uploaded turns
  // SMC fan control off (not a failure). `xclk_10khz` is kept for the RPM functions.
  [[nodiscard]] ThermalStatus start(const FanParameters& fan, uint32_t xclk_10khz);
  // SMC fan control stopped, the default fan mode, the alert off. Runs every step, returns the first failure.
  [[nodiscard]] ThermalStatus stop();
  // The range clamped to 0..255 degrees (thousandths of a degree in); BadRange when high < low.
  [[nodiscard]] ThermalStatus set_temperature_range(int32_t low_milli, int32_t high_milli);
  [[nodiscard]] ThermalStatus enable_alert(bool enable);

  [[nodiscard]] ThermalStatus fan_speed_percent(uint32_t* percent);
  [[nodiscard]] ThermalStatus set_fan_speed_percent(uint32_t percent);
  // 0: automatic (SMC fan control again, or the default mode without it); 1..7: that static mode, SMC fan control stopped.
  [[nodiscard]] ThermalStatus set_fan_control_mode(uint32_t mode);
  // 0 while the SMC controls the fan, else FDO_PWM_MODE.
  uint32_t fan_control_mode();
  [[nodiscard]] ThermalStatus fan_speed_rpm(uint32_t* rpm);
  [[nodiscard]] ThermalStatus set_fan_speed_rpm(uint32_t rpm);

  bool ucode_fan_control() const { return ucode_fan_control_; }
  bool smc_controls_fan() const { return smc_controls_fan_; }
  bool in_default_mode() const { return default_mode_; }
  int32_t range_low_milli() const { return low_milli_; }
  int32_t range_high_milli() const { return high_milli_; }

 private:
  struct Registers {
    uint32_t thermal_ctrl, thermal_status, thermal_int, mult_thermal_ctrl, fdo_ctrl0, fdo_ctrl1, fdo_ctrl2, tach_ctrl, tach_status;
  };
  uint32_t read(uint32_t reg);
  void update(uint32_t reg, uint32_t mask, uint32_t value);
  [[nodiscard]] ThermalStatus send(uint32_t message);
  [[nodiscard]] ThermalStatus send(uint32_t message, uint32_t argument);
  [[nodiscard]] ThermalStatus set_range_locked(int32_t low_milli, int32_t high_milli);
  [[nodiscard]] ThermalStatus alert_locked(bool enable);
  [[nodiscard]] ThermalStatus halt_smc();
  [[nodiscard]] ThermalStatus resume_smc();
  [[nodiscard]] ThermalStatus setup_fan_table();   // SmcFailed only for a halt / resume failure
  [[nodiscard]] ThermalStatus start_smc_fan_control();
  [[nodiscard]] ThermalStatus stop_smc_fan_control();
  void set_static_mode(uint32_t mode);
  void set_default_mode();
  uint32_t duty100();

  AmdSiRegisterAccess& access_;
  AmdSiSmc& smc_;
  Generation generation_;
  bool apu_;
  Registers regs_;
  kernel::Mutex mutex_;   // one operation at a time (the registers and the fan state below)
  FanParameters fan_;
  uint32_t xclk_10khz_ = 0;
  bool ucode_fan_control_ = false;
  bool smc_controls_fan_ = false;
  bool default_mode_ = true;
  uint32_t saved_mode_ = 0, saved_tmin_ = 0;
  int32_t low_milli_ = 0, high_milli_ = 0;
};

}  // namespace hardware::amd_si
