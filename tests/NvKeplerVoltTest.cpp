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

// The voltage regulator of docs/Hardware/Nvidia/NVE0Kepler.md 15.2 (NvKeplerVolt) on a BAR0 register model with VBIOS voltage tables
// built from VideoBios.PerfTables' layouts: the mode choice (PWM with the VID_PWM line, a PWM table without it as a mismatch, GPIO
// VID otherwise), GPIO VID set and get through the GK104 line registers (0x00d610 + line * 4, latch 0x00d604) with an entry map and a
// ranged map, VIDs limited to the bits that have a GPIO, the PWM divider and duty and their read-back, every refusal writing nothing,
// and lost devices. nvk_volt_config's refusal without a table is checked on the synthetic Kepler image.
#include "DmaArena.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVolt.hpp"

using namespace hardware::nv_kepler;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;
namespace vb = hardware::nv_vbios;

namespace {

constexpr uint32_t kTable = 0x200;

vb::NvVbiosRom open(const VbiosBuilder& b) {
  vb::NvVbiosRom rom;
  CHECK(rom.open(b.view()) == vb::NvVbiosRomStatus::Ok);
  return rom;
}

VbiosBuilder image() {
  VbiosBuilder b(0x1000);
  b.image(0, 8, 0x00, true);
  return b;
}

vb::NvVbiosGpioEntry line(uint8_t n) {
  vb::NvVbiosGpioEntry e;
  e.line = n;
  e.function = 0x04;
  e.log[0] = 0x0;   // output, driven low
  e.log[1] = 0x1;   // output, driven high
  return e;
}

// Version 0x30: 0.8, 0.9, 1.0, 1.1 V at VIDs 0 - 3 (byte +1 holds VID << 2), mask 0x3.
VbiosBuilder entry_table() {
  VbiosBuilder b = image();
  b.bytes(kTable, {0x30, 5, 2, 4, 0x3});
  const uint8_t volts[4] = {80, 90, 100, 110};
  for (uint8_t i = 0; i < 4; ++i) b.bytes(kTable + 5 + 2 * i, {volts[i], static_cast<uint8_t>(i << 2)});
  return b;
}

NvKeplerVoltConfig gpio_config(const vb::NvVbiosRom& rom, bool bit1 = true) {
  NvKeplerVoltConfig c;
  c.rom = &rom;
  CHECK(vb::parse_voltage_table(rom, kTable, &c.table) == vb::NvVbiosTableStatus::Ok);
  c.vid_present[0] = true;
  c.vid[0] = line(3);
  c.vid_present[1] = bit1;
  c.vid[1] = line(5);
  return c;
}

void gpio_mode() {
  const VbiosBuilder b = entry_table();
  const vb::NvVbiosRom rom = open(b);
  {
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    NvKeplerVolt volt(m, gpio_config(rom));
    CHECK(volt.mode() == NvKeplerVoltMode::Gpio && !volt.mismatch() && volt.usable_vid_mask() == 0x3 && volt.can_set());
    // 0.95 V: the smallest at or above is 1.0 V, VID 2: line 3 low (0x2000: output, 0), line 5 high (0x3000), each latched.
    uint32_t actual = 0;
    CHECK(volt.set(950000, &actual) == NvKeplerStatus::Ok && actual == 1000000);
    CHECK((m.peek(0x00d610 + 3 * 4) & 0x3000) == 0x2000 && (m.peek(0x00d610 + 5 * 4) & 0x3000) == 0x3000);
    CHECK(m.writes_to(0x00d604).size() == 2);
    // Above the top of the map: refused, nothing written.
    m.clear_log();
    CHECK(volt.set(1200000) == NvKeplerStatus::BadArgument && m.writes().empty());
    // Reading: the lines sense bit 14; line 3 high, line 5 low = VID 1 = 0.9 V. Nothing is driven.
    m.poke(0x00d610 + 3 * 4, 0x4000);
    m.poke(0x00d610 + 5 * 4, 0x0000);
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvKeplerStatus::Ok && uv == 900000 && m.writes().empty());
    m.set_dead(true);
    CHECK(volt.get(&uv) == NvKeplerStatus::DeviceLost);
  }
  {
    // Only VID bit 0 has a GPIO: VIDs 0 and 1 only; 0.85 V -> VID 1 (0.9 V); 0.95 V cannot be reached.
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    NvKeplerVolt volt(m, gpio_config(rom, false));
    CHECK(volt.usable_vid_mask() == 0x1);
    uint32_t actual = 0;
    CHECK(volt.set(850000, &actual) == NvKeplerStatus::Ok && actual == 900000 && (m.peek(0x00d610 + 3 * 4) & 0x3000) == 0x3000);
    CHECK(m.writes_to(0x00d610 + 5 * 4).empty());
    CHECK(volt.set(950000) == NvKeplerStatus::BadArgument);
  }
  {
    // A VID GPIO on a line the GK104 block does not have: refused before any line is driven.
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    NvKeplerVoltConfig c = gpio_config(rom);
    c.vid[1] = line(200);
    NvKeplerVolt volt(m, c);
    CHECK(volt.set(1000000) == NvKeplerStatus::BadState && m.writes().empty());
  }
  {
    // A sensed VID the map does not list (the map has VIDs 0 - 2 only).
    VbiosBuilder short_map = entry_table();
    short_map.u8(kTable + 3, 3);
    const vb::NvVbiosRom r = open(short_map);
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    NvKeplerVolt volt(m, gpio_config(r));
    m.poke(0x00d610 + 3 * 4, 0x4000);
    m.poke(0x00d610 + 5 * 4, 0x4000);
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvKeplerStatus::BadState);
  }
  {
    // A ranged table (0x40): base 0.6 V, step 12.5 mV, mask 0x3f; VID 7 -> 0.6875 V.
    VbiosBuilder ranged = image();
    ranged.bytes(kTable, {0x40, 0x0c, 0, 0});
    ranged.u32(kTable + 4, 600000);
    ranged.u16(kTable + 8, 12500);
    ranged.u8(kTable + 0x0b, 0x3f);
    const vb::NvVbiosRom r = open(ranged);
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    NvKeplerVoltConfig c = gpio_config(r);
    c.vid_present[2] = true;
    c.vid[2] = line(7);
    NvKeplerVolt volt(m, c);
    CHECK(volt.usable_vid_mask() == 0x7);
    m.poke(0x00d610 + 3 * 4, 0x4000);
    m.poke(0x00d610 + 5 * 4, 0x4000);
    m.poke(0x00d610 + 7 * 4, 0x4000);
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvKeplerStatus::Ok && uv == 687500);
    uint32_t actual = 0;
    CHECK(volt.set(630000, &actual) == NvKeplerStatus::Ok && actual == 637500);   // VID 3
    CHECK((m.peek(0x00d610 + 7 * 4) & 0x3000) == 0x2000 && (m.peek(0x00d610 + 3 * 4) & 0x3000) == 0x3000);
  }
}

// Version 0x50 PWM: 27648 Hz (divider 1000), base 0.6 V, range 0.6 V.
VbiosBuilder pwm_table() {
  VbiosBuilder b = image();
  b.bytes(kTable, {0x50, 0x1a, 0, 0, 0x1});
  b.u32(kTable + 5, 27648);
  b.u32(kTable + 0x0a, 600000);
  b.u32(kTable + 0x0e, 1200000);
  b.u32(kTable + 0x12, 600000);
  b.u32(kTable + 0x16, 600000);
  return b;
}

void pwm_mode() {
  const VbiosBuilder b = pwm_table();
  const vb::NvVbiosRom rom = open(b);
  NvKeplerVoltConfig c;
  c.rom = &rom;
  CHECK(vb::parse_voltage_table(rom, kTable, &c.table) == vb::NvVbiosTableStatus::Ok && c.table.pwm);
  {
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    c.pwm_gpio = true;
    NvKeplerVolt volt(m, c);
    CHECK(volt.mode() == NvKeplerVoltMode::Pwm && volt.can_set() && !volt.mismatch());
    // duty = ceil((0.9 - 0.6) V * 1000 / 0.6 V) = 500: 0x020340 = 1000, 0x020344 = 0x80000000 | 500.
    CHECK(volt.set(900000) == NvKeplerStatus::Ok);
    CHECK(m.writes_to(0x020340) == (std::vector<uint64_t>{1000}) && m.writes_to(0x020344) == (std::vector<uint64_t>{0x800001f4}));
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvKeplerStatus::Ok && uv == 900000);
    m.clear_log();
    CHECK(volt.set(1300000) == NvKeplerStatus::BadArgument && volt.set(500000) == NvKeplerStatus::BadArgument && m.writes().empty());
    m.set_dead(true);
    CHECK(volt.get(&uv) == NvKeplerStatus::DeviceLost);
  }
  {
    // A PWM table without the VID_PWM line: a mismatch, GPIO mode without a map: nothing can be set or read.
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    c.pwm_gpio = false;
    c.vid_present[0] = true;
    c.vid[0] = line(3);
    NvKeplerVolt volt(m, c);
    CHECK(volt.mode() == NvKeplerVoltMode::Gpio && volt.mismatch() && !volt.can_set());
    uint32_t uv = 0;
    CHECK(volt.set(900000) == NvKeplerStatus::Unsupported && volt.get(&uv) == NvKeplerStatus::Unsupported && m.writes().empty());
  }
  {
    // No table at all: no regulator.
    RegisterModel m("bar0", nvktest::kBar0Bytes);
    NvKeplerVolt volt(m, NvKeplerVoltConfig{});
    uint32_t uv = 0;
    CHECK(volt.mode() == NvKeplerVoltMode::None && volt.set(900000) == NvKeplerStatus::Unsupported &&
          volt.get(&uv) == NvKeplerStatus::Unsupported);
  }
}

void from_vbios() {
  drivertest::DmaArena arena;
  RegisterModel m("bar0", nvktest::kBar0Bytes);
  m.poke(0x000000, 0x0e4000a1);
  m.poke(0x101000, 0x00400000);
  const NvKeplerChip chip = nvktest::chip(0xe4);
  NvKeplerVbios vbios(arena);
  vb::NvVbiosPciIds ids;
  NvKeplerVoltConfig c;
  CHECK(nvk_volt_config(vbios, ids, &c) == NvKeplerStatus::NoFirmware);
  // The synthetic image's BIT 'P' is 8 bytes long: no voltage pointer.
  nvktest::KeplerVbios img;
  NvKeplerVbiosSources sources;
  sources.platform = img.view();
  CHECK(vbios.load(m, chip, 27000, ids, sources) == NvKeplerStatus::Ok);
  CHECK(nvk_volt_config(vbios, ids, &c) == NvKeplerStatus::NoFirmware);
  // With the pointer (token length 0x10, +0x0c) at a table of an unknown version: BadFirmware; at a good table: Ok, no DCB, no VID GPIO.
  nvktest::KeplerVbios with_table;
  with_table.b.u8(nvktest::KeplerVbios::kBit + 12 + 2 * 6 + 2, 0x10);   // the 'P' token's length
  with_table.b.u32(nvktest::KeplerVbios::kPerfToken + 0x0c, 0x780);
  with_table.b.bytes(0x780, {0x99});
  with_table.seal();
  sources.platform = with_table.view();
  CHECK(vbios.load(m, chip, 27000, ids, sources) == NvKeplerStatus::Ok && vbios.perf_pointers().voltage == 0x780);
  CHECK(nvk_volt_config(vbios, ids, &c) == NvKeplerStatus::BadFirmware);
  with_table.b.bytes(0x780, {0x30, 5, 2, 1, 0x1, 80, 0});
  with_table.seal();
  CHECK(vbios.load(m, chip, 27000, ids, sources) == NvKeplerStatus::Ok);
  CHECK(nvk_volt_config(vbios, ids, &c) == NvKeplerStatus::Ok && c.table.version == 0x30 && !c.vid_present[0] && !c.pwm_gpio);
  NvKeplerVolt volt(m, c);
  CHECK(volt.mode() == NvKeplerVoltMode::Gpio && !volt.can_set());
}

}  // namespace

int main() {
  gpio_mode();
  pwm_mode();
  from_vbios();
  return nvktest::report("NvKeplerVoltTest");
}
