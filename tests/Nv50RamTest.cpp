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

// I4 of the NV50 unit (docs/Hardware/Nvidia/NV50Tesla.md 15.6 "G80 to GT200"): the timing words T0-T8 and the GDDR3 mode registers
// worked out by hand from the document's tables for chosen VBIOS values (the arithmetic is in the comments), the vblank head of
// section 12, and the whole script executed by the HWSQ model of tests/FakeNv50Hwsq.hpp (15.2): the order of the steps, which writes
// happen with memory paused, the GPIO drive of the ODT and FBVDDQ lines, the 0x100710-0x10071c rebuild and the registers afterwards.
// Refusals (memory type, chip family, table versions, missing entries), truncated and bit-flipped tables, a dead device and a
// sequencer that never finishes.
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50Hwsq.hpp"
#include "FakeNvVbiosImage.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ram.hpp"

using namespace hardware::nv_nv50;
namespace vb = hardware::nv_vbios;
namespace mf = hardware::nv_memfifo;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;

namespace {

constexpr uint32_t kPerf = 0x1000, kTiming = 0x1100, kGpio = 0x1200, kRomSize = 0x2000;
constexpr uint32_t kEntryLength = 0x18, kSubSize = 11, kSubCount = 2, kStride = kEntryLength + kSubCount * kSubSize;
constexpr uint32_t kRamcfg = 1;   // the board's RAM configuration
constexpr uint32_t kCrystal = 27000;

// The timing entry: WR 8, WTR 4, CL 9, RC 0x20, RFC 0x30, RAS 0x18, RP 9, RCDRD 9, RCDWR 7, RRD 5, +0x0d 0x0b, ODT 1, +0x12 3, CWL 4.
void put_timing(VbiosBuilder& b) {
  b.bytes(kTiming, {0x10, 4, 1, 0x14});
  b.bytes(kTiming + 4, {8, 4, 9, 0x20, 0, 0x30, 0, 0x18, 0, 9, 9, 7, 5, 0x0b, 1, 0, 0, 0, 3, 4});
}

VbiosBuilder image() {
  VbiosBuilder b(kRomSize);
  b.image(0, kRomSize / 512, 0, true);
  // Perf 0x35: two entries of 0x18 bytes, each with two 11-byte RAM configuration sub-entries.
  b.bytes(kPerf, {0x35, 6, 2, kEntryLength, kSubCount, kSubSize});
  // Entry 0: P-state 3, memory 300 MHz. Entry 1: P-state 0x0f, memory 800 MHz, memory map +0x16 = 0x60, +0x17 = 0x02.
  const uint32_t e0 = kPerf + 6, e1 = kPerf + 6 + kStride;
  b.u8(e0, 0x03);
  b.u16(e0 + 0x0c, 300);
  b.u8(e1, 0x0f);
  b.u16(e1 + 0x0c, 800);
  b.u8(e1 + 0x16, 0x60);
  b.u8(e1 + 0x17, 0x02);
  // Entry 1, ramcfg 1: timing 0; byte 3 = 0x13 (0x01, 0x02, RON); byte 4 = 0x24 (0x04, 0x20); bytes 5-9 = 0x11-0x15.
  const uint32_t rc = e1 + kEntryLength + kRamcfg * kSubSize;
  b.bytes(rc, {0, 0, 0, 0x13, 0x24, 0x11, 0x12, 0x13, 0x14, 0x15, 0});
  // Entry 0's ramcfg 1 names no timing entry (0xff).
  b.bytes(e0 + kEntryLength + kRamcfg * kSubSize, {0, 0xff, 0, 0x84, 0, 0, 0, 0, 0, 0, 0});
  put_timing(b);
  // GPIO 4.0: ODT (0x2e) on line 9 and FBVDDQ (0x18) on line 12, both "logical 1 = out 1" (log[1] = 1).
  b.bytes(kGpio, {0x40, 4, 2, 4});
  b.u32(kGpio + 4, 9u | 0x2eu << 8 | 1u << 29);
  b.u32(kGpio + 8, 12u | 0x18u << 8 | 1u << 29);
  return b;
}

Nv50PllLimits mpll_limits() {
  Nv50PllLimits l;
  l.vco_min = 500000;
  l.vco_max = 1600000;
  l.in_min = 5000;
  l.in_max = 30000;
  l.p_min = 0;
  l.p_max = 6;
  l.p_bias = 2;
  return l;
}

struct Rig {
  explicit Rig(uint16_t chipset, VbiosBuilder builder = image()) : chip(nv50test::chip(chipset)), b(std::move(builder)) {
    bar0.poke(0, (uint32_t{chipset} << 20) | 0xa1);
    CHECK(rom.open(b.view()) == vb::NvVbiosRomStatus::Ok);
    bios.rom = &rom;
    perf_ok = vb::parse_perf_header(rom, kPerf, false, &bios.perf) == vb::NvVbiosTableStatus::Ok;
    bios.has_timing_table = vb::parse_timing(rom, kTiming, &bios.timing) == vb::NvVbiosTableStatus::Ok;
    bios.ramcfg = kRamcfg;
    gpio.address = kGpio;
    gpio.version = 0x40;
    gpio.header_length = 4;
    gpio.entry_count = 2;
    gpio.entry_length = 4;
    bios.gpio = &gpio;
    bios.mpll = mpll_limits();
    bios.mpll_ref_khz = kCrystal;
    // Registers before the reclock.
    for (uint32_t i = 0; i < 9; ++i) bar0.poke(kRamTiming0 + 4 * i, 0xa5a50000u | i);
    bar0.poke(kRamMr0, 0x10f74);
    bar0.poke(kRamMr1, 0x203fc);
    bar0.poke(kRamMr2, 0);
    bar0.poke(0x100710, 0x27f);
    bar0.poke(0x100714, 0xf0000120);
    bar0.poke(0x100718, 0x100);
    bar0.poke(0x10071c, 0x100);
    bar0.poke(0x100200, 0x1800);
    bar0.poke(0x10021c, 0x10000);
    bar0.poke(0x10053c, 0x1000);
    bar0.poke(kPllM, 0x80010000);
    bar0.poke(kRamMpllCoef, 0xabcd0000);
    // Head 0 1920x1080 and head 1 1920x1200, both on: head 1 is the larger.
    bar0.poke(kRamHeadEnable, 0x202);
    bar0.poke(kRamHeadMode, 1080u << 16 | 1920);
    bar0.poke(kRamHeadMode + kRamHeadStride, 1200u << 16 | 1920);
  }
  Nv50Chip chip;
  VbiosBuilder b;
  vb::NvVbiosRom rom;
  vb::NvVbiosGpioTable gpio;
  Nv50RamBios bios;
  bool perf_ok = false;
  RegisterModel bar0{"bar0", 0x1000000};
};

void timings() {
  vb::NvVbiosTiming10 t;
  t.t_wr = 8, t.t_wtr = 4, t.cl = 9, t.t_rc = 0x20, t.t_rfc = 0x30, t.t_ras = 0x18, t.t_rp = 9, t.t_rcd_read = 9, t.t_rcd_write = 7;
  t.t_rrd = 5, t.unk13 = 0x0b, t.odt = 1, t.unk18 = 3, t.cwl = 4;
  const uint32_t current[9] = {0, 0, 0, 0, 0xa5a50000, 0, 0, 0x12345678, 0x9abcdef0};
  Nv50RamTimings r;
  CHECK(nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr3, &t, false, current, &r));
  // T0 RP RAS RFC RC; T1 WR+1+CWL = 13, max(3, 1), WTR+1+CWL = 9, 3+CL-CWL = 8; T2 CWL-1, RRD, RCDWR, RCDRD.
  CHECK(r.word[0] == 0x09183020 && r.word[1] == 0x0d030908 && r.word[2] == 0x03050709);
  // T3 u-2+CL = 0x1d, u = 0x16, CL-1, CL-1; T4 keeps 31:16, field 0x0d twice; T5 RFC, max(RCD) 9, CL+2 = 11, RP.
  CHECK(r.word[3] == 0x1d160808 && r.word[4] == 0xa5a50b0b && r.word[5] == 0x30090b09);
  // T6 (0x2b+5) << 16 | max(2, 1) << 8 | 0x2e+5; T7 bits 23:16 = CL-1; T8 bits 7:0 = CL-2.
  CHECK(r.word[6] == 0x00300233 && r.word[7] == 0x12085678 && r.word[8] == 0x9abcde07);
  CHECK(r.cl == 9 && r.cwl == 4 && r.wr == 8);
  // DDR2: T5 CL+3, T8 CL-4.
  CHECK(nv50_ram_timings(0x84, mf::NvMemFifoRamType::Ddr2, &t, false, current, &r));
  CHECK((r.word[5] & 0xff00) == 0x0c00 && (r.word[8] & 0xff) == 5);
  // GT200 with the memory-map bit: u = 0x1a; T6 (0x2d+5+1) << 16 | CWL << 8 | 0x2f+5.
  CHECK(nv50_ram_timings(0xa0, mf::NvMemFifoRamType::Gddr3, &t, true, current, &r));
  CHECK(r.word[3] == 0x211a0808 && r.word[6] == 0x00330434);
  CHECK(nv50_ram_timings(0xa0, mf::NvMemFifoRamType::Gddr3, &t, false, current, &r) && r.word[3] == 0x20190808);
  // No CWL in the entry: GDDR3 takes T2 bits 31:24 + 1, DDR2 CL - 1.
  t.cwl = 0;
  const uint32_t t2[9] = {0, 0, 0x05000000, 0, 0, 0, 0, 0, 0};
  CHECK(nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr3, &t, false, t2, &r) && r.cwl == 6);
  CHECK(nv50_ram_timings(0x84, mf::NvMemFifoRamType::Ddr2, &t, false, t2, &r) && r.cwl == 8);
  // No timing entry: the words stay, CL = T3 + 1 = 10, CWL = T2 >> 24 + 1 = 6, WR = (T1 >> 24) - 1 - CWL = 0x12 - 7 = 11.
  const uint32_t derived[9] = {1, 0x12000000, 0x05000000, 0x09, 5, 6, 7, 8, 9};
  CHECK(nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr3, nullptr, false, derived, &r));
  CHECK(r.cl == 10 && r.cwl == 6 && r.wr == 11 && r.word[0] == 1 && r.word[8] == 9);
  // Refusals: another memory type, CL below 4, CWL far above CL, a field that does not fit a byte.
  t.cwl = 4;
  CHECK(!nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr5, &t, false, current, &r));
  vb::NvVbiosTiming10 low = t;
  low.cl = 3;
  CHECK(!nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr3, &low, false, current, &r));
  vb::NvVbiosTiming10 wide = t;
  wide.cwl = 20;
  CHECK(!nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr3, &wide, false, current, &r));
  vb::NvVbiosTiming10 big = t;
  big.cl = 250;
  big.cwl = 249;
  CHECK(!nv50_ram_timings(0x84, mf::NvMemFifoRamType::Gddr3, &big, false, current, &r));
}

void mode_registers() {
  // CL 9 (low code 1), CWL 4, WR 8 (code 5), ODT 1, RON 2, DLL on. MR0: ~0xf74 kept, CWL << 9, code bits 2:0 << 4, bit 3 >> 1.
  uint32_t mr[3] = {0x10f74, 0x203fc, 0};
  CHECK(nv50_gddr3_mode_registers(9, 4, 8, 1, 2, true, mr));
  CHECK(mr[0] == 0x10810 && mr[1] == 0x20294);
  // CL 12 low = code 8 (bit 3 into MR0 bit 2); WR 12 = code 1; DLL off sets bit 6; ODT < 0 keeps MR1's field (3).
  uint32_t m2[3] = {0, 0xc, 0};
  CHECK(nv50_gddr3_mode_registers(12, 7, 12, -1, 0, false, m2));
  CHECK(m2[0] == (7u << 9 | 4u) && m2[1] == (0xcu | 0x10u | 0x40u));
  // The high table (MR2 bit 0): CL 16 = code 0, CL 17 = 1, CL 9 has none.
  uint32_t m3[3] = {0, 0, 1};
  CHECK(nv50_gddr3_mode_registers(16, 3, 4, 0, 0, true, m3) && m3[0] == (3u << 9));
  m3[0] = 0;
  CHECK(nv50_gddr3_mode_registers(17, 3, 4, 0, 0, true, m3) && m3[0] == (3u << 9 | 0x10u));
  CHECK(!nv50_gddr3_mode_registers(9, 3, 4, 0, 0, true, m3));
  // Values without a code: CL 6, CL 18, WR 3, WR 14; CWL 0 and 8.
  uint32_t m4[3] = {0, 0, 0};
  CHECK(!nv50_gddr3_mode_registers(6, 3, 8, 0, 0, true, m4));
  CHECK(!nv50_gddr3_mode_registers(18, 3, 8, 0, 0, true, m4));
  CHECK(!nv50_gddr3_mode_registers(9, 3, 3, 0, 0, true, m4));
  CHECK(!nv50_gddr3_mode_registers(9, 3, 14, 0, 0, true, m4));
  CHECK(!nv50_gddr3_mode_registers(9, 0, 8, 0, 0, true, m4));
  CHECK(!nv50_gddr3_mode_registers(9, 8, 8, 0, 0, true, m4));
  CHECK(m4[0] == 0 && m4[1] == 0);   // untouched on refusal
}

void vblank_head() {
  Rig r(0x84);
  CHECK(nv50_ram_vblank_event(r.bar0) == kHwsqEventHead1Vblank);
  r.bar0.poke(kRamHeadEnable, 0x002);
  CHECK(nv50_ram_vblank_event(r.bar0) == kHwsqEventHead0Vblank);
  r.bar0.poke(kRamHeadEnable, 0x202);
  r.bar0.poke(kRamHeadMode, 1440u << 16 | 2560);
  CHECK(nv50_ram_vblank_event(r.bar0) == kHwsqEventHead0Vblank);
  r.bar0.poke(kRamHeadEnable, 0);
  CHECK(nv50_ram_vblank_event(r.bar0) == 0xff);
}

void plan() {
  Rig r(0x84);
  CHECK(r.perf_ok && r.bios.has_timing_table);
  Nv50RamPlan p;
  // 400 MHz: entry 0 (300 MHz) is below, entry 1 (800 MHz) is the first at least the target.
  CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::Ok);
  CHECK(p.perf_index == 1 && p.perf_memory_khz == 800000 && p.has_timing && p.odt && !p.dll_off && !p.fbvddq);
  CHECK(p.map_16_20 && p.map_16_40 && p.map_17_02);
  CHECK(p.timings.word[0] == 0x09183020 && p.timings.word[3] == 0x1d160808 && p.mr0 == 0x10810 && p.mr1 == 0x20294);
  const Nv50PllSolution expect = nv50_pll_search(mpll_limits(), kCrystal, 800000);
  CHECK(expect.khz != 0 && p.mpll.n == expect.n && p.mpll.m == expect.m && p.mpll.p == expect.p);
  // > 750 MHz: 0x80000000 | bias 2 << 19 | P << 22 | P << 16.
  CHECK(p.mpll_word == (0x80000000u | 2u << 19 | expect.p << 22 | expect.p << 16));
  CHECK(p.vblank_event == kHwsqEventHead1Vblank);
  CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 400000, &p) == Nv50RamStatus::Ok && p.perf_index == 1);
  // 300 MHz: entry 0, whose ramcfg names no timing entry: the words stay (CL from T3 = 3 + 1 = 4 has no MR code: refused).
  CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 300000, &p) == Nv50RamStatus::BadTiming);
  // Present words that give CL 9, CWL 4, WR 8: T3 = 8, T2 = 3 << 24, T1 = (8 + 1 + 4) << 24.
  r.bar0.poke(kRamTiming0 + 12, 8);
  r.bar0.poke(kRamTiming0 + 8, 3u << 24);
  r.bar0.poke(kRamTiming0 + 4, 13u << 24);
  CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 300000, &p) == Nv50RamStatus::Ok);
  CHECK(p.perf_index == 0 && !p.has_timing && !p.odt && p.dll_off && p.fbvddq && p.timings.word[3] == 8 && p.timings.cl == 9);
  // Entry 0's ramcfg: byte 3 = 0x84 (DLL off, FBVDDQ): MR1 bit 6 set, ODT kept from MR1 (0x203fc: 3).
  CHECK((p.mr1 & 0x40) != 0 && ((p.mr1 >> 2) & 3) == 3);
  // At most 750 MHz: 0x90000000.
  CHECK((p.mpll_word & 0xf0000000u) == 0x90000000u);
  // Nothing high enough.
  CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 900000, &p) == Nv50RamStatus::NotFound);
}

void refusals() {
  Nv50RamPlan p;
  {
    Rig r(0x84);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Ddr2, r.bios, 800000, &p) == Nv50RamStatus::Unsupported);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr5, r.bios, 800000, &p) == Nv50RamStatus::Unsupported);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 0, &p) == Nv50RamStatus::BadArgument);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, nullptr) == Nv50RamStatus::BadArgument);
    Nv50RamBios none = r.bios;
    none.rom = nullptr;
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, none, 800000, &p) == Nv50RamStatus::BadArgument);
    Nv50RamBios no_perf = r.bios;
    no_perf.perf = vb::NvVbiosPerfHeader();
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, no_perf, 800000, &p) == Nv50RamStatus::NotFound);
    // No MPLL coefficients: no M brings the 27 MHz reference into the input range.
    Nv50RamBios slow = r.bios;
    slow.mpll.in_min = 100000;
    slow.mpll.in_max = 200000;
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, slow, 800000, &p) == Nv50RamStatus::NoSolution);
    r.bar0.set_dead(true);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::DeviceLost);
  }
  // The GT215 family (MEMX, I3b) and MCP7x / MCP89.
  for (const uint16_t chipset : {uint16_t{0xa3}, uint16_t{0xa5}, uint16_t{0xa8}, uint16_t{0xaf}, uint16_t{0xaa}, uint16_t{0xac}}) {
    Rig r(chipset);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::Unsupported);
  }
  // Perf 0x25 (no ramcfg sub-entries this unit reads) and a BMP-form table.
  {
    VbiosBuilder b = image();
    b.u8(kPerf, 0x25);
    Rig r(0x84, b);
    CHECK(r.perf_ok);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::Unsupported);
  }
  // The board's ramcfg past the sub-entries: unreadable.
  {
    Rig r(0x84);
    r.bios.ramcfg = 5;
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::BadTable);
  }
  // A timing index past the table: no timing entry (the present words); a timing CL without a code: BadTiming.
  {
    VbiosBuilder b = image();
    b.u8(kPerf + 6 + kStride + kEntryLength + kRamcfg * kSubSize + 1, 4);
    Rig r(0x84, b);
    r.bar0.poke(kRamTiming0 + 12, 8);
    r.bar0.poke(kRamTiming0 + 8, 3u << 24);
    r.bar0.poke(kRamTiming0 + 4, 13u << 24);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::Ok && !p.has_timing);
  }
  {
    VbiosBuilder b = image();
    b.u8(kTiming + 4 + 2, 6);   // CL 6
    Rig r(0x84, b);
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::BadTiming);
  }
}

// The whole script on the HWSQ model.
void script_run(uint16_t chipset) {
  Rig r(chipset);
  drivertest::FakeDriverTime time;
  nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
  Nv50RamPlan p;
  const Nv50RamStatus status = nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p);
  if (status != Nv50RamStatus::Ok) printf("script_run 0x%x: %s\n", chipset, nv50_ram_status_name(status));
  CHECK(status == Nv50RamStatus::Ok);
  CHECK(sequencer.runs == 1 && sequencer.logged("end"));
  const auto at = [&](const std::string& line) { return sequencer.position(line); };
  // Step 3: vblank of head 1 (event 3, 0 then 1), display fetch, PFIFO frozen, 8 us, pause, 2 us.
  const int v0 = at("event 3 = 0"), v1 = at("event 3 = 1"), fetch = at("w 0x611200 0x3300"), freeze = at("w 0x2504 0x1");
  const int pause = at("flag 16 = 1"), resume = at("flag 16 = 0");
  CHECK(v0 >= 0 && v0 < v1 && v1 < fetch && fetch < freeze && freeze < pause && pause < resume);
  CHECK(at("event 0 = 1") == pause + 1 && at("event 0 = 0") == resume + 1);
  // Step 2 (G84 <= G96, ramcfg 3/0x02 set): 0x100710 bit 9 kept; 0x100200 bit 11 cleared before the vblank.
  CHECK(at("w 0x100200 0x1000") >= 0 && at("w 0x100200 0x1000") < v0);
  // Step 4: ODT line 9 on (0xe108 bits 5:4 = 3) while memory is paused.
  const int odt = at("w 0xe108 0x30 paused");
  CHECK(odt > pause);
  // Step 5.
  const int pre = at("w 0x1002d4 0x1 paused"), self = at("w 0x1002dc 0x1 paused");
  CHECK(pre > odt && self > pre && at("w 0x1002d0 0x1 paused") > pre && at("w 0x100210 0x0 paused") > pre);
  // Step 6: MPLL; FBVDDQ (ramcfg level 0: drive "!FBVDDQ" = 1) on line 12: 0xe108 bits 17:16 = 3.
  const Nv50PllSolution m = nv50_pll_search(mpll_limits(), kCrystal, 800000);
  const int c040 = at("w 0xc040 0xc000 paused");
  CHECK(c040 > self && at("w 0xe108 0x30030 paused") > c040);
  char line[64];
  snprintf(line, sizeof line, "w 0x400c 0x%x paused", 0xabcd0000u | m.n << 8 | m.m);
  CHECK(at(line) > c040);
  CHECK(at("w 0x100da0 0x0 paused") == (chipset >= 0x92 ? at("w 0x100da0 0x0 paused") : -1));
  if (chipset >= 0x92) CHECK(at("w 0x100da0 0x0 paused") > c040);
  // Step 8: MR1 then MR0, then T3 first.
  const int mr1 = at("w 0x1002c4 0x20294 paused"), mr0 = at("w 0x1002c0 0x10810 paused");
  CHECK(mr1 > c040 && mr0 == mr1 + 1);
  const uint32_t u = chipset == 0xa0 ? 0x1a : 0x16;
  snprintf(line, sizeof line, "w 0x10022c 0x%x paused", (u - 2 + 9) << 24 | u << 16 | 0x0808);
  CHECK(at(line) == mr0 + 1);
  CHECK(at("w 0x100220 0x9183020 paused") > mr0 && at("w 0x100234 0x30090b09 paused") > at("w 0x100220 0x9183020 paused"));
  // Step 9: 0x1005a0 / 0x1005a4 from ramcfg bytes 5-9, 0x10053c bit 12 cleared.
  CHECK(at("w 0x1005a0 0x131211 paused") > mr0 && at("w 0x1005a4 0x1514 paused") > mr0 && at("w 0x10053c 0x0 paused") > mr0);
  // Step 10: DLL reset (MR0 bit 8 set, then cleared) before the resume; the ODT stays on.
  const int dll_set = at("w 0x1002c0 0x10910 paused");
  CHECK(dll_set > mr0 && at("w 0x1002c0 0x10810 paused") == mr0 && dll_set < resume);
  CHECK(at("w 0xe108 0x30000 paused") == -1);
  // Step 11.
  CHECK(at("w 0x611200 0x3330") > resume && at("w 0x2504 0x0") > at("w 0x611200 0x3330"));
  // The registers afterwards (the 0x100710-0x10071c rebuild worked out in the status file's I4 notes).
  CHECK(r.bar0.peek(0x100710) == 0x37f && r.bar0.peek(0x100714) == 0x70000120 && r.bar0.peek(0x100718) == 0x100);
  CHECK(r.bar0.peek(0x10071c) == 0x100);
  CHECK(r.bar0.peek(0x100200) == 0x1800 && r.bar0.peek(0x10021c) == 0x10000 && r.bar0.peek(0x10053c) == 0);
  CHECK(r.bar0.peek(kPllM) == (p.mpll_word | 0x6000u));
  CHECK(r.bar0.peek(kRamMr0) == 0x10810 && r.bar0.peek(kRamMr1) == 0x20294 && r.bar0.peek(kRamTiming0 + 0x18) == (chipset == 0xa0 ? 0x00330434u : 0x00300233u));
  CHECK(r.bar0.peek(kClkMaster) == 0xc000 && !sequencer.memory_paused);
  // Every memory-controller write happened with memory paused.
  for (const std::string& l : sequencer.log) {
    const bool controller = l.rfind("w 0x1002c", 0) == 0 || l.rfind("w 0x1002d", 0) == 0 || l.rfind("w 0x10022", 0) == 0 ||
                            l.rfind("w 0x10023", 0) == 0 || l.rfind("w 0x100240", 0) == 0 || l.rfind("w 0x400c", 0) == 0;
    if (controller) CHECK(l.find("paused") != std::string::npos);
  }
}

// The script's length on each chip of the family: G94-GT200 hold it in their 128 words; G80-G92 have 64 (15.2), and this script
// (steps 2-12 with the GPIO drives and both MR writes) does not fit, so the reclock is refused before anything is uploaded.
void script_length() {
  for (const uint16_t chipset : {uint16_t{0x50}, uint16_t{0x84}, uint16_t{0x86}, uint16_t{0x92}, uint16_t{0x94}, uint16_t{0x96},
                                 uint16_t{0x98}, uint16_t{0xa0}}) {
    Rig r(chipset);
    Nv50RamPlan p;
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::Ok);
    Nv50HwsqScript s;
    const Nv50RamStatus status = nv50_ram_script(r.chip, r.bar0, r.bios, p, &s);
    printf("  0x%x: %u script words, the sequencer holds %u\n", chipset, s.word_count(), r.chip.hwsq_max_words);
    CHECK(s.word_count() > 64 && s.word_count() <= 128);
    CHECK(status == (r.chip.hwsq_max_words >= 128 ? Nv50RamStatus::Ok : Nv50RamStatus::ScriptTooLong));
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    r.bar0.clear_log();
    const Nv50RamStatus set = nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000);
    if (r.chip.hwsq_max_words < 128) CHECK(set == Nv50RamStatus::ScriptTooLong && sequencer.runs == 0 && r.bar0.writes().empty());
  }
}

void script_failures() {
  // A sequencer that never finishes: Timeout after 2 s.
  {
    Rig r(0x94);
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    sequencer.hang = true;
    CHECK(nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000) == Nv50RamStatus::Timeout);
  }
  // No head on: no vblank wait. No GPIO table: no GPIO writes.
  {
    Rig r(0x94);
    r.bar0.poke(kRamHeadEnable, 0);
    r.bios.gpio = nullptr;
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    CHECK(nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000) == Nv50RamStatus::Ok);
    bool events = false, gpio = false;
    for (const std::string& l : sequencer.log) {
      events |= l == "event 1 = 0" || l == "event 3 = 0";
      gpio |= l.rfind("w 0xe1", 0) == 0;
    }
    CHECK(!events && !gpio);
  }
  // A GPIO line already driven to the state: no write. Line inverted by bit 3 of its nibble: the opposite drive.
  {
    Rig r(0x94);
    r.bar0.poke(0x00e108, 0x30 | 0x80000);   // ODT on already; FBVDDQ nibble bit 3 inverts
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    CHECK(nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000) == Nv50RamStatus::Ok);
    // FBVDDQ: state 1, inverted to 0: (0 | 2) << 16.
    CHECK(sequencer.logged("w 0xe108 0xa0030 paused") && !sequencer.logged("w 0xe108 0x30 paused"));
  }
  // Script builder refusals and a dead device.
  {
    Rig r(0x94);
    Nv50RamPlan p;
    CHECK(nv50_ram_plan(r.chip, r.bar0, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p) == Nv50RamStatus::Ok);
    CHECK(nv50_ram_script(r.chip, r.bar0, r.bios, p, nullptr) == Nv50RamStatus::BadArgument);
    Nv50HwsqScript s;
    CHECK(nv50_ram_script(r.chip, r.bar0, r.bios, Nv50RamPlan(), &s) == Nv50RamStatus::BadArgument);
    // The last line of the fourth drive register (0xe284 bits 31:28).
    r.b.u32(kGpio + 4, 31u | 0x2eu << 8 | 1u << 29);
    CHECK(r.rom.open(r.b.view()) == vb::NvVbiosRomStatus::Ok);
    CHECK(nv50_ram_script(r.chip, r.bar0, r.bios, p, &s) == Nv50RamStatus::Ok);
    uint32_t drive = 0;
    CHECK(s.shadow(0x00e284, &drive) && drive == 0x30000000u);
    r.bar0.set_dead(true);
    CHECK(nv50_ram_script(r.chip, r.bar0, r.bios, p, &s) == Nv50RamStatus::DeviceLost);
    drivertest::FakeDriverTime time;
    CHECK(nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000) == Nv50RamStatus::DeviceLost);
  }
}

// Truncated images and every byte of the tables flipped: no crash, no out-of-range read (ASan), and a status from the list.
void truncation_and_flips() {
  const VbiosBuilder good = image();
  for (uint32_t cut = kPerf; cut < kGpio + 12; cut += 3) {
    VbiosBuilder b(cut);
    for (uint32_t i = 0; i < cut; ++i) b.u8(i, good.view()[i]);
    vb::NvVbiosRom rom;
    if (rom.open(b.view()) != vb::NvVbiosRomStatus::Ok) continue;
    Rig r(0x94, good);
    r.bios.rom = &rom;
    if (vb::parse_perf_header(rom, kPerf, false, &r.bios.perf) != vb::NvVbiosTableStatus::Ok) r.bios.perf = vb::NvVbiosPerfHeader();
    r.bios.has_timing_table = vb::parse_timing(rom, kTiming, &r.bios.timing) == vb::NvVbiosTableStatus::Ok;
    drivertest::FakeDriverTime time;
    nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
    Nv50RamPlan p;
    const Nv50RamStatus s = nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000, &p);
    CHECK(s != Nv50RamStatus::Timeout && s != Nv50RamStatus::DeviceLost);
  }
  uint32_t ok = 0, refused = 0;
  for (uint32_t at = kPerf; at < kGpio + 12; ++at) {
    for (const uint8_t mask : {uint8_t{0x01}, uint8_t{0x10}, uint8_t{0x80}, uint8_t{0xff}}) {
      VbiosBuilder b = good;
      b.u8(at, static_cast<uint8_t>(good.view()[at] ^ mask));
      Rig r(0x94, b);
      if (!r.perf_ok) r.bios.perf = vb::NvVbiosPerfHeader();
      drivertest::FakeDriverTime time;
      nv50test::FakeNv50Hwsq sequencer(r.bar0, r.chip.hwsq_code, r.chip.hwsq_max_words, r.chip.hwsq_trigger);
      const Nv50RamStatus s = nv50_ram_set(r.chip, r.bar0, time, mf::NvMemFifoRamType::Gddr3, r.bios, 800000);
      CHECK(s != Nv50RamStatus::Timeout && s != Nv50RamStatus::DeviceLost);
      if (s == Nv50RamStatus::Ok) {
        ++ok;
        CHECK(sequencer.runs == 1 && sequencer.logged("end") && !sequencer.memory_paused);
      } else {
        ++refused;
      }
    }
  }
  CHECK(ok > 0 && refused > 0);
}

}  // namespace

int main() {
  timings();
  mode_registers();
  vblank_head();
  plan();
  refusals();
  script_length();
  script_run(0x94);
  script_run(0x96);
  script_run(0xa0);
  script_failures();
  truncation_and_flips();
  return nv50test::report("Nv50RamTest");
}
