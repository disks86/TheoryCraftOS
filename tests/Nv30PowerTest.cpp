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

// GPIO, I2C, fan and voltage of the Nv30 unit against docs/Hardware/Nvidia/NV30NV40.md sections 5, 6 and 15 and
// VideoBios.PerfTables.md sections 3 and 6: the DCB GPIO functions on the NV10 GPIO registers, SMBus transfers over the NV04 CRTC and NV4E
// bit-bang buses (with an external sensor found through them), the PWM fan on lines 2 and 9 and its fall-backs, the software PWM, the
// tachometer, and the VID voltage lines.
//
// Assumptions of the GPIO model (section 5's register table): a line whose direction bit is 0 reads back its output bit in its sense bit;
// a line set to input reads the level `input_level[line]` the test gives it. PTIMER (0x009400 / 0x009410) counts the fake clock in
// nanoseconds.
#include <functional>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNvVbiosI2c.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Power.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

using namespace hardware::nv_nv30;
using namespace hardware::nv_vbios;

namespace {

constexpr uint32_t kGpioTable = 0x200, kVoltageTable = 0x300;

// GPIO 3.0 entry: line 4:0, function 10:5, log[0] 12:11, log[1] 14:13, PWM 15.
constexpr uint16_t gpio_entry(uint8_t line, uint8_t function, uint8_t log0, uint8_t log1, bool pwm = false) {
  return static_cast<uint16_t>(line | function << 5 | log0 << 11 | log1 << 13 | (pwm ? 0x8000 : 0));
}

struct Board {
  nvvbiostest::VbiosBuilder rom_image{0x1000};
  NvVbiosRom rom;
  Nv30GpioTables tables;
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  bool input_level[kNv30GpioLines] = {};
  std::function<bool(uint32_t line)> input_source;

  explicit Board(std::initializer_list<uint16_t> entries) {
    rom_image.image(0, 8, 0, true);
    rom_image.u8(kGpioTable, 0x30);
    rom_image.u8(kGpioTable + 1, 4);
    rom_image.u8(kGpioTable + 2, static_cast<uint8_t>(entries.size()));
    rom_image.u8(kGpioTable + 3, 2);
    uint32_t at = kGpioTable + 4;
    for (uint16_t e : entries) {
      rom_image.u16(at, e);
      at += 2;
    }
    // Voltage table 0x20: header 6 bytes (count +2, entry length +3, VID mask +5), entries (10 mV units, VID).
    const uint8_t volts[][2] = {{110, 0}, {120, 1}, {130, 2}, {140, 3}, {150, 5}, {160, 8}};
    rom_image.bytes(kVoltageTable, {0x20, 6, 6, 2, 0, 0x0f});
    for (uint32_t i = 0; i < 6; ++i) {
      rom_image.u8(kVoltageTable + 6 + 2 * i, volts[i][0]);
      rom_image.u8(kVoltageTable + 7 + 2 * i, volts[i][1]);
    }
    if (rom.open(rom_image.view()) != NvVbiosRomStatus::Ok) {
      printf("test set-up: ROM image refused\n");
      ++nv30test::g_failed;
    }
    tables.rom = &rom;
    tables.dcb.version = 0x30;
    tables.dcb.gpio_table = kGpioTable;
    if (parse_gpio_table(rom, tables.dcb, &tables.table) != NvVbiosTableStatus::Ok) {
      printf("test set-up: GPIO table refused\n");
      ++nv30test::g_failed;
    }
    wire_gpio();
    // PTIMER in nanoseconds.
    bar0.registers.define(reg::kTimerTime0).on_read([this](uint64_t) { return (time.now_us() * 1000) & 0xffffffffu; });
    bar0.registers.define(reg::kTimerTime1).on_read([this](uint64_t) { return (time.now_us() * 1000) >> 32; });
  }

  bool level(uint32_t line) { return input_source ? input_source(line) : input_level[line]; }

  void wire_gpio() {
    bar0.registers.define(kGpioNv10Lines01).on_read([this](uint64_t v) {
      for (uint32_t line = 0; line < 2; ++line) {
        const uint32_t shift = 16 * line;
        const bool input = ((v >> shift) & 0x10) != 0;
        const bool high = input ? level(line) : ((v >> shift) & 1) != 0;
        v = (v & ~(uint64_t{0x100} << shift)) | (uint64_t{high} << (shift + 8));
      }
      return v;
    });
    for (uint32_t bank = 0; bank < 2; ++bank) {
      const uint32_t reg = bank == 0 ? kGpioNv10Lines29 : kGpioNv10Lines1013;
      const uint32_t first = bank == 0 ? 2 : 10, count = bank == 0 ? 8 : 4;
      bar0.registers.define(reg).on_read([this, first, count](uint64_t v) {
        for (uint32_t k = 0; k < count; ++k) {
          const uint32_t shift = 4 * k;
          const bool input = ((v >> shift) & 0x2) != 0;
          const bool high = input ? level(first + k) : ((v >> shift) & 1) != 0;
          v = (v & ~(uint64_t{0x4} << shift)) | (uint64_t{high} << (shift + 2));
        }
        return v;
      });
    }
  }
  // The output and direction bits of a line as the driver left them.
  uint32_t field(uint32_t line) {
    if (line < 2) return (bar0.registers.peek(kGpioNv10Lines01) >> (16 * line)) & 0x11;
    const uint32_t reg = line < 10 ? kGpioNv10Lines29 : kGpioNv10Lines1013;
    const uint32_t shift = 4 * (line < 10 ? line - 2 : line - 10);
    return (bar0.registers.peek(reg) >> shift) & 0x3;
  }
};

void gpio_functions() {
  Board b({gpio_entry(2, kGpioFan, 0, 1, true), gpio_entry(5, kGpioFanTach, 2, 2), gpio_entry(0, 0x06, 1, 0), gpio_entry(12, 0x07, 2, 2)});
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosGpioEntry e;
  CHECK(gpio.find(kGpioFan, &e) == Nv30Status::Ok && e.line == 2 && e.param);
  CHECK(gpio.find(0x2a, &e) == Nv30Status::Unsupported);
  // Logical state 1 of the fan: log[1] = 1 -> direction 0 (output), value 1 at bits 1:0 of line 2's nibble.
  CHECK(gpio.set(kGpioFan, true) == Nv30Status::Ok && b.field(2) == 0x1);
  CHECK(gpio.set(kGpioFan, false) == Nv30Status::Ok && b.field(2) == 0x0);
  bool state = true;
  CHECK(gpio.get(kGpioFan, &state) == Nv30Status::Ok && !state);
  CHECK(gpio.set(kGpioFan, true) == Nv30Status::Ok && gpio.get(kGpioFan, &state) == Nv30Status::Ok && state);
  // Line 0 (16-bit field): an active-low function (log[0] = 1 drives 1).
  CHECK(gpio.set(0x06, false) == Nv30Status::Ok && b.field(0) == 0x01);
  CHECK(gpio.set(0x06, true) == Nv30Status::Ok && b.field(0) == 0x00);
  // Lines 10-13 at 0x600850; an input function: direction 1, read through the sense bit.
  CHECK(gpio.find(0x07, &e) == Nv30Status::Ok && gpio.prepare_input(e) == Nv30Status::Ok && b.field(12) == 0x2);
  b.input_level[12] = true;
  bool level = false;
  CHECK(gpio.sense(e, &level) == Nv30Status::Ok && level);
  b.input_level[12] = false;
  CHECK(gpio.sense(e, &level) == Nv30Status::Ok && !level);
  // Nothing outside the assigned lines was written (line 8 above all).
  CHECK(b.field(8) == 0 && b.field(3) == 0 && b.field(9) == 0);
  // A line past the block.
  NvVbiosGpioEntry far = e;
  far.line = 14;
  CHECK(gpio.set(far, true) == Nv30Status::BadArgument && gpio.sense(far, &level) == Nv30Status::BadArgument);
  CHECK(gpio.prepare_input(far) == Nv30Status::BadArgument);
  // No table.
  Nv30GpioTables none;
  Nv30Gpio empty(b.bar0, none);
  CHECK(empty.find(kGpioFan, &e) == Nv30Status::Unsupported && empty.set(kGpioFan, true) == Nv30Status::Unsupported);
  // A table that runs past the image.
  Nv30GpioTables cut = b.tables;
  cut.table.entry_count = 200;
  cut.table.address = 0xff0;
  Nv30Gpio truncated(b.bar0, cut);
  CHECK(truncated.find(0x2a, &e) == Nv30Status::NoDevice);
}

void i2c_buses() {
  drivertest::RegisterModel regs("bar0", 0x1000000);
  drivertest::FakeDriverTime time;
  nvvbiostest::FakeI2cDevice device(0x4c);
  nvvbiostest::Nv04Crtc crtc;
  crtc.drive = 0x3f;
  crtc.sense = 0x3e;
  nvvbiostest::wire_nv04(regs, crtc, device);
  Nv30I2cBus bus(regs, time);
  uint8_t v = 0;
  CHECK(bus.read_byte(0x4c, 0, &v) == NvVbiosI2cStatus::Unsupported);   // not attached
  NvVbiosCcbEntry entry;
  entry.type = NvVbiosCcbType::NvioBitBang;
  CHECK(bus.attach(entry) == Nv30Status::Unsupported && !bus.attached());
  entry.type = NvVbiosCcbType::Nv04BitBang;
  entry.drive = 0x3f;
  entry.sense = 0x3e;
  CHECK(bus.attach(entry) == Nv30Status::Ok && bus.attached());
  CHECK(bus.read_byte(0x4c, 0x10, &v) == NvVbiosI2cStatus::Ok && v == 0x10);
  CHECK(bus.write_byte(0x4c, 0x20, 0x55) == NvVbiosI2cStatus::Ok && device.memory[0x20] == 0x55);
  CHECK(bus.read_byte(0x4c, 0x20, &v) == NvVbiosI2cStatus::Ok && v == 0x55);
  CHECK(bus.read_byte(0x2d, 0x00, &v) == NvVbiosI2cStatus::Nack);
  CHECK(crtc.bit0_always_set);   // section 6: the drive register is written with bit 0 set
  bus.set_half_period_us(40);
  CHECK(bus.requested_half_period_us() == 40);

  // An external LM90 found and read through the bit-banged bus: the list probes every address before 0x4c and gets NACKs.
  device.memory[0xfe] = 0x01;
  device.memory[0xff] = 0x21;
  device.memory[0x01] = 61;
  device.memory[0x10] = 0x40;
  Nv30ExternalSensor sensor(bus);
  CHECK(sensor.probe(nullptr, false) == Nv30Status::Ok && sensor.device().kind == Nv30ExternalKind::Lm99);
  int32_t m = 0;
  CHECK(sensor.read_millicelsius(0, &m) == Nv30Status::Ok && m == 61250);

  // NV4E: the register 0x600800 + offset.
  drivertest::RegisterModel regs4e("bar0", 0x1000000);
  nvvbiostest::FakeI2cDevice device4e(0x2e);
  nvvbiostest::wire_nv4e(regs4e, 0x600800 + 0x20, device4e);
  Nv30I2cBus bus4e(regs4e, time);
  NvVbiosCcbEntry e4e;
  e4e.type = NvVbiosCcbType::Nv4eBitBang;
  e4e.nv4e_offset = 0x20;
  CHECK(bus4e.attach(e4e) == Nv30Status::Ok);
  CHECK(bus4e.read_byte(0x2e, 0x33, &v) == NvVbiosI2cStatus::Ok && v == 0x33);
  uint8_t out[3] = {};
  uint8_t cmd[1] = {0x40};
  CHECK(bus4e.write_read(0x2e, ConstByteView(cmd, 1), ByteView(out, 3)) == NvVbiosI2cStatus::Ok && out[0] == 0x40 && out[2] == 0x42);
  uint8_t data[2] = {0x50, 0x99};
  CHECK(bus4e.write(0x2e, ConstByteView(data, 2)) == NvVbiosI2cStatus::Ok && device4e.memory[0x50] == 0x99);
  e4e.nv4e_offset = 0x21;   // not a register
  CHECK(bus4e.attach(e4e) == Nv30Status::Unsupported && !bus4e.attached());
}

NvVbiosFanSettings settings(uint8_t min, uint8_t max, uint8_t type = 0xff) {
  NvVbiosFanSettings s;
  s.min_duty = min;
  s.max_duty = max;
  s.fan_type = type;
  return s;
}

void fan_pwm() {
  Board b({gpio_entry(2, kGpioFan, 0, 1, true)});
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosGpioEntry fan;
  CHECK(gpio.find(kGpioFan, &fan) == Nv30Status::Ok);
  // Line 2 with the period the VBIOS left (0x100) in 0x0010f0 bits 14:0.
  b.bar0.registers.poke(reg::kPbusPwm0, 0x80400100);
  Nv30Fan f(b.bar0, b.time, gpio);
  CHECK(f.attach(&fan, settings(0, 100), 0) == Nv30Status::Ok && f.mode() == Nv30FanMode::Pwm && f.period() == 0x100);
  // 40 %: duty (256 x 40 + 99) / 100 = 103, inverted on this family: 153.
  CHECK(f.set_percent(40) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(reg::kPbusPwm0) == (0x80000000u | (153u << 16) | 0x100u));
  uint32_t p = 0;
  CHECK(f.get_percent(&p) == Nv30Status::Ok && p == 40);
  CHECK(f.set_percent(100) == Nv30Status::Ok && b.bar0.registers.peek(reg::kPbusPwm0) == (0x80000000u | 0x100u));
  CHECK(f.set_percent(101) == Nv30Status::BadArgument);
  CHECK(f.tick() == 0);   // no software PWM
  // The output switched off: no speed to report.
  b.bar0.registers.poke(reg::kPbusPwm0, 0x00400100);
  CHECK(f.get_percent(&p) == Nv30Status::Unsupported);
  // Clamped to the VBIOS limits.
  Nv30Fan clamped(b.bar0, b.time, gpio);
  CHECK(clamped.attach(&fan, settings(30, 80), 0) == Nv30Status::Ok);
  CHECK(clamped.set_percent(10) == Nv30Status::Ok && clamped.get_percent(&p) == Nv30Status::Ok && p == 30);
  CHECK(clamped.set_percent(95) == Nv30Status::Ok && clamped.get_percent(&p) == Nv30Status::Ok && p == 80);
  // Period 0 in the register: the perf table divisor; one the 15-bit field cannot hold is refused.
  b.bar0.registers.poke(reg::kPbusPwm0, 0);
  Nv30Fan divided(b.bar0, b.time, gpio);
  CHECK(divided.attach(&fan, settings(0, 100), 1000) == Nv30Status::Ok && divided.period() == 1000);
  CHECK(divided.attach(&fan, settings(0, 100), 0x8000) == Nv30Status::BadArgument && divided.mode() == Nv30FanMode::None);
  CHECK(divided.set_percent(50) == Nv30Status::Unsupported);
  // Neither: the line is toggled instead, with the PWM output off.
  b.bar0.registers.poke(reg::kPbusPwm0, 0x80000000);
  Nv30Fan toggled(b.bar0, b.time, gpio);
  CHECK(toggled.attach(&fan, settings(0, 100), 0) == Nv30Status::Ok && toggled.mode() == Nv30FanMode::Toggle);
  CHECK((b.bar0.registers.peek(reg::kPbusPwm0) & 0x80000000u) == 0);
  // A fan table of type "toggle" on a PWM line.
  b.bar0.registers.poke(reg::kPbusPwm0, 0x80000100);
  Nv30Fan type0(b.bar0, b.time, gpio);
  CHECK(type0.attach(&fan, settings(0, 100, 0), 0) == Nv30Status::Ok && type0.mode() == Nv30FanMode::Toggle);
}

void fan_line9() {
  Board b({gpio_entry(9, kGpioFan, 1, 0, true)});   // log[0] bit 0 set: inverted anyway on this family
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosGpioEntry fan;
  CHECK(gpio.find(kGpioFan, &fan) == Nv30Status::Ok);
  Nv30Fan f(b.bar0, b.time, gpio);
  CHECK(f.attach(&fan, settings(0, 100), 1000) == Nv30Status::Ok && f.period() == 1000);
  CHECK(f.set_percent(50) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(reg::kPbusPwm1Period) == 1000 && b.bar0.registers.peek(reg::kPbusPwm1Duty) == (0x80000000u | 500u));
  CHECK(f.set_percent(25) == Nv30Status::Ok && b.bar0.registers.peek(reg::kPbusPwm1Duty) == (0x80000000u | 750u));
  uint32_t p = 0;
  CHECK(f.get_percent(&p) == Nv30Status::Ok && p == 25);
}

void fan_none() {
  Board b({gpio_entry(4, kGpioFan, 2, 2)});   // marked as an input: no fan
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosGpioEntry fan;
  CHECK(gpio.find(kGpioFan, &fan) == Nv30Status::Ok);
  Nv30Fan f(b.bar0, b.time, gpio);
  CHECK(f.attach(&fan, settings(0, 100), 0) == Nv30Status::Unsupported && f.mode() == Nv30FanMode::None);
  CHECK(f.attach(nullptr, settings(0, 100), 0) == Nv30Status::Unsupported);
  uint32_t p = 0;
  CHECK(f.set_percent(50) == Nv30Status::Unsupported && f.get_percent(&p) == Nv30Status::Unsupported);
}

void fan_toggle() {
  Board b({gpio_entry(4, kGpioFan, 0, 1)});
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosGpioEntry fan;
  CHECK(gpio.find(kGpioFan, &fan) == Nv30Status::Ok);
  Nv30Fan f(b.bar0, b.time, gpio);
  CHECK(f.attach(&fan, settings(0, 100), 0) == Nv30Status::Ok && f.mode() == Nv30FanMode::Toggle);
  // Starts at 100 %: on, no timer.
  CHECK(b.field(4) == 0x1 && f.next_deadline_us() == 0);
  uint32_t p = 0;
  CHECK(f.get_percent(&p) == Nv30Status::Ok && p == 100);
  // 30 %: on for 30 ms, off for 70 ms.
  CHECK(f.set_percent(30) == Nv30Status::Ok && b.field(4) == 0x1);
  const uint64_t t0 = b.time.now_us();
  CHECK(f.next_deadline_us() == t0 + 30'000);
  b.time.advance(30'000);
  CHECK(f.tick() == t0 + 100'000 && b.field(4) == 0x0);
  b.time.advance(70'000);
  CHECK(f.tick() == t0 + 130'000 && b.field(4) == 0x1);
  // 0 %: off and no timer; 100 %: on.
  CHECK(f.set_percent(0) == Nv30Status::Ok && b.field(4) == 0x0 && f.next_deadline_us() == 0 && f.tick() == 0);
  CHECK(f.set_percent(100) == Nv30Status::Ok && b.field(4) == 0x1 && f.tick() == 0);
}

void tachometer() {
  Board b({gpio_entry(2, kGpioFan, 0, 1, true), gpio_entry(5, kGpioFanTach, 2, 2)});
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosGpioEntry sense;
  CHECK(gpio.find(kGpioFanTach, &sense) == Nv30Status::Ok);
  Nv30Fan f(b.bar0, b.time, gpio);
  uint32_t rpm = 0;
  // 3000 RPM: a revolution every 20 ms, an edge every 5 ms.
  b.input_source = [&b](uint32_t line) { return line == 5 && (b.time.now_us() / 5000) % 2 == 1; };
  CHECK(f.read_rpm(&sense, &rpm) == Nv30Status::Ok && rpm == 3000);
  CHECK(b.field(5) == 0x2);   // set to input first
  // 1200 RPM: an edge every 12.5 ms.
  b.input_source = [&b](uint32_t line) { return line == 5 && (b.time.now_us() / 12500) % 2 == 1; };
  CHECK(f.read_rpm(&sense, &rpm) == Nv30Status::Ok && rpm == 1200);
  // A stopped fan: 0 after the 250 ms window.
  b.input_source = [](uint32_t) { return false; };
  const uint64_t before = b.time.now_us();
  CHECK(f.read_rpm(&sense, &rpm) == Nv30Status::Ok && rpm == 0);
  CHECK(b.time.now_us() - before >= kNv30TachWindowUs && b.time.now_us() - before < kNv30TachWindowUs + 1000);
  // Slower than one revolution in the window (an edge every 70 ms): 0.
  b.input_source = [&b](uint32_t line) { return line == 5 && (b.time.now_us() / 70000) % 2 == 1; };
  CHECK(f.read_rpm(&sense, &rpm) == Nv30Status::Ok && rpm == 0);
  // No sense line.
  CHECK(f.read_rpm(nullptr, &rpm) == Nv30Status::Unsupported);
  // PTIMER that stops: bounded by the poll count.
  b.input_source = [](uint32_t) { return false; };
  b.bar0.registers.define(reg::kTimerTime0).on_read([](uint64_t) { return 1000; });
  b.bar0.registers.define(reg::kTimerTime1).on_read([](uint64_t) { return 0; });
  CHECK(f.read_rpm(&sense, &rpm) == Nv30Status::Timeout);
  // A dead chip.
  b.bar0.set_dead(true);
  CHECK(f.read_rpm(&sense, &rpm) == Nv30Status::NoDevice);
}

void voltage() {
  // VID0 on line 3, VID1 on line 10, VID2 on line 0; VID3 (function 0x1a) is not wired.
  Board b({gpio_entry(3, 0x04, 0, 1), gpio_entry(10, 0x05, 0, 1), gpio_entry(0, 0x06, 0, 1)});
  Nv30Gpio gpio(b.bar0, b.tables);
  NvVbiosVoltageTable table;
  CHECK(parse_voltage_table(b.rom, kVoltageTable, &table) == NvVbiosTableStatus::Ok && table.vid_mask == 0x0f);
  Nv30Voltage v(gpio);
  uint32_t uv = 0;
  CHECK(v.set(1200000, &uv) == Nv30Status::Unsupported && v.get(&uv) == Nv30Status::Unsupported);
  CHECK(v.attach(b.rom, table) == Nv30Status::Ok && v.usable_mask() == 0x07);
  // 1.15 V: the lowest at or above is 1.20 V (VID 1).
  CHECK(v.set(1150000, &uv) == Nv30Status::Ok && uv == 1200000);
  CHECK(b.field(3) == 0x1 && b.field(10) == 0x0 && b.field(0) == 0x00);
  CHECK(v.get(&uv) == Nv30Status::Ok && uv == 1200000);
  // 1.45 V: 1.50 V, VID 5 = lines VID0 and VID2.
  CHECK(v.set(1450000, &uv) == Nv30Status::Ok && uv == 1500000);
  CHECK(b.field(3) == 0x1 && b.field(10) == 0x0 && b.field(0) == 0x01);
  CHECK(v.get(&uv) == Nv30Status::Ok && uv == 1500000);
  // Exactly an entry.
  CHECK(v.set(1300000, &uv) == Nv30Status::Ok && uv == 1300000 && v.get(&uv) == Nv30Status::Ok && uv == 1300000);
  // 1.55 V: only VID 8 reaches it, which needs the missing VID3 line.
  CHECK(v.set(1550000, &uv) == Nv30Status::BadArgument);
  // Lines showing a VID with no entry (VID 7).
  b.bar0.registers.poke(kGpioNv10Lines29, 0x1 << 4);        // line 3 output 1
  b.bar0.registers.poke(kGpioNv10Lines1013, 0x1);           // line 10 output 1
  b.bar0.registers.poke(kGpioNv10Lines01, 0x1);             // line 0 output 1
  CHECK(v.get(&uv) == Nv30Status::BadArgument);
  // No VID line at all.
  Board bare({gpio_entry(2, kGpioFan, 0, 1)});
  Nv30Gpio bare_gpio(bare.bar0, bare.tables);
  Nv30Voltage none(bare_gpio);
  NvVbiosVoltageTable t2;
  CHECK(parse_voltage_table(bare.rom, kVoltageTable, &t2) == NvVbiosTableStatus::Ok);
  CHECK(none.attach(bare.rom, t2) == Nv30Status::Unsupported);
  // A PWM regulator is not this family's.
  NvVbiosVoltageTable pwm = table;
  pwm.pwm = true;
  CHECK(none.attach(b.rom, pwm) == Nv30Status::Unsupported);
  // Ranged: base 0.8 V + 25 mV per VID.
  NvVbiosVoltageTable ranged = table;
  ranged.ranged = true;
  ranged.base_uv = 800000;
  ranged.step_uv = 25000;
  Nv30Voltage r(gpio);
  CHECK(r.attach(b.rom, ranged) == Nv30Status::Ok);
  CHECK(r.set(860000, &uv) == Nv30Status::Ok && uv == 875000);   // VID 3
  CHECK(r.get(&uv) == Nv30Status::Ok && uv == 875000);
}

}  // namespace

int main() {
  gpio_functions();
  i2c_buses();
  fan_pwm();
  fan_line9();
  fan_none();
  fan_toggle();
  tachometer();
  voltage();
  return nv30test::report("Nv30PowerTest");
}
