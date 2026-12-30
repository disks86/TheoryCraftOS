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

// The performance levels inside the started device (docs/Hardware/Nvidia/MaxwellPascal.md 15: GM107 / GM108 use the Kepler clock and
// voltage code, NVE0Kepler.md 15.1 and 15.2) on the board model (FakeNvMaxwellBoard) with a VBIOS in its PROM window that carries BIT 'P'
// v2 (perf 0x40, voltage 0x50 in GPIO VID mode, vmap 0x20, cstep 0x10: the tables of tests/FakeNvMaxwellPerf.hpp), BIT 'C' v2 with a
// PLL limits table 0x40 that lists the gpc PLL 0x137000, and a DCB 4.1 whose GPIO table names the VID lines. Checks that the device
// wires the VBIOS pointers, the DCB GPIO table, the PLL limits, the speedo fuse and the sensor temperature into NvMaxwellPerf: the
// levels are offered, nothing is reclocked at start, set_performance_level() raises the voltage on the VID lines before the clocks
// (gpc on its PLL with the VBIOS limits, the rest on their dividers), and stop() takes the levels down. A board without a usable speedo
// offers the levels without voltage scaling and refuses a change with nothing written.
#include <stdio.h>
#include <string.h>
#include <string>
#include "FakeNvMaxwellBoard.hpp"
#include "FakeNvMaxwellPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"

using namespace hardware;
using namespace hardware::nv_maxwell;
using nvmtest::FakeNvMaxwellBoard;

namespace {

constexpr uint32_t kBitP = 0x1000, kBitC = 0x1100, kPllTable = 0x1200, kGpcLimits = 0x1300, kDcb = 0x600;

NvMaxwellDeviceConfig config_for(FakeNvMaxwellBoard& b, uint16_t device) {
  NvMaxwellDeviceConfig c;
  c.allocator = &b.arena;
  c.bar0 = &b.bar0;
  c.time = &b.time;
  c.firmware = &b.firmware;
  c.pci_device = device;
  c.subsystem_vendor = 0x1043;
  c.subsystem_device = 0x8517;
  c.bar1_bytes = nvmtest::kBoardBar1Bytes;
  c.bar2_bytes = nvmtest::kBoardBar2Bytes;
  return c;
}

// VideoBios.md 6 / VideoBios.PerfTables.md 2-4, 7 / VideoBios.md 12 (PLL limits 0x40) / VideoBios.md "DCB" 4.1 and "GPIO table".
std::vector<uint8_t> perf_board_vbios(uint16_t device) {
  nvvbiostest::VbiosBuilder b(0x8000);
  b.image(0, 0x8000 / 512, 0x00, true, 0x40, device);
  b.bit(0x100, {{'P', 2, 0x3c, kBitP}, {'C', 2, 4, kBitC}});
  nvmaxperf::write_perf_tables(b);
  // BIT 'P' v2: +0 perf, +0x0c voltage, +0x20 vmap, +0x34 cstep (no boost table).
  b.u32(kBitP + 0x00, nvmaxperf::kPerf);
  b.u32(kBitP + 0x0c, nvmaxperf::kVoltGpio);
  b.u32(kBitP + 0x20, nvmaxperf::kVmap);
  b.u32(kBitP + 0x34, nvmaxperf::kCstep);
  // BIT 'C' v2: +0 the PLL limits table (32 bits). Table 0x40: version, header 4, entry 11, one entry: type, limits pointer, register, ref.
  b.u32(kBitC, kPllTable);
  b.bytes(kPllTable, {0x40, 4, 11, 1});
  b.u8(kPllTable + 4, 0x00);
  b.u16(kPllTable + 4 + 1, kGpcLimits);
  b.u32(kPllTable + 4 + 3, 0x137000);
  b.u16(kPllTable + 4 + 9, 0);   // reference 0: the crystal
  // gpc PLL: VCO 1000 - 2000 MHz, input 13 - 50 MHz, M 1 - 255, N 8 - 255, P 1 - 63.
  b.u16(kGpcLimits + 0, 1000);
  b.u16(kGpcLimits + 2, 2000);
  b.u16(kGpcLimits + 4, 13);
  b.u16(kGpcLimits + 6, 50);
  b.bytes(kGpcLimits + 8, {1, 255, 8, 255, 1, 63});
  // DCB 4.1 without outputs: version, header length, entry count 0, entry length 8; +6 signature; +0x0a the GPIO table.
  b.u16(0x36, kDcb);
  b.bytes(kDcb, {0x41, 0x17, 0, 8});
  b.u32(kDcb + 0x06, 0x4edcbdcbu);
  b.u16(kDcb + 0x0a, nvmaxperf::kGpio);
  b.fix_checksum(0, 0x8000, 0x7fff);
  return b.rom;
}

// The VBIOS in the PROM window (0x300000), the clock tree and GPIO lines of FakeNvMaxwellPerf.hpp, and the GR topology (with a VBIOS
// image GM107's PGRAPH stage reads the topology first; without nouveau's GR files it is then skipped, so the device runs without it).
void prepare(FakeNvMaxwellBoard& b) {
  b.model_gr();
  const std::vector<uint8_t> rom = perf_board_vbios(0x1380);
  for (size_t at = 0; at + 4 <= rom.size(); at += 4) {
    const uint32_t word = uint32_t{rom[at]} | uint32_t{rom[at + 1]} << 8 | uint32_t{rom[at + 2]} << 16 | uint32_t{rom[at + 3]} << 24;
    b.bar0.poke(0x300000 + at, word);
  }
  nvmaxperf::model_clocks_and_gpio(b.bar0);
}

uint32_t clock(FakeNvMaxwellBoard& b, uint32_t index) {
  uint32_t khz = 0;
  CHECK(nvmaxwell_clk_read_index(b.bar0, nvmaxperf::kCrystal, index, &khz) == NvMaxwellStatus::Ok);
  return khz;
}

bool line_high(FakeNvMaxwellBoard& b, uint8_t line) { return (b.bar0.read32(nvmaxperf::line_register(line)) & 0x4000) != 0; }

size_t first_write(const FakeNvMaxwellBoard& b, uint64_t from, uint64_t to) {
  const auto& writes = b.bar0.writes();
  for (size_t i = 0; i < writes.size(); ++i)
    if (writes[i].offset >= from && writes[i].offset < to) return i;
  return SIZE_MAX;
}
size_t last_write(const FakeNvMaxwellBoard& b, uint64_t from, uint64_t to) {
  const auto& writes = b.bar0.writes();
  size_t last = SIZE_MAX;
  for (size_t i = 0; i < writes.size(); ++i)
    if (writes[i].offset >= from && writes[i].offset < to) last = i;
  return last;
}

void test_levels() {
  FakeNvMaxwellBoard b(0x117, 0x1380);
  prepare(b);
  b.bar0.poke(kNvMaxwellSpeedoFuse, 1987);
  {
    NvMaxwellDevice d(config_for(b, 0x1380));
    CHECK(d.start() == NvMaxwellStatus::Ok);
    if (!d.running()) printf("  start: %s\n", d.status());
    CHECK(d.perf() != nullptr);
    if (d.perf_missing()[0]) printf("  perf: %s\n", d.perf_missing());
    CHECK(d.perf_missing()[0] == 0);
    if (d.perf() == nullptr) return;
    const NvMaxwellPerf& perf = *d.perf();
    CHECK(perf.ready() && perf.voltage_scaling());
    CHECK_EQ(perf.level_count(), 2u);
    CHECK_EQ(perf.boot_uv(), 850000u);   // VID lines undriven: VID 0
    CHECK_EQ(perf.boot_khz()[0], 2700000u);   // gpc on VCO A, undivided
    CHECK_EQ(perf.current_level(), -1);
    // Nothing reclocked at start: no clock register and no GPIO line written.
    CHECK(first_write(b, 0x137000, 0x137400) == SIZE_MAX);
    CHECK(first_write(b, nvmaxperf::line_register(0), nvmaxperf::line_register(32)) == SIZE_MAX);
    // The speedo was read (0x122634 = 0, the fuse, 0x122634 = 0x41).
    CHECK((b.bar0.writes_to(kNvMaxwellSpeedoControl) == std::vector<uint64_t>{0, 0x41}));

    // Level 1 (P0): vmap id 1 = 1000 mV, so VID 3 (both lines high) before any clock register.
    b.bar0.clear_log();
    CHECK(d.set_performance_level(1) == NvMaxwellStatus::Ok);
    const NvMaxwellPerfReport& r = perf.report();
    CHECK(r.status == NvMaxwellStatus::Ok && r.raised && !r.lowered && !r.floored);
    CHECK_EQ(r.uv_before, 850000u);
    CHECK_EQ(r.uv_after, 1000000u);
    CHECK(r.memory_kept);
    CHECK(line_high(b, nvmaxperf::kVid0Line) && line_high(b, nvmaxperf::kVid1Line));
    const size_t gpio_last = last_write(b, nvmaxperf::line_register(0), nvmaxperf::line_register(32));
    const size_t clocks_first = first_write(b, 0x137000, 0x137400);
    CHECK(gpio_last != SIZE_MAX && clocks_first != SIZE_MAX && gpio_last < clocks_first);
    // gpc 621 MHz exactly through its PLL with the VBIOS limits: P = 2000 / 621 = 3, M 1, N = 621 * 3 / 27 = 69; select bit 0 set.
    CHECK_EQ(b.bar0.peek(0x137004), 3u << 16 | 69u << 8 | 1u);
    CHECK((b.bar0.peek(0x137100) & 1) != 0);
    CHECK_EQ(clock(b, 0x0), 621000u);
    // The PLLs the table does not list stay off; the domains run from their dividers.
    CHECK((b.bar0.peek(0x137100) & 0x6) == 0);
    CHECK_EQ(clock(b, 0x1), 540000u);   // rop
    CHECK_EQ(clock(b, 0x2), 540000u);   // hubk07
    CHECK_EQ(clock(b, 0x7), 540000u);   // hubk06
    CHECK_EQ(clock(b, 0x8), 270000u);   // hubk01
    CHECK_EQ(clock(b, 0xc), 108000u);   // pmu
    CHECK_EQ(clock(b, 0xe), 270000u);   // vdec
    CHECK_EQ(perf.current_level(), 1);
    // The memory clock is not touched (15.3 gap).
    CHECK(first_write(b, 0x132000, 0x133000) == SIZE_MAX);
    CHECK(b.bar0.writes_to(kNvMaxwellMemSelect).empty());

    // Back down to level 0 (vmap id 0 = 900 mV): clocks first, then the voltage.
    b.bar0.clear_log();
    CHECK(d.set_performance_level(0) == NvMaxwellStatus::Ok);
    CHECK(perf.report().lowered && !perf.report().raised);
    CHECK_EQ(perf.report().uv_after, 900000u);
    CHECK(last_write(b, 0x137000, 0x137400) < first_write(b, nvmaxperf::line_register(0), nvmaxperf::line_register(32)));
    CHECK_EQ(clock(b, 0x0), 270000u);
    // A level the table does not have: refused, nothing written.
    b.bar0.clear_log();
    CHECK(d.set_performance_level(2) == NvMaxwellStatus::BadArgument);
    CHECK(d.set_performance_level(1, 5) == NvMaxwellStatus::BadArgument);
    CHECK(b.bar0.writes().empty());

    d.stop();
    CHECK(d.perf() == nullptr);
    CHECK(d.set_performance_level(1) == NvMaxwellStatus::Unsupported);
  }
}

void test_no_speedo() {
  // Speedo fuse 0: the levels are read but there is no voltage scaling, so no level can be set and nothing is written.
  FakeNvMaxwellBoard b(0x117, 0x1380);
  prepare(b);
  NvMaxwellDevice d(config_for(b, 0x1380));
  CHECK(d.start() == NvMaxwellStatus::Ok);
  CHECK(d.perf() != nullptr && !d.perf()->voltage_scaling());
  CHECK(strstr(d.perf_missing(), "no voltage scaling") != nullptr);
  b.bar0.clear_log();
  CHECK(d.set_performance_level(1) == NvMaxwellStatus::Unsupported);
  CHECK(b.bar0.writes().empty());
  d.stop();
}

void test_speedo_dead_read() {
  // A speedo fuse that reads as a PRI error: the device runs on with its boot clocks and says why.
  FakeNvMaxwellBoard b(0x117, 0x1380);
  prepare(b);
  b.bar0.poke(kNvMaxwellSpeedoFuse, 0xbadf1200);
  NvMaxwellDevice d(config_for(b, 0x1380));
  CHECK(d.start() == NvMaxwellStatus::Ok);
  CHECK(d.perf() == nullptr);
  CHECK(strstr(d.perf_missing(), "speedo fuse") != nullptr);
  CHECK(d.set_performance_level(0) == NvMaxwellStatus::Unsupported);
  d.stop();
}

}  // namespace

int main() {
  test_levels();
  test_no_speedo();
  test_speedo_dead_read();
  return nvmaxtest::report("NvMaxwellDevicePerfTest");
}
