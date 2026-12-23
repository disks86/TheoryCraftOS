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

// The thermal code of the Nv30 unit against docs/Hardware/Nvidia/NV30NV40.md section 15 and NV30NV40.I2cDevices.md section 5: the on-die
// sensor set-up of both layouts, the calibrated reading and its refusals, the thresholds in raw units, the interrupt decode, and the
// external-chip probe order, identification and temperature formats against a model of the SMBus devices.
//
// Assumptions of the SMBus model (written from the companion's register tables, not from the driver): each device answers every register
// read at its 7-bit address from a 256-byte register file (unset registers read 0); an address with no device NACKs; writes store the
// byte; the half period in force at each transfer is recorded.
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Therm.hpp"

using namespace hardware::nv_nv30;
using hardware::nv_vbios::NvVbiosI2cStatus;
using hardware::nv_vbios::NvVbiosThermalSensor;

namespace {

NvVbiosThermalSensor calibration(int16_t mult, int16_t div, int16_t num, int16_t den, int32_t constant) {
  NvVbiosThermalSensor s;
  s.slope_multiplier = mult;
  s.slope_divisor = div;
  s.offset_numerator = num;
  s.offset_denominator = den;
  s.offset_constant = constant;
  return s;
}

void layouts() {
  // Section 15 table: 0x43, 0x44, 0x4a, 0x47 NV43 layout; 0x46, 0x49, 0x4b, 0x4e, 0x4c, 0x63, 0x67, 0x68 G70; the others none.
  for (uint8_t c : {0x43, 0x44, 0x4a, 0x47}) CHECK(nv30test::chip(c).therm == Nv30ThermLayout::Nv43);
  for (uint8_t c : {0x46, 0x49, 0x4b, 0x4e, 0x4c, 0x63, 0x67, 0x68}) CHECK(nv30test::chip(c).therm == Nv30ThermLayout::G70);
  for (uint8_t c : {0x30, 0x31, 0x34, 0x35, 0x36, 0x40, 0x41, 0x42, 0x45}) CHECK(nv30test::chip(c).therm == Nv30ThermLayout::None);
}

void nv43_sensor() {
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  const Nv30Chip chip = nv30test::chip(0x43);
  Nv30OnDieSensor sensor(bar0, time, chip);
  CHECK(sensor.present() && sensor.raw_max() == 0xff);
  CHECK(sensor.setup() == Nv30Status::Ok);
  CHECK(bar0.registers.writes_to(reg::kPbusThermCfg0) == std::vector<uint64_t>{0xff});
  CHECK(bar0.registers.writes_to(reg::kPbusThermCfg1).empty());   // the NV43 set-up does not touch CFG1
  CHECK(time.total_delay_us() >= kNv30ThermSettleUs);

  // raw = STATUS & 0xff; bits above are the ALARM bit and the ADC divider.
  bar0.registers.poke(reg::kPbusThermStatus, 0xfe000150);
  uint32_t raw = 0;
  CHECK(sensor.read_raw(&raw) == Nv30Status::Ok && raw == 0x50);
  // T = raw * 1/1 + 1/1 + 0 - 8 = 73.
  const NvVbiosThermalSensor cal = calibration(1, 1, 1, 1, 0);
  int32_t c = 0;
  CHECK(sensor.read_celsius(cal, &c) == Nv30Status::Ok && c == 73);
  // A negative result is 0.
  bar0.registers.poke(reg::kPbusThermStatus, 0x03);
  CHECK(sensor.read_celsius(cal, &c) == Nv30Status::Ok && c == 0);
  // Any calibration value 0: no temperature.
  for (int k = 0; k < 4; ++k) {
    NvVbiosThermalSensor bad = cal;
    if (k == 0) bad.slope_multiplier = 0;
    if (k == 1) bad.slope_divisor = 0;
    if (k == 2) bad.offset_numerator = 0;
    if (k == 3) bad.offset_denominator = 0;
    CHECK(sensor.read_celsius(bad, &c) == Nv30Status::Unsupported);
  }

  // Thresholds: raw(90) = 97, raw(60) = 67, raw(95) = 102. CFG0 keeps the sensor offset (23:16), clears DISABLE, sets ALARM_INTR_EN.
  bar0.registers.poke(reg::kPbusThermCfg0, 0x01120000 | 0xff);
  CHECK(sensor.program_thresholds(cal, 90, 60, 95) == Nv30Status::Ok);
  CHECK(bar0.registers.peek(reg::kPbusThermCfg0) == (0x00120000u | (1u << 28) | 97u));
  CHECK(bar0.registers.peek(reg::kPbusThermRange) == ((102u << 8) | 67u));
  // Above what the sensor can show: the top of the range.
  uint32_t r = 0;
  CHECK(sensor.raw_for_celsius(cal, 400, &r) == Nv30Status::Ok && r == 0xff);
  CHECK(sensor.raw_for_celsius(cal, -20, &r) == Nv30Status::Ok && r == 0);
  CHECK(sensor.program_thresholds(cal, 90, 96, 95) == Nv30Status::BadArgument);
  // A negative slope has no inverse.
  CHECK(sensor.raw_for_celsius(calibration(-1, 1, 1, 1, 0), 50, &r) == Nv30Status::Unsupported);
  CHECK(sensor.raw_for_celsius(calibration(-2, -1, 1, 1, 0), 50, &r) == Nv30Status::Ok);   // same signs: increasing
  CHECK(sensor.quiet_alarm() == Nv30Status::Ok && (bar0.registers.peek(reg::kPbusThermCfg0) & 0xff) == 0xff);

  bar0.set_dead(true);
  CHECK(sensor.read_raw(&raw) == Nv30Status::NoDevice);
  CHECK(sensor.program_thresholds(cal, 90, 60, 95) == Nv30Status::NoDevice);
}

void g70_sensor() {
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  const Nv30Chip chip = nv30test::chip(0x46);
  Nv30OnDieSensor sensor(bar0, time, chip);
  CHECK(sensor.raw_max() == 0x3fff);
  bar0.registers.poke(reg::kPbusThermCfg1, 0x80820000);
  CHECK(sensor.setup() == Nv30Status::Ok);
  // Clear 0x0015b8 bit 31 first, then 0x0015b0 = 0x80003fff.
  const auto writes = bar0.registers.writes();
  CHECK(writes.size() == 2);
  CHECK(writes.size() == 2 && writes[0].offset == reg::kPbusThermCfg1 && writes[0].value == 0x00820000);
  CHECK(writes.size() == 2 && writes[1].offset == reg::kPbusThermCfg0 && writes[1].value == 0x80003fff);
  bar0.registers.poke(reg::kPbusThermStatus, 0xfc011234);
  uint32_t raw = 0;
  CHECK(sensor.read_raw(&raw) == Nv30Status::Ok && raw == 0x1234);
  // T = raw * 1/64 + 16/2 - 8 + 2: 0x1234 = 4660 -> 72 + 8 - 8 + 2 = 74.
  const NvVbiosThermalSensor cal = calibration(1, 64, 16, 2, 2);
  int32_t c = 0;
  CHECK(sensor.read_celsius(cal, &c) == Nv30Status::Ok && c == 74);
  // The inverse agrees with the reading exactly: raw_for_celsius(74) is the first raw value that reads 74.
  uint32_t r = 0;
  CHECK(sensor.raw_for_celsius(cal, 74, &r) == Nv30Status::Ok);
  int32_t at = 0, below = 0;
  CHECK(hardware::nv_vbios::sensor_temperature(cal, static_cast<int32_t>(r), &at) && at >= 74);
  CHECK(r == 0 || (hardware::nv_vbios::sensor_temperature(cal, static_cast<int32_t>(r - 1), &below) && below < 74));
  bar0.registers.poke(reg::kPbusThermCfg0, 0x40050000 | 0x3fff);   // DISABLE set, an offset of 5
  CHECK(sensor.program_thresholds(cal, 100, 40, 90) == Nv30Status::Ok);
  uint32_t alarm = 0, low = 0, high = 0;
  CHECK(sensor.raw_for_celsius(cal, 100, &alarm) == Nv30Status::Ok);
  CHECK(sensor.raw_for_celsius(cal, 40, &low) == Nv30Status::Ok);
  CHECK(sensor.raw_for_celsius(cal, 90, &high) == Nv30Status::Ok);
  CHECK(bar0.registers.peek(reg::kPbusThermCfg0) == (0x80050000u | alarm));
  CHECK(bar0.registers.peek(reg::kPbusThermRange) == ((high << 16) | low));
}

void no_sensor() {
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  for (uint8_t chipset : {0x30, 0x40, 0x45}) {
    const Nv30Chip chip = nv30test::chip(chipset);
    Nv30OnDieSensor sensor(bar0, time, chip);
    uint32_t raw = 0;
    int32_t c = 0;
    CHECK(!sensor.present());
    CHECK(sensor.setup() == Nv30Status::Unsupported);
    CHECK(sensor.read_raw(&raw) == Nv30Status::Unsupported);
    CHECK(sensor.read_celsius(calibration(1, 1, 1, 1, 0), &c) == Nv30Status::Unsupported);
    CHECK(sensor.quiet_alarm() == Nv30Status::Unsupported);
  }
  CHECK(bar0.registers.writes().empty());
}

void events() {
  Nv30ThermalEvents e = nv30_thermal_events(0x00070000);
  CHECK(e.alarm && e.below_low && e.above_high);
  e = nv30_thermal_events(0x00020000);
  CHECK(!e.alarm && e.below_low && !e.above_high);
  e = nv30_thermal_events(0);
  CHECK(!e.alarm && !e.below_low && !e.above_high);
}

// ---- External chips ----

class FakeSmbus final : public INv30Smbus {
 public:
  std::map<uint8_t, std::array<uint8_t, 256>> devices;
  std::vector<std::pair<uint8_t, uint32_t>> transfers;   // (address, half period)
  bool stuck = false;
  uint32_t half_period = 0;
  uint32_t fail_reads = 0;   // the next reads NACK

  void add(uint8_t address, std::initializer_list<std::pair<uint8_t, uint8_t>> regs) {
    auto& file = devices[address];
    file.fill(0);
    for (const auto& [r, v] : regs) file[r] = v;
  }
  NvVbiosI2cStatus read_byte(uint8_t address7, uint8_t reg, uint8_t* value) override {
    transfers.push_back({address7, half_period});
    if (stuck) return NvVbiosI2cStatus::Timeout;
    if (fail_reads > 0) {
      --fail_reads;
      return NvVbiosI2cStatus::Nack;
    }
    const auto found = devices.find(address7);
    if (found == devices.end()) return NvVbiosI2cStatus::Nack;
    *value = found->second[reg];
    return NvVbiosI2cStatus::Ok;
  }
  NvVbiosI2cStatus write_byte(uint8_t address7, uint8_t reg, uint8_t value) override {
    transfers.push_back({address7, half_period});
    if (stuck) return NvVbiosI2cStatus::Timeout;
    const auto found = devices.find(address7);
    if (found == devices.end()) return NvVbiosI2cStatus::Nack;
    found->second[reg] = value;
    return NvVbiosI2cStatus::Ok;
  }
  void set_half_period_us(uint32_t us) override { half_period = us; }
};

void probe_order() {
  // Nothing on the bus: every entry of the list is tried, in order, at its half period.
  FakeSmbus bus;
  Nv30ExternalSensor sensor(bus);
  CHECK(sensor.probe(nullptr, false) == Nv30Status::Unsupported);
  CHECK(!sensor.device().present());
  CHECK(bus.transfers.size() == sizeof(kNv30ExternalProbes) / sizeof(kNv30ExternalProbes[0]));
  for (size_t i = 0; i < bus.transfers.size() && i < 20; ++i) {
    CHECK(bus.transfers[i].first == kNv30ExternalProbes[i].address7);
    CHECK(bus.transfers[i].second == kNv30ExternalProbes[i].half_period_us);
  }
  CHECK(bus.half_period == 0);   // back to the standard timing
  // The ADT7473 probes are the slow ones (40 us).
  CHECK(kNv30ExternalProbes[2].kind == Nv30ExternalKind::Adt7473 && kNv30ExternalProbes[2].half_period_us == 40);
  // "Do not probe": nothing at all.
  FakeSmbus quiet;
  Nv30ExternalSensor s2(quiet);
  CHECK(s2.probe(nullptr, true) == Nv30Status::Unsupported && quiet.transfers.empty());
}

void lm90_family() {
  // An LM99 at 0x4c (National, chip 0x3x): the remote channel reads 16 degrees low.
  FakeSmbus bus;
  bus.add(0x4c, {{0xfe, 0x01}, {0xff, 0x34}, {0x01, 0x3c}, {0x10, 0xa0}});
  Nv30ExternalSensor sensor(bus);
  CHECK(sensor.probe(nullptr, false) == Nv30Status::Ok);
  CHECK(sensor.device().kind == Nv30ExternalKind::Lm99 && sensor.device().address7 == 0x4c && sensor.device().add_16);
  int32_t m = 0;
  // 0x3c = 60, low 0xa0 = 5/8: 60.625 + 16 = 76.625; plus the VBIOS offset constant 2.
  CHECK(sensor.read_millicelsius(2, &m) == Nv30Status::Ok && m == 78625);
  // The low byte's 5 low bits are not part of the value.
  bus.devices[0x4c][0x10] = 0xbf;
  CHECK(sensor.read_millicelsius(0, &m) == Nv30Status::Ok && m == 76625);
  // Negative temperatures (signed 16 bit), without the LM99 correction on an Analog Devices part.
  FakeSmbus bus2;
  bus2.add(0x4d, {{0xfe, 0x41}, {0xff, 0x41}, {0x01, 0xf6}, {0x10, 0x00}});   // ADM1032 at 0x4d: -10
  Nv30ExternalSensor s2(bus2);
  CHECK(s2.probe(nullptr, false) == Nv30Status::Ok && s2.device().kind == Nv30ExternalKind::Lm90 && !s2.device().add_16);
  CHECK(s2.read_millicelsius(0, &m) == Nv30Status::Ok && m == -10000);
  // ADT7461 with the extended range: offset-64 format.
  FakeSmbus bus3;
  bus3.add(0x4c, {{0xfe, 0x41}, {0xff, 0x51}, {0x03, 0x04}, {0x01, 0x80}, {0x10, 0x40}});
  Nv30ExternalSensor s3(bus3);
  CHECK(s3.probe(nullptr, false) == Nv30Status::Ok && s3.device().extended_range);
  CHECK(s3.read_millicelsius(0, &m) == Nv30Status::Ok && m == 64250);   // 0x8040 - 0x4000 = 0x4040 -> 64.25
  // A conversion between the reads: the high byte changed, so the low byte is read again.
  struct Racing final : INv30Smbus {
    uint32_t high_reads = 0;
    NvVbiosI2cStatus read_byte(uint8_t, uint8_t reg, uint8_t* v) override {
      if (reg == 0xfe) *v = 0x01;
      else if (reg == 0xff) *v = 0x21;   // LM90
      else if (reg == 0x01) *v = ++high_reads == 1 ? 40 : 41;
      else if (reg == 0x10) *v = high_reads <= 1 ? 0xe0 : 0x20;
      else *v = 0;
      return NvVbiosI2cStatus::Ok;
    }
    NvVbiosI2cStatus write_byte(uint8_t, uint8_t, uint8_t) override { return NvVbiosI2cStatus::Ok; }
    void set_half_period_us(uint32_t) override {}
  } racing;
  Nv30ExternalSensor s4(racing);
  Nv30ExternalDevice d;
  CHECK(s4.identify(Nv30ExternalKind::Lm90, 0x4c, 0, &d));
  CHECK(s4.probe(nullptr, false) == Nv30Status::Ok);
  racing.high_reads = 0;
  CHECK(s4.read_millicelsius(0, &m) == Nv30Status::Ok && m == 41125);   // 41 + 1/8, not 40 + 7/8 or 41 + 7/8

  // An unknown manufacturer is not accepted.
  FakeSmbus bus5;
  bus5.add(0x4c, {{0xfe, 0x99}, {0xff, 0x00}});
  Nv30ExternalSensor s5(bus5);
  CHECK(s5.probe(nullptr, false) == Nv30Status::Unsupported);
}

void other_parts() {
  int32_t m = 0;
  uint32_t rpm = 0;
  // ADT7473 at 0x2d (the second ADT7473 entry), two's-complement format; probed at 40 us.
  FakeSmbus bus;
  bus.add(0x2d, {{0x3e, 0x41}, {0x3d, 0x73}, {0x3f, 0x6a}, {0x7c, 0x01}, {0x25, 0x37}, {0x77, 0x0c}, {0x28, 0x10}, {0x29, 0x27}, {0x5c, 0x42}});
  Nv30ExternalSensor sensor(bus);
  CHECK(sensor.probe(nullptr, false) == Nv30Status::Ok);
  CHECK(sensor.device().kind == Nv30ExternalKind::Adt7473 && sensor.device().address7 == 0x2d && sensor.device().half_period_us == 40);
  // W83L785TS and W83781D share 0x2d but their IDs do not match an ADT7473.
  CHECK(bus.half_period == 40);
  // 0x37 << 2 | 3 = 223 quarters = 55.75.
  CHECK(sensor.read_millicelsius(0, &m) == Nv30Status::Ok && m == 55750);
  // Offset-64 format: subtract 256 quarters.
  bus.devices[0x2d][0x7c] = 0;
  Nv30ExternalSensor offset64(bus);
  CHECK(offset64.probe(nullptr, false) == Nv30Status::Ok);
  CHECK(offset64.read_millicelsius(0, &m) == Nv30Status::Ok && m == -8250);
  // Tachometer 1: 0x2710 = 10000 -> 540 RPM; 0xffff and 0 are no reading.
  CHECK(sensor.read_fan_rpm(&rpm) == Nv30Status::Ok && rpm == 540);
  bus.devices[0x2d][0x28] = 0xff;
  bus.devices[0x2d][0x29] = 0xff;
  CHECK(sensor.read_fan_rpm(&rpm) == Nv30Status::Ok && rpm == 0);
  // Manual PWM: configuration bits 7:5 = 7, duty 50 % = 128; back to automatic: bits 7:5 = 0, the rest kept.
  CHECK(sensor.set_adt7473_pwm(true, 50) == Nv30Status::Ok);
  CHECK(bus.devices[0x2d][0x5c] == 0xe2 && bus.devices[0x2d][0x30] == 128);
  CHECK(sensor.set_adt7473_pwm(false, 0) == Nv30Status::Ok && bus.devices[0x2d][0x5c] == 0x02);
  CHECK(sensor.set_adt7473_pwm(true, 101) == Nv30Status::BadArgument);

  // W83L785TS at 0x2d: whole signed degrees in 0x27, reads retried.
  FakeSmbus wb;
  wb.add(0x2d, {{0x4c, 0xa3}, {0x4d, 0x5c}, {0x4e, 0x70}, {0x27, 0xc8}});
  Nv30ExternalSensor w(wb);
  CHECK(w.probe(nullptr, false) == Nv30Status::Ok && w.device().kind == Nv30ExternalKind::W83l785ts);
  CHECK(w.read_millicelsius(0, &m) == Nv30Status::Ok && m == -56000);
  wb.fail_reads = 2;
  CHECK(w.read_millicelsius(0, &m) == Nv30Status::Ok && m == -56000);
  wb.fail_reads = 3;
  CHECK(w.read_millicelsius(0, &m) == Nv30Status::Timeout);
  CHECK(w.read_fan_rpm(&rpm) == Nv30Status::Unsupported);
  // Its configuration bits must be clear.
  wb.devices[0x2d][0x40] = 0x80;
  Nv30ExternalSensor w2(wb);
  CHECK(w2.probe(nullptr, false) == Nv30Status::Unsupported);

  // W83781D: the vendor byte follows the bank select.
  FakeSmbus wd;
  wd.add(0x2d, {{0x4e, 0x80}, {0x4f, 0x5c}, {0x58, 0x10}, {0x27, 45}});
  Nv30ExternalSensor d(wd);
  CHECK(d.probe(nullptr, false) == Nv30Status::Ok && d.device().kind == Nv30ExternalKind::W83781d);
  CHECK(d.read_millicelsius(0, &m) == Nv30Status::Ok && m == 45000);
  wd.devices[0x2d][0x4f] = 0xa3;   // the low byte with bit 7 set: not Winbond
  Nv30ExternalSensor d2(wd);
  CHECK(d2.probe(nullptr, false) == Nv30Status::Unsupported);

  // F75387 at 0x2e: temperature 1 with its low byte.
  FakeSmbus f;
  f.add(0x2e, {{0x5d, 0x19}, {0x5e, 0x34}, {0x5a, 0x04}, {0x5b, 0x10}, {0x14, 50}, {0x1a, 0x80}});
  Nv30ExternalSensor fs(f);
  CHECK(fs.probe(nullptr, false) == Nv30Status::Ok && fs.device().kind == Nv30ExternalKind::F75375 && fs.device().f75387);
  CHECK(fs.read_millicelsius(0, &m) == Nv30Status::Ok && m == 50500);

  // LM64 at 0x18: the adm1021 entry at 0x18 comes first but its ID (National 0x51) is not an LM90-family part; then lm63 at 0x18.
  FakeSmbus lm;
  lm.add(0x18, {{0xfe, 0x01}, {0xff, 0x51}, {0x01, 30}, {0x10, 0x00}, {0x46, 0x13}, {0x47, 0x27}});
  Nv30ExternalSensor l(lm);
  CHECK(l.probe(nullptr, false) == Nv30Status::Ok && l.device().kind == Nv30ExternalKind::Lm63);
  CHECK(l.read_millicelsius(0, &m) == Nv30Status::Ok && m == 30000);
  // Tachometer: 0x2713 with the low two bits masked = 10000 -> 540 RPM.
  CHECK(l.read_fan_rpm(&rpm) == Nv30Status::Ok && rpm == 540);
  Nv30ExternalDevice dev;
  CHECK(!l.identify(Nv30ExternalKind::Lm63, 0x4c, 0, &dev));   // an LM64 is not at 0x4c
  CHECK(!l.identify(Nv30ExternalKind::Adm1021, 0x18, 0, &dev));
  // LM96163 (0x49) at 0x4e.
  FakeSmbus lm96;
  lm96.add(0x4e, {{0xfe, 0x01}, {0xff, 0x49}, {0x01, 30}, {0x46, 0xff}, {0x47, 0xff}});
  Nv30ExternalSensor l96(lm96);
  CHECK(l96.probe(nullptr, false) == Nv30Status::Ok && l96.device().kind == Nv30ExternalKind::Lm63);
  CHECK(l96.read_fan_rpm(&rpm) == Nv30Status::Ok && rpm == 0);   // 0xfffc: no reading
}

void extdev_first() {
  // An extdev LM89 entry at 8-bit address 0x98 (0x4c) is probed as lm90 before the list.
  FakeSmbus bus;
  bus.add(0x4c, {{0xfe, 0x01}, {0xff, 0x31}, {0x01, 50}});
  bus.add(0x2d, {{0x3e, 0x41}, {0x3d, 0x73}, {0x3f, 0x68}});   // an ADT7473 the list would find first
  Nv30ExternalSensor sensor(bus);
  hardware::nv_vbios::NvVbiosExtdevEntry e;
  e.type = hardware::nv_vbios::kExtdevLm89;
  e.address8 = 0x98;
  CHECK(sensor.probe(&e, false) == Nv30Status::Ok);
  CHECK(sensor.device().kind == Nv30ExternalKind::Lm90 && sensor.device().from_extdev && sensor.device().add_16);
  CHECK(bus.transfers.front().first == 0x4c);
  // An ADT7473 entry is probed at 20 us.
  FakeSmbus adt;
  adt.add(0x2e, {{0x3e, 0x41}, {0x3d, 0x73}, {0x3f, 0x68}});
  Nv30ExternalSensor a(adt);
  e.type = hardware::nv_vbios::kExtdevAdt7473;
  e.address8 = 0x5c;
  CHECK(a.probe(&e, false) == Nv30Status::Ok && a.device().half_period_us == kNv30ExtdevAdt7473HalfPeriodUs);
  CHECK(adt.transfers.front().second == 20);
  // An entry whose device does not answer: no fall-back to the list.
  FakeSmbus none;
  none.add(0x2d, {{0x3e, 0x41}, {0x3d, 0x73}, {0x3f, 0x68}});
  Nv30ExternalSensor n(none);
  CHECK(n.probe(&e, false) == Nv30Status::Unsupported && !n.device().present());
  CHECK(none.half_period == 0);
  // An entry of another type is ignored: the list runs.
  e.type = 0x40;
  Nv30ExternalSensor n2(none);
  CHECK(n2.probe(&e, false) == Nv30Status::Ok && n2.device().kind == Nv30ExternalKind::Adt7473);
}

void failures() {
  int32_t m = 0;
  uint32_t rpm = 0;
  FakeSmbus bus;
  Nv30ExternalSensor sensor(bus);
  CHECK(sensor.read_millicelsius(0, &m) == Nv30Status::Unsupported);
  CHECK(sensor.read_fan_rpm(&rpm) == Nv30Status::Unsupported);
  CHECK(sensor.set_adt7473_pwm(true, 10) == Nv30Status::Unsupported);
  bus.add(0x4c, {{0xfe, 0x01}, {0xff, 0x21}, {0x01, 50}});
  CHECK(sensor.probe(nullptr, false) == Nv30Status::Ok);
  bus.stuck = true;
  CHECK(sensor.read_millicelsius(0, &m) == Nv30Status::Timeout);
  // A device that drops off between identification and reading.
  bus.stuck = false;
  bus.devices.clear();
  CHECK(sensor.read_millicelsius(0, &m) == Nv30Status::Timeout);
  // Every bit flip of the LM90 identification bytes either still identifies an accepted manufacturer or is refused; never crashes.
  for (uint32_t bit = 0; bit < 16; ++bit) {
    FakeSmbus f;
    const uint16_t word = static_cast<uint16_t>(0x0121u ^ (1u << bit));
    f.add(0x4c, {{0xfe, static_cast<uint8_t>(word >> 8)}, {0xff, static_cast<uint8_t>(word)}});
    Nv30ExternalSensor s(f);
    Nv30ExternalDevice d;
    const bool ok = s.identify(Nv30ExternalKind::Lm90, 0x4c, 0, &d);
    if (ok) CHECK(d.manufacturer == static_cast<uint8_t>(word >> 8));
  }
}

}  // namespace

int main() {
  layouts();
  nv43_sensor();
  g70_sensor();
  no_sensor();
  events();
  probe_order();
  lm90_family();
  other_parts();
  extdev_first();
  failures();
  return nv30test::report("Nv30ThermTest");
}
