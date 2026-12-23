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

// Kepler thermal sensor, fans and PWM voltage (docs/Hardware/Nvidia/NVE0Kepler.md 5.9, 15.2): the fuse-gated sensor set-up with its
// masks and 20 ms settle, the temperature, the fan PWM unit decode and enable, both PWM register forms with their latch bits, the
// tachometer set-up order and RPM, the voltage arithmetic worked by hand, and the PTHERM shutdown.
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTherm.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

void sensor() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x021100 + 0x1a8, 1);
    bar0.poke(0x020008, 0x00008001u);
    bar0.poke(0x02000c, 0x80000007u);
    CHECK(nvk_therm_sensor_init(bar0, time) == NvKeplerStatus::Ok);
    CHECK(bar0.peek(0x020008) == 0x80000001u && bar0.peek(0x02000c) == 0x00000004u);
    CHECK(bar0.wrote_in_order({{0x020008, 0x80000001u}, {0x02000c, 0x00000004u}}));
    CHECK(time.total_delay_us() >= 20'000);
    bar0.poke(0x020400, 57);
    CHECK(nvk_therm_temperature(bar0).value() == 57);
  }
  {
    // An uncalibrated sensor: nothing written apart from the fuse window, no wait.
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.poke(0x021100 + 0x1a8, 0);
    CHECK(nvk_therm_sensor_init(bar0, time) == NvKeplerStatus::Unsupported);
    CHECK(bar0.writes_to(0x020008).empty() && bar0.writes_to(0x02000c).empty() && time.total_delay_us() == 0);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    bar0.set_dead(true);
    CHECK(nvk_therm_sensor_init(bar0, time) == NvKeplerStatus::DeviceLost);
    CHECK(!nvk_therm_temperature(bar0).has_value());
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    nvk_therm_fini(bar0);
    CHECK(bar0.wrote_exactly({{0x020000, 0}, {0x020100, 0xffffffffu}, {0x001100, 0x00010000u}}));
  }
}

void fans() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  bar0.poke(0x00d610 + 4 * 3, 0x0000301cu);
  bar0.poke(0x00d610 + 4 * 4, 0x00000019u);
  bar0.poke(0x00d610 + 4 * 5, 0x0000001eu);
  bar0.poke(0x00d610 + 4 * 6, 0x00000000u);
  bar0.poke(0x00d610 + 4 * 7, 0x00000005u);
  CHECK(nvk_fan_pwm_unit(bar0, 3).value() == NvKeplerPwm::Pwm0);
  CHECK(nvk_fan_pwm_unit(bar0, 4).value() == NvKeplerPwm::Pwm1);
  CHECK(nvk_fan_pwm_unit(bar0, 5).value() == NvKeplerPwm::Ptherm);
  CHECK(nvk_fan_pwm_unit(bar0, 6).value() == NvKeplerPwm::Ptherm);
  CHECK(!nvk_fan_pwm_unit(bar0, 7).has_value() && !nvk_fan_pwm_unit(bar0, 32).has_value());
  bar0.poke(0x00d610 + 4 * 3, 0x000030dcu);   // bits 7:6 = 11 before the enable
  CHECK(nvk_fan_pwm_enable(bar0, 3, NvKeplerPwm::Pwm0) == NvKeplerStatus::Ok);
  CHECK(bar0.peek(0x00d610 + 4 * 3) == 0x0000305cu);
  const uint64_t writes = bar0.writes().size();
  CHECK(nvk_fan_pwm_enable(bar0, 5, NvKeplerPwm::Ptherm) == NvKeplerStatus::Ok && bar0.writes().size() == writes);
  CHECK(nvk_fan_pwm_enable(bar0, 32, NvKeplerPwm::Pwm1) == NvKeplerStatus::BadArgument);

  CHECK(nvk_pwm_clock_hz(27000, NvKeplerPwm::Pwm1) == 1'350'000 && nvk_pwm_clock_hz(27000, NvKeplerPwm::Ptherm) == 2'700'000);
  CHECK(nvk_pwm_set(bar0, NvKeplerPwm::Pwm1, 54, 27) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_in_order({{0x00e11c, 54}, {0x00e120, 0x8000001bu}}));
  bar0.poke(0x0200d8, 0xabcde000u | 0x0123u);
  CHECK(nvk_pwm_set(bar0, NvKeplerPwm::Ptherm, 0x1000, 0x800) == NvKeplerStatus::Ok);
  CHECK(bar0.peek(0x0200d8) == (0xabcde000u | 0x1000u) && bar0.peek(0x0200dc) == 0x40000800u);
  const Optional<NvKeplerPwmValue> pt = nvk_pwm_get(bar0, NvKeplerPwm::Ptherm);
  CHECK(pt.has_value() && pt.value().divider == 0x1000 && pt.value().duty == 0x800);
  const Optional<NvKeplerPwmValue> p1 = nvk_pwm_get(bar0, NvKeplerPwm::Pwm1);
  CHECK(p1.has_value() && p1.value().divider == 54 && p1.value().duty == 27);
  CHECK(nvk_pwm_set(bar0, NvKeplerPwm::Pwm0, 0, 0) == NvKeplerStatus::BadArgument);
  CHECK(nvk_pwm_set(bar0, NvKeplerPwm::Pwm0, 10, 11) == NvKeplerStatus::BadArgument);
  CHECK(nvk_pwm_set(bar0, NvKeplerPwm::Ptherm, 0x2000, 1) == NvKeplerStatus::BadArgument);
  CHECK(nvk_pwm_set(bar0, NvKeplerPwm::Pwm0, 0x80000000u, 1) == NvKeplerStatus::BadArgument);
  CHECK(bar0.violations().empty());
}

void tachometer() {
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    bar0.poke(0x00e720, 0xf0u);
    bar0.poke(0x00d79c, 0xff00u);
    CHECK(nvk_tach_init(bar0, 27000, 9) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x00e720, 0xf2u}, {0x00d79c, 0xff09u}, {0x00e724, 27'000'000u}, {0x00e720, 0xf3u}, {0x00e720, 0xf1u}}));
    bar0.poke(0x00e728, 0xffff0028u);
    CHECK(nvk_tach_rpm(bar0).value() == 40 * 60 / 2);
  }
  {
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    CHECK(nvk_tach_init(bar0, 27000, -1) == NvKeplerStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x00e720, 0x2u}, {0x00e720, 0x0u}}));
    CHECK(!nvk_tach_rpm(bar0).has_value());   // no tachometer
    CHECK(nvk_tach_init(bar0, 27000, 256) == NvKeplerStatus::BadArgument);
    bar0.set_dead(true);
    CHECK(!nvk_tach_rpm(bar0).has_value());
  }
}

void voltage() {
  // 25 kHz: divider 27648000 / 25000 = 1105. 600 mV base, 800 mV range; 1.0 V: ceil(400000 * 1105 / 800000) = ceil(552.5) = 553.
  NvKeplerVoltagePwm pwm;
  pwm.base_uv = 600'000;
  pwm.range_uv = 800'000;
  pwm.frequency_hz = 25'000;
  CHECK(nvk_voltage_pwm_divider(pwm).value() == 1105);
  CHECK(nvk_voltage_pwm_duty(pwm, 1105, 1'000'000).value() == 553);
  CHECK(nvk_voltage_pwm_uv(pwm, 1105, 553).value() == 600'000 + 800'000ull * 553 / 1105);
  CHECK(nvk_voltage_pwm_duty(pwm, 1105, 600'000).value() == 0 && nvk_voltage_pwm_duty(pwm, 1105, 1'400'000).value() == 1105);
  CHECK(!nvk_voltage_pwm_duty(pwm, 1105, 599'999).has_value() && !nvk_voltage_pwm_duty(pwm, 1105, 1'400'001).has_value());
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  CHECK(nvk_voltage_set(bar0, pwm, 1'000'000) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x020340, 1105}, {0x020344, 0x80000000u | 553}}));
  const Optional<uint32_t> uv = nvk_voltage_get(bar0, pwm);
  CHECK(uv.has_value() && uv.value() >= 1'000'000 && uv.value() < 1'000'000 + 800'000 / 1105 + 1);
  NvKeplerVoltagePwm bad = pwm;
  bad.frequency_hz = 0;
  CHECK(nvk_voltage_set(bar0, bad, 1'000'000) == NvKeplerStatus::BadArgument);
  bad = pwm;
  bad.range_uv = 0;
  CHECK(nvk_voltage_set(bar0, bad, 600'000) == NvKeplerStatus::BadArgument);
  CHECK(nvk_voltage_set(bar0, pwm, 2'000'000) == NvKeplerStatus::BadArgument);
  CHECK(bar0.writes().size() == 2);
  bar0.poke(0x020340, 0);
  CHECK(!nvk_voltage_get(bar0, pwm).has_value());
}

}  // namespace

int main() {
  sensor();
  fans();
  tachometer();
  voltage();
  return nvktest::report("NvKeplerThermTest");
}
