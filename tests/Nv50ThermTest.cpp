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

// I5 of the NV50 unit against docs/Hardware/Nvidia/NV50Tesla.md 15.4: the G80 sensor through the VBIOS calibration, the G84 fuse and
// sensor enable, the alarm programming and the hysteresis emulation of the interrupt handler (walked up and down a threshold), the
// shutdown direction, the GT215 software comparison and its fini, the fan PWM on lines 4, 9 and 16 with each PWM clock rule and the
// inversion, the tachometer, and the refusals (no sensor, no fan, a dead device).
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Therm.hpp"

using namespace hardware::nv_nv50;
using drivertest::RegisterModel;
namespace vb = hardware::nv_vbios;

namespace {

constexpr uint32_t kCrystal = 27000;

struct Rig {
  explicit Rig(uint16_t chipset) : chip(nv50test::chip(chipset)), therm(chip, bar0, time) {
    bar0.poke(0, (uint32_t{chipset} << 20) | 0xa1);
  }
  Nv50Chip chip;
  RegisterModel bar0{"bar0", 0x1000000};
  drivertest::FakeDriverTime time;
  Nv50Therm therm;
};

vb::NvVbiosThermalSensor calibrated() {
  vb::NvVbiosThermalSensor s;
  s.slope_multiplier = 1;
  s.slope_divisor = 2;
  s.offset_numerator = 20;
  s.offset_denominator = 2;
  s.offset_constant = 4;
  return s;
}

void g80_sensor() {
  Rig r(0x50);
  r.bar0.poke(kThermG80Control, 0x40000000u | 0x5);
  r.bar0.poke(kThermG80Raw, 0xc000u | 120);   // bits 13:0 = 120: 120 / 2 + 20 / 2 + 4 - 8 = 66
  CHECK(r.therm.start(kCrystal, calibrated(), Nv50FanConfig{}) == Nv50ThermStatus::Ok);
  CHECK(r.bar0.peek(kThermG80Control) == 0x5 && r.time.total_delay_us() >= kSensorSettleUs);
  int32_t c = 0;
  CHECK(r.therm.temperature(&c) == Nv50ThermStatus::Ok && c == 66);
  // A low raw value clamps at 0; G80 has no alarm registers.
  r.bar0.poke(kThermG80Raw, 0);
  CHECK(r.therm.temperature(&c) == Nv50ThermStatus::Ok && c == 6);
  CHECK(r.bar0.writes_to(kThermAlarmEnable).empty());
  r.therm.stop();
  CHECK(r.bar0.writes_to(kThermAlarmEnable).empty());
  // Without calibration: no sensor.
  Rig u(0x50);
  CHECK(u.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, Nv50FanConfig{}) == Nv50ThermStatus::NoSensor);
  CHECK(u.therm.temperature(&c) == Nv50ThermStatus::NoSensor);
  CHECK(u.therm.temperature(nullptr) == Nv50ThermStatus::BadArgument);
}

void g84_sensor_and_alarms() {
  Rig r(0x84);
  r.bar0.poke(kFuseEnable, 0x1);
  r.bar0.poke(kFuseWindow + kFuseThermal, 1);
  r.bar0.poke(kThermG84Control0, 0x00008001);
  r.bar0.poke(kThermG84Control1, 0x80000007);
  r.bar0.poke(kThermTemperature, 50);
  vb::NvVbiosThermalSensor s;   // the VideoBios defaults: fan boost 90/3, down-clock 95/3, critical 105/5, shutdown 135/5
  CHECK(r.therm.start(kCrystal, s, Nv50FanConfig{}) == Nv50ThermStatus::Ok);
  // The fuse read with 0x1084 bit 11 set, then 0x1084 restored; the sensor enable masks.
  CHECK(r.bar0.wrote_in_order({{kFuseEnable, 0x801}, {kFuseEnable, 0x1}}));
  CHECK(r.bar0.peek(kThermG84Control0) == 0x80000001 && r.bar0.peek(kThermG84Control1) == 0x4);
  // The alarms of 15.4.
  CHECK(r.bar0.peek(kThermAlarmEnable) == 0x3ff && r.bar0.peek(kThermShutdown) == 135 && r.bar0.peek(kThermShutdownHysteresis) == 5);
  CHECK(r.bar0.peek(kThermCritical) == 105 && r.bar0.peek(kThermFanBoost) == 90 && r.bar0.peek(kThermDownClock) == 95);
  CHECK(r.bar0.writes_to(kThermFifth).empty());
  int32_t c = 0;
  CHECK(r.therm.temperature(&c) == Nv50ThermStatus::Ok && c == 50);
  // The whole register is the temperature (15.4): a reading with bits above 13 set is not masked.
  r.bar0.poke(kThermTemperature, 0x4032);
  CHECK(r.therm.temperature(&c) == Nv50ThermStatus::Ok && c == 0x4032);
  r.bar0.poke(kThermTemperature, 0x80000000u);
  CHECK(r.therm.temperature(&c) == Nv50ThermStatus::NoSensor);
  r.bar0.poke(kThermTemperature, 50);

  // Up through the fan-boost threshold: the register moves to 90 - 3, the state goes high, the status is acknowledged.
  r.bar0.poke(kThermTemperature, 91);
  r.bar0.poke(kThermAlarmStatus, kAlarmFanBoost);
  r.bar0.clear_log();
  r.therm.thermal_alarm();
  CHECK(r.bar0.peek(kThermFanBoost) == 87 && (r.therm.state().active & kAlarmFanBoost) != 0);
  CHECK(r.bar0.writes_to(kThermAlarmStatus).size() == 1 && r.bar0.writes_to(kThermAlarmStatus)[0] == 0xffffffffu);
  // Back down: the alarm temperature again, the state low.
  r.bar0.poke(kThermTemperature, 86);
  r.bar0.poke(kThermAlarmStatus, kAlarmFanBoost);
  r.therm.thermal_alarm();
  CHECK(r.bar0.peek(kThermFanBoost) == 90 && (r.therm.state().active & kAlarmFanBoost) == 0);
  // Down-clock and critical together.
  r.bar0.poke(kThermTemperature, 106);
  r.bar0.poke(kThermAlarmStatus, kAlarmDownClock | kAlarmCritical);
  r.therm.thermal_alarm();
  CHECK(r.bar0.peek(kThermDownClock) == 92 && r.bar0.peek(kThermCritical) == 100);
  CHECK((r.therm.state().active & (kAlarmDownClock | kAlarmCritical)) == (kAlarmDownClock | kAlarmCritical));
  // Shutdown: only the direction, its register untouched.
  r.bar0.poke(kThermTemperature, 136);
  r.bar0.poke(kThermAlarmStatus, kAlarmShutdown);
  r.therm.thermal_alarm();
  CHECK(r.therm.state().shutdown_events == 1 && (r.therm.state().active & kAlarmShutdown) && r.bar0.peek(kThermShutdown) == 135);
  // Nothing pending: no acknowledgement, no count.
  const uint32_t interrupts = r.therm.state().interrupts;
  r.bar0.poke(kThermAlarmStatus, 0);
  r.bar0.clear_log();
  r.therm.thermal_alarm();
  CHECK(r.therm.state().interrupts == interrupts && r.bar0.writes().empty());
  // stop(): alarms off and acknowledged; a later interrupt does nothing.
  r.therm.stop();
  CHECK(r.bar0.peek(kThermAlarmEnable) == 0 && r.bar0.writes_to(kThermAlarmStatus).size() == 1);
  r.bar0.poke(kThermAlarmStatus, kAlarmFanBoost);
  r.bar0.clear_log();
  r.therm.thermal_alarm();
  CHECK(r.bar0.writes().empty());

  // Without the fuse: no sensor and no alarms.
  Rig n(0x92);
  n.bar0.poke(kFuseWindow + kFuseThermal, 0);
  CHECK(n.therm.start(kCrystal, s, Nv50FanConfig{}) == Nv50ThermStatus::NoSensor && n.bar0.writes_to(kThermAlarmEnable).empty());
  // A dead device.
  Rig d(0x84);
  d.bar0.set_dead(true);
  CHECK(d.therm.start(kCrystal, s, Nv50FanConfig{}) == Nv50ThermStatus::DeviceLost);
}

void gt215_polling() {
  Rig r(0xa3);
  r.bar0.poke(kFuseWindow + kFuseThermal, 1);
  r.bar0.poke(kThermTemperature, 60);
  vb::NvVbiosThermalSensor s;
  CHECK(r.therm.start(kCrystal, s, Nv50FanConfig{}) == Nv50ThermStatus::Ok);
  // 15.4: mainline programs neither 0x20000 nor the thresholds on these chips.
  CHECK(r.bar0.writes_to(kThermAlarmEnable).empty() && r.bar0.writes_to(kThermFanBoost).empty());
  CHECK(r.therm.poll() == Nv50ThermStatus::Ok && r.therm.state().active == 0);
  r.bar0.poke(kThermTemperature, 96);
  CHECK(r.therm.poll() == Nv50ThermStatus::Ok && r.therm.state().active == (kAlarmFanBoost | kAlarmDownClock));
  // Within the hysteresis (fan boost 90 - 3): still high; below it: low.
  r.bar0.poke(kThermTemperature, 87);
  CHECK(r.therm.poll() == Nv50ThermStatus::Ok && r.therm.state().active == kAlarmFanBoost);
  r.bar0.poke(kThermTemperature, 86);
  CHECK(r.therm.poll() == Nv50ThermStatus::Ok && r.therm.state().active == 0);
  r.bar0.poke(kThermTemperature, 140);
  CHECK(r.therm.poll() == Nv50ThermStatus::Ok && r.therm.state().shutdown_events == 1);
  CHECK(r.therm.poll() == Nv50ThermStatus::Ok && r.therm.state().shutdown_events == 1);
  // The PBUS route is not used: thermal_alarm() does nothing.
  r.bar0.poke(kThermAlarmStatus, kAlarmFanBoost);
  r.bar0.clear_log();
  r.therm.thermal_alarm();
  CHECK(r.bar0.writes().empty());
  // fini: 0x20000 = 0, 0x20100 acknowledged.
  r.therm.stop();
  CHECK(r.bar0.wrote_in_order({{kThermAlarmEnable, 0}, {kThermAlarmStatus, 0xffffffffu}}));
  r.bar0.set_dead(true);
  CHECK(r.therm.poll() == Nv50ThermStatus::DeviceLost);
}

void fan_pwm() {
  {
    // G84, line 9 (PWM 1), PWM clock with 0xc040 bit 23 clear: (27 MHz >> 2) / 20 = 337500 Hz; 25 kHz -> divisor 13; 40 % -> 6.
    Rig r(0x84);
    r.bar0.poke(kPwmClockShift, 2);
    r.bar0.poke(kFanControlLow, 0x00000000);
    Nv50FanConfig fan;
    fan.present = true;
    fan.line = 9;
    fan.pwm_hz = 25000;
    (void)r.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);   // no fuse: no sensor, the fan still usable
    CHECK(r.therm.pwm_clock_hz() == 337500);
    CHECK(r.therm.set_fan_percent(40) == Nv50ThermStatus::Ok);
    CHECK(r.bar0.peek(kFanControlLow) == (1u << 9) && r.bar0.peek(kPwmDivisor + 8) == 13 && r.bar0.peek(kPwmDuty + 8) == 0x80000006u);
    uint32_t percent = 0;
    CHECK(r.therm.fan_percent(&percent) == Nv50ThermStatus::Ok && percent == 46);   // 6 x 100 / 13
    // 0xc040 bit 23: (100 MHz >> 2) x 10 / 24 = 10416666.
    r.bar0.poke(0x00c040, 1u << 23);
    CHECK(r.therm.pwm_clock_hz() == 10416666);
    CHECK(r.therm.set_fan_percent(101) == Nv50ThermStatus::BadArgument);
    CHECK(r.therm.fan_percent(nullptr) == Nv50ThermStatus::BadArgument);
  }
  {
    // G94, line 16 (0xe28c bit 0, PWM 0), inverted, the VBIOS's own divisor kept: 27 MHz / 20 and divisor 100 -> 30 % = 70 written.
    Rig r(0x94);
    r.bar0.poke(kPwmClockShift, 5);   // ignored from G94 on
    r.bar0.poke(kFanControlHigh, 0x00010000);
    r.bar0.poke(kPwmDivisor, 100);
    Nv50FanConfig fan;
    fan.present = true;
    fan.line = 16;
    fan.inverted = true;
    (void)r.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);
    CHECK(r.therm.pwm_clock_hz() == 1350000);
    CHECK(r.therm.set_fan_percent(30) == Nv50ThermStatus::Ok);
    CHECK(r.bar0.peek(kFanControlHigh) == 1u && r.bar0.peek(kPwmDivisor) == 100 && r.bar0.peek(kPwmDuty) == 0x80000046u);
    uint32_t percent = 0;
    CHECK(r.therm.fan_percent(&percent) == Nv50ThermStatus::Ok && percent == 30);
  }
  {
    // Line 4: 0xe100 bit 4, PWM 0. G80 uses crystal / 20 whatever 0x410c says.
    Rig r(0x50);
    r.bar0.poke(kPwmClockShift, 3);
    Nv50FanConfig fan;
    fan.present = true;
    fan.line = 4;
    fan.pwm_hz = 1350000 / 50;
    (void)r.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);
    CHECK(r.therm.pwm_clock_hz() == 1350000);
    CHECK(r.therm.set_fan_percent(100) == Nv50ThermStatus::Ok);
    CHECK(r.bar0.peek(kFanControlLow) == (1u << 4) && r.bar0.peek(kPwmDivisor) == 50 && r.bar0.peek(kPwmDuty) == 0x80000032u);
  }
  {
    // No fan, a line without a PWM, a divisor of 0, a dead device.
    Rig r(0x84);
    (void)r.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, Nv50FanConfig{});
    CHECK(r.therm.set_fan_percent(50) == Nv50ThermStatus::NoFan);
    Rig l(0x84);
    Nv50FanConfig fan;
    fan.present = true;
    fan.line = 7;
    (void)l.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);
    CHECK(l.therm.set_fan_percent(50) == Nv50ThermStatus::NoFan);
    Rig z(0x84);
    fan.line = 4;
    (void)z.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);
    CHECK(z.therm.set_fan_percent(50) == Nv50ThermStatus::NoFan);   // the divisor register reads 0
    uint32_t percent = 0;
    CHECK(z.therm.fan_percent(&percent) == Nv50ThermStatus::NoFan);
    z.bar0.set_dead(true);
    CHECK(z.therm.set_fan_percent(50) == Nv50ThermStatus::DeviceLost);
    CHECK(z.therm.fan_percent(&percent) == Nv50ThermStatus::DeviceLost);
  }
}

void tachometer() {
  Rig r(0xa3);
  r.bar0.poke(kTachControl, 0x00000001);
  Nv50FanConfig fan;
  fan.tach = true;
  fan.tach_line = 21;
  (void)r.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);
  CHECK(r.therm.start_tachometer() == Nv50ThermStatus::Ok);
  // Reset (bits 1:0 = 2), the one-second window, the line, then run.
  CHECK(r.bar0.wrote_in_order({{kTachControl, 0x2}, {kTachWindow, 27000000}, {kTachControl, 0x00150002}, {kTachControl, 0x00150001}}));
  r.bar0.poke(kTachCount, 0xabcd1234);
  uint32_t pulses = 0;
  CHECK(r.therm.tachometer_pulses(&pulses) == Nv50ThermStatus::Ok && pulses == 0x1234);
  CHECK(r.therm.tachometer_pulses(nullptr) == Nv50ThermStatus::BadArgument);
  r.bar0.set_dead(true);
  CHECK(r.therm.tachometer_pulses(&pulses) == Nv50ThermStatus::DeviceLost);
  // Before GT215 there is no counter; without a tach GPIO there is nothing to count.
  Rig g(0x94);
  (void)g.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, fan);
  CHECK(g.therm.start_tachometer() == Nv50ThermStatus::Unsupported && g.therm.tachometer_pulses(&pulses) == Nv50ThermStatus::Unsupported);
  Rig n(0xa5);
  (void)n.therm.start(kCrystal, vb::NvVbiosThermalSensor{}, Nv50FanConfig{});
  CHECK(n.therm.start_tachometer() == Nv50ThermStatus::NoFan);
}

void names() {
  for (Nv50ThermStatus s : {Nv50ThermStatus::Ok, Nv50ThermStatus::NoSensor, Nv50ThermStatus::NoFan, Nv50ThermStatus::Unsupported,
                            Nv50ThermStatus::BadArgument, Nv50ThermStatus::DeviceLost}) {
    CHECK(nv50_therm_status_name(s)[0] != '?');
  }
}

}  // namespace

int main() {
  g80_sensor();
  g84_sensor_and_alarms();
  gt215_polling();
  fan_pwm();
  tachometer();
  names();
  return nv50test::report("Nv50ThermTest");
}
