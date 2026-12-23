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

// NvFermiVolt against a G94-style GPIO register model that reflects driven levels, with a VBIOS voltage table built in a fake image:
// the VID lines from the GPIO entries, the usable mask, setting and reading a VID bit by bit, the VID choice for a request, ranged
// tables, a VID the table does not list, missing lines, a PWM table and a line the GPIO generation refuses; the GF119 line form.
#include "FakeNvFermiCheck.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVolt.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;
namespace vb = hardware::nv_vbios;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
constexpr uint32_t kVoltage = 0x1200;

// The G94 drive registers: an output nibble (bit 1 set) reads its driven level back in bit 2.
void reflect(RegisterModel& b, uint32_t reg) {
  b.define(reg).on_write([&b, reg](uint64_t v) {
    uint32_t value = static_cast<uint32_t>(v);
    for (uint32_t n = 0; n < 8; ++n) {
      const uint32_t nibble = (value >> (4 * n)) & 0xf;
      if (nibble & 2) value = (value & ~(4u << (4 * n))) | ((nibble & 1) << (4 * n + 2));
    }
    b.poke(reg, value);
  });
}

vb::NvVbiosGpioEntry entry(uint8_t function, uint8_t line) {
  vb::NvVbiosGpioEntry e;
  e.function = function;
  e.line = line;
  e.log[0] = 0;   // output, low
  e.log[1] = 1;   // output, high
  return e;
}

struct Board {
  VbiosBuilder b{0x2000};
  vb::NvVbiosRom rom;
  vb::NvVbiosVoltageTable table;
  Board() {
    b.image(0, 0x10, vb::kImageTypePcAt, true);
    // Version 0x20, 4 entries of 2 bytes, VID mask 0x03: 0.90, 0.95, 1.00, 1.10 V for VIDs 0-3.
    b.bytes(kVoltage, {0x20, 6, 4, 2, 0, 0x03});
    b.bytes(kVoltage + 6, {90, 0, 95, 1, 100, 2, 110, 3});
    CHECK(rom.open(b.view()) == vb::NvVbiosRomStatus::Ok);
    CHECK(vb::parse_voltage_table(rom, kVoltage, &table) == vb::NvVbiosTableStatus::Ok);
  }
};

void lines_and_mask() {
  const vb::NvVbiosGpioEntry entries[] = {entry(0xff, 0), entry(vb::kGpioVid[0], 3), entry(vb::kGpioVid[0], 7), entry(vb::kGpioVid[1], 9),
                                          entry(vb::kGpioVid[3], 11)};
  const NvFermiVidLines lines = nvf_volt_lines(entries);
  CHECK(lines.present[0] && lines.entry[0].line == 3 && lines.present[1] && lines.entry[1].line == 9);
  CHECK(!lines.present[2] && lines.present[3] && !lines.present[4]);
  Board board;
  CHECK(nvf_volt_usable_mask(board.table, lines) == 0x03);   // VID3's GPIO is outside the table's mask
}

void set_and_get() {
  Board board;
  RegisterModel bar0("bar0", kBar0);
  reflect(bar0, 0x00e104);
  reflect(bar0, 0x00e108);
  vb::NvVbiosGpio gpio(bar0, vb::NvVbiosGpioGeneration::G94);
  const vb::NvVbiosGpioEntry entries[] = {entry(vb::kGpioVid[0], 3), entry(vb::kGpioVid[1], 9), entry(vb::kGpioVid[3], 11)};
  const NvFermiVidLines lines = nvf_volt_lines(entries);

  uint8_t vid = 0;
  uint32_t uv = 0;
  CHECK(nvf_volt_set(board.rom, board.table, gpio, lines, 960000, &vid, &uv) == NvFermiStatus::Ok && vid == 2 && uv == 1000000);
  CHECK(((bar0.peek(0x00e104) >> 12) & 3) == 2);   // line 3 (VID0): output, low
  CHECK(((bar0.peek(0x00e108) >> 4) & 3) == 3);    // line 9 (VID1): output, high
  CHECK(bar0.writes_to(0x00e108).size() == 1 && ((bar0.peek(0x00e108) >> 12) & 3) == 0);   // line 11 (VID3) untouched
  CHECK(nvf_volt_get(board.rom, board.table, gpio, lines, &uv) == NvFermiStatus::Ok && uv == 1000000);
  CHECK(nvf_volt_get_vid(gpio, board.table, lines, &vid) == NvFermiStatus::Ok && vid == 2);
  CHECK(nvf_volt_set(board.rom, board.table, gpio, lines, 1050000, &vid, &uv) == NvFermiStatus::Ok && vid == 3 && uv == 1100000);
  CHECK(nvf_volt_get(board.rom, board.table, gpio, lines, &uv) == NvFermiStatus::Ok && uv == 1100000);
  CHECK(nvf_volt_set(board.rom, board.table, gpio, lines, 0, &vid, &uv) == NvFermiStatus::Ok && vid == 0 && uv == 900000);
  // Above the table's top voltage: nothing driven.
  bar0.clear_log();
  CHECK(nvf_volt_set(board.rom, board.table, gpio, lines, 1200000, &vid, &uv) == NvFermiStatus::BadArgument && bar0.write_count() == 0);
  // A VID outside the usable mask.
  CHECK(nvf_volt_set_vid(gpio, board.table, lines, 4) == NvFermiStatus::BadArgument && bar0.write_count() == 0);

  // Only VID0 has a GPIO: VIDs 0 and 1 only.
  const vb::NvVbiosGpioEntry only0[] = {entry(vb::kGpioVid[0], 3)};
  const NvFermiVidLines l0 = nvf_volt_lines(only0);
  CHECK(nvf_volt_set(board.rom, board.table, gpio, l0, 960000, &vid, &uv) == NvFermiStatus::BadArgument);
  CHECK(nvf_volt_set(board.rom, board.table, gpio, l0, 920000, &vid, &uv) == NvFermiStatus::Ok && vid == 1 && uv == 950000);
  // No VID lines, or a PWM table: Unsupported.
  const NvFermiVidLines none;
  CHECK(nvf_volt_set(board.rom, board.table, gpio, none, 900000, &vid, &uv) == NvFermiStatus::Unsupported);
  CHECK(nvf_volt_get(board.rom, board.table, gpio, none, &uv) == NvFermiStatus::Unsupported);
  vb::NvVbiosVoltageTable pwm = board.table;
  pwm.pwm = true;
  CHECK(nvf_volt_set(board.rom, pwm, gpio, lines, 900000, &vid, &uv) == NvFermiStatus::Unsupported);
  CHECK(nvf_volt_of_vid(board.rom, pwm, 0, &uv) == NvFermiStatus::Unsupported);
  // A line the generation does not have.
  const vb::NvVbiosGpioEntry bad[] = {entry(vb::kGpioVid[0], 40), entry(vb::kGpioVid[1], 9)};
  CHECK(nvf_volt_set_vid(gpio, board.table, nvf_volt_lines(bad), 3) == NvFermiStatus::DeviceError);
  uint8_t got = 0;
  CHECK(nvf_volt_get_vid(gpio, board.table, nvf_volt_lines(bad), &got) == NvFermiStatus::DeviceError);
}

void vid_voltages() {
  Board board;
  uint32_t uv = 0;
  CHECK(nvf_volt_of_vid(board.rom, board.table, 1, &uv) == NvFermiStatus::Ok && uv == 950000);
  CHECK(nvf_volt_of_vid(board.rom, board.table, 7, &uv) == NvFermiStatus::DeviceError && uv == 0);
  // Ranged: base + vid * step within the mask.
  vb::NvVbiosVoltageTable ranged;
  ranged.ranged = true;
  ranged.base_uv = 600000;
  ranged.step_uv = 12500;
  ranged.vid_mask = 0x3f;
  CHECK(nvf_volt_of_vid(board.rom, ranged, 4, &uv) == NvFermiStatus::Ok && uv == 650000);
  CHECK(nvf_volt_of_vid(board.rom, ranged, 0x40, &uv) == NvFermiStatus::DeviceError);
  ranged.step_uv = -200000;
  CHECK(nvf_volt_of_vid(board.rom, ranged, 4, &uv) == NvFermiStatus::DeviceError);
  // A truncated table.
  vb::NvVbiosVoltageTable cut = board.table;
  cut.table = 0x1ffc;
  CHECK(nvf_volt_of_vid(board.rom, cut, 1, &uv) == NvFermiStatus::DeviceError);
}

void gf119_lines() {
  Board board;
  RegisterModel bar0("bar0", kBar0);
  vb::NvVbiosGpio gpio(bar0, vb::NvVbiosGpioGeneration::Gf119);
  const vb::NvVbiosGpioEntry entries[] = {entry(vb::kGpioVid[0], 3), entry(vb::kGpioVid[1], 9)};
  const NvFermiVidLines lines = nvf_volt_lines(entries);
  CHECK(nvf_volt_set_vid(gpio, board.table, lines, 1) == NvFermiStatus::Ok);
  CHECK((bar0.peek(0x00d610 + 3 * 4) & 0x3000) == 0x3000 && (bar0.peek(0x00d610 + 9 * 4) & 0x3000) == 0x2000);
  CHECK(bar0.writes_to(0x00d604).size() == 2);   // the latch after each line
  bar0.poke(0x00d610 + 3 * 4, 0x4000);
  bar0.poke(0x00d610 + 9 * 4, 0x4000);
  uint8_t vid = 0;
  CHECK(nvf_volt_get_vid(gpio, board.table, lines, &vid) == NvFermiStatus::Ok && vid == 3);
}

}  // namespace

int main() {
  lines_and_mask();
  set_and_get();
  vid_voltages();
  gf119_lines();
  return nvfermitest::report("NvFermiVoltTest");
}
