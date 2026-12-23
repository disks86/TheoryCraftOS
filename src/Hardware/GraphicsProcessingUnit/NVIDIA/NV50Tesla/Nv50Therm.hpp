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

// PTHERM and the fan of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 15.4, 5.6, 14.5), with the VBIOS thermal and fan tables
// read by the VideoBios unit.
//
// Sensor: G80 (0x20010 bit 30 cleared, 20 ms, raw 0x20014 bits 13:0 through the VBIOS calibration, unusable without it); G84 and later
// (fuse 0x1a8 read through 0x021000 with 0x1084 bit 11 set: only a fuse of 1 makes the sensor usable; then 0x20008/0x2000c, 20 ms, and
// 0x20400 in degrees).
//
// Alarms. G84-GT200 and MCP7x: 0x20000 = 0x3ff, the four thresholds the VBIOS gives (shutdown 0x20480 with its hysteresis 0x20484,
// critical 0x204c0, fan boost 0x204c4, down-clock 0x20414), and the interrupt of 0x20100 through PBUS bit 16 (thermal_alarm(), called
// by the PBUS handler before it acknowledges PBUS), with the hysteresis the hardware lacks emulated by moving the threshold. GT215,
// GT216, GT218 and MCP89: the alarms are compared in software from poll(), as the document says mainline does; stop() writes
// 0x20000 = 0 and acknowledges 0x20100.
//
// Fan: the PWM behind the VBIOS fan GPIO (function 0x09) on line 4, 9 or 16, its clock per chip, divisor and duty (bit 31), the
// inversion the GPIO entry asks for; the tachometer of GT215 and later (0xe720-0xe728) over a one-second window.
//
// Not synchronized: the device calls everything under its lock (thermal_alarm() runs in its deferred interrupt pass).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kThermAlarmEnable = 0x020000, kThermG84Control0 = 0x020008, kThermG84Control1 = 0x02000c,
                          kThermG80Control = 0x020010, kThermG80Raw = 0x020014, kThermAlarmStatus = 0x020100,
                          kThermTemperature = 0x020400, kThermDownClock = 0x020414, kThermFifth = 0x020418,
                          kThermShutdown = 0x020480, kThermShutdownHysteresis = 0x020484, kThermCritical = 0x0204c0,
                          kThermFanBoost = 0x0204c4;
inline constexpr uint32_t kFuseWindow = 0x021000, kFuseThermal = 0x1a8, kFuseEnable = 0x001084, kFuseEnableBit = 1u << 11;
inline constexpr uint32_t kFanControlLow = 0x00e100, kFanControlHigh = 0x00e28c;   // lines 0-15, 16-31
inline constexpr uint32_t kPwmDivisor = 0x00e114, kPwmDuty = 0x00e118, kPwmClockShift = 0x00410c;
inline constexpr uint32_t kTachControl = 0x00e720, kTachWindow = 0x00e724, kTachCount = 0x00e728;
inline constexpr uint64_t kSensorSettleUs = 20'000;

// 0x20100 bits (15.4).
inline constexpr uint32_t kAlarmFifth = 0x001, kAlarmDownClock = 0x002, kAlarmShutdown = 0x004, kAlarmFanBoost = 0x008,
                          kAlarmCritical = 0x010;

enum class Nv50ThermStatus : uint8_t {
  Ok,
  NoSensor,      // G80 without VBIOS calibration, G84+ without fuse 0x1a8 = 1
  NoFan,         // no fan GPIO, a fan line without a PWM (only 4, 9 and 16 have one), no PWM frequency to start from
  Unsupported,   // the chip has no such part (the tachometer before GT215)
  BadArgument,
  DeviceLost,
};
const char* nv50_therm_status_name(Nv50ThermStatus status);

// The fan as the VBIOS GPIO table and fan settings describe it.
struct Nv50FanConfig {
  bool present = false;
  uint8_t line = 0;          // the GPIO line of function 0x09
  bool inverted = false;     // the GPIO entry's log[0] bit 0 (15.4 / VideoBios: fan_pwm_inverted)
  uint32_t pwm_hz = 0;       // the VBIOS PWM frequency (0: keep the divisor the VBIOS programmed)
  bool tach = false;         // a tachometer GPIO (function 0x3d) on a chip with the counter
  uint8_t tach_line = 0;
};

struct Nv50ThermState {
  bool sensor = false;                 // the sensor is usable
  int32_t last_celsius = -1;
  uint32_t active = 0;                 // kAlarm* bits whose threshold is crossed (emulated hysteresis on G84-GT200)
  uint32_t interrupts = 0;             // thermal_alarm() calls that found something
  uint32_t shutdown_events = 0;        // the shutdown threshold reported going up
};

class Nv50Therm final : public INv50ThermalAlarm {
 public:
  // `chip` is read at start(), so the owner may fill it in later.
  Nv50Therm(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) : chip_(chip), bar0_(bar0), time_(time) {}
  Nv50Therm(const Nv50Therm&) = delete;
  Nv50Therm& operator=(const Nv50Therm&) = delete;

  // The sensor and, on G84-GT200 / MCP7x, the alarm thresholds. NoSensor leaves the alarms off but the fan usable.
  [[nodiscard]] Nv50ThermStatus start(uint32_t crystal_khz, const nv_vbios::NvVbiosThermalSensor& sensor, const Nv50FanConfig& fan);
  // Alarms off (0x20000 = 0) and acknowledged.
  void stop();

  // The current temperature in degrees Celsius.
  [[nodiscard]] Nv50ThermStatus temperature(int32_t* celsius);
  // INv50ThermalAlarm (PBUS bit 16, G84-GT200 and MCP7x).
  void thermal_alarm() override;
  // GT215 family: the software comparison against the thresholds (with their hysteresis). Elsewhere it only reads the temperature.
  [[nodiscard]] Nv50ThermStatus poll();
  const Nv50ThermState& state() const { return state_; }
  const nv_vbios::NvVbiosThermalSensor& thresholds() const { return sensor_; }

  // Fan (15.4): duty in percent of the PWM period, and back.
  [[nodiscard]] Nv50ThermStatus set_fan_percent(uint32_t percent);
  [[nodiscard]] Nv50ThermStatus fan_percent(uint32_t* percent);
  // The PWM clock of the chip in Hz (15.4).
  uint32_t pwm_clock_hz();
  // Tachometer (GT215 and later): starts a one-second count on the tach line; read the pulses of the last window.
  [[nodiscard]] Nv50ThermStatus start_tachometer();
  [[nodiscard]] Nv50ThermStatus tachometer_pulses(uint32_t* pulses);

 private:
  struct Pwm {
    uint32_t control = 0, shift = 0, index = 0;
  };
  [[nodiscard]] bool pwm_of(uint8_t line, Pwm* out) const;
  void program_alarms();
  void hysteresis(uint32_t status, uint32_t bit, uint32_t reg, const nv_vbios::NvVbiosThreshold& threshold);
  void compare(int32_t celsius);

  const Nv50Chip& chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  uint32_t crystal_khz_ = 0;
  nv_vbios::NvVbiosThermalSensor sensor_;
  Nv50FanConfig fan_;
  Nv50ThermState state_;
  bool started_ = false, alarms_ = false;
};

}  // namespace hardware::nv_nv50
