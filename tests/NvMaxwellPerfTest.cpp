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

// The GM107 / GM108 voltage and performance levels (docs/Hardware/Nvidia/MaxwellPascal.md 15; NVE0Kepler.md 15.1 "Performance levels" and
// 15.2 "Voltage"; VideoBios.PerfTables.md 2-4, 7) on the board of FakeNvMaxwellPerf.hpp: the regulator modes and their arithmetic, the
// speedo fuse, the regulator from the VBIOS tables, the P-states and clock states built from the image, the order "voltage up, clocks,
// voltage down", the boot-voltage floor while the memory keeps its boot clock, and the failure paths (no tables, unusable tables, no speedo,
// a voltage the regulator cannot reach, a PLL that does not lock, a dead GPU).
#include "FakeNvMaxwellPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVolt.hpp"

using namespace hardware::nv_maxwell;
namespace vb = hardware::nv_vbios;
using nvmaxperf::Board;

namespace {

struct Image {
  std::vector<uint8_t> bytes;
  vb::NvVbiosRom rom;
  explicit Image(const nvmaxperf::PerfVbiosOptions& o = {}) : bytes(nvmaxperf::perf_vbios(o)) {
    CHECK(rom.open(ConstByteView(bytes.data(), bytes.size())) == vb::NvVbiosRomStatus::Ok);
  }
};

vb::NvVbiosGpioEntry vid_entry(uint8_t line, uint8_t function) {
  vb::NvVbiosGpioEntry e;
  e.line = line;
  e.function = function;
  e.log[0] = 0;   // output, low
  e.log[1] = 1;   // output, high
  return e;
}

NvMaxwellVoltConfig gpio_config(const Image& image, bool vid1 = true) {
  NvMaxwellVoltConfig c;
  c.rom = &image.rom;
  CHECK(vb::parse_voltage_table(image.rom, nvmaxperf::kVoltGpio, &c.table) == vb::NvVbiosTableStatus::Ok);
  c.has_table = true;
  c.vid_present[0] = true;
  c.vid[0] = vid_entry(nvmaxperf::kVid0Line, 0x04);
  c.vid_present[1] = vid1;
  c.vid[1] = vid_entry(nvmaxperf::kVid1Line, 0x05);
  return c;
}

NvMaxwellVoltConfig pwm_config(const Image& image, bool pwm_gpio = true) {
  NvMaxwellVoltConfig c;
  c.rom = &image.rom;
  CHECK(vb::parse_voltage_table(image.rom, nvmaxperf::kVoltPwm, &c.table) == vb::NvVbiosTableStatus::Ok);
  c.has_table = true;
  c.pwm_gpio = pwm_gpio;
  return c;
}

bool line_high(Board& b, uint8_t line) { return (b.bar0.read32(nvmaxperf::line_register(line)) & 0x4000) != 0; }

void test_speedo() {
  nvmaxtest::Bar0 bar0;
  bar0.poke(kNvMaxwellSpeedoFuse, 1987);
  int32_t speedo = 0;
  CHECK(nvmaxwell_read_speedo(bar0, &speedo) == NvMaxwellStatus::Ok);
  CHECK_EQ(speedo, 1987);
  CHECK((bar0.writes_to(kNvMaxwellSpeedoControl) == std::vector<uint64_t>{0, 0x41}));
  CHECK(bar0.wrote_in_order({{kNvMaxwellSpeedoControl, 0}, {kNvMaxwellSpeedoControl, 0x41}}));
  CHECK_EQ(bar0.read_count(kNvMaxwellSpeedoFuse), 1u);
  CHECK(nvmaxwell_read_speedo(bar0, nullptr) == NvMaxwellStatus::BadArgument);
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_read_speedo(dead, &speedo) == NvMaxwellStatus::DeviceLost);
  bar0.poke(kNvMaxwellSpeedoFuse, 0xbadf1200);
  CHECK(nvmaxwell_read_speedo(bar0, &speedo) == NvMaxwellStatus::PrivError);
}

void test_volt_gpio() {
  Image image;
  Board b;
  NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
  CHECK(volt.mode() == NvMaxwellVoltMode::Gpio);
  CHECK(!volt.mismatch());
  CHECK_EQ(volt.usable_vid_mask(), 3u);
  CHECK(volt.can_set());
  CHECK_EQ(volt.max_uv(), 1000000u);
  uint32_t uv = 0;
  CHECK(volt.get(&uv) == NvMaxwellStatus::Ok);   // lines undriven: VID 0
  CHECK_EQ(uv, 850000u);
  uint32_t actual = 0;
  CHECK(volt.set(870000, &actual) == NvMaxwellStatus::Ok);   // the smallest at or above: VID 1
  CHECK_EQ(actual, 900000u);
  CHECK(line_high(b, nvmaxperf::kVid0Line));
  CHECK(!line_high(b, nvmaxperf::kVid1Line));
  CHECK_EQ(b.bar0.peek(nvmaxperf::line_register(nvmaxperf::kVid0Line)) & 0x3000u, 0x3000u);   // output enable (bit 13), high (bit 12)
  CHECK_EQ(b.bar0.peek(nvmaxperf::line_register(nvmaxperf::kVid1Line)) & 0x3000u, 0x2000u);
  CHECK(volt.get(&uv) == NvMaxwellStatus::Ok);
  CHECK_EQ(uv, 900000u);
  CHECK(volt.set(1000000, &actual) == NvMaxwellStatus::Ok);
  CHECK_EQ(actual, 1000000u);
  CHECK(volt.get(&uv) == NvMaxwellStatus::Ok);
  CHECK_EQ(uv, 1000000u);
  // Above the table: nothing written.
  b.bar0.clear_log();
  CHECK(volt.set(1000001, &actual) == NvMaxwellStatus::BadArgument);
  CHECK(b.bar0.writes().empty());
  CHECK(volt.get(nullptr) == NvMaxwellStatus::BadArgument);
  // A dead GPU.
  b.bar0.set_dead(true);
  CHECK(volt.get(&uv) == NvMaxwellStatus::DeviceLost);
  CHECK(volt.set(900000, &actual) == NvMaxwellStatus::DeviceLost);
}

void test_volt_gpio_partial() {
  Image image;
  {
    // Only VID0 has a GPIO: VIDs 0 and 1 are reachable, 950 mV is not.
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image, false));
    CHECK_EQ(volt.usable_vid_mask(), 1u);
    uint32_t actual = 0;
    CHECK(volt.set(950000, &actual) == NvMaxwellStatus::BadArgument);
    CHECK(volt.set(880000, &actual) == NvMaxwellStatus::Ok);
    CHECK_EQ(actual, 900000u);
    CHECK(b.bar0.writes_to(nvmaxperf::line_register(nvmaxperf::kVid1Line)).empty());
  }
  {
    // A VID GPIO on a line the block does not have is dropped like a missing one.
    Board b;
    NvMaxwellVoltConfig c = gpio_config(image);
    c.vid[1].line = 40;
    NvMaxwellVolt volt(b.bar0, 0x117, c);
    CHECK_EQ(volt.usable_vid_mask(), 1u);
  }
  {
    // No VID GPIO at all: GPIO mode that cannot set or read anything.
    Board b;
    NvMaxwellVoltConfig c = gpio_config(image);
    c.vid_present[0] = c.vid_present[1] = false;
    NvMaxwellVolt volt(b.bar0, 0x117, c);
    CHECK(volt.mode() == NvMaxwellVoltMode::Gpio);
    CHECK(!volt.can_set());
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvMaxwellStatus::Unsupported);
    CHECK(volt.set(900000, &uv) == NvMaxwellStatus::Unsupported);
  }
  {
    // A sensed VID the table has no entry for (a mask wider than the entries).
    Board b;
    std::vector<uint8_t> bytes = nvmaxperf::perf_vbios();
    bytes[nvmaxperf::kVoltGpio + 3] = 2;   // only VIDs 0 and 1 listed
    vb::NvVbiosRom rom;
    CHECK(rom.open(ConstByteView(bytes.data(), bytes.size())) == vb::NvVbiosRomStatus::Ok);
    NvMaxwellVoltConfig c = gpio_config(image);
    c.rom = &rom;
    CHECK(vb::parse_voltage_table(rom, nvmaxperf::kVoltGpio, &c.table) == vb::NvVbiosTableStatus::Ok);
    NvMaxwellVolt volt(b.bar0, 0x117, c);
    b.bar0.poke(nvmaxperf::line_register(nvmaxperf::kVid1Line), 0x3000);   // VID 2
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvMaxwellStatus::BadFirmware);
  }
  {
    // No table: no regulator.
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, NvMaxwellVoltConfig{});
    CHECK(volt.mode() == NvMaxwellVoltMode::None);
    CHECK_EQ(volt.max_uv(), 0u);
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvMaxwellStatus::Unsupported);
    CHECK(volt.set(900000, &uv) == NvMaxwellStatus::Unsupported);
    CHECK(b.bar0.writes().empty());
  }
}

void test_volt_pwm() {
  Image image;
  Board b;
  NvMaxwellVolt volt(b.bar0, 0x117, pwm_config(image));
  CHECK(volt.mode() == NvMaxwellVoltMode::Pwm);
  CHECK(volt.can_set());
  uint32_t uv = 0, actual = 0;
  CHECK(volt.get(&uv) == NvMaxwellStatus::Unsupported);   // divider 0: never programmed
  CHECK(volt.set(900000, &actual) == NvMaxwellStatus::Ok);
  CHECK(b.bar0.wrote_exactly({{0x020340, 1000}, {0x020344, 0x80000000u | 500}}));   // 27648000 / 27648; ceil(300 mV x 1000 / 600 mV)
  CHECK_EQ(actual, 900000u);
  CHECK(volt.get(&uv) == NvMaxwellStatus::Ok);
  CHECK_EQ(uv, 900000u);
  CHECK(volt.set(900001, &actual) == NvMaxwellStatus::Ok);   // rounded up
  CHECK_EQ(b.bar0.peek(0x020344), 0x80000000u | 501);
  CHECK_EQ(actual, 900600u);
  CHECK(volt.set(600000, &actual) == NvMaxwellStatus::Ok);
  CHECK_EQ(b.bar0.peek(0x020344), 0x80000000u);
  CHECK(volt.set(1200000, &actual) == NvMaxwellStatus::Ok);
  CHECK_EQ(b.bar0.peek(0x020344), 0x80000000u | 1000);
  // Outside [base, base + range] and the table's [min, max]: nothing written.
  b.bar0.clear_log();
  CHECK(volt.set(599999, &actual) == NvMaxwellStatus::BadArgument);
  CHECK(volt.set(1200001, &actual) == NvMaxwellStatus::BadArgument);
  CHECK(b.bar0.writes().empty());
  b.bar0.poke(0x020344, 0xbadf3000);
  CHECK(volt.get(&uv) == NvMaxwellStatus::PrivError);
  b.bar0.set_dead(true);
  CHECK(volt.get(&uv) == NvMaxwellStatus::DeviceLost);

  // A PWM table without the VID_PWM line: a mismatch, GPIO mode without a VID map.
  Board m;
  NvMaxwellVolt mismatch(m.bar0, 0x117, pwm_config(image, false));
  CHECK(mismatch.mode() == NvMaxwellVoltMode::Gpio);
  CHECK(mismatch.mismatch());
  CHECK(!mismatch.can_set());
  CHECK(mismatch.get(&uv) == NvMaxwellStatus::Unsupported);
  CHECK(mismatch.set(900000, &uv) == NvMaxwellStatus::Unsupported);
  CHECK(m.bar0.writes().empty());
}

void test_volt_config() {
  Image image;
  const vb::NvVbiosDcbHeader dcb = nvmaxperf::dcb_header();
  vb::NvVbiosGpioTable gpio;
  CHECK(vb::parse_gpio_table(image.rom, dcb, &gpio) == vb::NvVbiosTableStatus::Ok);
  vb::NvVbiosPciIds ids;
  ids.vendor = 0x10de;
  ids.device = 0x1381;
  NvMaxwellVoltConfig c;
  CHECK(nvmaxwell_volt_config(image.rom, nvmaxperf::kVoltGpio, &dcb, &gpio, ids, &c) == NvMaxwellStatus::Ok);
  CHECK(c.has_table);
  CHECK(c.rom == &image.rom);
  CHECK(c.vid_present[0]);
  CHECK(c.vid_present[1]);
  for (uint32_t i = 2; i < 8; ++i) CHECK(!c.vid_present[i]);
  CHECK_EQ(c.vid[0].line, nvmaxperf::kVid0Line);
  CHECK_EQ(c.vid[1].line, nvmaxperf::kVid1Line);
  CHECK_EQ(c.vid[1].log[1], 1u);
  CHECK(c.pwm_gpio);
  CHECK_EQ(c.table.vid_mask, 3u);
  // The regulator built from it works through the table's lines.
  Board b;
  NvMaxwellVolt volt(b.bar0, 0x117, c);
  uint32_t actual = 0;
  CHECK(volt.set(950000, &actual) == NvMaxwellStatus::Ok);
  CHECK(!line_high(b, nvmaxperf::kVid0Line));
  CHECK(line_high(b, nvmaxperf::kVid1Line));
  // The PWM table with the VID_PWM line: PWM mode.
  CHECK(nvmaxwell_volt_config(image.rom, nvmaxperf::kVoltPwm, &dcb, &gpio, ids, &c) == NvMaxwellStatus::Ok);
  NvMaxwellVolt pwm(b.bar0, 0x117, c);
  CHECK(pwm.mode() == NvMaxwellVoltMode::Pwm);
  // Without the GPIO table: the table alone, no VID line.
  CHECK(nvmaxwell_volt_config(image.rom, nvmaxperf::kVoltGpio, nullptr, nullptr, ids, &c) == NvMaxwellStatus::Ok);
  CHECK(!c.vid_present[0]);
  CHECK(!c.pwm_gpio);
  // No table, and a table of an unknown version.
  CHECK(nvmaxwell_volt_config(image.rom, 0, &dcb, &gpio, ids, &c) == NvMaxwellStatus::NoFirmware);
  CHECK(!c.has_table);
  std::vector<uint8_t> bytes = nvmaxperf::perf_vbios();
  bytes[nvmaxperf::kVoltGpio] = 0x60;
  vb::NvVbiosRom rom;
  CHECK(rom.open(ConstByteView(bytes.data(), bytes.size())) == vb::NvVbiosRomStatus::Ok);
  CHECK(nvmaxwell_volt_config(rom, nvmaxperf::kVoltGpio, &dcb, &gpio, ids, &c) == NvMaxwellStatus::BadFirmware);
  CHECK(nvmaxwell_volt_config(rom, nvmaxperf::kVoltGpio, &dcb, &gpio, ids, nullptr) == NvMaxwellStatus::BadArgument);
}

NvMaxwellPerfInputs inputs_for(const Image& image, int32_t speedo = 1500) {
  NvMaxwellPerfInputs in;
  in.rom = &image.rom;
  in.pointers.perf = nvmaxperf::kPerf;
  in.pointers.vmap = nvmaxperf::kVmap;
  in.pointers.cstep = nvmaxperf::kCstep;
  in.chipset = 0x117;
  in.crystal_khz = nvmaxperf::kCrystal;
  in.limits = nvmaxperf::limits();
  in.speedo = speedo;
  return in;
}

void test_perf_init() {
  Image image;
  Board b;
  NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
  NvMaxwellPerf perf(b.bar0, b.time, volt);
  CHECK(!perf.ready());
  CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::Ok);
  CHECK(perf.ready());
  CHECK_EQ(perf.level_count(), 2u);   // the unused entry is skipped
  const NvMaxwellPerfLevel* low = perf.level(0);
  const NvMaxwellPerfLevel* high = perf.level(1);
  CHECK(low && high && !perf.level(2));
  if (!low || !high) return;
  CHECK_EQ(low->pstate, 0x0fu);
  CHECK_EQ(low->voltage_id, 0u);
  // VBIOS positions to register indices: gpc 0, hubk07 2, rop 1, mem, hubk06 7, hubk01 8, vdec 0xe, pmu 0xc.
  CHECK_EQ(low->khz[0], 270000u);
  CHECK_EQ(low->khz[2], 108000u);
  CHECK_EQ(low->khz[1], 270000u);
  CHECK_EQ(low->khz[7], 270000u);
  CHECK_EQ(low->khz[8], 135000u);
  CHECK_EQ(low->khz[0xe], 135000u);
  CHECK_EQ(low->khz[0xc], 108000u);
  CHECK_EQ(low->mem_khz, 1350000u);
  for (uint32_t i : {3u, 4u, 5u, 6u, 9u, 10u, 11u, 13u, 15u}) CHECK_EQ(low->khz[i], 0u);
  CHECK_EQ(high->pstate, 0x00u);
  CHECK_EQ(high->voltage_id, 1u);
  CHECK_EQ(high->khz[0], 621000u);
  CHECK_EQ(high->mem_khz, 2500000u);
  // Clock states: P-state 0x0f has extra 0 (405 MHz, vmap 2); P-state 0x00 extras 1 and 0, highest first. Core domains (gpc, hubk07,
  // rop, hubk06) take the cstep clock, the others the P-state's.
  CHECK_EQ(low->cstate_count, 1u);
  CHECK_EQ(high->cstate_count, 2u);
  const NvMaxwellClockState* s0 = perf.cstate(high->first_cstate);
  const NvMaxwellClockState* s1 = perf.cstate(high->first_cstate + 1);
  CHECK(s0 && s1);
  if (s0 && s1) {
    CHECK_EQ(s0->voltage_id, 1u);
    CHECK_EQ(s0->khz[0], 540000u);
    CHECK_EQ(s0->khz[7], 540000u);
    CHECK_EQ(s0->khz[8], 270000u);
    CHECK_EQ(s1->voltage_id, 2u);
    CHECK_EQ(s1->min_uv, 800000u);
    CHECK_EQ(s1->khz[0], 405000u);
    CHECK_EQ(s1->khz[1], 405000u);
    CHECK_EQ(s1->khz[2], 405000u);
    CHECK_EQ(s1->khz[7], 405000u);
    CHECK_EQ(s1->khz[0xe], 270000u);
  }
  CHECK(!perf.cstate(3));
  // The boot state: the voltage on the lines and the clocks the registers give.
  CHECK(perf.boot_uv_known());
  CHECK_EQ(perf.boot_uv(), 850000u);
  CHECK_EQ(perf.boot_khz()[0], 2700000u);   // VCO A undivided
  CHECK_EQ(perf.boot_mem_khz(), 0u);
  CHECK(perf.voltage_scaling());
  CHECK_EQ(perf.current_level(), -1);
  // The voltage map.
  uint32_t uv = 0;
  CHECK(perf.voltage_for(0, 40, &uv) == NvMaxwellStatus::Ok);
  CHECK_EQ(uv, 900000u);
  CHECK(perf.voltage_for(3, 40, &uv) == NvMaxwellStatus::Ok);
  CHECK_EQ(uv, 1100000u);
  CHECK(perf.voltage_for(9, 40, &uv) == NvMaxwellStatus::BadFirmware);
  CHECK(perf.voltage_for(0, 40, nullptr) == NvMaxwellStatus::BadArgument);
  // Init only reads.
  CHECK(b.bar0.writes().empty());
}

// The position of the first and last write to registers in [from, to).
struct Span {
  int64_t first = -1, last = -1;
};
Span span(const nvmaxtest::Bar0& bar0, uint64_t from, uint64_t to, uint64_t start = 0) {
  Span s;
  const auto writes = bar0.writes();
  for (uint64_t i = start; i < writes.size(); ++i) {
    if (writes[i].offset < from || writes[i].offset >= to) continue;
    if (s.first < 0) s.first = static_cast<int64_t>(i);
    s.last = static_cast<int64_t>(i);
  }
  return s;
}

void check_clocks(Board& b, const uint32_t (&khz)[kNvMaxwellClockIndices]) {
  for (uint32_t i = 0; i < kNvMaxwellClockIndices; ++i) {
    if (khz[i] == 0) continue;
    uint32_t got = 0;
    CHECK(nvmaxwell_clk_read_index(b.bar0, nvmaxperf::kCrystal, i, &got) == NvMaxwellStatus::Ok);
    CHECK_EQ(got, khz[i]);
  }
}

void test_perf_set_level() {
  Image image;
  Board b;
  NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
  NvMaxwellPerf perf(b.bar0, b.time, volt);
  CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::Ok);
  const NvMaxwellPerfLevel& high = *perf.level(1);
  const NvMaxwellPerfLevel& low = *perf.level(0);
  const uint64_t gpio_from = nvmaxperf::line_register(0), gpio_to = nvmaxperf::line_register(32);

  // Up to the high level: the voltage first (850 -> 1000 mV), then the clocks.
  CHECK(perf.set_level(1, -1, 40) == NvMaxwellStatus::Ok);
  const NvMaxwellPerfReport& r = perf.report();
  CHECK(r.status == NvMaxwellStatus::Ok);
  CHECK_EQ(r.level_uv, 1000000u);
  CHECK_EQ(r.target_uv, 1000000u);
  CHECK(!r.floored);
  CHECK_EQ(r.uv_before, 850000u);
  CHECK_EQ(r.uv_after, 1000000u);
  CHECK(r.raised);
  CHECK(!r.lowered);
  CHECK(r.memory_kept);   // 2500 MHz named, the memory stays at its boot clock
  Span gpio = span(b.bar0, gpio_from, gpio_to), clocks = span(b.bar0, 0x137000, 0x137400);
  CHECK(gpio.first >= 0 && clocks.first >= 0);
  CHECK(gpio.last < clocks.first);
  check_clocks(b, high.khz);
  CHECK_EQ(perf.current_level(), 1);
  uint32_t uv = 0;
  CHECK(volt.get(&uv) == NvMaxwellStatus::Ok);
  CHECK_EQ(uv, 1000000u);
  // Nothing of the memory clock was touched.
  CHECK(span(b.bar0, 0x132000, 0x133000).first < 0);
  CHECK(b.bar0.writes_to(kNvMaxwellMemSelect).empty());

  // Down to the low level: the clocks first, then the voltage (1000 -> 900 mV).
  const uint64_t mark = b.bar0.write_count();
  CHECK(perf.set_level(0, -1, 40) == NvMaxwellStatus::Ok);
  CHECK(perf.report().lowered);
  CHECK(!perf.report().raised);
  CHECK_EQ(perf.report().uv_after, 900000u);
  gpio = span(b.bar0, gpio_from, gpio_to, mark);
  clocks = span(b.bar0, 0x137000, 0x137400, mark);
  CHECK(gpio.first >= 0 && clocks.first >= 0);
  CHECK(clocks.last < gpio.first);
  check_clocks(b, low.khz);
  CHECK_EQ(perf.current_level(), 0);

  // A clock state whose voltage (800 mV) is below the boot voltage: the boot voltage is kept (850 mV).
  CHECK(perf.set_level(1, 1, 40) == NvMaxwellStatus::Ok);
  CHECK(perf.report().floored);
  CHECK_EQ(perf.report().level_uv, 800000u);
  CHECK_EQ(perf.report().target_uv, 850000u);
  CHECK_EQ(perf.report().uv_after, 850000u);
  CHECK(perf.report().lowered);
  check_clocks(b, perf.cstate(high.first_cstate + 1)->khz);
  // The highest clock state (540 MHz at 1000 mV).
  CHECK(perf.set_level(1, 0, 40) == NvMaxwellStatus::Ok);
  CHECK(perf.report().raised);
  check_clocks(b, perf.cstate(high.first_cstate)->khz);
  // The same level again changes no voltage.
  CHECK(perf.set_level(1, 0, 40) == NvMaxwellStatus::Ok);
  CHECK(!perf.report().raised && !perf.report().lowered);

  // Bad indices: nothing written.
  const uint64_t before = b.bar0.write_count();
  CHECK(perf.set_level(2, -1, 40) == NvMaxwellStatus::BadArgument);
  CHECK(perf.set_level(1, 2, 40) == NvMaxwellStatus::BadArgument);
  CHECK(perf.set_level(1, -2, 40) == NvMaxwellStatus::BadArgument);
  CHECK(perf.set_level(0, 1, 40) == NvMaxwellStatus::BadArgument);
  CHECK(perf.report().status == NvMaxwellStatus::BadArgument);
  CHECK_EQ(b.bar0.write_count(), before);
}

void test_perf_failures() {
  {
    // Before init and without a usable speedo: Unsupported, nothing written.
    Image image;
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    CHECK(perf.set_level(0, -1, 40) == NvMaxwellStatus::Unsupported);
    CHECK(perf.init(inputs_for(image, 0)) == NvMaxwellStatus::Ok);
    CHECK(!perf.voltage_scaling());
    CHECK(perf.set_level(1, -1, 40) == NvMaxwellStatus::Unsupported);
    CHECK(b.bar0.writes().empty());
  }
  {
    // A regulator that cannot be set (no VID line): Unsupported.
    Image image;
    Board b;
    NvMaxwellVoltConfig c = gpio_config(image);
    c.vid_present[0] = c.vid_present[1] = false;
    NvMaxwellVolt volt(b.bar0, 0x117, c);
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::Ok);
    CHECK(!perf.boot_uv_known());
    CHECK(perf.set_level(1, -1, 40) == NvMaxwellStatus::Unsupported);
    CHECK(b.bar0.writes().empty());
  }
  {
    // A level whose voltage the regulator cannot reach (vmap id 3 = 1100 mV > 1000 mV): nothing changed, clocks included.
    nvmaxperf::PerfVbiosOptions o;
    o.level1_vmap_id = 3;
    Image image(o);
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::Ok);
    CHECK(perf.set_level(1, -1, 40) == NvMaxwellStatus::BadArgument);
    CHECK(b.bar0.writes().empty());
    CHECK_EQ(perf.current_level(), -1);
  }
  {
    // A PLL that never locks: Timeout after the voltage went up; the voltage stays up and no level is current.
    Image image;
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::Ok);
    b.bar0.define(0x137000).on_read([](uint64_t v) { return v & ~uint64_t{1u << 17}; });
    CHECK(perf.set_level(1, -1, 40) == NvMaxwellStatus::Timeout);
    CHECK(perf.report().raised);
    CHECK(perf.report().status == NvMaxwellStatus::Timeout);
    uint32_t uv = 0;
    CHECK(volt.get(&uv) == NvMaxwellStatus::Ok);
    CHECK_EQ(uv, 1000000u);
    CHECK_EQ(perf.current_level(), -1);
  }
  {
    // A clock target that no path can give (a domain source that does not run) fails before anything is written.
    Image image;
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::Ok);
    b.bar0.poke(kNvMaxwellDomainSource + 4 * 8, 1);
    CHECK(perf.set_level(0, -1, 40) == NvMaxwellStatus::Unsupported);
    CHECK(b.bar0.writes().empty());
  }
  {
    // init: no table, a table of another version, a table with only unused entries, bad inputs, a dead GPU.
    Image image;
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    NvMaxwellPerfInputs in = inputs_for(image);
    in.pointers.perf = 0;
    CHECK(perf.init(in) == NvMaxwellStatus::NoFirmware);
    CHECK(!perf.ready());
    nvmaxperf::PerfVbiosOptions o35;
    o35.perf_version = 0x35;
    Image old(o35);
    CHECK(perf.init(inputs_for(old)) == NvMaxwellStatus::Unsupported);
    nvmaxperf::PerfVbiosOptions unused;
    unused.all_unused = true;
    Image empty(unused);
    CHECK(perf.init(inputs_for(empty)) == NvMaxwellStatus::BadFirmware);
    nvmaxperf::PerfVbiosOptions o99;
    o99.perf_version = 0x99;
    Image unknown(o99);
    CHECK(perf.init(inputs_for(unknown)) == NvMaxwellStatus::BadFirmware);
    in = inputs_for(image);
    in.rom = nullptr;
    CHECK(perf.init(in) == NvMaxwellStatus::BadArgument);
    in = inputs_for(image);
    in.crystal_khz = 0;
    CHECK(perf.init(in) == NvMaxwellStatus::BadArgument);
    // Without vmap and cstep: no clock states, id n = n x 10 mV.
    in = inputs_for(image);
    in.pointers.vmap = 0;
    in.pointers.cstep = 0;
    CHECK(perf.init(in) == NvMaxwellStatus::Ok);
    CHECK_EQ(perf.level(1)->cstate_count, 0u);
    uint32_t uv = 0;
    CHECK(perf.voltage_for(95, 40, &uv) == NvMaxwellStatus::Ok);
    CHECK_EQ(uv, 950000u);
    b.bar0.set_dead(true);
    CHECK(perf.init(inputs_for(image)) == NvMaxwellStatus::DeviceLost);
    CHECK(!perf.ready());
  }
  {
    // A truncated image: the performance table runs past the end.
    std::vector<uint8_t> bytes = nvmaxperf::perf_vbios();
    bytes.resize(nvmaxperf::kPerf + 0x10);
    vb::NvVbiosRom rom;
    (void)rom.open(ConstByteView(bytes.data(), bytes.size()));
    Image image;
    Board b;
    NvMaxwellVolt volt(b.bar0, 0x117, gpio_config(image));
    NvMaxwellPerf perf(b.bar0, b.time, volt);
    NvMaxwellPerfInputs in = inputs_for(image);
    in.rom = &rom;
    const NvMaxwellStatus s = perf.init(in);
    CHECK(s == NvMaxwellStatus::BadFirmware || s == NvMaxwellStatus::NoFirmware);
    CHECK(!perf.ready());
  }
}

// Every single-byte corruption of the tables (bit flips across the perf, vmap, cstep and voltage tables): init and set_level either
// succeed or fail with a status, never read outside the image (ASan) and never hang.
void test_perf_bit_flips() {
  const std::vector<uint8_t> clean = nvmaxperf::perf_vbios();
  uint32_t ok = 0, failed = 0;
  for (uint32_t at = nvmaxperf::kPerf; at < nvmaxperf::kVoltPwm; ++at) {
    for (uint8_t bit : {0, 3, 7}) {
      std::vector<uint8_t> bytes = clean;
      bytes[at] ^= static_cast<uint8_t>(1u << bit);
      vb::NvVbiosRom rom;
      if (rom.open(ConstByteView(bytes.data(), bytes.size())) != vb::NvVbiosRomStatus::Ok) continue;
      Board b;
      NvMaxwellVoltConfig c;
      if (nvmaxwell_volt_config(rom, nvmaxperf::kVoltGpio, nullptr, nullptr, vb::NvVbiosPciIds{}, &c) == NvMaxwellStatus::Ok) {
        c.vid_present[0] = c.vid_present[1] = true;
        c.vid[0] = vid_entry(nvmaxperf::kVid0Line, 0x04);
        c.vid[1] = vid_entry(nvmaxperf::kVid1Line, 0x05);
      }
      NvMaxwellVolt volt(b.bar0, 0x117, c);
      NvMaxwellPerf perf(b.bar0, b.time, volt);
      NvMaxwellPerfInputs in;
      in.rom = &rom;
      in.pointers.perf = nvmaxperf::kPerf;
      in.pointers.vmap = nvmaxperf::kVmap;
      in.pointers.cstep = nvmaxperf::kCstep;
      in.chipset = 0x117;
      in.crystal_khz = nvmaxperf::kCrystal;
      in.limits = nvmaxperf::limits();
      in.speedo = 1500;
      if (perf.init(in) != NvMaxwellStatus::Ok) {
        ++failed;
        continue;
      }
      for (uint32_t l = 0; l < perf.level_count(); ++l) {
        (void)perf.set_level(l, -1, 40);
        for (uint32_t s = 0; s < perf.level(l)->cstate_count; ++s) (void)perf.set_level(l, static_cast<int32_t>(s), 40);
      }
      ++ok;
    }
  }
  CHECK(ok > 0);
  CHECK(failed > 0);
}

}  // namespace

int main() {
  test_speedo();
  test_volt_gpio();
  test_volt_gpio_partial();
  test_volt_pwm();
  test_volt_config();
  test_perf_init();
  test_perf_set_level();
  test_perf_failures();
  test_perf_bit_flips();
  return nvmaxtest::report("NvMaxwellPerfTest");
}
