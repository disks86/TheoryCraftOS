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

// NvVbiosGpio and NvVbiosI2cBitBang: the GPIO drive, sense and interrupt registers of every generation, the GPIO reset of the 4.0 and
// 4.1 tables, the hot-plug and auxiliary-power functions, and bit-banged I2C over every CCB bus type against tests/FakeNvVbiosI2c.hpp
// (docs/Hardware/Nvidia/VideoBios.md section 6, "GPIO registers", "GPIO reset", "Bit-bang registers"; section 14).
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvVbiosI2c.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosI2c.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvvbiostest::FakeI2cDevice;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBar0 = 0x1000000;

NvVbiosGpioEntry entry(uint8_t line, uint8_t log0, uint8_t log1) {
  NvVbiosGpioEntry e;
  e.line = line;
  e.function = 0x01;
  e.log[0] = log0;
  e.log[1] = log1;
  return e;
}

void test_generations() {
  CHECK(gpio_generation(0x04) == NvVbiosGpioGeneration::None);
  CHECK(gpio_generation(0x11) == NvVbiosGpioGeneration::Nv10);
  CHECK(gpio_generation(0x4e) == NvVbiosGpioGeneration::Nv10);
  CHECK(gpio_generation(0x67) == NvVbiosGpioGeneration::Nv10);
  CHECK(gpio_generation(0x50) == NvVbiosGpioGeneration::Nv50);
  CHECK(gpio_generation(0x92) == NvVbiosGpioGeneration::Nv50);
  CHECK(gpio_generation(0x94) == NvVbiosGpioGeneration::G94);
  CHECK(gpio_generation(0xa3) == NvVbiosGpioGeneration::G94);
  CHECK(gpio_generation(0xc0) == NvVbiosGpioGeneration::G94);
  CHECK(gpio_generation(0xd9) == NvVbiosGpioGeneration::Gf119);
  CHECK(gpio_generation(0xe4) == NvVbiosGpioGeneration::Gk104);
  CHECK(gpio_generation(0x164) == NvVbiosGpioGeneration::Gk104);
  CHECK(gpio_generation(0x172) == NvVbiosGpioGeneration::Ga102);
  CHECK(gpio_generation(0x194) == NvVbiosGpioGeneration::Ga102);
}

void test_nv10() {
  RegisterModel regs("bar0", kBar0);
  regs.define(kGpioNv10Lines01).reset_value(0xffffffff);
  NvVbiosGpio gpio(regs, NvVbiosGpioGeneration::Nv10);
  CHECK(gpio.line_count() == 14 && gpio.interrupt_line_count() == 16);
  // Lines 0 - 1: field mask 0x11 at 16 x line, bit 4 = D, bit 0 = out.
  CHECK(gpio.drive(1, false, false) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(kGpioNv10Lines01) == (0xffffffffu & ~(0x11u << 16)));
  CHECK(gpio.drive(0, true, false) == NvVbiosGpioStatus::Ok);
  CHECK((regs.peek(kGpioNv10Lines01) & 0x11) == 0x10);
  // Lines 2 - 9: 0x60081c at 4 x (line - 2), bit 1 = D.
  CHECK(gpio.drive(5, true, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(kGpioNv10Lines29) == 0x3u << 12);
  // Lines 10 - 13: 0x600850.
  CHECK(gpio.drive(12, false, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(kGpioNv10Lines1013) == 0x1u << 8);
  CHECK(gpio.drive(14, false, true) == NvVbiosGpioStatus::BadLine);
  bool level = true;
  regs.poke(kGpioNv10Lines01, 0x100u << 16);
  CHECK(gpio.sense(1, &level) == NvVbiosGpioStatus::Ok && level);
  CHECK(gpio.sense(0, &level) == NvVbiosGpioStatus::Ok && !level);
  regs.poke(kGpioNv10Lines29, 0x4u << 8);
  CHECK(gpio.sense(4, &level) == NvVbiosGpioStatus::Ok && level);
  CHECK(gpio.sense(5, &level) == NvVbiosGpioStatus::Ok && !level);
  CHECK(gpio.sense(14, &level) == NvVbiosGpioStatus::BadLine);
  // Interrupts: one bank, 16 lines.
  CHECK(gpio.set_interrupt(3, true, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(kGpioNv10IrqEnable) == 0x00080008);
  CHECK(gpio.set_interrupt(16, true, false) == NvVbiosGpioStatus::BadLine);
  // No GPIO reset form for NV10.
  NvVbiosGpioEntry e = entry(2, 0, 1);
  CHECK(gpio.reset_entry(0x30, e) == NvVbiosGpioStatus::Unsupported);
  NvVbiosGpio none(regs, NvVbiosGpioGeneration::None);
  CHECK(none.drive(0, false, true) == NvVbiosGpioStatus::Unsupported);
  CHECK(none.set_interrupt(0, true, true) == NvVbiosGpioStatus::Unsupported);
}

void test_nv50() {
  RegisterModel regs("bar0", kBar0);
  NvVbiosGpio gpio(regs, NvVbiosGpioGeneration::Nv50);
  // Lines 8 - 15: 0xe108, 4 bits per line, bit 1 = !D (output enable), bit 0 = out.
  CHECK(gpio.drive(9, false, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0xe108) == 0x30);
  CHECK(gpio.drive(20, true, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0xe280) == 0x1u << 16);
  CHECK(gpio.drive(31, false, false) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0xe284) == 0x2u << 28);
  CHECK(gpio.drive(32, false, false) == NvVbiosGpioStatus::BadLine);
  regs.poke(0xe104, 0x4u << 12);
  bool level = false;
  CHECK(gpio.sense(3, &level) == NvVbiosGpioStatus::Ok && level);
  // A function's logical state: log[1] & 1 = 1 means "on" is a high level.
  NvVbiosGpioEntry e = entry(3, 0, 1);
  bool state = false;
  CHECK(gpio.get(e, &state) == NvVbiosGpioStatus::Ok && state);
  e.log[1] = 0;
  CHECK(gpio.get(e, &state) == NvVbiosGpioStatus::Ok && !state);
  CHECK(gpio.set(entry(10, 0x02, 0x01), false) == NvVbiosGpioStatus::Ok);   // log[0] = input: OE bit clear
  CHECK((regs.peek(0xe108) & 0x300) == 0x000);
  CHECK(gpio.set(entry(10, 0x02, 0x01), true) == NvVbiosGpioStatus::Ok);
  CHECK((regs.peek(0xe108) & 0x300) == 0x300);
  // Interrupts: NV50 has 16.
  CHECK(gpio.interrupt_line_count() == 16);
  CHECK(gpio.set_interrupt(3, true, false) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(kGpioNv50IrqEnable) == 0x8);
  CHECK(gpio.set_interrupt(20, true, true) == NvVbiosGpioStatus::BadLine);
  regs.poke(kGpioNv50IrqStatus, 0x00090008);
  uint32_t high = 0, low = 0;
  gpio.acknowledge(&high, &low);
  CHECK(high == 0x8 && low == 0);
  CHECK(regs.writes_to(kGpioNv50IrqStatus).size() == 1 && regs.writes_to(kGpioNv50IrqStatus)[0] == 0x00090008);
  CHECK(regs.read_count(kGpioG94IrqStatusHigh) == 0);
  // GPIO reset, GPIO 4.0 form: drive the default state, then mask 0x00010001 << (line & 15) in 0xe100 / 0xe28c.
  RegisterModel r2("bar0", kBar0);
  NvVbiosGpio g2(r2, NvVbiosGpioGeneration::Nv50);
  NvVbiosGpioEntry reset = entry(18, 0x00, 0x00);
  reset.default_state = true;
  reset.unk0 = 1;
  reset.unk1 = 1;
  r2.poke(0xe28c, 0xffffffff);
  CHECK(g2.reset_entry(0x40, reset) == NvVbiosGpioStatus::Ok);
  CHECK(r2.wrote_in_order({{0xe280, 0x2u << 8}, {0xe28c, 0xffffffff}}));
  RegisterModel r3("bar0", kBar0);
  NvVbiosGpio g3(r3, NvVbiosGpioGeneration::Nv50);
  reset.line = 2;
  reset.unk0 = 1;
  reset.unk1 = 0;
  CHECK(g3.reset_entry(0x40, reset) == NvVbiosGpioStatus::Ok);
  CHECK(r3.peek(0xe100) == 0x4);
  reset.function = kGpioUnused;
  CHECK(g3.reset_entry(0x40, reset) == NvVbiosGpioStatus::Ok);
  CHECK(r3.write_count() == 2);
  CHECK(g3.reset_entry(0x41, entry(2, 0, 1)) == NvVbiosGpioStatus::Unsupported);
}

void test_g94_gk104_ga102() {
  RegisterModel regs("bar0", kBar0);
  NvVbiosGpio g94(regs, NvVbiosGpioGeneration::G94);
  CHECK(g94.interrupt_line_count() == 32);
  CHECK(g94.set_interrupt(20, true, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(kGpioG94IrqEnableHigh) == 0x00100010);
  regs.poke(kGpioNv50IrqEnable, 0xffffffff);
  regs.poke(kGpioNv50IrqStatus, 0x00010000);
  regs.poke(kGpioG94IrqStatusHigh, 0x00000010);
  uint32_t high = 0, low = 0;
  g94.acknowledge(&high, &low);
  CHECK(high == (0x10u << 16) && low == 0x1);

  NvVbiosGpio gf(regs, NvVbiosGpioGeneration::Gf119);
  regs.clear_log();
  CHECK(gf.drive(3, false, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.wrote_in_order({{0xd61c, 0x3000}, {kGpioGf119Latch, 0x1}}));
  CHECK(gf.drive(3, true, false) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0xd61c) == 0x0000);
  regs.poke(0xd61c, 0x4000);
  bool level = false;
  CHECK(gf.sense(3, &level) == NvVbiosGpioStatus::Ok && level);
  CHECK(gf.set_interrupt(17, false, true) == NvVbiosGpioStatus::Ok);   // GF119: G94 interrupt registers
  CHECK((regs.peek(kGpioG94IrqEnableHigh) & 0x00020002) == 0x00020000);

  NvVbiosGpio gk(regs, NvVbiosGpioGeneration::Gk104);
  CHECK(gk.set_interrupt(17, true, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0xdc88) == 0x00020002);
  CHECK(gk.set_interrupt(2, true, false) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0xdc08) == 0x4);
  regs.poke(0xdc00, 0x00040004);
  gk.acknowledge(&high, &low);
  CHECK(high == 0x4 && low == 0);
  CHECK(regs.writes_to(0xdc00).back() == 0x00040004);

  NvVbiosGpio ga(regs, NvVbiosGpioGeneration::Ga102);
  CHECK(ga.drive(5, false, true) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0x021214) == 0x3000);
  CHECK(ga.set_interrupt(16, true, false) == NvVbiosGpioStatus::Ok);
  CHECK(regs.peek(0x021654) == 0x1);
  CHECK(ga.set_interrupt(32, true, false) == NvVbiosGpioStatus::BadLine);

  // GPIO 4.1 reset: drive, latch, the line's low byte = output select, input select (unk1 - 1) routed to the line.
  RegisterModel r2("bar0", kBar0);
  NvVbiosGpio g2(r2, NvVbiosGpioGeneration::Gf119);
  NvVbiosGpioEntry e = entry(4, 0x02, 0x01);
  e.default_state = false;
  e.unk0 = 0x40;
  e.unk1 = 3;
  CHECK(g2.reset_entry(0x41, e) == NvVbiosGpioStatus::Ok);
  CHECK(r2.wrote_exactly({{0xd620, 0x0000}, {kGpioGf119Latch, 1}, {0xd620, 0x40}, {0xd748, 0x04}}));
  CHECK(g2.reset_entry(0x40, e) == NvVbiosGpioStatus::Unsupported);
  e.line = 40;
  CHECK(g2.reset_entry(0x41, e) == NvVbiosGpioStatus::BadLine);
  RegisterModel r3("bar0", kBar0);
  NvVbiosGpio g3(r3, NvVbiosGpioGeneration::Ga102);
  e.line = 1;
  e.unk1 = 0;
  CHECK(g3.reset_entry(0x41, e) == NvVbiosGpioStatus::Ok);
  CHECK(r3.peek(0x021204) == 0x40 && r3.writes_to(0xd740).empty());

  // A device that answers all-ones: sense works, nothing breaks.
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  NvVbiosGpio gd(dead, NvVbiosGpioGeneration::Gk104);
  CHECK(gd.sense(0, &level) == NvVbiosGpioStatus::Ok && level);
  gd.acknowledge(&high, &low);
  CHECK(high == 0xffffffff && low == 0xffffffff);
}

// A DCB 4.0 image with a GPIO 4.1 table: reset of the whole table, hot-plug lines and the auxiliary-power check.
void test_table_functions() {
  VbiosBuilder b(0x2000);
  b.image(0, 16, kImageTypePcAt, true);
  b.u16(0x36, 0x400);
  b.bytes(0x400, {0x40, 0x10, 0, 8, 0, 0});
  b.u32(0x406, kDcbSignature);
  b.u16(0x40a, 0x600);
  b.bytes(0x600, {0x41, 6, 4, 5, 0, 0});
  auto put = [&](size_t at, uint32_t raw, uint8_t extra) {
    b.u32(at, raw);
    b.u8(at + 4, extra);
  };
  put(0x606, 2 | 0x4c << 8, 0x40);                   // power alert on line 2: "on" = high
  put(0x60b, 3 | 0x79 << 8, 0x40);                   // external power low on line 3
  put(0x610, 5 | 0x08 << 8 | 0x80 | 0x07 << 16, 0x40);   // hot-plug B on line 5, default on, output select 7
  put(0x615, 0xff00, 0);
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  NvVbiosDcbHeader dcb;
  CHECK(parse_dcb_header(rom, 0xe4, true, nullptr, &dcb) == NvVbiosTableStatus::Ok);
  NvVbiosGpioTable table;
  CHECK(parse_gpio_table(rom, dcb, &table) == NvVbiosTableStatus::Ok);
  NvVbiosPciIds ids;
  RegisterModel regs("bar0", kBar0);
  NvVbiosGpio gpio(regs, NvVbiosGpioGeneration::Gk104);
  bool missing = true;
  CHECK(check_auxiliary_power(rom, dcb, table, ids, gpio, &missing) == NvVbiosGpioStatus::Ok && !missing);
  regs.poke(0xd61c, 0x4000);   // line 3 high: external power low asserted
  CHECK(check_auxiliary_power(rom, dcb, table, ids, gpio, &missing) == NvVbiosGpioStatus::Ok && missing);

  NvVbiosConnector connector;
  connector.hotplug = 0x02;
  connector.hotplug_function = hotplug_gpio_function(connector.hotplug);
  NvVbiosGpioEntry hp;
  CHECK(connector_hotplug_line(rom, dcb, table, ids, connector, &hp) == NvVbiosGpioStatus::Ok && hp.line == 5);
  connector.hotplug = 0x01;
  connector.hotplug_function = hotplug_gpio_function(connector.hotplug);
  CHECK(connector_hotplug_line(rom, dcb, table, ids, connector, &hp) == NvVbiosGpioStatus::Absent);
  connector.hotplug_function = 0;
  CHECK(connector_hotplug_line(rom, dcb, table, ids, connector, &hp) == NvVbiosGpioStatus::Absent);

  regs.clear_log();
  CHECK(gpio.reset(rom, table) == NvVbiosGpioStatus::Ok);
  // Three used entries: each drives (one write + latch) and sets its output select; none has an input select.
  CHECK(regs.writes_to(kGpioGf119Latch).size() == 3);
  CHECK((regs.peek(0xd624) & 0x30ff) == 0x3007);   // line 5: default "on" (log 1 = out 1, output), select 7

  // No power functions at all: Absent.
  b.u32(0x606, 0xff00);
  b.u32(0x60b, 0xff00);
  NvVbiosRom rom2;
  CHECK(rom2.open(b.view()) == NvVbiosRomStatus::Ok);
  CHECK(check_auxiliary_power(rom2, dcb, table, ids, gpio, &missing) == NvVbiosGpioStatus::Absent && !missing);
  // A truncated table.
  NvVbiosRom cut;
  CHECK(cut.open(ConstByteView(b.rom.data(), 0x60d)) == NvVbiosRomStatus::Ok);
  CHECK(gpio.reset(cut, table) == NvVbiosGpioStatus::Truncated);
}

// --- I2C ---------------------------------------------------------------------------------------------------------------------------------

NvVbiosCcbEntry ccb(NvVbiosCcbType type, uint8_t port) {
  NvVbiosCcbEntry e;
  e.type = type;
  e.port = port;
  return e;
}

void exercise_bus(NvVbiosI2cBitBang& bus, FakeI2cDevice& device) {
  uint8_t out[4] = {};
  const uint8_t pointer[1] = {0x10};
  CHECK(bus.write_read(0x50, ConstByteView(pointer, 1), ByteView(out, 4)) == NvVbiosI2cStatus::Ok);
  CHECK(out[0] == 0x10 && out[1] == 0x11 && out[2] == 0x12 && out[3] == 0x13);
  const uint8_t data[3] = {0x20, 0xaa, 0xbb};
  CHECK(bus.write(0x50, ConstByteView(data, 3)) == NvVbiosI2cStatus::Ok);
  CHECK(device.memory[0x20] == 0xaa && device.memory[0x21] == 0xbb);
  CHECK(bus.write_read(0x50, ConstByteView(data, 1), ByteView(out, 2)) == NvVbiosI2cStatus::Ok);
  CHECK(out[0] == 0xaa && out[1] == 0xbb);
  CHECK(bus.read(0x50, ByteView(out, 1)) == NvVbiosI2cStatus::Ok && out[0] == 0x22);   // continues after the last read
  // Nobody at 0x51: NACK, and the bus is left idle with a stop.
  const uint32_t stops = device.stops;
  CHECK(bus.write_read(0x51, ConstByteView(pointer, 1), ByteView(out, 1)) == NvVbiosI2cStatus::Nack);
  CHECK(device.stops == stops + 1 && device.idle());
  CHECK(bus.write(0x51, ConstByteView()) == NvVbiosI2cStatus::Nack);
  CHECK(bus.write(0x50, ConstByteView()) == NvVbiosI2cStatus::Ok);   // address-only probe
}

void test_i2c_nv50_gf119() {
  RegisterModel regs("bar0", kBar0);
  FakeDriverTime time;
  FakeI2cDevice device(0x50);
  nvvbiostest::wire_nv50_port(regs, kI2cNv50Ports[3], device);
  NvVbiosI2cBitBang bus(regs, time, NvVbiosGpioGeneration::Nv50);
  CHECK(bus.attach(ccb(NvVbiosCcbType::NvioBitBang, 3)) == NvVbiosI2cStatus::Ok);
  CHECK(regs.writes_to(kI2cNv50Ports[3]).front() == 0x7);
  exercise_bus(bus, device);
  // Every write keeps bit 2 (the shadow is written whole).
  for (uint64_t v : regs.writes_to(kI2cNv50Ports[3])) CHECK((v & 0x4) != 0);
  // Timing: every SCL release is followed by at least the 1 us rise wait.
  CHECK(time.total_delay_us() > 0);

  // Clock stretching that ends: the transfer waits and succeeds.
  device.stretch_reads = 100;
  uint8_t out[1] = {};
  const uint8_t pointer[1] = {0x05};
  const uint64_t before = time.total_delay_us();
  CHECK(bus.write_read(0x50, ConstByteView(pointer, 1), ByteView(out, 1)) == NvVbiosI2cStatus::Ok && out[0] == 0x05);
  CHECK(time.total_delay_us() - before >= 100);
  // Stretching for ever: a timeout after 2.2 ms.
  device.stretch_forever = true;
  const uint64_t t0 = time.total_delay_us();
  CHECK(bus.write(0x50, ConstByteView(pointer, 1)) == NvVbiosI2cStatus::Timeout);
  CHECK(time.total_delay_us() - t0 >= kI2cStretchTimeoutUs);
  device.stretch_forever = false;
  // SDA held low by a device: busy.
  device.hold_sda_low = true;
  CHECK(bus.write(0x50, ConstByteView(pointer, 1)) == NvVbiosI2cStatus::Busy);
  device.hold_sda_low = false;
  CHECK(bus.write(0x50, ConstByteView(pointer, 1)) == NvVbiosI2cStatus::Ok);

  // Port numbers beyond the ten NV50 ports, AUX and PMGR entries, and NV10 generations have no bit-bang NVIO bus.
  CHECK(bus.attach(ccb(NvVbiosCcbType::NvioBitBang, 10)) == NvVbiosI2cStatus::Unsupported);
  CHECK(bus.write(0x50, ConstByteView(pointer, 1)) == NvVbiosI2cStatus::Unsupported);
  CHECK(bus.attach(ccb(NvVbiosCcbType::NvioAux, 0)) == NvVbiosI2cStatus::Unsupported);
  CHECK(bus.attach(ccb(NvVbiosCcbType::Pmgr, 0)) == NvVbiosI2cStatus::Unsupported);
  CHECK(bus.attach(ccb(NvVbiosCcbType::Unused, 0)) == NvVbiosI2cStatus::Unsupported);
  NvVbiosI2cBitBang old(regs, time, NvVbiosGpioGeneration::Nv10);
  CHECK(old.attach(ccb(NvVbiosCcbType::NvioBitBang, 0)) == NvVbiosI2cStatus::Unsupported);

  RegisterModel r2("bar0", kBar0);
  FakeI2cDevice d2(0x50);
  nvvbiostest::wire_gf119_port(r2, kI2cGf119Port + 2 * kI2cGf119PortStride, d2);
  NvVbiosI2cBitBang gf(r2, time, NvVbiosGpioGeneration::Gk104);
  CHECK(gf.attach(ccb(NvVbiosCcbType::NvioBitBang, 2)) == NvVbiosI2cStatus::Ok);
  CHECK(r2.writes_to(0xd054).front() == 0x7);
  exercise_bus(gf, d2);
  CHECK(regs.violations().empty() && r2.violations().empty());
}

void test_i2c_nv4e_nv04() {
  RegisterModel regs("bar0", kBar0);
  FakeDriverTime time;
  FakeI2cDevice device(0x50);
  nvvbiostest::wire_nv4e(regs, 0x600800 + 0x50, device);
  NvVbiosCcbEntry e = ccb(NvVbiosCcbType::Nv4eBitBang, 0);
  e.nv4e_offset = 0x51;
  NvVbiosI2cBitBang bus(regs, time, NvVbiosGpioGeneration::Nv10);
  CHECK(bus.attach(e) == NvVbiosI2cStatus::Unsupported);   // a 32-bit register must be aligned
  e.nv4e_offset = 0x50;
  CHECK(bus.attach(e) == NvVbiosI2cStatus::Ok);
  exercise_bus(bus, device);
  // The NV4E drive values: bit 0 always set, SCL = 0x21 / 0x01 under mask 0x2f, SDA = 0x11 / 0x01 under 0x1f.
  CHECK(!regs.writes_to(0x600850).empty());
  for (uint64_t v : regs.writes_to(0x600850)) CHECK((v & 0x01) != 0);
  CHECK(regs.violations().empty());

  RegisterModel r2("bar0", kBar0);
  FakeI2cDevice d2(0x50);
  nvvbiostest::Nv04Crtc crtc;
  crtc.drive = 0x3f;
  crtc.sense = 0x3e;
  nvvbiostest::wire_nv04(r2, crtc, d2);
  NvVbiosCcbEntry n = ccb(NvVbiosCcbType::Nv04BitBang, 0);
  n.drive = 0x3f;
  n.sense = 0x3e;
  NvVbiosI2cBitBang nv04(r2, time, NvVbiosGpioGeneration::None);
  CHECK(nv04.attach(n) == NvVbiosI2cStatus::Ok);
  exercise_bus(nv04, d2);
  CHECK(crtc.drive_writes > 0 && crtc.bit0_always_set);
  CHECK(r2.violations().empty());
}

}  // namespace

int main() {
  test_generations();
  test_nv10();
  test_nv50();
  test_g94_gk104_ga102();
  test_table_functions();
  test_i2c_nv50_gf119();
  test_i2c_nv4e_nv04();
  if (g_failed) {
    printf("NvVbiosGpioTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosGpioTest: all passed\n");
  return 0;
}
