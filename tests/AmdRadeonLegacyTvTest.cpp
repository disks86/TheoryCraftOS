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

// TV-out (RadeonKmsCore/AmdRadeonLegacyTv) against the LegacyDisplay companion section 9: every derived value for NTSC at 27 MHz worked
// out by hand from the formulas, the standard groupings (PAL-60's mixed tables, PAL-M, NTSC-J, SCART-PAL), picture position and size,
// the refusals, the code-table addresses, the full write order with the TV PLL sequence, its lock test on CLOCK_CNTL_DATA byte 3 and the
// host FIFO words, a FIFO that never acknowledges, and the CRTC timing and pixel PLL values of 9.7.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyTv.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using PllWrite = FakeAmdRadeonPll::Write;
using W = RegisterModel::Write;

const AmdRadeonChip kRv100(Family::RV100, flag::kPci, 0x5159);
const AmdRadeonChip kRv350(Family::RV350, flag::kAgp, 0x4150);

TvDacAdjust adjust() {
  TvDacAdjust a;
  a.ps2 = 0x00760000, a.pal = 0x00540000, a.ntsc = 0x00320000;
  return a;
}

void ntsc_27mhz() {
  TvRegisters r;
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  CHECK(r.set == 0);
  // 9.3: offset -50 at the centre position.
  CHECK(r.h_code[6] == 0x126d - 50 && r.h_code[8] == 0x1a8f + 50 && r.h_code[0] == 0x0007 && r.h_code[16] == 0x201b && r.h_code[17] == 0);
  CHECK(r.v_code[0] == 0x2001 && r.v_code[12] == 0x0002 && r.v_code[13] == 0);
  // 9.4: offset_crtc = -50 * 1022 / 1000 = -51; restart 625643 = 631 * 990 + 953.
  CHECK(r.hrestart == 953 && r.vrestart == 631 && r.frestart == 0);
  CHECK(r.h_inc == 1593);   // 800 * 4096 * 233 / 479166
  // 9.5: vert_space = 740 * 2 * 10000 / 525 = 28190; UV_INC = 46186.
  CHECK(r.uv_inc == 46186);
  CHECK(r.vscaler_cntl1_set == (46186u | 2u << 26 | 0x20000000));
  CHECK(r.vscaler_cntl2_set == 0x1000000f);
  CHECK(r.timing_cntl == (91u << 24 | 0x000b0000 | 1593));
  CHECK(r.master_cntl == (0x20u | 0x200 | 0x400 | 0x80000000 | 0x40000000 | 0x8));
  CHECK(r.modulator_cntl1 == 0x60c63b8c && r.modulator_cntl2 == 0x191);
  CHECK(r.rgb_cntl == 0xc77b0020);
  CHECK(r.dac_cntl == (0x00320000u | 0x3 | 0x100));
  CHECK(r.pll_cntl == 0x0500af16);   // M 22, N 175, P 5
  CHECK(r.uv_adr == 0xc8 && r.ftotal == 1 && r.htotal == 989 && r.hdisp == 799 && r.hstart == 813 && r.vtotal == 739 && r.vdisp == 599);
  // Flicker 3: the slope limit table's entry 3 (slope 4, coefficient 4, enabled).
  CHECK(r.flicker == 3);
  CHECK(r.y_saw_tooth_cntl == 0x10002d1a);
  CHECK(r.y_fall_cntl == 0x80030440);
  CHECK(r.y_rise_cntl == 0x00012bc0);
}

void standards() {
  TvRegisters r;
  // PAL-60 at 14.318 MHz: the PAL timing set 3 and size constants, the NTSC frame, tables and DAC adjust, entries 6/8 from the PAL table.
  CHECK(AmdRadeonLegacyTv::compute(kRv350, TvStandard::Pal60, 1432, TvPosition{}, TvSource::Crtc2, adjust(), &r));
  CHECK(r.set == 3 && r.ftotal == 1 && r.v_code[1] == 0x200d && r.h_code[1] == 0x003f);
  CHECK(r.h_code[6] == 0x124f && r.h_code[8] == 0x1b22);
  CHECK(r.dac_cntl == (0x00320000u | 0x3) && r.master_cntl == (0x20u | 0x200 | 0x400 | 0x80000000));   // R300: no TVCLK_ALWAYS_ONb
  CHECK(r.pll_cntl == (19u | 353u << 8 | 5u << 24) && (r.vscaler_cntl1_set & 0x20000000) == 0);
  CHECK((r.rgb_cntl & 0x300) == 0x200);
  CHECK(r.modulator_cntl2 == ((static_cast<uint32_t>(-78) & 0x1ff) | 62u << 16));
  // PAL-M: NTSC timing set and -50 offset, PAL dividers and modulator, NTSC frame.
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::PalM, 2700, TvPosition{}, TvSource::Crtc1Rmx, adjust(), &r));
  CHECK(r.set == 0 && r.h_code[6] == 0x126d - 50 && r.pll_cntl == (113u | (668u & 0x1ff) << 8 | 1u << 21 | 3u << 24) && (r.master_cntl & 0x8) == 0);
  CHECK((r.rgb_cntl & 0x300) == 0x100 && r.dac_cntl == (0x00320000u | 0x3));
  // PAL: everything PAL; frame total 3.
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Pal, 2700, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  CHECK(r.set == 1 && r.ftotal == 3 && r.h_code[1] == 0x0058 && r.v_code[1] == 0x200c && r.dac_cntl == (0x00540000u | 0x3));
  CHECK((r.modulator_cntl1 & 0x00ffff40) == (0x800000u | 0x40 | 0x3bu << 16 | 0x3bu << 8));
  // SCART-PAL: ALT_PHASE_EN only, no burst.
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::ScartPal, 2700, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  CHECK(r.modulator_cntl1 == (0x800000u | 0x80 | 0x4 | 0x8 | 6u << 28 | 0x40) && r.modulator_cntl2 == 0);
  // NTSC-J: the NTSC dividers and phase fix.
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::NtscJ, 1432, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  CHECK(r.set == 2 && r.pll_cntl == (33u | (693u & 0x1ff) << 8 | 1u << 21 | 7u << 24) && (r.master_cntl & 0x8) != 0);
  // A divider N above 9 bits and M above 8 bits land in their high fields (PAL at 27 MHz: N 668 = 0x29c).
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Pal, 2700, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  CHECK(r.pll_cntl == (113u | (668u & 0x1ff) << 8 | 1u << 21 | 3u << 24));
}

void positions() {
  TvRegisters r;
  TvPosition p;
  p.v_pos = 2;   // v_offset = 740 * 990 * 2 * 2 / 525 = 5581
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, p, TvSource::Crtc1, adjust(), &r));
  CHECK(r.hrestart == 322 && r.vrestart == 626 && r.frestart == 0);
  p = TvPosition{};
  p.h_pos = -5;   // offset -100, offset_crtc -102: restart 625694 = 632 * 990 + 14
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, p, TvSource::Crtc1, adjust(), &r));
  CHECK(r.hrestart == 14 && r.vrestart == 632 && r.h_code[6] == 0x126d - 100 && r.h_code[8] == 0x1a8f + 100);
  p = TvPosition{};
  p.h_size = -5;   // 800 * 4096 * 233 / (479166 - 47390)
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, p, TvSource::Crtc1, adjust(), &r));
  CHECK(r.h_inc == 1768 && (r.timing_cntl & 0xfff) == 1768);
  // Refusals: out of range, or a chip without TV-out.
  p = TvPosition{};
  p.h_pos = 6;
  CHECK(!AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, p, TvSource::Crtc1, adjust(), &r));
  p.h_pos = 0, p.v_pos = -6;
  CHECK(!AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, p, TvSource::Crtc1, adjust(), &r));
  for (const Family f : {Family::R100, Family::R200, Family::RS600, Family::RV515}) {
    CHECK(!AmdRadeonLegacyTv::compute(AmdRadeonChip(f, flag::kPci, 1), TvStandard::Ntsc, 2700, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  }
  CHECK(AmdRadeonLegacyTv::has_tv_out(AmdRadeonChip(Family::RS480, flag::kIgp, 1)));
}

void addresses() {
  uint32_t h = 0, v = 0;
  CHECK(AmdRadeonLegacyTv::code_table_addresses(0xc8, &h, &v) && h == 0x1ff && v == 0x191);
  CHECK(AmdRadeonLegacyTv::code_table_addresses(0x0a345612 | 1u << 25 | 1u << 27, &h, &v) && h == 0x56 * 2 && v == 0x56 * 2 + 1);
  CHECK(AmdRadeonLegacyTv::code_table_addresses(0x00345612 | 2u << 25 | 2u << 27, &h, &v) && h == 0x34 * 2 && v == 0x34 * 2 + 1);
  CHECK(!AmdRadeonLegacyTv::code_table_addresses(3u << 25, &h, &v));
  CHECK(!AmdRadeonLegacyTv::code_table_addresses(3u << 27, &h, &v));
}

struct Board {
  explicit Board(const AmdRadeonChip& chip) : mmio("mmio", 0x10000), pll(mmio), access(mmio, chip, time), tv(access) {}
  FakeDriverTime time;
  RegisterModel mmio;
  FakeAmdRadeonPll pll;
  AmdRadeonRegisterAccess access;
  AmdRadeonLegacyTv tv;
};

void program() {
  Board b(kRv100);
  // The TV PLL counter: byte 3 of CLOCK_CNTL_DATA reads at the threshold at once.
  b.mmio.define(0x000f).width(1).on_read([](uint64_t) { return uint64_t{200}; });
  b.mmio.poke(0x084c, 0xffffffff);
  b.mmio.poke(0x0854, 0xffffffff);
  b.mmio.poke(0x088c, 0x00000003);
  b.mmio.poke(0x0124, 0xffffffff);
  b.pll.regs[0x13] = 0x00000300;
  b.pll.regs[0x22] = 0x0000800f;
  TvRegisters r;
  CHECK(AmdRadeonLegacyTv::compute(kRv100, TvStandard::Ntsc, 2700, TvPosition{}, TvSource::Crtc1, adjust(), &r));
  const TvProgramResult result = b.tv.program(r);
  CHECK(result.fifo_timeouts == 0 && result.lock_tests_short == 0);
  CHECK(b.mmio.wrote_in_order({{0x0800, r.master_cntl | 0x13}, {0x088c, 0x07000042}, {0x0804, r.rgb_cntl}, {0x080c, 989}, {0x0810, 799},
                               {0x0818, 813}, {0x0820, 739}, {0x0824, 599}, {0x082c, 1}, {0x084c, 0xe3ff0000 | r.vscaler_cntl1_set},
                               {0x0854, 0x00fffff0 | r.vscaler_cntl2_set}, {0x0858, r.y_fall_cntl}, {0x085c, r.y_rise_cntl},
                               {0x0860, r.y_saw_tooth_cntl}, {0x0800, r.master_cntl | 0x3}, {0x0834, 0}, {0x0838, 953}, {0x083c, 631},
                               {0x08ac, 0xc8}, {0x0844, 0x7u << 14 | 0x3f}, {0x0848, 0x1ff}, {0x0848, 0x1ff | 0x4000}, {0x0848, 0},
                               {0x0844, 0x200du << 14 | 0x2001}, {0x0848, 0x197}, {0x0800, r.master_cntl | 0x1}, {0x0808, 0x28}, {0x0850, r.timing_cntl},
                               {0x0870, r.modulator_cntl1}, {0x0874, r.modulator_cntl2}, {0x0888, 0xf}, {0x0890, 0},
                               {0x0800, r.master_cntl}, {0x0868, 0x017f05ff}, {0x086c, 0x01000100}, {0x088c, r.dac_cntl}}));
  // 9 horizontal and 7 vertical FIFO words.
  uint32_t fifo_words = 0;
  for (const uint64_t v : b.mmio.writes_to(0x0848)) fifo_words += (v & 0x4000) != 0;
  CHECK(fifo_words == 16);
  const std::vector<uint64_t> data = b.mmio.writes_to(0x0844);
  CHECK(data.size() == 16 && data[8] == (uint64_t{0x201b} << 14) && data[9] == (uint64_t{0x200d} << 14 | 0x2001) &&
        data[15] == 0x0002);
  // The TV PLL: source deselected, dividers, reset, lock tests, reset cleared, bits 3:0, source, TVPDC 1, sleep cleared; the lock test's
  // PLL_TEST_CNTL changes restored each time.
  std::vector<PllWrite> tv_pll;
  for (const PllWrite& w : b.pll.writes)
    if (w.reg == 0x21 || w.reg == 0x22) tv_pll.push_back(w);
  const std::vector<PllWrite> expected = {{0x22, 0x0000800f}, {0x21, 0x0500af16}, {0x22, 0x0000800f},   // (reset bit already set)
                                          {0x22, 0x0000800d}, {0x22, 0x00008000}, {0x22, 0x40008000}, {0x22, 0x40004000},
                                          {0x22, 0x40004000}};
  CHECK(tv_pll.size() == expected.size());
  for (size_t i = 0; i < expected.size() && i < tv_pll.size(); ++i) CHECK(tv_pll[i] == expected[i]);
  std::vector<uint32_t> test_cntl;
  for (const PllWrite& w : b.pll.writes)
    if (w.reg == 0x13) test_cntl.push_back(w.value);
  CHECK((test_cntl == std::vector<uint32_t>{0x100, 0x300, 0x100, 0x300, 0x100, 0x300}));
  CHECK(b.mmio.writes_to(0x000f).size() == 200 + 300 + 200);
  CHECK(b.pll.violations == 0);
}

void lock_test_and_fifo() {
  // A counter below the threshold: every test runs all its loops and the result is "short" (not an error).
  Board b(kRv350);
  uint32_t reads = 0;
  b.mmio.define(0x000f).width(1).on_read([&reads](uint64_t) {
    ++reads;
    return uint64_t{5};
  });
  CHECK(!b.tv.pll_lock_test(3, 4, 10) && reads == 12);
  CHECK(b.mmio.writes_to(0x0124) == (std::vector<uint64_t>{0x100, 0}));
  // The index selects PLL 0x13 without the write enable.
  bool selected = false;
  for (const uint64_t v : b.mmio.writes_to(0x0008)) selected |= v == 0x13;
  CHECK(selected);
  reads = 0;
  b.mmio.define(0x000f).on_read([&reads](uint64_t) { return uint64_t{++reads == 3 ? 10u : 0u}; });
  CHECK(b.tv.pll_lock_test(1, 4, 10) && reads == 3);

  // A FIFO whose acknowledge never clears: 10000 polls, the control cleared, a time-out counted per word.
  Board f(kRv350);
  f.mmio.define(0x000f).width(1).on_read([](uint64_t) { return uint64_t{255}; });
  f.mmio.define(0x0848).on_read([](uint64_t v) { return v | 0x8000; });
  CHECK(!f.tv.fifo_write(0x1ff, 0x1234));
  CHECK(f.mmio.read_count(0x0848) == 10000 && f.mmio.writes_to(0x0848).back() == 0);
  TvRegisters r;
  CHECK(AmdRadeonLegacyTv::compute(kRv350, TvStandard::Pal, 2700, TvPosition{}, TvSource::Crtc2, adjust(), &r));
  const TvProgramResult result = f.tv.program(r);
  CHECK(result.fifo_timeouts == 9 + 8 && result.lock_tests_short == 0);
  // R300 class: TV_DAC_CNTL power-down bits of its layout.
  CHECK(f.mmio.writes_to(0x088c).front() == 0x07000040);
}

void crtc_and_pll() {
  const TvTimingSet& set = AmdRadeonLegacyTv::timing_set(0);
  LegacyTiming current;
  current.h_sync_strt_wid = 0x00910410, current.v_sync_strt_wid = 0x00860302;
  const LegacyTiming t = AmdRadeonLegacyTv::crtc_timing(set, current);
  CHECK(t.h_total_disp == 0x0063007a && t.h_sync_strt_wid == 0x00910330 && t.v_total_disp == 0x025702e3 && t.v_sync_strt_wid == 0x00860277);
  const TvTimingSet& set2 = AmdRadeonLegacyTv::timing_set(2);   // H sync start 840: character 104, pixel 0
  CHECK(AmdRadeonLegacyTv::crtc_timing(set2, current).h_sync_strt_wid == (0x00910000u | 104u << 3));

  Board b(kRv100);
  b.mmio.poke(0x0304, 0x00910410);
  b.mmio.poke(0x030c, 0x00860302);
  CHECK(b.tv.apply_crtc_timing(1, set));
  CHECK(b.mmio.peek(0x0300) == 0x0063007a && b.mmio.peek(0x0304) == 0x00910330 && b.mmio.peek(0x0308) == 0x025702e3 &&
        b.mmio.peek(0x030c) == 0x00860277);
  CHECK(!b.tv.apply_crtc_timing(2, set));

  const LegacyPllSettings p1 = AmdRadeonLegacyTv::pll_settings(0, set, 2700);
  CHECK(p1.ref_div == 91 && p1.fb_div == 592 && p1.post_div == 4 && p1.htotal_cntl == (6u | 0x10000000) && p1.reference_freq == 2700);
  const LegacyPllSettings p2 = AmdRadeonLegacyTv::pll_settings(1, AmdRadeonLegacyTv::timing_set(3), 1432);
  CHECK(p2.ref_div == 9 && p2.fb_div == 211 && p2.post_div == 8 && p2.htotal_cntl == (1131u & 7));
  // The settings program through the legacy CRTC's P2PLL sequence.
  b.pll.regs[0x2d] = 0x1ff;
  b.pll.done_at_once[0x2b] = 0x8000;
  AmdRadeonLegacyCrtc crtc(b.access);
  CHECK(crtc.program_pll(1, p2).status == LegacyPllStatus::Ok);
  CHECK(b.pll.regs[0x2b] == 9 && (b.pll.regs[0x2c] & 0x7ff) == 211 && b.pll.regs[0x2e] == 3);

  b.pll.regs[0x2d] = 0x1ff;
  b.tv.apply_pixel_clock_source(0);
  CHECK(b.pll.regs[0x2d] == 0x0ff);
  b.pll.regs[0x2d] = 0x0fc;
  b.tv.apply_pixel_clock_source(1);
  CHECK(b.pll.regs[0x2d] == 0x1ff);
}

}  // namespace

int main() {
  ntsc_27mhz();
  standards();
  positions();
  addresses();
  program();
  lock_test_and_fifo();
  crtc_and_pll();
  if (g_failed != 0) {
    printf("AmdRadeonLegacyTvTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonLegacyTvTest: all passed\n");
  return 0;
}
