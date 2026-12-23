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

// NvFermiTherm against a BAR0 register model: the sensor calibration of 15.6 (with and without fuse 0x1a8), the tachometer of both forms,
// the fan PWM of both forms (GT215 lines 4/9/16, the GF119 per-line select with PWM 0, PWM 1 and PTHERM), the percent arithmetic with
// its limits, and the GPIO / bit-banged I2C generation of 15.7 driven through NvVbiosGpio and NvVbiosI2cBitBang on GF117 and GF119.
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvVbiosI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosI2c.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace vb = hardware::nv_vbios;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
constexpr uint32_t kCrystalKhz = 27000;

void temperature() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.poke(0x0212a8, 1);
  bar0.poke(0x020008, 0x00008001);
  bar0.poke(0x02000c, 0x80000007);
  NvFermiThermState state;
  CHECK(nvf_therm_init(bar0, time, &state) == NvFermiStatus::Ok && state.calibrated);
  CHECK(bar0.peek(0x020008) == 0x80000001 && bar0.peek(0x02000c) == 0x00000004);
  CHECK(time.total_delay_us() >= 20'000);
  CHECK(bar0.wrote_in_order({{0x020008, 0x80000001}, {0x02000c, 0x00000004}}));
  bar0.poke(0x020400, 57);
  uint32_t c = 0;
  CHECK(nvf_therm_temperature(bar0, state, &c) == NvFermiStatus::Ok && c == 57);

  // Fuse 0 or 2: no internal sensor, nothing programmed.
  for (uint32_t fuse : {0u, 2u}) {
    RegisterModel b("bar0", kBar0);
    FakeDriverTime t;
    b.poke(0x0212a8, fuse);
    NvFermiThermState s;
    CHECK(nvf_therm_init(b, t, &s) == NvFermiStatus::Ok && !s.calibrated);
    CHECK(b.writes_to(0x020008).empty() && t.total_delay_us() == 0);
    CHECK(nvf_therm_temperature(b, s, &c) == NvFermiStatus::Unsupported);
  }
  // A GPU that fell off the bus.
  bar0.set_dead(true);
  NvFermiThermState gone;
  CHECK(nvf_therm_init(bar0, time, &gone) == NvFermiStatus::NoDevice && !gone.calibrated);
  CHECK(nvf_therm_temperature(bar0, state, &c) == NvFermiStatus::NoDevice);
}

void tachometer() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x00e720, 0x00ff0001);
  CHECK(nvf_fan_tach_start(gf100, bar0, kCrystalKhz, 7) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_in_order({{0x00e720, 0x00ff0002}, {0x00e724, 27'000'000}, {0x00e720, 0x00e70002}, {0x00e720, 0x00e70003},
                             {0x00e720, 0x00e70001}}));
  CHECK(bar0.writes_to(0x00d79c).empty());
  bar0.poke(0x00e728, 0xabcd0000 | 50);   // 50 pulses in one second
  uint32_t rpm = 0;
  CHECK(nvf_fan_rpm(bar0, &rpm) == NvFermiStatus::Ok && rpm == 1500);
  bar0.poke(0x00e720, 0);
  CHECK(nvf_fan_rpm(bar0, &rpm) == NvFermiStatus::Unsupported);
  CHECK(nvf_fan_tach_start(gf100, bar0, kCrystalKhz, 32) == NvFermiStatus::BadArgument);
  CHECK(nvf_fan_tach_start(gf100, bar0, 0, 1) == NvFermiStatus::BadArgument);

  // GF119: the line goes into 0x00d79c bits 7:0; 0x00e720 bits 20:16 are left alone.
  const NvFermiChip gf119 = nvfermitest::chip(0xd9);
  RegisterModel b("bar0", kBar0);
  b.poke(0x00d79c, 0x1200);
  b.poke(0x00e720, 0x00050000);
  CHECK(nvf_fan_tach_start(gf119, b, kCrystalKhz, 0x0b) == NvFermiStatus::Ok);
  CHECK(b.peek(0x00d79c) == 0x120b && b.peek(0x00e720) == 0x00050001);
  CHECK(nvf_fan_tach_start(nvfermitest::chip(0xd7), b, kCrystalKhz, 3) == NvFermiStatus::Ok && b.peek(0x00d79c) == 0x1203);
  b.set_dead(true);
  CHECK(nvf_fan_rpm(b, &rpm) == NvFermiStatus::NoDevice);
}

void pwm_gt215() {
  const NvFermiChip chip = nvfermitest::chip(0xc4);
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x00e100, 0x02000000);
  NvFermiFanPwm pwm;
  CHECK(nvf_fan_pwm_attach(chip, bar0, 9, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Pwm1);
  CHECK(bar0.peek(0x00e100) == 0x00000200);   // bit 9 set, bit 25 cleared
  CHECK(nvf_fan_pwm_attach(chip, bar0, 4, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Pwm0);
  CHECK(bar0.peek(0x00e100) == 0x00000210);
  bar0.poke(0x00e28c, 0x00010000);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 16, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Pwm0 && pwm.line == 16);
  CHECK(bar0.peek(0x00e28c) == 1);
  for (uint8_t line : {0, 5, 8, 15, 17, 31}) CHECK(nvf_fan_pwm_attach(chip, bar0, line, &pwm) == NvFermiStatus::Unsupported);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 32, &pwm) == NvFermiStatus::BadArgument);

  // 27 MHz / 20 = 1.35 MHz; a 25 kHz fan PWM gives a divider of 54; 40 % is 21.
  CHECK(nvf_fan_pwm_clock_hz(kCrystalKhz, NvFermiPwmIndex::Pwm0) == 1'350'000);
  NvFermiFanPwm one{9, NvFermiPwmIndex::Pwm1};
  CHECK(nvf_fan_set_percent(bar0, one, kCrystalKhz, 25'000, 40) == NvFermiStatus::Ok);
  CHECK(bar0.writes_to(0x00e11c).back() == 54 && bar0.writes_to(0x00e120).back() == (0x80000000u | 21));
  uint32_t divider = 0, duty = 0, percent = 0;
  CHECK(nvf_fan_pwm_get(bar0, one, &divider, &duty) == NvFermiStatus::Ok && divider == 54 && duty == 21);
  CHECK(nvf_fan_get_percent(bar0, one, &percent) == NvFermiStatus::Ok && percent == 38);
  CHECK(nvf_fan_set_percent(bar0, one, kCrystalKhz, 25'000, 100) == NvFermiStatus::Ok);
  CHECK(nvf_fan_get_percent(bar0, one, &percent) == NvFermiStatus::Ok && percent == 100);
  // Limits.
  CHECK(nvf_fan_set_percent(bar0, one, kCrystalKhz, 25'000, 101) == NvFermiStatus::BadArgument);
  CHECK(nvf_fan_set_percent(bar0, one, kCrystalKhz, 0, 50) == NvFermiStatus::BadArgument);
  CHECK(nvf_fan_set_percent(bar0, one, kCrystalKhz, 2'000'000, 50) == NvFermiStatus::BadArgument);   // divider 0
  CHECK(nvf_fan_pwm_set(bar0, one, 0, 0) == NvFermiStatus::BadArgument);
  CHECK(nvf_fan_pwm_set(bar0, one, 10, 11) == NvFermiStatus::BadArgument);
  CHECK(nvf_fan_pwm_set(bar0, one, 0x80000000u, 1) == NvFermiStatus::BadArgument);
  NvFermiFanPwm zero{4, NvFermiPwmIndex::Pwm0};
  CHECK(nvf_fan_get_percent(bar0, zero, &percent) == NvFermiStatus::DeviceError);   // never set
  bar0.set_dead(true);
  CHECK(nvf_fan_pwm_get(bar0, one, &divider, &duty) == NvFermiStatus::NoDevice);
}

void pwm_gf119() {
  const NvFermiChip chip = nvfermitest::chip(0xd9);
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x00d610 + 4 * 2, 0x0000001c);
  bar0.poke(0x00d610 + 4 * 3, 0x00000099);   // bits 7:6 = 2: not a PWM pin
  bar0.poke(0x00d610 + 4 * 5, 0x00000059);   // PWM 1, bits 7:6 = 1
  bar0.poke(0x00d610 + 4 * 6, 0x0000001e);
  bar0.poke(0x00d610 + 4 * 7, 0x00000000);
  bar0.poke(0x00d610 + 4 * 8, 0x00000005);
  NvFermiFanPwm pwm;
  CHECK(nvf_fan_pwm_attach(chip, bar0, 2, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Pwm0);
  CHECK(bar0.peek(0x00d618) == 0x5c);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 3, &pwm) == NvFermiStatus::Unsupported);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 5, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Pwm1 && bar0.peek(0x00d624) == 0x59);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 6, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Ptherm);
  CHECK(bar0.writes_to(0x00d628).empty());
  CHECK(nvf_fan_pwm_attach(chip, bar0, 7, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Ptherm);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 8, &pwm) == NvFermiStatus::Unsupported);
  // An untouched line reads 0: select 0x00, the PTHERM PWM.
  CHECK(nvf_fan_pwm_attach(chip, bar0, 4, &pwm) == NvFermiStatus::Ok && pwm.index == NvFermiPwmIndex::Ptherm && pwm.line == 4);

  // PTHERM: 27 MHz / 10 = 2.7 MHz; 25 kHz gives 108; the high bits of 0x0200d8 are kept; the duty carries bit 30.
  NvFermiFanPwm ptherm{6, NvFermiPwmIndex::Ptherm};
  CHECK(nvf_fan_pwm_clock_hz(kCrystalKhz, NvFermiPwmIndex::Ptherm) == 2'700'000);
  bar0.poke(0x0200d8, 0xabc0ffff);
  CHECK(nvf_fan_set_percent(bar0, ptherm, kCrystalKhz, 25'000, 50) == NvFermiStatus::Ok);
  CHECK(bar0.peek(0x0200d8) == 0xabc0e06c && bar0.writes_to(0x0200dc).back() == (0x40000000u | 54));
  uint32_t percent = 0;
  CHECK(nvf_fan_get_percent(bar0, ptherm, &percent) == NvFermiStatus::Ok && percent == 50);
  CHECK(nvf_fan_pwm_set(bar0, ptherm, 0x2000, 1) == NvFermiStatus::BadArgument);   // 13 bits
  CHECK(nvf_fan_set_percent(bar0, ptherm, kCrystalKhz, 300, 50) == NvFermiStatus::BadArgument);   // divider 9000
  // PWM 0 of GF119 uses the same registers as GT215.
  NvFermiFanPwm p0{2, NvFermiPwmIndex::Pwm0};
  CHECK(nvf_fan_pwm_set(bar0, p0, 100, 30) == NvFermiStatus::Ok);
  CHECK(bar0.writes_to(0x00e114).back() == 100 && bar0.writes_to(0x00e118).back() == (0x80000000u | 30));
  bar0.set_dead(true);
  CHECK(nvf_fan_pwm_attach(chip, bar0, 2, &pwm) == NvFermiStatus::NoDevice);
}

void gpio_and_i2c() {
  CHECK(nvf_gpio_generation(nvfermitest::chip(0xc0)) == vb::NvVbiosGpioGeneration::G94);
  CHECK(nvf_gpio_generation(nvfermitest::chip(0xcf)) == vb::NvVbiosGpioGeneration::G94);
  CHECK(nvf_gpio_generation(nvfermitest::chip(0xd7)) == vb::NvVbiosGpioGeneration::Gf119);   // GF117: below 0xd9, GF119 GPIO
  CHECK(nvf_gpio_generation(nvfermitest::chip(0xd9)) == vb::NvVbiosGpioGeneration::Gf119);

  // GF117 drives line 5 through 0x00d610 + 5*4 and latches with 0x00d604 bit 0 (15.7). Bit 13 is NvVbiosGpio's: VideoBios.md calls it
  // the output enable (!D), NVC0Fermi.md 15.7 the output disable; the status file keeps the conflict as an open gap.
  RegisterModel bar0("bar0", kBar0);
  vb::NvVbiosGpio gpio(bar0, nvf_gpio_generation(nvfermitest::chip(0xd7)));
  CHECK(gpio.line_count() == kNvfGpioLines);
  CHECK(gpio.drive(5, false, true) == vb::NvVbiosGpioStatus::Ok);
  CHECK((bar0.peek(0x00d624) & 0x3000) == 0x3000 && (bar0.peek(0x00d604) & 1) == 1);
  bar0.poke(0x00d624, 0x4000);
  bool level = false;
  CHECK(gpio.sense(5, &level) == vb::NvVbiosGpioStatus::Ok && level);
  // GF100 drives the same line through the G94 bank registers.
  RegisterModel g94("bar0", kBar0);
  vb::NvVbiosGpio old(g94, nvf_gpio_generation(nvfermitest::chip(0xc0)));
  CHECK(old.drive(5, false, true) == vb::NvVbiosGpioStatus::Ok && (g94.peek(0x00e104) & 0xf00000) == 0x300000);
  CHECK(g94.writes_to(0x00d624).empty());

  // GF119 I2C port 2 at 0x00d014 + 2*0x20: released with 7, then a register read from an EEPROM at 0x50.
  RegisterModel regs("bar0", kBar0);
  FakeDriverTime time;
  nvvbiostest::FakeI2cDevice device(0x50);
  nvvbiostest::wire_gf119_port(regs, 0x00d054, device);
  vb::NvVbiosI2cBitBang bus(regs, time, nvf_gpio_generation(nvfermitest::chip(0xd9)));
  vb::NvVbiosCcbEntry entry;
  entry.type = vb::NvVbiosCcbType::NvioBitBang;
  entry.port = 2;
  CHECK(bus.attach(entry) == vb::NvVbiosI2cStatus::Ok && regs.writes_to(0x00d054).front() == 0x7);
  uint8_t out[2] = {};
  const uint8_t pointer[1] = {0x10};
  CHECK(bus.write_read(0x50, ConstByteView(pointer, 1), ByteView(out, 2)) == vb::NvVbiosI2cStatus::Ok);
  CHECK(out[0] == 0x10 && out[1] == 0x11);
  CHECK(bus.write(0x51, ConstByteView()) == vb::NvVbiosI2cStatus::Nack);
  // GF117 uses the same ports (15.7).
  RegisterModel regs17("bar0", kBar0);
  nvvbiostest::FakeI2cDevice device17(0x50);
  nvvbiostest::wire_gf119_port(regs17, 0x00d014, device17);
  vb::NvVbiosI2cBitBang bus17(regs17, time, nvf_gpio_generation(nvfermitest::chip(0xd7)));
  entry.port = 0;
  CHECK(bus17.attach(entry) == vb::NvVbiosI2cStatus::Ok);
  CHECK(bus17.write_read(0x50, ConstByteView(pointer, 1), ByteView(out, 1)) == vb::NvVbiosI2cStatus::Ok && out[0] == 0x10);
}

}  // namespace

int main() {
  temperature();
  tachometer();
  pwm_gt215();
  pwm_gf119();
  gpio_and_i2c();
  return nvfermitest::report("NvFermiThermTest");
}
