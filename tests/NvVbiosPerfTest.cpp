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

// NvVbiosPerf and NvVbiosPower: the BIT 'P' pointers and every table of docs/Hardware/Nvidia/VideoBios.PerfTables.md sections 1 - 12,
// with the voltage, fan and P0260 register writes checked against tests/RegisterModel.hpp. The values below are worked out from the
// document's formulas by hand; every table is also parsed after every truncation and every single-bit flip.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

using namespace hardware::nv_vbios;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPerf = 0x1000, kVoltage = 0x1200, kVmap = 0x1300, kThermal = 0x1400, kFan = 0x1500, kCstep = 0x1600, kBoost = 0x1700,
                   kVpstate = 0x1800, kBudget = 0x1900, kIcc = 0x1a00, kP0260 = 0x1b00, kRammap = 0x1c00, kTiming = 0x1d00;

// One 8 KiB image with a BIT whose 'P' v2 token names every table.
VbiosBuilder perf_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 0x10, kImageTypePcAt, true);
  b.bit(0x100, {{'P', 2, 0x64, 0x200}});
  const std::pair<uint32_t, uint32_t> pointers[] = {{0x00, kPerf}, {0x04, kRammap}, {0x08, kTiming}, {0x0c, kVoltage}, {0x10, kThermal},
                                                    {0x20, kVmap}, {0x28, kIcc}, {0x2c, kBudget}, {0x30, kBoost}, {0x34, kCstep},
                                                    {0x38, kVpstate}, {0x58, kFan}, {0x60, kP0260}};
  for (const auto& [field, table] : pointers) b.u32(0x200 + field, table);
  return b;
}

NvVbiosRom open_rom(const VbiosBuilder& b) {
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  return rom;
}

void test_pointers() {
  VbiosBuilder b = perf_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosBit bit;
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok);
  NvVbiosPerfPointers p;
  CHECK(read_perf_pointers(&bit, nullptr, &p) && p.token_version == 2 && !p.perf_is_bmp);
  CHECK(p.perf == kPerf && p.rammap == kRammap && p.timing == kTiming && p.voltage == kVoltage && p.thermal == kThermal && p.vmap == kVmap);
  CHECK(p.iccsense == kIcc && p.power_budget == kBudget && p.boost == kBoost && p.cstep == kCstep && p.vpstate == kVpstate && p.fan == kFan);
  CHECK(p.p0260 == kP0260);

  // A shorter token: the fields beyond its length are absent (power budget needs length 0x30).
  b.bit(0x100, {{'P', 2, 0x2c, 0x200}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_perf_pointers(&bit, nullptr, &p));
  CHECK(p.iccsense == kIcc && p.power_budget == 0 && p.boost == 0 && p.fan == 0);
  // Version 1 offsets.
  b.bit(0x100, {{'P', 1, 0x14, 0x200}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_perf_pointers(&bit, nullptr, &p) && p.token_version == 1);
  CHECK(p.perf == kPerf && p.timing == kRammap && p.thermal == kVoltage && p.voltage == kThermal && p.rammap == 0 && p.vmap == 0);
  // Another token version: nothing.
  b.bit(0x100, {{'P', 3, 0x14, 0x200}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && !read_perf_pointers(&bit, nullptr, &p));
  // A BMP board: BMP +0x94.
  VbiosBuilder m(0x1000);
  m.image(0, 8, kImageTypePcAt, true);
  m.bmp(0x200, 5, 0x25);
  m.u16(0x200 + 0x94, 0x0600);
  NvVbiosRom romm = open_rom(m);
  NvVbiosBmp bmp;
  CHECK(bmp.open(romm) == NvVbiosBmpStatus::Ok && read_perf_pointers(nullptr, &bmp, &p) && p.perf == 0x600 && p.perf_is_bmp && p.token_version == 0);
  CHECK(!read_perf_pointers(nullptr, nullptr, &p));
}

void test_perf_table() {
  VbiosBuilder b = perf_rom();
  // Version 0x40: header 7, entry 0x0c, 3 sub-entries of 2 bytes, 2 entries.
  b.bytes(kPerf, {0x40, 7, 0x0c, 2, 3, 2, 0});
  const uint32_t e0 = kPerf + 7, e1 = e0 + 0x0c + 6;
  b.u8(e0, 0x0f);
  b.u8(e0 + 2, 0x21);
  b.u8(e0 + 0x0b, 2);
  b.u16(e0 + 0x0c, 0xc000 | 1000);   // bits 15:14 are not part of the frequency
  b.u16(e0 + 0x0e, 405);
  b.u16(e0 + 0x10, 3505);
  b.u8(e1, 0xff);
  NvVbiosRom rom = open_rom(b);
  NvVbiosPerfHeader h;
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::Ok && h.entry_count == 2 && h.entry_length == 0x0c && h.sub_count == 3);
  CHECK(h.sub_size == 2 && h.stride() == 0x12 && !h.has_pwm_divisor);
  NvVbiosPerfEntry e;
  CHECK(read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok && e.pstate == 0x0f && e.has_voltage && e.voltage_id == 0x21);
  CHECK(e.pcie == NvVbiosPcieSpeed::Gen3 && e.domain_count == 3 && e.domain_khz[0] == 1000000 && e.domain_khz[1] == 405000);
  CHECK(e.domain_khz[2] == 3505000 && !e.has_fan);
  CHECK(read_perf_entry(rom, h, 1, 0, &e) == NvVbiosTableStatus::Absent);
  CHECK(read_perf_entry(rom, h, 2, 0, &e) == NvVbiosTableStatus::Absent);
  // PCIe speed encodings.
  for (const auto& [raw, speed] : {std::pair<uint8_t, NvVbiosPcieSpeed>{0, NvVbiosPcieSpeed::Gen2}, {1, NvVbiosPcieSpeed::Gen1},
                                   {3, NvVbiosPcieSpeed::Gen1}, {0xfe, NvVbiosPcieSpeed::Gen3}}) {
    b.u8(e0 + 0x0b, raw);
    NvVbiosRom r = open_rom(b);
    CHECK(read_perf_entry(r, h, 0, 0, &e) == NvVbiosTableStatus::Ok && e.pcie == speed);
  }

  // Version 0x35 with a PWM divisor; 0x30 adds the script.
  b.bytes(kPerf, {0x35, 8, 1, 0x16, 0, 0});
  b.u16(kPerf + 6, 0x1234);
  const uint32_t f = kPerf + 8;
  b.bytes(f, {0x03, 0, 0x99, 0x00, 0, 0, 40, 0x11});
  b.u16(f + 0x08, 500);
  b.u16(f + 0x0a, 1000);
  b.u16(f + 0x0c, 900);
  b.u16(f + 0x10, 300);
  b.u16(f + 0x14, 400);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::Ok && h.has_pwm_divisor && h.pwm_divisor == 0x1234);
  CHECK(read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok && e.pstate == 3 && e.fan_duty == 40 && e.voltage_id == 0x11);
  CHECK(e.core_khz == 500000 && e.shader_khz == 1000000 && e.memory_khz == 900000 && e.vdec_khz == 300000 && e.display_khz == 400000);
  CHECK(e.script == 0);
  b.u8(kPerf, 0x30);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::Ok && read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.script == 0x0099 && e.core_khz == 500000);
  // An entry too short for its later fields: they are absent, not read from the next entry.
  b.u8(kPerf + 3, 0x0a);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::Ok && read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.core_khz == 500000 && e.shader_khz == 0 && e.memory_khz == 0);

  // Version 0x25.
  b.bytes(kPerf, {0x25, 6, 1, 0x0e, 0, 0});
  const uint32_t g = kPerf + 6;
  b.bytes(g, {0x01, 0, 0, 0, 55, 0x02});
  b.u16(g + 6, 600);
  b.u16(g + 0x0a, 1200);
  b.u16(g + 0x0c, 800);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::Ok && read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.fan_duty == 55 && e.voltage_id == 2 && e.core_khz == 600000 && e.shader_khz == 1200000 && e.memory_khz == 800000);

  // Version 0x24: core = shader + s8 x 1000; memory x 2000, x 1000 on chipsets 0x49 and 0x4b.
  b.bytes(kPerf, {0x24, 6, 1, 0x0d, 0, 0});
  b.bytes(g, {0x01, 0, 0, 0, 30, 0x04});
  b.u16(g + 6, 1000);
  b.u8(g + 8, static_cast<uint8_t>(-100));
  b.u16(g + 0x0b, 400);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::Ok && read_perf_entry(rom, h, 0, 0x50, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.shader_khz == 1000000 && e.core_khz == 900000 && e.memory_khz == 800000);
  CHECK(read_perf_entry(rom, h, 0, 0x49, &e) == NvVbiosTableStatus::Ok && e.memory_khz == 400000);
  CHECK(read_perf_entry(rom, h, 0, 0x4b, &e) == NvVbiosTableStatus::Ok && e.memory_khz == 400000);

  // BMP form 0x12 - 0x14.
  b.bytes(kPerf, {4, 0x13, 1, 0x39});
  const uint32_t k = kPerf + 4;
  b.u8(k, 0);
  b.u32(k + 1, 40000);
  b.u32(k + 5, 25000);
  b.u8(k + 0x37, 70);
  b.u8(k + 0x38, 9);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, true, &h) == NvVbiosTableStatus::Ok && h.version == 0x13 && h.entry_count == 1);
  CHECK(read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok && e.core_khz == 400000 && e.memory_khz == 500000 && e.fan_duty == 70);
  CHECK(e.has_voltage && e.voltage_id == 9);
  b.u8(kPerf + 3, 0x38);   // entry length 0x38: no voltage id
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, true, &h) == NvVbiosTableStatus::Ok && read_perf_entry(rom, h, 0, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(!e.has_voltage && e.has_fan);
  b.u8(kPerf + 1, 0x15);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, true, &h) == NvVbiosTableStatus::UnknownVersion);
  // Unknown versions and no table.
  b.u8(kPerf, 0x41);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &h) == NvVbiosTableStatus::UnknownVersion);
  CHECK(parse_perf_header(rom, 0, false, &h) == NvVbiosTableStatus::Absent);
  CHECK(parse_perf_header(rom, 0x2000, false, &h) == NvVbiosTableStatus::Truncated);
  CHECK(table_status_name(NvVbiosTableStatus::UnknownVersion)[0] != 0);
}

void test_voltage() {
  VbiosBuilder b = perf_rom();
  // Version 0x20: 4 entries.
  b.bytes(kVoltage, {0x20, 6, 4, 2, 0, 0x03});
  b.bytes(kVoltage + 6, {90, 0, 95, 1, 100, 2, 110, 3});
  NvVbiosRom rom = open_rom(b);
  NvVbiosVoltageTable v;
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.entry_count == 4 && v.vid_mask == 3 && !v.ranged && !v.pwm);
  uint32_t uv = 0;
  uint8_t vid = 0;
  CHECK(read_voltage_entry(rom, v, 2, &uv, &vid) == NvVbiosTableStatus::Ok && uv == 1000000 && vid == 2);
  CHECK(choose_vid(rom, v, 3, 960000, &vid, &uv) == NvVbiosTableStatus::Ok && vid == 2 && uv == 1000000);
  CHECK(choose_vid(rom, v, 3, 900000, &vid, &uv) == NvVbiosTableStatus::Ok && vid == 0 && uv == 900000);
  CHECK(choose_vid(rom, v, 1, 960000, &vid, &uv) == NvVbiosTableStatus::Absent);   // VIDs 0 and 1 only: 950 mV at most
  CHECK(choose_vid(rom, v, 1, 920000, &vid, &uv) == NvVbiosTableStatus::Ok && vid == 1 && uv == 950000);
  CHECK(choose_vid(rom, v, 3, 1200000, &vid, &uv) == NvVbiosTableStatus::Absent);
  // A VID mask bit whose GPIO is missing is dropped.
  const bool gpios[8] = {true, false, true, true, true, true, true, true};
  CHECK(usable_vid_mask(0x03, gpios) == 0x01);
  CHECK(choose_vid(rom, v, usable_vid_mask(0x03, gpios), 1050000, &vid, &uv) == NvVbiosTableStatus::Absent);
  CHECK(kGpioVid[3] == 0x1a && kGpioVid[7] == 0x76);
  // Version 0x30: VID = byte +1 >> 2; header fields move.
  b.bytes(kVoltage, {0x30, 5, 2, 4, 0x0f});
  b.bytes(kVoltage + 5, {80, 0x0c, 85, 0x10});
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.entry_count == 4 && v.vid_mask == 0x0f);
  CHECK(read_voltage_entry(rom, v, 1, &uv, &vid) == NvVbiosTableStatus::Ok && uv == 850000 && vid == 4);
  // Version 0x12: fixed header of 5.
  b.bytes(kVoltage, {0x12, 2, 1, 0, 0x07, 70, 5});
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.header_length == 5);
  CHECK(read_voltage_entry(rom, v, 0, &uv, &vid) == NvVbiosTableStatus::Ok && uv == 700000 && vid == 5);
  // Version 0x40: ranged; a negative step; the max at +0x0e.
  b.bytes(kVoltage, {0x40, 0x12, 0, 0});
  b.u32(kVoltage + 4, 1200000);
  b.u16(kVoltage + 8, static_cast<uint16_t>(-12500));
  b.u8(kVoltage + 0x0b, 0x1f);
  b.u32(kVoltage + 0x0e, 0);
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.ranged && v.min_uv == 812500 && v.max_uv == 1200000);
  CHECK(choose_vid(rom, v, 0x1f, 1000000, &vid, &uv) == NvVbiosTableStatus::Ok && vid == 16 && uv == 1000000);
  CHECK(choose_vid(rom, v, 0x1f, 1000001, &vid, &uv) == NvVbiosTableStatus::Ok && vid == 15 && uv == 1012500);
  b.u32(kVoltage + 0x0e, 1100000);
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.max_uv == 1100000);
  CHECK(read_voltage_entry(rom, v, 0, &uv, &vid) == NvVbiosTableStatus::Absent);
  // Version 0x50 GPIO entries: u32 bits 20:0 voltage, bits 30:23 VID.
  b.bytes(kVoltage, {0x50, 0x1a, 4, 1, 0x00, 0, 0x7f});
  b.u32(kVoltage + 0x0a, 600000);
  b.u32(kVoltage + 0x0e, 1200000);
  b.u32(kVoltage + 0x12, 0xff000000 | 500000);
  b.u32(kVoltage + 0x1a, (5u << 23) | 875000);
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && !v.pwm && v.vid_mask == 0x7f && v.base_uv == 500000);
  CHECK(v.min_uv == 600000 && v.max_uv == 1200000);
  CHECK(read_voltage_entry(rom, v, 0, &uv, &vid) == NvVbiosTableStatus::Ok && uv == 875000 && vid == 5);
  // Version 0x50 GPIO ranged (flag bit 1): step s16 at +0x16.
  b.u8(kVoltage + 4, 2);
  b.u16(kVoltage + 0x16, 6250);
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.ranged && v.step_uv == 6250);
  CHECK(choose_vid(rom, v, 0x7f, 510000, &vid, &uv) == NvVbiosTableStatus::Ok && vid == 2 && uv == 512500);
  // Version 0x50 PWM: frequency at +5, range at +0x16.
  b.u8(kVoltage + 4, 1);
  b.u32(kVoltage + 5, 13824);      // period 27648000 / 13824 = 2000
  b.u32(kVoltage + 0x16, 700000);
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Ok && v.pwm && v.pwm_hz == 13824 && v.range_uv == 700000);
  CHECK(voltage_uses_pwm(v, true) && !voltage_uses_pwm(v, false));
  uint32_t period = 0, duty = 0;
  CHECK(pwm_period(v.pwm_hz, &period) && period == 2000);
  CHECK(!pwm_period(0, &period) && !pwm_period(kPwmClockHz + 1, &period));
  // 0.9 V: ceil(400000 x 2000 / 700000) = ceil(1142.857) = 1143.
  CHECK(pwm_duty(v, 2000, 900000, &duty) && duty == 1143);
  CHECK(pwm_duty(v, 2000, 400000, &duty) && duty == 0);
  CHECK(pwm_duty(v, 2000, 2000000, &duty) && duty == 2000);
  CHECK(pwm_duty(v, 2000, 850000, &duty) && duty == 1000);   // exact: no rounding up
  RegisterModel regs("pwm", 0x1000000);
  CHECK(pwm_set_voltage(regs, v, 900000));
  CHECK(regs.wrote_exactly({{kPwmPeriodRegister, 2000}, {kPwmDutyRegister, 0x80000000u | 1143}}));
  CHECK(pwm_get_voltage(regs, v, &uv) && uv == 500000 + 700000ull * 1143 / 2000);
  regs.poke(kPwmPeriodRegister, 0);
  CHECK(!pwm_get_voltage(regs, v, &uv));
  NvVbiosVoltageTable no_range = v;
  no_range.range_uv = 0;
  const uint64_t writes = regs.write_count();
  CHECK(!pwm_set_voltage(regs, no_range, 900000) && regs.write_count() == writes);
  CHECK(choose_vid(rom, v, 0x7f, 900000, &vid, &uv) == NvVbiosTableStatus::Invalid);
  b.u8(kVoltage + 1, 0x16);   // a PWM header too short for the range
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::Invalid);
  b.u8(kVoltage, 0x60);
  rom = open_rom(b);
  CHECK(parse_voltage_table(rom, kVoltage, &v) == NvVbiosTableStatus::UnknownVersion);
}

void test_vmap() {
  VbiosBuilder b = perf_rom();
  // Version 0x20: 3 entries of 0x22 bytes; entry 0 mode 0, entry 1 mode 1 linking to 2, entry 2 mode 3.
  b.bytes(kVmap, {0x20, 0x0d, 0x22, 3, 0, 0, 0, 0x01, 0x02, 0, 0, 0, 0xff});
  const uint32_t e = kVmap + 0x0d;
  b.bytes(e, {0, 0xff});
  b.u32(e + 2, 700000);
  b.u32(e + 6, 1100000);
  b.u32(e + 0x0a, 6000000);                         // 600000
  b.u32(e + 0x0e, 1000);                            // + 1000 x S / 10
  b.u32(e + 0x12, static_cast<uint32_t>(-50000));   // - 50000 x S x S / 100000
  const uint32_t f = e + 0x22;
  b.bytes(f, {1, 2});
  b.u32(f + 2, 0);
  b.u32(f + 6, 2000000);
  b.u32(f + 0x0a, 1 << 18);                         // 15625
  b.u32(f + 0x0e, 1 << 18);                         // + S x 15625
  b.u32(f + 0x12, 1 << 10);                         // + T x 15625
  const uint32_t g = f + 0x22;
  b.bytes(g, {3, 0xff});
  b.u32(g + 2, 10000);
  b.u32(g + 6, 30000);
  NvVbiosRom rom = open_rom(b);
  NvVbiosVmapTable m;
  CHECK(parse_vmap_table(rom, kVmap, &m) == NvVbiosTableStatus::Ok && m.entry_count == 3 && m.max_id[0] == 1 && m.max_id[1] == 2);
  CHECK(m.max_id[2] == 0xff);
  uint32_t uv = 0;
  // Mode 0, S = 1000: 600000 + 100000 - 500000 = 200000, clamped up to 700000.
  CHECK(vmap_voltage(rom, &m, 0, 1000, 50, &uv) == NvVbiosTableStatus::Ok && uv == 700000);
  // S = 100: 600000 + 10000 - 5000 = 605000 -> 700000; S = 300: 600000 + 30000 - 45000 = 585000 -> 700000. S = 0: 600000 -> 700000.
  b.u32(e + 0x0a, 8000000);   // 800000 + 1000 x S / 10 - S^2 / 2
  rom = open_rom(b);
  CHECK(vmap_voltage(rom, &m, 0, 100, 0, &uv) == NvVbiosTableStatus::Ok && uv == 805000);
  // Mode 1, S = 4, T = 2: 15625 + 4 x 15625 + 2 x 15625 = 109375; plus entry 2 (mode 3: (10000 + 30000) / 2 = 20000).
  CHECK(vmap_voltage(rom, &m, 1, 4, 2, &uv) == NvVbiosTableStatus::Ok && uv == 109375 + 20000);
  // Negative temperature makes a term negative (arithmetic shift): S = 0, T = -1 -> 15625 - 15625 = 0.
  CHECK(vmap_voltage(rom, &m, 1, 0, -1, &uv) == NvVbiosTableStatus::Ok && uv == 0 + 20000);
  // Minimum voltage: min plus the linked minimum.
  CHECK(vmap_min_voltage(rom, &m, 1, &uv) == NvVbiosTableStatus::Ok && uv == 10000);
  CHECK(vmap_min_voltage(rom, &m, 0, &uv) == NvVbiosTableStatus::Ok && uv == 700000);
  // Mode 2 and unknown modes: min.
  b.u8(g, 2);
  rom = open_rom(b);
  CHECK(vmap_voltage(rom, &m, 2, 4, 2, &uv) == NvVbiosTableStatus::Ok && uv == 10000);
  b.u8(g, 9);
  rom = open_rom(b);
  CHECK(vmap_voltage(rom, &m, 2, 4, 2, &uv) == NvVbiosTableStatus::Ok && uv == 10000);
  // A loop of links is refused, and so is an id past the count.
  b.u8(g + 1, 1);
  rom = open_rom(b);
  CHECK(vmap_voltage(rom, &m, 1, 4, 2, &uv) == NvVbiosTableStatus::Invalid);
  CHECK(vmap_voltage(rom, &m, 3, 4, 2, &uv) == NvVbiosTableStatus::Invalid);
  // A huge coefficient overflows: refused, not wrapped.
  b.u8(g + 1, 0xff);
  b.u32(f + 0x1a, 0x7fffffff);
  rom = open_rom(b);
  CHECK(vmap_voltage(rom, &m, 1, 0x7fffffff, 0, &uv) == NvVbiosTableStatus::Invalid);
  // No table: id x 10000.
  CHECK(vmap_voltage(rom, nullptr, 85, 0, 0, &uv) == NvVbiosTableStatus::Ok && uv == 850000);
  CHECK(vmap_min_voltage(rom, nullptr, 85, &uv) == NvVbiosTableStatus::Ok && uv == 850000);
  // Version 0x10: no mode, no link.
  b.bytes(kVmap, {0x10, 4, 0x14, 1});
  b.u32(kVmap + 4, 500000);
  b.u32(kVmap + 8, 900000);
  b.u32(kVmap + 0x0c, 7000000);
  b.u32(kVmap + 0x10, 0);
  b.u32(kVmap + 0x14, 0);
  rom = open_rom(b);
  CHECK(parse_vmap_table(rom, kVmap, &m) == NvVbiosTableStatus::Ok && vmap_voltage(rom, &m, 0, 1, 1, &uv) == NvVbiosTableStatus::Ok && uv == 700000);
  b.u8(kVmap + 2, 0x13);
  rom = open_rom(b);
  CHECK(parse_vmap_table(rom, kVmap, &m) == NvVbiosTableStatus::Invalid);
  b.u8(kVmap, 0x30);
  rom = open_rom(b);
  CHECK(parse_vmap_table(rom, kVmap, &m) == NvVbiosTableStatus::UnknownVersion);
  CHECK(!speedo_usable(0) && speedo_usable(1));
}

void put_thermal(VbiosBuilder& b, const std::vector<std::pair<uint8_t, uint16_t>>& items) {
  b.bytes(kThermal, {0x10, 4, 3, static_cast<uint8_t>(items.size())});
  for (size_t i = 0; i < items.size(); ++i) {
    b.u8(kThermal + 4 + 3 * i, items[i].first);
    b.u16(kThermal + 4 + 3 * i + 1, items[i].second);
  }
}

void test_thermal() {
  VbiosBuilder b = perf_rom();
  put_thermal(b, {{0x00, 0},
                  {0x01, 0x0a00},          // offset constant 10 / 2 = 5
                  {0x10, 2}, {0x11, 1}, {0x12, 3}, {0x13, 2},
                  {0x04, (100 << 4) | 1},  // hysteresis raised to 2
                  {0x07, (92 << 4) | 4},
                  {0x08, (85 << 4) | 3},
                  {0x32, (125 << 4) | 6},
                  {0x01, 0xf000},          // a second sensor section: its calibration is not used
                  {0x10, 99},
                  {0x22, (80 << 8) | 20},
                  {0x24, (2 << 12) | (40 << 4) | 1},
                  {0x24, (8 << 12) | (60 << 4) | 4},
                  {0x25, 90},
                  {0x26, 25000}, {0x26, 1},
                  {0x3b, 300}, {0x3c, 1500},
                  {0x00, 1},               // ambient section: thresholds stop here
                  {0x04, (50 << 4) | 5},
                  {0x46, (90 << 8) | 30}});
  NvVbiosRom rom = open_rom(b);
  NvVbiosThermalSensor s;
  CHECK(parse_thermal_sensor(rom, kThermal, &s) == NvVbiosTableStatus::Ok);
  CHECK(s.offset_constant == 5 && s.offset_numerator == 2 && s.offset_denominator == 1 && s.slope_multiplier == 3 && s.slope_divisor == 2);
  CHECK(s.critical.celsius == 100 && s.critical.hysteresis == 2 && s.critical.from_table);
  CHECK(s.down_clock.celsius == 92 && s.down_clock.hysteresis == 4 && s.fan_boost.celsius == 85 && s.shutdown.celsius == 125);
  int32_t celsius = 0;
  // 40 x 3 / 2 + 2 / 1 + 5 - 8 = 59.
  CHECK(sensor_temperature(s, 40, &celsius) && celsius == 59);
  CHECK(sensor_temperature(s, 0, &celsius) && celsius == 0);   // -1 clamped to 0
  NvVbiosFanSettings fan;
  CHECK(parse_thermal_fan(rom, kThermal, &fan) == NvVbiosTableStatus::Ok);
  CHECK(fan.mode == NvVbiosFanMode::TripPoints && fan.min_duty == 20 && fan.max_duty == 80 && fan.pwm_hz == 25000);
  CHECK(fan.bump_ms == 300 && fan.slowdown_ms == 1500 && fan.linear_min_c == 30 && fan.linear_max_c == 90);
  CHECK(fan.trip_count == 2 && fan.trip[0].celsius == 40 && fan.trip[0].duty == 25 && fan.trip[0].hysteresis == 2);
  CHECK(fan.trip[1].celsius == 60 && fan.trip[1].hysteresis == 4 && fan.trip[1].duty == 90);

  // Trip points with hysteresis.
  int32_t last = -1;
  CHECK(fan_duty_trip_points(fan, 30, &last) == 0 && last == -1);
  CHECK(fan_duty_trip_points(fan, 45, &last) == 25 && last == 0);
  CHECK(fan_duty_trip_points(fan, 61, &last) == 90 && last == 1);
  CHECK(fan_duty_trip_points(fan, 58, &last) == 90 && last == 1);   // 60 - 4 < 58 <= 60: keep
  CHECK(fan_duty_trip_points(fan, 56, &last) == 25 && last == 0);
  // Linear mode.
  CHECK(fan_duty_linear(20, 80, 30, 90, 10) == 20 && fan_duty_linear(20, 80, 30, 90, 95) == 80 && fan_duty_linear(20, 80, 30, 90, 60) == 50);
  CHECK(fan_duty_linear(20, 80, 30, 90, 31) == 21);
  // "Other" mode: the perf level's duty, else linear between 30 C and the fan-boost threshold.
  NvVbiosFanSettings other;
  CHECK(other.mode == NvVbiosFanMode::Other);
  int32_t trip = -1;
  CHECK(fan_target_duty(other, s, 50, 65, &trip) == 65);
  CHECK(fan_target_duty(other, s, 30, -1, &trip) == 0 && fan_target_duty(other, s, 85, -1, &trip) == 100);
  CHECK(fan_target_duty(fan, s, 45, -1, &trip) == 25);
  // Steps of at most 3 %.
  uint32_t wait = 0;
  CHECK(fan_step(fan, 10, 20, &wait) == 13 && wait == 300);
  CHECK(fan_step(fan, 20, 10, &wait) == 17 && wait == 1500);
  CHECK(fan_step(fan, 18, 20, &wait) == 20 && fan_step(fan, 20, 20, &wait) == 20 && wait == 0);
  // PWM duty and readback, with inversion.
  uint32_t duty = 0, percent = 0;
  CHECK(fan_pwm_duty(1000, 33, false, &duty) && duty == 330 && fan_pwm_duty(1001, 33, false, &duty) && duty == 331);
  CHECK(fan_pwm_duty(1000, 33, true, &duty) && duty == 670);
  CHECK(fan_pwm_percent(1000, 670, true, &percent) && percent == 33 && fan_pwm_percent(1000, 330, false, &percent) && percent == 33);
  CHECK(!fan_pwm_duty(0, 33, false, &duty) && !fan_pwm_duty(1000, 101, false, &duty) && !fan_pwm_percent(1000, 1001, false, &percent));
  CHECK(fan_pwm_inverted(true, 0) && fan_pwm_inverted(false, 1) && !fan_pwm_inverted(false, 2));
  CHECK(fan_gpio_usable(16, 2) && !fan_gpio_usable(5, 2) && fan_gpio_usable(5, 1));

  // Defaults, clamps and the linear mode.
  put_thermal(b, {{0x01, 0}, {0x04, 0}, {0x22, (150 << 8) | 120}, {0x46, (85 << 8) | 40}});
  rom = open_rom(b);
  CHECK(parse_thermal_sensor(rom, kThermal, &s) == NvVbiosTableStatus::Ok && s.critical.celsius == 0 && s.critical.hysteresis == 2);
  CHECK(s.fan_boost.celsius == 90 && s.fan_boost.hysteresis == 3 && s.down_clock.celsius == 95 && s.shutdown.celsius == 135);
  CHECK(s.shutdown.hysteresis == 5 && !s.fan_boost.from_table && !s.calibrated() && !sensor_temperature(s, 40, &celsius));
  CHECK(parse_thermal_fan(rom, kThermal, &fan) == NvVbiosTableStatus::Ok && fan.max_duty == 100 && fan.min_duty == 100);
  CHECK(fan.mode == NvVbiosFanMode::Linear && fan.bump_ms == 500 && fan.slowdown_ms == 2000 && fan.pwm_hz == 0);
  put_thermal(b, {{0x22, (30 << 8) | 60}});
  rom = open_rom(b);
  CHECK(parse_thermal_fan(rom, kThermal, &fan) == NvVbiosTableStatus::Ok && fan.min_duty == 30 && fan.max_duty == 30);
  CHECK(fan.mode == NvVbiosFanMode::Other && fan.linear_min_c == 40 && fan.linear_max_c == 85);

  // The fan table overrides the thermal table's fan items and selects linear control.
  b.bytes(kFan, {0x10, 4, 0x0f, 1});
  b.bytes(kFan + 4, {1, 0, 15, 95});
  b.u32(kFan + 4 + 0x0b, 0xab006400);   // bits 23:0: 25600 Hz
  rom = open_rom(b);
  CHECK(apply_fan_table(rom, kFan, &fan) == NvVbiosTableStatus::Ok && fan.from_fan_table && fan.fan_type == 1 && !fan.toggle());
  CHECK(fan.min_duty == 15 && fan.max_duty == 95 && fan.pwm_hz == 0x006400 && fan.mode == NvVbiosFanMode::Linear);
  b.u8(kFan, 0x11);
  rom = open_rom(b);
  NvVbiosFanSettings kept = fan;
  CHECK(apply_fan_table(rom, kFan, &fan) == NvVbiosTableStatus::UnknownVersion && fan.min_duty == kept.min_duty);
  b.bytes(kFan, {0x10, 4, 0x0e, 1});
  rom = open_rom(b);
  CHECK(apply_fan_table(rom, kFan, &fan) == NvVbiosTableStatus::Invalid);
  CHECK(apply_fan_table(rom, 0, &fan) == NvVbiosTableStatus::Absent);
}

void test_cstep_boost_vpstate() {
  VbiosBuilder b = perf_rom();
  // cstep: 2 entries of 4 bytes, 3 extras of 5 bytes.
  b.bytes(kCstep, {0x10, 6, 4, 2, 5, 3});
  b.u16(kCstep + 6, 0x0f << 5);
  b.u8(kCstep + 6 + 3, 2);
  b.u16(kCstep + 10, 0x07 << 5);
  b.u8(kCstep + 10 + 3, 0);
  const uint32_t x = kCstep + 6 + 8;
  for (uint32_t i = 0; i < 3; ++i) {
    b.u16(x + 5 * i, static_cast<uint16_t>(500 + 100 * i));
    b.u8(x + 5 * i + 4, static_cast<uint8_t>(0x40 + i));
  }
  NvVbiosRom rom = open_rom(b);
  NvVbiosCstepHeader c;
  CHECK(parse_cstep_header(rom, kCstep, &c) == NvVbiosTableStatus::Ok && c.entry_count == 2 && c.extra_count == 3);
  uint32_t index = 0;
  NvVbiosCstepEntry ce;
  CHECK(find_cstep_entry(rom, c, 7, &index, &ce) == NvVbiosTableStatus::Ok && index == 1 && ce.highest_extra == 0);
  CHECK(find_cstep_entry(rom, c, 0x0f, &index, &ce) == NvVbiosTableStatus::Ok && index == 0 && ce.highest_extra == 2);
  CHECK(find_cstep_entry(rom, c, 3, &index, &ce) == NvVbiosTableStatus::Absent);
  NvVbiosCstepExtra ex;
  CHECK(read_cstep_extra(rom, c, 2, &ex) == NvVbiosTableStatus::Ok && ex.khz == 700000 && ex.voltage_id == 0x42);
  CHECK(read_cstep_extra(rom, c, 3, &ex) == NvVbiosTableStatus::Absent);

  // boost: 1 entry for P-state 0x0f, 2 sub-entries.
  b.bytes(kBoost, {0x11, 6, 6, 6, 2, 1});
  const uint32_t be = kBoost + 6;
  b.u16(be, 0x0f << 5);
  b.u16(be + 2, 300);
  b.u16(be + 4, 1500);
  b.bytes(be + 6, {0x00, 90});
  b.u16(be + 8, 400);
  b.u16(be + 10, 1200);
  b.bytes(be + 12, {0x03, 100});
  b.u16(be + 14, 0);
  b.u16(be + 16, 2000);
  rom = open_rom(b);
  NvVbiosBoostHeader bh;
  CHECK(parse_boost_header(rom, kBoost, &bh) == NvVbiosTableStatus::Ok && bh.entry_count == 1 && bh.sub_count == 2);
  uint32_t khz = 0;
  CHECK(boost_clamp(rom, bh, 0x0f, 0, 2000000, false, &khz) == NvVbiosTableStatus::Ok && khz == 1200000);
  CHECK(boost_clamp(rom, bh, 0x0f, 0, 1000000, true, &khz) == NvVbiosTableStatus::Ok && khz == 900000);
  CHECK(boost_clamp(rom, bh, 0x0f, 0, 100000, false, &khz) == NvVbiosTableStatus::Ok && khz == 400000);
  CHECK(boost_clamp(rom, bh, 0x0f, 5, 100000, false, &khz) == NvVbiosTableStatus::Ok && khz == 300000);   // no sub-entry: entry clamp only
  CHECK(boost_clamp(rom, bh, 0x07, 0, 123, false, &khz) == NvVbiosTableStatus::Absent && khz == 123);
  b.u8(kBoost, 0x10);
  rom = open_rom(b);
  CHECK(parse_boost_header(rom, kBoost, &bh) == NvVbiosTableStatus::UnknownVersion);

  // vpstate: header 0x12, 3 entries of 5 + 2 x 2 bytes.
  b.bytes(kVpstate, {0x10, 0x12, 5, 2, 2, 3});
  b.u8(kVpstate + 0x0f, 0);
  b.u8(kVpstate + 0x10, 1);
  b.u8(kVpstate + 0x11, 2);
  for (uint32_t i = 0; i < 3; ++i) {
    b.u8(kVpstate + 0x12 + 9 * i, 0x0f);
    b.u16(kVpstate + 0x12 + 9 * i + 5, static_cast<uint16_t>(1000 + 100 * i));
  }
  rom = open_rom(b);
  NvVbiosVpstateHeader vh;
  CHECK(parse_vpstate_header(rom, kVpstate, &vh) == NvVbiosTableStatus::Ok && vh.base_index == 2 && vh.boost_index == 1 && vh.nouveau_base_index == 0);
  CHECK(vpstate_clock(rom, vh, vh.base_index, &khz) == NvVbiosTableStatus::Ok && khz == 1200000);
  CHECK(vpstate_clock(rom, vh, vh.boost_index, &khz) == NvVbiosTableStatus::Ok && khz == 1100000);
  CHECK(vpstate_clock(rom, vh, 0xff, &khz) == NvVbiosTableStatus::Absent && vpstate_clock(rom, vh, 3, &khz) == NvVbiosTableStatus::Invalid);
  b.u8(kVpstate + 0x12 + 9, 0xff);
  rom = open_rom(b);
  CHECK(vpstate_clock(rom, vh, 1, &khz) == NvVbiosTableStatus::Absent);
  // A header of 0x10 bytes has neither the boost nor the base index.
  b.u8(kVpstate + 1, 0x10);
  rom = open_rom(b);
  CHECK(parse_vpstate_header(rom, kVpstate, &vh) == NvVbiosTableStatus::Ok && vh.boost_index == 0xff && vh.base_index == 0xff);
}

void test_budget_iccsense_p0260() {
  VbiosBuilder b = perf_rom();
  b.bytes(kBudget, {0x30, 0x0b, 0x0e, 2, 0, 0, 0, 0, 0, 0, 1});
  b.u32(kBudget + 0x0b + 0x0e + 2, 100000000);
  b.u32(kBudget + 0x0b + 0x0e + 6, 180000000);
  b.u32(kBudget + 0x0b + 0x0e + 0x0a, 200000000);
  NvVbiosRom rom = open_rom(b);
  NvVbiosPowerBudgetHeader ph;
  NvVbiosPowerBudgetEntry pe;
  CHECK(parse_power_budget(rom, kBudget, &ph) == NvVbiosTableStatus::Ok && ph.cap_index == 1);
  CHECK(power_budget_cap(rom, ph, &pe) == NvVbiosTableStatus::Ok && pe.min_uw == 100000000 && pe.average_uw == 180000000 && pe.max_uw == 200000000);
  b.u8(kBudget, 0x20);   // version 0x20: the cap index at +9 (0)
  rom = open_rom(b);
  CHECK(parse_power_budget(rom, kBudget, &ph) == NvVbiosTableStatus::Ok && ph.cap_index == 0);
  b.u8(kBudget + 9, 2);
  rom = open_rom(b);
  CHECK(parse_power_budget(rom, kBudget, &ph) == NvVbiosTableStatus::Ok && power_budget_cap(rom, ph, &pe) == NvVbiosTableStatus::Invalid);
  b.u8(kBudget + 9, 0xff);
  rom = open_rom(b);
  CHECK(parse_power_budget(rom, kBudget, &ph) == NvVbiosTableStatus::Ok && power_budget_cap(rom, ph, &pe) == NvVbiosTableStatus::Absent);

  // iccsense v0x20 with an init script; rail 0 an INA3221 with shunt 2 disabled; rail 1 mode 0.
  b.bytes(kIcc, {0x20, 8, 0x10, 2});
  b.u32(kIcc + 4, 0x1234);
  const uint32_t r0 = kIcc + 8;
  b.bytes(r0, {1, 3, 0, 0, 0, 5, 0, 10, 0, 2, 0x40, 0x27, 0x71});
  b.bytes(r0 + 0x10, {0, 4});
  rom = open_rom(b);
  NvVbiosIccsenseHeader ih;
  CHECK(parse_iccsense_header(rom, kIcc, &ih) == NvVbiosTableStatus::Ok && ih.has_init_script && ih.init_script == 0x1234);
  NvVbiosIccsenseRail rail;
  CHECK(read_iccsense_rail(rom, ih, 0, &rail) == NvVbiosTableStatus::Ok && rail.measured() && rail.extdev == 3 && rail.resistors == r0 + 5);
  CHECK(decode_iccsense_shunts(rom, ih, kExtdevIna3221, &rail) == NvVbiosTableStatus::Ok && rail.shunt_count == 3);
  CHECK(rail.shunt[0].milliohm == 5 && rail.shunt[0].enabled && rail.shunt[1].milliohm == 10 && !rail.shunt[2].enabled);
  CHECK(rail.config == 0x7127);
  CHECK(decode_iccsense_shunts(rom, ih, 0x10, &rail) == NvVbiosTableStatus::UnknownVersion);
  CHECK(read_iccsense_rail(rom, ih, 1, &rail) == NvVbiosTableStatus::Ok && !rail.measured() && rail.extdev == 4);
  CHECK(read_iccsense_rail(rom, ih, 2, &rail) == NvVbiosTableStatus::Absent);
  // v0x10: mode from byte +1.
  b.bytes(kIcc, {0x10, 4, 7, 1, 0, 0xf9, 6, 2, 0, 0x9f, 0x39});
  rom = open_rom(b);
  CHECK(parse_iccsense_header(rom, kIcc, &ih) == NvVbiosTableStatus::Ok && !ih.has_init_script);
  CHECK(read_iccsense_rail(rom, ih, 0, &rail) == NvVbiosTableStatus::Ok && rail.measured() && rail.extdev == 6 && rail.resistors == kIcc + 7);
  CHECK(decode_iccsense_shunts(rom, ih, kExtdevIna219, &rail) == NvVbiosTableStatus::Ok && rail.shunt_count == 1 && rail.config == 0x399f);
  CHECK(decode_iccsense_shunts(rom, ih, kExtdevIna3221, &rail) == NvVbiosTableStatus::Invalid);   // three shunts do not fit 7 bytes
  NvVbiosCurrentSensorRegisters sr;
  CHECK(current_sensor_registers(kExtdevIna3221, 2, &sr) && sr.shunt_register == 5 && sr.bus_register == 6 && sr.lsb == 320);
  CHECK(current_sensor_registers(kExtdevIna209, 0, &sr) && sr.shunt_register == 3 && sr.bus_register == 4 && sr.bus_shift == 3);
  CHECK(!current_sensor_registers(kExtdevIna219, 1, &sr) && !current_sensor_registers(kExtdevIna3221, 3, &sr) && !current_sensor_registers(1, 0, &sr));
  uint64_t uw = 0;
  CHECK(current_sensor_registers(kExtdevIna219, 0, &sr));
  // vshunt 1000, vbus 0x2000 >> 3 = 1024: 1024 x 1000 x 40 / 2 = 20480000.
  CHECK(current_sensor_power_uw(sr, 1000, 0x2000, 2, &uw) && uw == 20480000);
  CHECK(!current_sensor_power_uw(sr, 1000, 0x2000, 0, &uw));

  // P0260: 6 entries (only 5 used), 2 extras.
  b.bytes(kP0260, {0x10, 4, 6, 2});
  for (uint32_t i = 0; i < 6; ++i) b.u32(kP0260 + 4 + 4 * i, 0xa0 + i);
  b.u32(kP0260 + 4 + 24, 0x11);
  b.u32(kP0260 + 4 + 28, 0x22);
  rom = open_rom(b);
  NvVbiosP0260Header p0;
  CHECK(parse_p0260(rom, kP0260, &p0) == NvVbiosTableStatus::Ok && p0.entry_count == 6 && p0.extra_count == 2);
  RegisterModel regs("gr", 0x1000000);
  CHECK(apply_p0260(rom, p0, regs) == NvVbiosTableStatus::Ok);
  CHECK(regs.wrote_exactly({{0x419ed8, 0xa0}, {0x419ee0, 0x11}, {0x419ee0, 0x22}, {0x419ad0, 0xa1}, {0x419ad4, 0x11}, {0x419ad4, 0x22},
                            {0x419ae0, 0xa2}, {0x419ae4, 0x11}, {0x419ae4, 0x22}, {0x419af0, 0xa3}, {0x419af4, 0x11}, {0x419af4, 0x22},
                            {0x419af8, 0xa4}, {0x419afc, 0x11}, {0x419afc, 0x22}}));
  // A table whose extras run past the image writes nothing.
  VbiosBuilder t(0x1000);
  t.image(0, 8, kImageTypePcAt, true);
  t.bytes(0xff0, {0x10, 4, 1, 4});
  NvVbiosRom romt = open_rom(t);
  RegisterModel none("gr", 0x1000000);
  CHECK(parse_p0260(romt, 0xff0, &p0) == NvVbiosTableStatus::Ok && apply_p0260(romt, p0, none) == NvVbiosTableStatus::Truncated);
  CHECK(none.write_count() == 0);
}

// Parses every table the 'P' token names; must never read outside the image or fail an assertion of its own.
void parse_all(const NvVbiosRom& rom, const NvVbiosPerfPointers& p, RegisterModel& regs) {
  NvVbiosPerfHeader ph;
  if (parse_perf_header(rom, p.perf, p.perf_is_bmp, &ph) == NvVbiosTableStatus::Ok)
    for (uint32_t i = 0; i < ph.entry_count; ++i) {
      NvVbiosPerfEntry e;
      (void)read_perf_entry(rom, ph, i, 0x4b, &e);
    }
  NvVbiosVoltageTable v;
  if (parse_voltage_table(rom, p.voltage, &v) == NvVbiosTableStatus::Ok) {
    uint8_t vid = 0;
    uint32_t uv = 0;
    (void)choose_vid(rom, v, 0xff, 900000, &vid, &uv);
    if (v.pwm && pwm_set_voltage(regs, v, 900000)) (void)pwm_get_voltage(regs, v, &uv);
  }
  NvVbiosVmapTable m;
  if (parse_vmap_table(rom, p.vmap, &m) == NvVbiosTableStatus::Ok)
    for (uint32_t i = 0; i <= m.entry_count; ++i) {
      uint32_t uv = 0;
      (void)vmap_voltage(rom, &m, i, 1500, 60, &uv);
      (void)vmap_min_voltage(rom, &m, i, &uv);
    }
  NvVbiosThermalSensor s;
  NvVbiosFanSettings fan;
  if (parse_thermal_sensor(rom, p.thermal, &s) == NvVbiosTableStatus::Ok) {
    int32_t c = 0;
    (void)sensor_temperature(s, 0x3fff, &c);
  }
  if (parse_thermal_fan(rom, p.thermal, &fan) == NvVbiosTableStatus::Ok) {
    (void)apply_fan_table(rom, p.fan, &fan);
    int32_t trip = -1;
    for (int32_t t = -10; t < 140; t += 7) {
      const uint8_t duty = fan_target_duty(fan, s, t, -1, &trip);
      CHECK(duty <= 100);
    }
  }
  NvVbiosCstepHeader c;
  if (parse_cstep_header(rom, p.cstep, &c) == NvVbiosTableStatus::Ok) {
    uint32_t index = 0;
    NvVbiosCstepEntry ce;
    NvVbiosCstepExtra ex;
    if (find_cstep_entry(rom, c, 0x0f, &index, &ce) == NvVbiosTableStatus::Ok) (void)read_cstep_extra(rom, c, ce.highest_extra, &ex);
  }
  NvVbiosBoostHeader bh;
  uint32_t khz = 0;
  if (parse_boost_header(rom, p.boost, &bh) == NvVbiosTableStatus::Ok) (void)boost_clamp(rom, bh, 0x0f, 0, 1000000, true, &khz);
  NvVbiosVpstateHeader vh;
  if (parse_vpstate_header(rom, p.vpstate, &vh) == NvVbiosTableStatus::Ok) (void)vpstate_clock(rom, vh, vh.base_index, &khz);
  NvVbiosPowerBudgetHeader pb;
  NvVbiosPowerBudgetEntry pe;
  if (parse_power_budget(rom, p.power_budget, &pb) == NvVbiosTableStatus::Ok) (void)power_budget_cap(rom, pb, &pe);
  NvVbiosIccsenseHeader ih;
  if (parse_iccsense_header(rom, p.iccsense, &ih) == NvVbiosTableStatus::Ok)
    for (uint32_t i = 0; i < ih.entry_count; ++i) {
      NvVbiosIccsenseRail rail;
      if (read_iccsense_rail(rom, ih, i, &rail) == NvVbiosTableStatus::Ok) (void)decode_iccsense_shunts(rom, ih, kExtdevIna3221, &rail);
    }
  NvVbiosP0260Header p0;
  if (parse_p0260(rom, p.p0260, &p0) == NvVbiosTableStatus::Ok) (void)apply_p0260(rom, p0, regs);
}

// Every table filled in, then every prefix of the image and every single-bit flip of the tables parsed.
void test_truncation_and_flips() {
  VbiosBuilder b = perf_rom();
  b.bytes(kPerf, {0x40, 7, 0x0c, 2, 3, 2, 0});
  b.u8(kPerf + 7, 0x0f);
  b.u16(kPerf + 7 + 0x0c, 1000);
  b.bytes(kVoltage, {0x50, 0x1a, 1, 4, 0x01});
  b.u32(kVoltage + 5, 13824);
  b.u32(kVoltage + 0x16, 700000);
  b.bytes(kVmap, {0x20, 0x0d, 0x22, 2, 0, 0, 0, 0x01, 0xff, 0, 0, 0, 0xff});
  b.bytes(kVmap + 0x0d, {1, 1});
  b.u32(kVmap + 0x0d + 6, 1000000);
  b.u32(kVmap + 0x0d + 0x0a, 1 << 18);
  b.bytes(kVmap + 0x0d + 0x22, {0, 0xff});
  put_thermal(b, {{0x01, 0x0a00}, {0x10, 2}, {0x11, 1}, {0x12, 3}, {0x13, 2}, {0x24, (2 << 12) | (40 << 4)}, {0x46, (90 << 8) | 30}});
  b.bytes(kFan, {0x10, 4, 0x0f, 1, 1, 0, 15, 95});
  b.bytes(kCstep, {0x10, 6, 4, 1, 5, 1, 0xe0, 0x01, 0, 0, 0xf4, 0x01, 0, 0, 0x30});
  b.bytes(kBoost, {0x11, 6, 6, 6, 1, 1, 0xe0, 0x01, 0x2c, 0x01, 0xdc, 0x05, 0, 90, 0x90, 0x01, 0xb0, 0x04});
  b.bytes(kVpstate, {0x10, 0x12, 5, 2, 1, 1});
  b.u8(kVpstate + 0x11, 0);
  b.bytes(kBudget, {0x30, 0x0b, 0x0e, 1, 0, 0, 0, 0, 0, 0, 0});
  b.bytes(kIcc, {0x20, 8, 0x10, 1, 0, 0, 0, 0, 1, 3, 0, 0, 0, 5, 0, 10, 0, 2, 0x40, 0x27, 0x71});
  b.bytes(kP0260, {0x10, 4, 2, 1, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0});
  const std::vector<uint8_t> good = b.rom;
  RegisterModel regs("gpu", 0x1000000);
  NvVbiosPerfPointers p;
  {
    NvVbiosRom rom = open_rom(b);
    NvVbiosBit bit;
    CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_perf_pointers(&bit, nullptr, &p));
  }
  // Truncation: the image's PCIR keeps claiming 8 KiB, so the shorter views give an incomplete image read up to its end.
  for (size_t length = kPerf; length <= good.size(); ++length) {
    NvVbiosRom rom;
    if (rom.open(ConstByteView(good.data(), length)) == NvVbiosRomStatus::Ok) parse_all(rom, p, regs);
  }
  std::vector<uint8_t> copy = good;
  for (size_t at = kPerf; at < 0x1c00; ++at) {
    if (good[at] == 0 && (at & 0xff) > 0x40) continue;   // the empty space after each table
    for (int bitno = 0; bitno < 8; ++bitno) {
      copy[at] = static_cast<uint8_t>(good[at] ^ (1u << bitno));
      NvVbiosRom rom;
      if (rom.open(ConstByteView(copy.data(), copy.size())) == NvVbiosRomStatus::Ok) parse_all(rom, p, regs);
      copy[at] = good[at];
    }
  }
}

}  // namespace

int main() {
  test_pointers();
  test_perf_table();
  test_voltage();
  test_vmap();
  test_thermal();
  test_cstep_boost_vpstate();
  test_budget_iccsense_p0260();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosPerfTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosPerfTest: all passed\n");
  return 0;
}
