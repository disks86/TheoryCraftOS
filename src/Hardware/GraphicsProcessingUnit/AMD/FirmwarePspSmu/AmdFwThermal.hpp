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

// The thermal block and the PMFW interrupt (docs/Hardware/AMD/FirmwarePspSmu.md sections 5.5, 14 and 15.4 to 15.5):
//   - thm_layout(): the THM register offsets per THM version (generated from section 5.5);
//   - AmdFwThermal: THM interrupt thresholds (enable, disable, the fan-abnormal threshold), the CTF temperature, fan PWM and RPM in
//     static mode, and the PWM / RPM read-back;
//   - AmdFwMp1Interrupt: the MP1 software interrupt (enable, disable, ack) and the dispatch of its context IDs;
//   - software_ctf_check(): the 50 ms re-check after a high-threshold interrupt.
// The FAN_CONTROL feature (disabled before a manual PWM or RPM) is a feature-mask message: the caller sends it (section 15.2) before calling
// the fan setters here.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"

namespace hardware::amd_fw {

class AmdFwSmc;

// The layout of a THM version, or nullptr when the document gives none. THM 10.0 has only the temperature and interrupt registers and
// CG_MULT_THERMAL_STATUS; THM 15.0.0 only THM_TCON_CUR_TMP and CG_MULT_THERMAL_STATUS (section 5.5).
const thm::ThmLayout* thm_layout(IpVersion thm_version);

enum class ThermalStatus : uint8_t {
  Ok,
  NotSupported,   // the THM version has no such register
  NoRegister,     // the segment is missing on this device
  BadArgument,    // an RPM out of 1 .. 2^32 / 8, a PWM above 255
  NoDuty100,      // CG_FDO_CTRL1.FMAX_DUTY100 reads 0
};

enum class FanPwmMode : uint8_t { Static = 1, StaticRpm = 5 };   // CG_FDO_CTRL2.FDO_PWM_MODE

class AmdFwThermal {
 public:
  AmdFwThermal(IAmdFwDevice& device, const thm::ThmLayout& layout, uint8_t instance = 0) : device_(device), layout_(layout), instance_(instance) {}

  // 14.2 step 1: low = max(0, range_min_c), high = min(255, shutdown_c).
  [[nodiscard]] ThermalStatus enable_interrupts(int32_t range_min_c, int32_t shutdown_c);
  [[nodiscard]] ThermalStatus disable_interrupts();
  // DIG_THERM_INTH alone: fan abnormal lowers it to min(255, shutdown + offset), fan recovery restores the shutdown temperature.
  [[nodiscard]] ThermalStatus set_high_threshold(int32_t celsius);

  // 15.4: CG_MULT_THERMAL_STATUS.CTF_TEMP in degrees C (powerplay Vega).
  [[nodiscard]] ThermalStatus ctf_temperature(uint32_t* celsius);

  // 15.5 (FAN_CONTROL already disabled by the caller).
  [[nodiscard]] ThermalStatus set_pwm(uint32_t pwm);
  [[nodiscard]] ThermalStatus set_rpm(uint32_t rpm);
  [[nodiscard]] ThermalStatus read_pwm(uint32_t* pwm);
  [[nodiscard]] ThermalStatus read_rpm(uint32_t* rpm);

 private:
  [[nodiscard]] bool offset_of(uint32_t reg, uint64_t* out);

  IAmdFwDevice& device_;
  thm::ThmLayout layout_;
  uint8_t instance_;
};

// 15.4 on SMU 7: the same field through the SMC indirect space; bit 9 of the field set means below range, reported as 255.
uint32_t smu7_ctf_temperature(AmdFwSmc& smc);
// 15.5 target period for an RPM (rpm must be 1 .. 2^32 / 8), and the RPM of a tach period (0 for a period of 0).
[[nodiscard]] bool fan_target_period(uint32_t rpm, uint32_t* period);
uint32_t fan_rpm_of_period(uint32_t period);
// 15.4: SMUSVI0_TEL_PLANE0.SVI0_PLANE0_VDDCOR to millivolts (the low 8 bits of the field are kept, as the reference driver does).
uint32_t vddgfx_millivolts(uint32_t tel_plane0);

// --- MP1 software interrupt (14.1, 14.2)

enum class Mp1Context : uint8_t {
  Baco = 2, Ac = 3, Dc = 4, AudioD0 = 5, AudioD3 = 6, ThermalThrottling = 7, FanAbnormal = 8, FanRecovery = 9,
};
enum class Mp1Action : uint8_t {
  None,              // logged only
  ReenableAcDc,      // send ReenableAcDcInterrupt (after AC or DC)
  LowerThreshold,    // fan abnormal: set_high_threshold(shutdown + offset)
  RestoreThreshold,  // fan recovery: set_high_threshold(shutdown)
};
struct Mp1Event {
  Mp1Action action = Mp1Action::None;
  bool on_ac = false;    // for Ac / Dc
  bool known = false;
};
Mp1Event decode_mp1_context(uint32_t context_id);

// The MP1_SMN_IH_SW_INT pair: MP1 13.0.0 (segment 0, 0x2C2/0x2C3) and MP1 15.0.x (the Mp15Registers companion). False for other versions.
[[nodiscard]] bool mp1_interrupt_registers(IpVersion mp1, RegisterName* sw_int, RegisterName* sw_int_ctrl);

class AmdFwMp1Interrupt {
 public:
  AmdFwMp1Interrupt(IAmdFwDevice& device, IpVersion mp1) : device_(device), mp1_(mp1) {}
  [[nodiscard]] ThermalStatus enable();    // ID = 0xFE, VALID = 0; INT_MASK = 0
  [[nodiscard]] ThermalStatus disable();   // INT_MASK = 1
  [[nodiscard]] ThermalStatus ack();       // INT_ACK = 1

 private:
  [[nodiscard]] bool resolve(uint64_t* sw_int, uint64_t* ctrl);
  IAmdFwDevice& device_;
  IpVersion mp1_;
};

// --- software CTF check (14.1)

class IHotspotSensor {
 public:
  // The hotspot temperature in millidegrees C. False: no reading.
  [[nodiscard]] virtual bool hotspot_millidegrees(int32_t* value) = 0;

 protected:
  ~IHotspotSensor() = default;
};
enum class CtfDecision : uint8_t { Spike, PowerOff };
inline constexpr uint64_t kSoftwareCtfDelayUs = 50'000;
// Waits 50 ms, reads the hotspot, and decides: below `shutdown_c` the event was a spike; at or above it, or with no reading, power off.
CtfDecision software_ctf_check(driver::ITimeSource& time, IHotspotSensor& sensor, int32_t shutdown_c);

}  // namespace hardware::amd_fw
