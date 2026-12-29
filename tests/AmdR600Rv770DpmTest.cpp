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

// The R7xx dynamic power management (R600R700/AmdR600Rv770Dpm, docs/Hardware/AMD/R600R700.Dpm.md section 7). The level arithmetic
// (7.3 engine clocks in the RV770/RV730 and RV740 forms with spread spectrum, 7.4 memory clocks in the three forms with every encoding
// table, spread spectrum, DLL speed, strobe and EDC, 7.5 software states and thresholds, 7.6 initial and ACPI states per form, 7.7 the
// RV770 timing words) is checked against values worked out from the document's formulas; the sequences (7.1 set-up, 7.9 enable,
// 7.10 state change with the ODT switch and the RV730 timing sets, forced levels, the display gap, 7.11 disable, the current level)
// against a register model of BAR 2 with the PCIe port pair and the SMC model (FakeAmdR600Smc: RAM, messages, Halt and SMC_STOP_MODE),
// the BIOS answers of FakeAmdR600DpmBios. Refusals: wrong engine, zero references, not initialised, already running, not running, no
// SMC image, zero clocks, no dividers, dividers out of range, field overflow, a voltage above the table, an SMC that does not answer
// or does not stop after Halt (and is resumed), UVD clocks that fail.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600DpmBios.hpp"
#include "FakeAmdR600PowerPlay.hpp"
#include "FakeAmdR600Smc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv770Dpm.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amd_r600_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kRef = 2700;   // 27 MHz: xclk and both PLL references
constexpr uint32_t kSpeed = 0xA4;
constexpr uint32_t kEverSent = 1u << 23, kSupports = 1u << 24, kCurrentRate = 1u << 11;

uint64_t field(uint32_t word, uint32_t shift, uint32_t width) { return (word >> shift) & ((uint64_t{1} << width) - 1); }

AmdR600Rv770Facts facts_for(AmdR600Rv770Form form, bool gddr5 = false) {
  AmdR600Rv770Facts f;
  f.form = form;
  f.gddr5 = gddr5;
  f.sclk_reference_10khz = kRef;
  f.mclk_reference_10khz = kRef;
  CHECK(dpm_period(1000, kRef, &f.bsp) && dpm_period(200000, kRef, &f.bsp_high));
  return f;
}

AmdR600Rv770Saved saved_words() {
  AmdR600Rv770Saved s;
  s.spll_func_cntl = 0x80000000u;       // a bit no field of 7.3 touches, kept
  s.spll_func_cntl_2 = 0x04000000u;     // SCLK_MUX_UPDATE kept
  s.spll_func_cntl_3 = 0x40000000u;
  s.spll_ss = 0x00010000u;
  s.spll_ss2 = 0x80000000u;
  s.mpll_ad_func_cntl = 0x80000000u;    // PDNB kept
  s.mpll_ad_func_cntl_2 = 0x00080000u;  // BYPASS kept
  s.mpll_dq_func_cntl = 0x40000000u;
  s.mpll_dq_func_cntl_2 = 0x01000000u;
  s.mpll_ss1 = 0x10000000u;
  s.mpll_ss2 = 0x20000000u;
  s.cg_mpll_func_cntl = 0x00000002u;    // MPLL_SLEEP
  s.cg_mpll_func_cntl_2 = 0x00000005u;
  s.cg_mpll_func_cntl_3 = 0x20000000u;
  s.cg_mpll_ss = 0x00100000u;
  s.cg_mpll_ss2 = 0x08000000u;
  s.mclk_pwrmgt_cntl = 0x00000040u;     // DLL_READY
  s.dll_cntl = 0x00000123u;
  s.s0_vid_lower_smio = 0x30;
  return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Tables of 7.4.

void test_encodings() {
  // IBIAS: each bound belongs to its row.
  const uint32_t clkf[] = {0, 0x10, 0x11, 0x19, 0x1A, 0x21, 0x22, 0x27, 0x28, 0x31, 0x32, 0x7F};
  const uint32_t bias[] = {0x4B, 0x4B, 0x5B, 0x5B, 0x2B, 0x2B, 0x6C, 0x6C, 0x9D, 0x9D, 0xC6, 0xC6};
  for (size_t i = 0; i < sizeof(clkf) / sizeof(clkf[0]); ++i) CHECK(rv770_ibias(clkf[i]) == bias[i]);
  uint32_t code = 9;
  CHECK(rv770_yclk_post_div(1, &code) && code == 0);
  CHECK(rv770_yclk_post_div(2, &code) && code == 1);
  CHECK(rv770_yclk_post_div(4, &code) && code == 2);
  CHECK(rv770_yclk_post_div(8, &code) && code == 3);
  CHECK(rv770_yclk_post_div(16, &code) && code == 4);
  for (uint32_t bad : {0u, 3u, 5u, 6u, 12u, 32u}) CHECK(!rv770_yclk_post_div(bad, &code) && code == 0);
  const uint32_t clkr[6] = {0, 0, 16, 17, 20, 21};
  for (uint32_t r = 1; r <= 5; ++r) CHECK(rv770_clkr(r, &code) && code == clkr[r]);
  CHECK(!rv770_clkr(0, &code) && !rv770_clkr(6, &code));
  const std::pair<uint32_t, uint32_t> decode[] = {{0, 1}, {16, 2}, {17, 3}, {18, 2}, {19, 3}, {20, 4}, {21, 5}};
  for (const auto& [c, r] : decode) CHECK(rv740_decode_clkr(c, &code) && code == r);
  for (uint32_t bad : {1u, 15u, 22u, 31u}) CHECK(!rv740_decode_clkr(bad, &code) && code == 0);
  // DLL speed rows: min < rate <= max. Rate = m x 2 / 1000 (x 4 for GDDR5).
  const std::pair<uint32_t, uint32_t> dll[] = {{0, 0x0F},    {1, 0x00},     {42, 0x00},  {43, 0x01},  {60, 0x01},  {61, 0x02},
                                               {65, 0x02},   {66, 0x03},    {70, 0x03},  {71, 0x04},  {78, 0x04},  {79, 0x05},
                                               {85, 0x05},   {86, 0x06},    {95, 0x06},  {96, 0x07},  {110, 0x07}, {111, 0x08},
                                               {120, 0x08},  {121, 0x09},   {140, 0x09}, {141, 0x0A}, {160, 0x0A}, {161, 0x0B},
                                               {180, 0x0B},  {181, 0x0C},   {200, 0x0C}, {201, 0x0D}, {240, 0x0D}, {241, 0x0E},
                                               {270, 0x0E},  {271, 0x0F},   {319, 0x0F}, {320, 0x0F}, {5000, 0x0F}};
  for (const auto& [rate, c] : dll) CHECK(rv740_dll_speed(rate * 500, false) == c);
  CHECK(rv740_dll_speed(30000, true) == 0x08);   // GDDR5: 30000 x 4 / 1000 = 120, the row 110 < rate <= 120
  // Strobe and EDC.
  CHECK(rv740_strobe_mode(9999) == 0x10 && rv740_strobe_mode(10000) == 0x10 && rv740_strobe_mode(12499) == 0x10);
  CHECK(rv740_strobe_mode(12500) == 0x11 && rv740_strobe_mode(30000) == 0x18 && rv740_strobe_mode(30001) == 0);
  CHECK(rv740_mc_flags(30000, false) == 0 && rv740_mc_flags(30001, false) == 3);
  CHECK(rv740_mc_flags(30000, true) == 3 && rv740_mc_flags(29999, true) == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.3

void test_sclk() {
  const AmdR600Rv770Saved saved = saved_words();
  for (AmdR600Rv770Form form : {AmdR600Rv770Form::Rv770, AmdR600Rv770Form::Rv730}) {
    FakeAmdR600DpmBios bios;   // ref_div 1, nibbles 1 and 1, enabled: R = 2, P = 4
    AmdR600Rv770Facts f = facts_for(form);
    AmdR600SmcEngineClock c;
    CHECK(rv770_sclk_value(bios, f, saved, 50000, &c) == AmdR600DpmStatus::Ok);
    const uint64_t fb = uint64_t{50000} * 2 * 4 * 16384 / kRef;
    CHECK(c.spll_func_cntl == (0x80000000u | (1u << 2) | (1u << 4) | (1u << 12) | (1u << 16)));
    CHECK(c.spll_func_cntl_2 == (0x04000000u | 2u));
    CHECK(c.spll_func_cntl_3 == (0x40000000u | (1u << 28) | static_cast<uint32_t>(fb)));
    CHECK(c.spll_spread_spectrum == saved.spll_ss && c.spll_spread_spectrum_2 == saved.spll_ss2 && c.sclk_value == 50000);
    // Spread spectrum: CLK_S = ref x 5 / (R x rate), CLK_V = percent x fb / (CLK_S x 10000).
    bios.engine_ss = true;
    f.sclk_ss = true;
    CHECK(rv770_sclk_value(bios, f, saved, 50000, &c) == AmdR600DpmStatus::Ok);
    const uint64_t clk_s = uint64_t{kRef} * 5 / (2 * 30), clk_v = 250 * fb / (clk_s * 10000);
    CHECK(bios.ss_lookups.back() == 200000);   // VCO = c x P
    CHECK(c.spll_spread_spectrum == (saved.spll_ss | 1u | static_cast<uint32_t>(clk_s << 4)));
    CHECK(c.spll_spread_spectrum_2 == (saved.spll_ss2 | static_cast<uint32_t>(clk_v)));
    // Post divider disabled: P = 1, DIVEN clear.
    struct NoPost final : public IAmdR600DpmBios {
      FakeAmdR600DpmBios& b;
      explicit NoPost(FakeAmdR600DpmBios& base) : b(base) {}
      bool engine_dividers(uint32_t s, AmdR600EngineDividers* o) override {
        const bool ok = b.engine_dividers(s, o);
        o->post_div_enabled = false;
        o->post_div_high = o->post_div_low = 0;
        return ok;
      }
      bool memory_dividers(uint32_t m, AmdR600MemoryDividers* o) override { return b.memory_dividers(m, o); }
      bool engine_dram_timings(uint32_t s, uint32_t m) override { return b.engine_dram_timings(s, m); }
      bool set_engine_clock(uint32_t s) override { return b.set_engine_clock(s); }
      bool set_memory_clock(uint32_t m) override { return b.set_memory_clock(m); }
      bool voltage_is_gpio(AmdR600VoltageType t) override { return b.voltage_is_gpio(t); }
      bool voltage_gpio(AmdR600VoltageType t, uint16_t mv, AmdR600VoltageGpio* o) override { return b.voltage_gpio(t, mv, o); }
      bool voltage_step(AmdR600VoltageType t, uint16_t* mv) override { return b.voltage_step(t, mv); }
      bool voltage_range(AmdR600VoltageType t, uint16_t* lo, uint16_t* hi) override { return b.voltage_range(t, lo, hi); }
      bool set_voltage(AmdR600VoltageType t, uint16_t mv) override { return b.set_voltage(t, mv); }
      bool internal_ss(AmdR600SsClock k, uint32_t c2, AmdR600SpreadSpectrum* o) override { return b.internal_ss(k, c2, o); }
      bool memory_module_type(uint8_t i, AmdR600MemoryType* o) override { return b.memory_module_type(i, o); }
    } no_post(bios);
    f.sclk_ss = false;
    CHECK(rv770_sclk_value(no_post, f, saved, 50000, &c) == AmdR600DpmStatus::Ok);
    CHECK((c.spll_func_cntl & (1u << 2)) == 0 && field(c.spll_func_cntl_3, 0, 26) == uint64_t{50000} * 2 * 16384 / kRef);
  }
  {
    // RV740: the post divider byte as one value (0x11 = 17) in SPLL_PDIV_A, no DIVEN; CLK_V x 4.
    FakeAmdR600DpmBios bios;
    bios.engine_ss = true;
    AmdR600Rv770Facts f = facts_for(AmdR600Rv770Form::Rv740);
    f.sclk_ss = true;
    AmdR600SmcEngineClock c;
    CHECK(rv770_sclk_value(bios, f, saved, 30000, &c) == AmdR600DpmStatus::Ok);
    const uint64_t fb = uint64_t{30000} * 2 * 17 * 16384 / kRef;
    CHECK(c.spll_func_cntl == (0x80000000u | (1u << 4) | (17u << 20)));
    CHECK(field(c.spll_func_cntl_3, 0, 26) == fb);
    const uint64_t clk_s = uint64_t{kRef} * 5 / (2 * 30), clk_v = 4 * 250 * fb / (clk_s * 10000);
    CHECK(field(c.spll_spread_spectrum_2, 0, 26) == clk_v && bios.ss_lookups.back() == 30000u * 17);
  }
  {
    FakeAmdR600DpmBios bios;
    AmdR600Rv770Facts f = facts_for(AmdR600Rv770Form::Rv770);
    AmdR600SmcEngineClock c;
    bios.fail_engine = true;
    CHECK(rv770_sclk_value(bios, f, saved, 50000, &c) == AmdR600DpmStatus::NoDividers && c.sclk_value == 0);
    bios.fail_engine = false;
    CHECK(rv770_sclk_value(bios, f, saved, 0xFFFFFF, &c) == AmdR600DpmStatus::FieldOverflow);   // the feedback divider > 26 bits
    f.sclk_reference_10khz = 0;
    CHECK(rv770_sclk_value(bios, f, saved, 50000, &c) == AmdR600DpmStatus::FieldOverflow);
    f = facts_for(AmdR600Rv770Form::Rv770);
    bios.engine_ref_div = 64;   // REF_DIV is 6 bits
    CHECK(rv770_sclk_value(bios, f, saved, 50000, &c) == AmdR600DpmStatus::FieldOverflow);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.4

void test_mclk_rv770() {
  const AmdR600Rv770Saved saved = saved_words();
  FakeAmdR600DpmBios bios;
  bios.r7xx_memory = true;
  bios.memory.ref_div = 2;
  bios.memory.post_div = 2;
  bios.memory.vco_mode = true;
  AmdR600Rv770Facts f = facts_for(AmdR600Rv770Form::Rv770);
  AmdR600SmcLevel l;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::Ok);
  // f_y = m x 4 / 2; fb8 = 8 x f_y x 2 x 2 / 2700 = 474: CLKF 59, CLKFRAC 2, IBIAS 0xC6, CLKR 16, YCLK_POST_DIV 1.
  const uint32_t ad = 0x80000000u | 59u | (16u << 7) | (2u << 12) | (1u << 17) | (0xC6u << 20);
  CHECK(l.mclk770.mpll_ad_func_cntl == ad);
  CHECK(l.mclk770.mpll_ad_func_cntl_2 == (0x00080000u | (1u << 29)));
  CHECK(l.mclk770.mpll_dq_func_cntl == saved.mpll_dq_func_cntl && l.mclk770.mpll_dq_func_cntl_2 == saved.mpll_dq_func_cntl_2);
  CHECK(l.mclk770.mclk_pwrmgt_cntl == saved.mclk_pwrmgt_cntl && l.mclk770.dll_cntl == saved.dll_cntl);
  CHECK(l.mclk770.mpll_ss == 0 && l.mclk770.mpll_ss2 == 0 && l.mclk770.mclk_value == 20000 && l.strobe_mode == 0 && l.mc_flags == 0);
  // GDDR5: f_y = m x 8 / 2, and the DQ pair gets the same values.
  f.gddr5 = true;
  bios.memory.ref_div = 1;
  bios.memory.post_div = 1;
  bios.memory.vco_mode = false;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::Ok);
  // fb8 = 8 x 80000 x 1 x 1 / 2700 = 237: CLKF 29, CLKFRAC 5, IBIAS 0x2B.
  const uint32_t fields = 29u | (5u << 12) | (0x2Bu << 20);
  CHECK(l.mclk770.mpll_ad_func_cntl == (0x80000000u | fields) && l.mclk770.mpll_dq_func_cntl == (0x40000000u | fields));
  CHECK(l.mclk770.mpll_ad_func_cntl_2 == 0x00080000u && l.mclk770.mpll_dq_func_cntl_2 == 0x01000000u);
  CHECK(l.strobe_mode == 0 && l.mc_flags == 0);   // RV740 only
  // Refusals.
  bios.memory.ref_div = 6;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::BadDividers);
  bios.memory.ref_div = 0;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::BadDividers);
  bios.memory.ref_div = 1;
  bios.memory.post_div = 3;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::BadDividers);
  bios.memory.post_div = 16;   // code 4 does not fit the 2-bit field
  CHECK(rv770_mclk_value(bios, f, saved, 2000, &l) == AmdR600DpmStatus::FieldOverflow);
  bios.memory.post_div = 1;
  CHECK(rv770_mclk_value(bios, f, saved, 90000, &l) == AmdR600DpmStatus::FieldOverflow);   // CLKF 133 > 7 bits
  bios.fail_memory = true;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::NoDividers && l.mclk770.mclk_value == 0);
}

void test_mclk_rv740() {
  const AmdR600Rv770Saved saved = saved_words();
  FakeAmdR600DpmBios bios;
  bios.r7xx_memory = true;
  bios.memory.ref_div = 16;   // ATOM's encoded reference divider (2)
  bios.memory.post_div = 1;
  bios.memory.fb_div = 40;
  bios.memory.fb_div_frac = 3;
  bios.memory.vco_mode = true;
  bios.memory_ss = true;
  AmdR600Rv770Facts f = facts_for(AmdR600Rv770Form::Rv740, true);
  f.mclk_ss = true;
  AmdR600SmcLevel l;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::Ok);
  const uint32_t fields = 40u | (16u << 7) | (3u << 12) | (1u << 17) | (0x9Du << 20);
  CHECK(l.mclk770.mpll_ad_func_cntl == (0x80000000u | fields) && l.mclk770.mpll_dq_func_cntl == (0x40000000u | fields));
  CHECK(l.mclk770.mpll_ad_func_cntl_2 == (0x00080000u | (1u << 29)) && l.mclk770.mpll_dq_func_cntl_2 == (0x01000000u | (1u << 29)));
  // SS: decoded divider 2; CLKS = 2700 x 5 / (2 x 30) = 225; CLKV = 0x40000 x 250 x (40 x 8 + 3) / (8 x 225 x 10000).
  const uint64_t clks = 225, clkv = uint64_t{0x40000} * 250 * (40 * 8 + 3) / (8 * clks * 10000);
  CHECK(bios.ss_lookups.back() == 20000);
  CHECK(l.mclk770.mpll_ss == (saved.mpll_ss1 | static_cast<uint32_t>(clkv)) && l.mclk770.mpll_ss2 == (saved.mpll_ss2 | static_cast<uint32_t>(clks)));
  // DLL speed: rate 20000 x 4 / 1000 = 80 -> 0x05.
  CHECK(l.mclk770.mclk_pwrmgt_cntl == (saved.mclk_pwrmgt_cntl | 0x05u) && l.mclk770.dll_cntl == saved.dll_cntl);
  CHECK(l.strobe_mode == 0x14 && l.mc_flags == 0 && l.mclk770.mclk_value == 20000);
  CHECK(rv770_mclk_value(bios, f, saved, 40000, &l) == AmdR600DpmStatus::Ok && l.strobe_mode == 0 && l.mc_flags == 3);
  // Without GDDR5: no DQ values, no strobe, DLL speed from rate x 2.
  f.gddr5 = false;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::Ok);
  CHECK(l.mclk770.mpll_dq_func_cntl == saved.mpll_dq_func_cntl && l.strobe_mode == 0 && l.mc_flags == 0);
  CHECK(l.mclk770.mclk_pwrmgt_cntl == (saved.mclk_pwrmgt_cntl | 0x00u));   // rate 40 -> 0x00
  // Without an SS entry the saved MPLL_SS words stay.
  bios.memory_ss = false;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::Ok && l.mclk770.mpll_ss == saved.mpll_ss1 &&
        l.mclk770.mpll_ss2 == saved.mpll_ss2);
  // An encoded reference divider the SS decoding does not know; values that do not fit.
  bios.memory_ss = true;
  bios.memory.ref_div = 22;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::BadDividers);
  bios.memory.ref_div = 32;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::FieldOverflow);
  bios.memory.ref_div = 16;
  bios.memory.fb_div = 128;
  CHECK(rv770_mclk_value(bios, f, saved, 20000, &l) == AmdR600DpmStatus::FieldOverflow);
}

void test_mclk_rv730() {
  const AmdR600Rv770Saved saved = saved_words();
  FakeAmdR600DpmBios bios;
  bios.r7xx_memory = true;
  bios.memory.ref_div = 3;
  bios.memory.post_div = 0x21;
  bios.memory.post_div_enabled = true;
  bios.memory.fb_div = 1000;
  bios.memory.dithering = true;
  bios.memory_ss = true;
  bios.ss = {50000, 30};
  AmdR600Rv770Facts f = facts_for(AmdR600Rv770Form::Rv730);
  f.mclk_ss = true;
  AmdR600SmcLevel l;
  CHECK(rv770_mclk_value(bios, f, saved, 40000, &l) == AmdR600DpmStatus::Ok);
  const AmdR600SmcMclk730& m = l.mclk730;
  CHECK(m.mpll_func_cntl == (0x2u | (1u << 2) | (3u << 4) | (2u << 12) | (1u << 16)));
  CHECK(m.mpll_func_cntl_2 == saved.cg_mpll_func_cntl_2);
  CHECK(m.mpll_func_cntl_3 == (0x20000000u | 1000u | (1u << 28)));
  // R = 4, P = 2 + 2 + 1 = 5: VCO 200000; CLK_S = 2700 x 5 / (4 x 30) = 112; CLK_V = 50000 x 1000 / (112 x 10000) = 44, in the second.
  CHECK(bios.ss_lookups.back() == 200000);
  CHECK(m.mpll_ss == (saved.cg_mpll_ss | 1u | (112u << 4)) && m.mpll_ss2 == (saved.cg_mpll_ss2 | 44u));
  CHECK(m.mclk_pwrmgt_cntl == saved.mclk_pwrmgt_cntl && m.dll_cntl == saved.dll_cntl && m.mclk_value == 40000);
  CHECK(l.mclk770.mclk_value == 0);
  // Dithering off clears MPLL_DITHEN; no post divider clears DIVEN.
  bios.memory.dithering = false;
  bios.memory.post_div_enabled = false;
  bios.memory_ss = false;
  CHECK(rv770_mclk_value(bios, f, saved, 40000, &l) == AmdR600DpmStatus::Ok);
  CHECK((l.mclk730.mpll_func_cntl_3 & (1u << 28)) == 0 && (l.mclk730.mpll_func_cntl & (1u << 2)) == 0);
  CHECK(l.mclk730.mpll_ss == saved.cg_mpll_ss && l.mclk730.mpll_ss2 == saved.cg_mpll_ss2);
  bios.memory.ref_div = 64;
  CHECK(rv770_mclk_value(bios, f, saved, 40000, &l) == AmdR600DpmStatus::FieldOverflow);
  bios.memory.ref_div = 3;
  bios.memory.fb_div = 1u << 26;
  CHECK(rv770_mclk_value(bios, f, saved, 40000, &l) == AmdR600DpmStatus::FieldOverflow);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.5, 7.6, 7.7

AmdR600PowerState perf_state() {
  AmdR600PowerState s;
  s.level_count = 3;
  s.levels[0] = {20000, 20000, dpm_flags::kLowPower, 1000, 0};
  s.levels[1] = {40000, 30000, dpm_flags::kPcieGen2, 1100, 0};
  s.levels[2] = {60000, 40000, dpm_flags::kPcieGen2 | dpm_flags::kBackBias, 1150, 0};
  return s;
}

void test_states() {
  const AmdR600Rv770Saved saved = saved_words();
  FakeAmdR600DpmBios bios;
  bios.r7xx_memory = true;
  bios.memory.ref_div = 1;
  bios.memory.post_div = 1;
  AmdR600Rv770Voltages v;
  CHECK(v.build_vddc(bios) == AmdR600Rv770VoltageStatus::Ok);   // 800..1300 by 25: index = (mv - 800) / 25 rounded up
  AmdR600Rv770Facts f = facts_for(AmdR600Rv770Form::Rv770);
  f.pcie_gen2 = true;
  const AmdR600PowerState state = perf_state();
  AmdR600SmcSwState s;
  CHECK(rv770_fill_state(bios, f, saved, v, state, &s) == AmdR600DpmStatus::Ok);
  CHECK(s.flags == smc_table::kSwStateDc);
  const AmdR600ActivityThresholds t = rv770_activity_thresholds(20000, 40000, 60000);
  // The pair formula with the R7xx defaults, worked out: (l, m) = (20000, 40000), LMP 10, RLP 10: a_n = 40000 x 10 + 20000 x (5 - 10)
  // = 300000, a_d = 20000 x 90 + 40000 x 10 = 2200000; lp[1] = 10 - 3000000 / 2200000 = 9, rp[0] = 10 + 27000000 / 2200000 = 22.
  CHECK(t.lp[0] == 0 && t.lp[1] == 9 && t.rp[0] == 22 && t.rp[2] == 100);
  // (m, h) = (40000, 60000), LHP 25, RMP 25: a_n = 1500000 - 800000 = 700000, a_d = 3000000 + 1500000 = 4500000; lp[2] = 25 - 3 = 22,
  // rp[1] = 25 + 52500000 / 4500000 = 36.
  CHECK(t.lp[2] == 22 && t.rp[1] == 36);
  for (uint32_t i = 0; i < 3; ++i) {
    const AmdR600SmcLevel& l = s.levels[i];
    const uint32_t bsp = i < 2 ? f.bsp.bsp : f.bsp_high.bsp;
    CHECK(l.a_t == ((uint32_t(t.rp[i]) * bsp / 200) | ((uint32_t(t.lp[i]) * bsp / 200) << 16)));
    CHECK(l.b_sp == (i < 2 ? f.bsp : f.bsp_high).register_value());
    CHECK(l.arb_value == 0x0B + i && l.display_watermark == (i == 2 ? 1 : 0));
    CHECK(l.sclk.sclk_value == state.levels[i].sclk && l.mclk770.mclk_value == state.levels[i].mclk);
    CHECK(l.mvdd.index == kMvddHighIndex && l.mvdd.value == kMvddHighValue);   // no MVDD control: high everywhere
  }
  CHECK(s.levels[0].seq_value == 5 && s.levels[1].seq_value == 6 && s.levels[2].seq_value == 6);
  CHECK(s.levels[0].gen2_pcie == 0 && s.levels[1].gen2_pcie == 1 && s.levels[1].gen2_xsp == 1 && s.levels[2].backbias == 1 && s.levels[1].backbias == 0);
  CHECK(s.levels[0].vddc.value == 1000 && s.levels[0].vddc.index == 8 && s.levels[1].vddc.index == 12 && s.levels[2].vddc.index == 14);
  // A link without gen 2: gen2PCIE 0, gen2XSP still the flag.
  f.pcie_gen2 = false;
  CHECK(rv770_fill_state(bios, f, saved, v, state, &s) == AmdR600DpmStatus::Ok && s.levels[1].gen2_pcie == 0 && s.levels[1].gen2_xsp == 1);
  // "Disallow on DC".
  AmdR600PowerState ac = state;
  ac.caps = 0x4000;
  CHECK(rv770_fill_state(bios, f, saved, v, ac, &s) == AmdR600DpmStatus::Ok && s.flags == 0);
  // Refusals: a zero clock, a voltage above the table, no dividers.
  AmdR600PowerState zero = state;
  zero.levels[1].mclk = 0;
  CHECK(rv770_fill_state(bios, f, saved, v, zero, &s) == AmdR600DpmStatus::BadState);
  AmdR600PowerState high = state;
  high.levels[2].vddc = 1301;
  CHECK(rv770_fill_state(bios, f, saved, v, high, &s) == AmdR600DpmStatus::VoltageNotInTable);
  bios.fail_engine = true;
  CHECK(rv770_fill_state(bios, f, saved, v, state, &s) == AmdR600DpmStatus::NoDividers);
  bios.fail_engine = false;

  // 7.6 initial state.
  AmdR600PowerState boot;
  boot.classification = dpm_class::kBoot;
  for (AmdR600PowerLevel& l : boot.levels) l = {50000, 35000, dpm_flags::kPcieGen2, 1100, 0};
  f.booted_gen2 = true;
  AmdR600SmcSwState initial;
  CHECK(rv770_initial_state(f, saved, v, boot, &initial) == AmdR600DpmStatus::Ok);
  CHECK(initial.flags == smc_table::kSwStateDc);
  for (const AmdR600SmcLevel& l : initial.levels) {
    CHECK(l.sclk.spll_func_cntl == saved.spll_func_cntl && l.sclk.spll_func_cntl_3 == saved.spll_func_cntl_3 && l.sclk.sclk_value == 50000);
    CHECK(l.mclk770.mpll_ad_func_cntl == saved.mpll_ad_func_cntl && l.mclk770.mclk_value == 35000 && l.mclk770.mpll_ss == saved.mpll_ss1);   // the saved words (0 on a real RV770)
    CHECK(l.arb_value == 0x0A && l.seq_value == 6 && l.a_t == 0xFFFF && l.b_sp == f.bsp.register_value());
    CHECK(l.gen2_pcie == 1 && l.gen2_xsp == 1 && l.vddc.index == 12 && l.mvdd.index == kMvddHighIndex);
  }
  // 7.6 ACPI state, RV770: no ACPI state in the table -> the smallest VDDC, gen2PCIE 0.
  FakeAmdR600Alloc alloc;
  AmdR600PowerTable empty(alloc);
  AmdR600SmcSwState acpi;
  CHECK(rv770_acpi_state(f, saved, v, empty, initial, &acpi) == AmdR600DpmStatus::Ok);
  CHECK(acpi.flags == 0);
  for (const AmdR600SmcLevel& l : acpi.levels) {
    CHECK(l.vddc.value == 0 && l.vddc.index == 0 && l.gen2_pcie == 0);
    CHECK(l.mclk770.mpll_ad_func_cntl_2 == (saved.mpll_ad_func_cntl_2 | (1u << 24) | (1u << 25)));
    CHECK(l.mclk770.mpll_dq_func_cntl_2 == (saved.mpll_dq_func_cntl_2 | (1u << 24) | (1u << 25)));
    CHECK(l.mclk770.mclk_pwrmgt_cntl == 0x00FF0000u && l.mclk770.dll_cntl == 0xFF000000u);
    CHECK(l.sclk.spll_func_cntl == (saved.spll_func_cntl | 0xBu) && (l.sclk.spll_func_cntl_2 & 0x1FF) == 4);
    CHECK(l.sclk.sclk_value == 0 && l.mclk770.mclk_value == 0 && l.arb_value == 0x0A && l.mvdd.index == kMvddHighIndex);
  }
  // RV740: DQ_2 also BYPASS, the saved MCLK_PWRMGT_CNTL and DLL_CNTL bits kept.
  AmdR600Rv770Facts f740 = facts_for(AmdR600Rv770Form::Rv740, true);
  CHECK(rv770_initial_state(f740, saved, v, boot, &initial) == AmdR600DpmStatus::Ok);
  CHECK(initial.levels[0].mclk770.mpll_ss == saved.mpll_ss1 && initial.levels[0].strobe_mode == 0 && initial.levels[0].mc_flags == 3);   // 35000: above the strobe threshold, EDC at or above 30000
  CHECK(rv770_acpi_state(f740, saved, v, empty, initial, &acpi) == AmdR600DpmStatus::Ok);
  CHECK(acpi.levels[2].mclk770.mpll_dq_func_cntl_2 == (saved.mpll_dq_func_cntl_2 | (1u << 19) | (1u << 24) | (1u << 25)));
  CHECK(acpi.levels[2].mclk770.mclk_pwrmgt_cntl == (saved.mclk_pwrmgt_cntl | 0x00FF0000u));
  CHECK(acpi.levels[2].mclk770.dll_cntl == (saved.dll_cntl | 0xFF000000u));
  // RV730: the CG_MPLL triple; SPLL_SLEEP and MPLL_SLEEP cleared.
  AmdR600Rv770Facts f730 = facts_for(AmdR600Rv770Form::Rv730);
  CHECK(rv770_initial_state(f730, saved, v, boot, &initial) == AmdR600DpmStatus::Ok);
  CHECK(initial.levels[1].mclk730.mpll_func_cntl == saved.cg_mpll_func_cntl && initial.levels[1].mclk730.mclk_value == 35000);
  AmdR600Rv770Saved sleepy = saved;
  sleepy.spll_func_cntl |= 2;
  CHECK(rv770_acpi_state(f730, sleepy, v, empty, initial, &acpi) == AmdR600DpmStatus::Ok);
  const AmdR600SmcMclk730& m = acpi.levels[1].mclk730;
  CHECK(m.mpll_func_cntl == ((saved.cg_mpll_func_cntl | 0x9u) & ~0x2u) && (m.mpll_func_cntl_2 & 0x1FF) == 1);
  CHECK(m.mclk_pwrmgt_cntl == 0x00FFFF00u && m.dll_cntl == 0xFF000000u && m.mclk_value == 0);
  CHECK(acpi.levels[1].sclk.spll_func_cntl == ((sleepy.spll_func_cntl | 0x9u) & ~0x2u));

  // A boot VDDC above the table.
  boot.levels[0].vddc = 1400;
  CHECK(rv770_initial_state(f, saved, v, boot, &initial) == AmdR600DpmStatus::VoltageNotInTable);

  // 7.7 RV770.
  AmdR600Rv770MemoryTiming mt;
  const uint32_t sclk[3] = {20000, 40000, 60000};
  const uint32_t ramcfg = 2u << 3, misc0 = 1;   // 4096 rows, refresh rate 2^4
  CHECK(rv770_memory_timing(50000, sclk, ramcfg, misc0, &mt));
  CHECK(mt.high_clock == 60000);
  CHECK(mt.sqm_ratio == (76u | (192u << 8) | (96u << 16) | (64u << 24)));
  const auto refresh = [](uint32_t e) { return static_cast<uint32_t>((((uint64_t{e} * 10) << 4) >> 12) - 32) / 64; };
  CHECK(mt.refresh_rate == (refresh(50000) | (refresh(20000) << 8) | (refresh(40000) << 16) | (refresh(60000) << 24)));
  CHECK(rv770_refresh_value(1, ramcfg, misc0) == 0 && rv770_refresh_value(0xFFFFFF, 0, 3) == 0xFF);
  const uint32_t limited[3] = {1000, 40000, 60000};   // high limited to 1000 x 255 / 64 = 3984
  CHECK(rv770_memory_timing(1000, limited, ramcfg, misc0, &mt) && mt.high_clock == 3984);
  const uint32_t zero_clock[3] = {0, 1, 2};
  CHECK(!rv770_memory_timing(50000, zero_clock, ramcfg, misc0, &mt) && !rv770_memory_timing(0, sclk, ramcfg, misc0, &mt));
  const uint32_t steep[3] = {64, 100000, 100000};
  CHECK(!rv770_memory_timing(1, steep, ramcfg, misc0, &mt));   // STATE0 = 64 x 255 / 1 does not fit
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The sequences.

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  FakeAmdR600Smc smc_model{bar};
  AmdR600Mmio mmio;
  AmdR600Smc smc{mmio};
  std::map<uint32_t, uint32_t> port, pcie;
  std::vector<std::pair<uint32_t, uint32_t>> port_writes;
  uint32_t port_index = 0, pcie_index = 0;
  explicit Board(const AmdR600Chip& c) : chip(c), mmio(bar, chip, time) {
    bar.define(0x38).on_write([this](uint64_t v) { port_index = static_cast<uint32_t>(v); });
    bar.define(0x3C).on_read([this](uint64_t) { return uint64_t{port[port_index]}; }).on_write([this](uint64_t v) {
      port[port_index] = static_cast<uint32_t>(v);
      port_writes.push_back({port_index, static_cast<uint32_t>(v)});
    });
    bar.define(0x30).on_write([this](uint64_t v) { pcie_index = static_cast<uint32_t>(v); });
    bar.define(0x34).on_read([this](uint64_t) { return uint64_t{pcie[pcie_index]}; }).on_write([this](uint64_t v) {
      pcie[pcie_index] = static_cast<uint32_t>(v);
    });
  }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(bar.peek(offset)); }
};

PpTableSpec spec(bool acpi = true, uint32_t caps = dpm_caps::kBackBias | dpm_caps::kAspmL0s | dpm_caps::kAspmL1 | dpm_caps::kTurnOffPllAspmL1 |
                                                     dpm_caps::kHardwareDc) {
  PpTableSpec s;
  s.voltage_time = 1500;
  s.backbias_time = 400;
  s.platform_caps = caps;
  s.clocks = {
      {50000, 35000, 0, 1100, 0},
      {20000, 20000, 0, 1000, dpm_flags::kLowPower},
      {40000, 30000, 0, 1100, dpm_flags::kPcieGen2},
      {60000, 40000, 0, 1150, dpm_flags::kPcieGen2 | dpm_flags::kBackBias},
      {30000, 25000, 0, 1050, 0},
      {10000, 10000, 0, 900, dpm_flags::kPcieGen2},
  };
  s.non_clocks = {
      {dpm_class::kBoot, 0, 0, 0, 0},
      {0, 0, 0, 0, 0},
      {dpm_class::kUvd, 0, 0, 0, 0},
      {dpm_class::kAcpi, 0, 0, 0, 0},
  };
  s.states = {{0, {0, 0, 0}}, {1, {1, 2, 3}}, {2, {4, 4, 4}}};
  if (acpi) s.states.push_back({3, {5, 5, 5}});
  return s;
}

struct Rig {
  Board board;
  FakeAmdR600Alloc alloc;
  PpOpened pp;
  AmdR600PowerTable table{alloc};
  FakeAmdR600DpmBios bios;
  FakeAmdR600DpmHost host;
  AmdR600Rv770Config config;
  AmdR600Rv770Dpm* dpm = nullptr;
  std::vector<uint8_t> image = std::vector<uint8_t>(64, 0x5A);

  explicit Rig(Family family = Family::RV770, uint16_t device = 0x9440, const PpTableSpec& s = spec())
      : board(AmdR600Chip::for_tests(family, device)) {
    if (!pp.open(s)) printf("PowerPlay table did not open\n");
    AmdR600PowerInputs in;
    in.default_sclk = 50000;
    in.default_mclk = 35000;
    in.default_vddc = 1100;
    in.max_vddc = 1250;
    if (table.parse(board.chip, pp.powerplay, in) != AmdR600PowerStatus::Ok) printf("power table did not parse\n");
    config.xclk_10khz = config.sclk_reference_10khz = config.mclk_reference_10khz = kRef;
    bios.r7xx_memory = true;
    bios.memory.ref_div = family == Family::RV740 ? 16 : 1;
    bios.memory.post_div = 1;
    bios.memory.fb_div = 40;
    board.port[kSpeed] = kEverSent | kSupports;
  }
  ~Rig() { delete dpm; }
  AmdR600Rv770Dpm& make() {
    delete dpm;
    dpm = new AmdR600Rv770Dpm(board.mmio, board.smc, bios, host, table, config);
    return *dpm;
  }
  AmdR600Rv770Dpm& running() {
    AmdR600Rv770Dpm& d = make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable(ConstByteView(image.data(), image.size())) == AmdR600DpmStatus::Ok);
    return d;
  }
  const AmdR600PowerState& perf() const { return table.state(1); }
};

void test_init() {
  {
    Rig r;
    r.board.bar.poke(r7::kMcSeqMisc0, 0x50000000u);     // GDDR5
    r.board.bar.poke(r7::kBiosScratch_4, 2u << 16);     // module 2
    r.board.bar.poke(r7::kCgSpllFuncCntl, 0x1234);
    r.board.bar.poke(r7::kMpllAdFuncCntl, 0x5678);
    r.board.bar.poke(r7::kS0VidLowerSmioCntl, 0x77);
    r.board.port[kSpeed] = kEverSent | kSupports | kCurrentRate;
    r.bios.module_types[2] = AmdR600MemoryType::Gddr5;
    AmdR600Rv770Dpm& d = r.make();
    CHECK(!d.initialised() && d.enable(ConstByteView(r.image.data(), r.image.size())) == AmdR600DpmStatus::NotInitialised);
    CHECK(d.init() == AmdR600DpmStatus::Ok && d.initialised() && !d.running());
    CHECK(d.facts().form == AmdR600Rv770Form::Rv770 && d.facts().gddr5 && d.facts().pcie_gen2 && d.facts().booted_gen2);
    CHECK(d.saved().spll_func_cntl == 0x1234 && d.saved().mpll_ad_func_cntl == 0x5678 && d.saved().s0_vid_lower_smio == 0x77);
    CHECK(d.ref_div() == 2 && d.voltage_control() && d.memory_type() == AmdR600MemoryType::Gddr5 && d.odt_threshold() == 0);
    CHECK(r.bios.module_queries.back() == 2);
    AmdR600DpmPeriod p;
    CHECK(dpm_period(1000, kRef, &p) && d.facts().bsp.bsp == p.bsp && d.facts().bsp.bsu == p.bsu);
    CHECK(dpm_period(200000, kRef, &p) && d.facts().bsp_high.bsp == p.bsp && d.facts().bsp_high.bsu == p.bsu);
    CHECK(d.current().boot());
  }
  {
    // RV730 mobility with DDR3: the ODT threshold; gen 2 only when the other side both sent and supports it.
    Rig r(Family::RV730, 0x9480);
    r.board.port[kSpeed] = kSupports | kCurrentRate;
    r.bios.module_types[0] = AmdR600MemoryType::Ddr3;
    r.bios.fail_engine = true;
    r.config.odt_switching = true;
    AmdR600Rv770Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok && d.facts().form == AmdR600Rv770Form::Rv730 && d.odt_threshold() == 30000);
    CHECK(!d.facts().pcie_gen2 && !d.facts().booted_gen2 && d.ref_div() == 4);
    r.bios.module_types[0] = AmdR600MemoryType::Gddr3;
    CHECK(r.make().init() == AmdR600DpmStatus::Ok && r.dpm->odt_threshold() == 0);
    r.bios.module_types.clear();   // the BIOS cannot say
    CHECK(r.make().init() == AmdR600DpmStatus::Ok && r.dpm->memory_type() == AmdR600MemoryType::Unknown && r.dpm->odt_threshold() == 0);
    r.config.odt_switching = false;
    r.bios.module_types[0] = AmdR600MemoryType::Ddr2;
    CHECK(r.make().init() == AmdR600DpmStatus::Ok && r.dpm->odt_threshold() == 0);
  }
  {
    // RV710 and RV740 forms; RV770 ODT switching has no effect.
    Rig r710(Family::RV710, 0x9540);
    CHECK(r710.make().init() == AmdR600DpmStatus::Ok && r710.dpm->facts().form == AmdR600Rv770Form::Rv730);
    Rig r740(Family::RV740, 0x94A0);
    r740.board.bar.poke(rv740_pm::kMpllSs1, 0xAB);
    CHECK(r740.make().init() == AmdR600DpmStatus::Ok && r740.dpm->facts().form == AmdR600Rv770Form::Rv740 && r740.dpm->saved().mpll_ss1 == 0xAB);
    Rig r;
    r.config.odt_switching = true;
    r.bios.module_types[0] = AmdR600MemoryType::Ddr3;
    CHECK(r.make().init() == AmdR600DpmStatus::Ok && r.dpm->odt_threshold() == 0);
  }
  {
    // Refusals.
    Rig r6(Family::RV610, 0x94C1);
    CHECK(r6.make().init() == AmdR600DpmStatus::WrongEngine);
    Rig z;
    z.config.xclk_10khz = 0;
    CHECK(z.make().init() == AmdR600DpmStatus::FieldOverflow);
    Rig zm;
    zm.config.mclk_reference_10khz = 0;
    CHECK(zm.make().init() == AmdR600DpmStatus::FieldOverflow);
  }
}

void test_setup_asic() {
  Rig r;
  AmdR600Rv770Dpm& d = r.make();
  CHECK(d.init() == AmdR600DpmStatus::Ok);
  d.setup_asic();
  CHECK((r.board.reg(r7::kGeneralPwrmgt) & 2) != 0);
  const uint32_t lc = r.board.port[0xA0];
  CHECK(field(lc, 8, 4) == 3 && field(lc, 12, 4) == 8 && (lc & ((1u << 16) | (1u << 24))) == 0);
  const uint32_t p = r.board.pcie[0x40];
  CHECK((p & (1u << 3)) != 0 && (p & (1u << 12)) != 0 && (p & ((1u << 4) | (1u << 9))) == 0);
  Rig n;
  n.config.aspm = false;
  CHECK(n.make().init() == AmdR600DpmStatus::Ok);
  n.dpm->setup_asic();
  CHECK((n.board.reg(r7::kGeneralPwrmgt) & 2) != 0 && n.board.port.count(0xA0) == 0);
}

void test_enable() {
  Rig r;
  r.board.bar.poke(r7::kBiosScratch_4, 0);
  r.bios.engine_ss = true;
  r.bios.module_types[0] = AmdR600MemoryType::Gddr3;
  r.bios.zero_mv_pins = true;
  AmdR600Rv770Dpm& d = r.running();
  CHECK(d.running() && r.board.smc_model.running() && r.board.smc_model.violations().empty());
  const uint32_t general = r.board.reg(r7::kGeneralPwrmgt);
  CHECK((general & 1) != 0);                                    // GLOBAL_PWRMGT_EN
  CHECK((general & (1u << 10)) != 0);                           // VOLT_PWRMGT_EN
  CHECK((general & (1u << 18)) != 0);                           // BACKBIAS_PAD_EN
  CHECK((general & (1u << 23)) != 0);                           // DYN_SPREAD_SPECTRUM_EN
  CHECK((general & (1u << 4)) != 0);                            // ENABLE_GEN2PCIE
  CHECK((general & (1u << 2)) == 0);                            // thermal protection on
  CHECK((r.board.reg(r7::kSclkPwrmgtCntl) & 1) == 0 && (r.board.reg(r7::kSclkPwrmgtCntl) & (1u << 7)) != 0);
  CHECK((r.board.reg(r7::kSclkPwrmgtCntl) & (1u << 5)) == 0 && (r.board.reg(r7::kMclkPwrmgtCntl) & (1u << 5)) == 0);
  CHECK(r.board.reg(r7::kMpllTime) == (200u | (150u << 16)));   // RV770 without GDDR5: 100 x ref_div 2
  CHECK(r.board.reg(r7::kCgBsp) == d.facts().bsp.register_value());
  CHECK(field(r.board.reg(r7::kCgGit), 0, 16) == 0x200 && r.board.reg(r7::kCgTpc) == 0x200);
  CHECK(r.board.reg(r7::kCgSsp) == 0xC8 && (r.board.reg(r7::kSpllCntlMode) & (1u << 5)) != 0);
  CHECK(r.board.reg(r7::kCgFfct_0) == dpm_trend_coefficient(0) && r.board.reg(r7::kCgFfct_0 + 4 * 14) == dpm_trend_coefficient(14));
  CHECK(field(r.board.reg(r7::kCgDisplayGapCntl), 24, 2) == 3 && field(r.board.reg(r7::kCgDisplayGapCntl), 26, 2) == 3);
  CHECK(r.board.reg(r7::kCgFtv) == 0x3F);
  CHECK(r.board.reg(r7::kCgCgttLocal_0) == 0x00100000u && r.board.reg(r7::kCgCgttLocal_1) == (0xFFFF0000u & 0xFFFFCFFFu) &&
        r.board.reg(r7::kCgtsSmCtrlReg) == 0x55940000u);
  CHECK(field(r.board.reg(r7::kCgThermalCtrl), 0, 3) == 2);
  const uint32_t speed = r.board.port[kSpeed];
  CHECK(field(speed, 12, 2) == 1 && (speed & 1) != 0);
  // The image at 0x0100, the state table at 0xB000 as the unit encodes it, the response times.
  CHECK(r.board.smc_model.ram(0x100) == 0x5A && r.board.smc_model.ram(0x13F) == 0x5A);
  std::vector<uint8_t> want(kSmcStateTableBytes);
  CHECK(encode_state_table(d.state_table(), AmdR600SmcMclkForm::Rv770, ByteView(want.data(), want.size())));
  bool same = true;
  for (uint32_t i = 0; i < kSmcStateTableBytes; ++i) same &= r.board.smc_model.ram(kSmcStateTable + i) == want[i];
  CHECK(same);
  const AmdR600SmcStateTable& t = d.state_table();
  CHECK(t.thermal_protect_type == smc_table::kThermalInternal && (t.system_flags & smc_table::kSystemGpioDc) != 0);
  CHECK(t.states[0].levels[0].arb_value == 0x0A && t.states[0].levels[0].sclk.sclk_value == 50000);
  CHECK(t.states[1].flags == 0 && t.states[1].levels[0].vddc.value == 900 && t.states[1].levels[0].gen2_pcie == 1);   // the ACPI state
  CHECK(t.states[2].levels[2].sclk.sclk_value == 50000 && t.states[3].levels[0].sclk.sclk_value == 0);
  CHECK(d.mvdd_control() && t.low_mask[kVoltageMaskMvdd] == r.bios.mvdd_mask);
  const AmdR600SmcResponseTimes times = smc_response_times(kRef, 1500, 400);
  AmdR600SmcTables reader(r.board.smc, r.board.chip);
  uint32_t value = 0;
  CHECK(reader.read_soft(smc_soft::kVoltageDelay, &value) == AmdR600SmcStatus::Ok && value == times.voltage_delay);
  CHECK(reader.read_soft(smc_soft::kBackBiasDelay, &value) == AmdR600SmcStatus::Ok && value == times.backbias_delay);
  CHECK(reader.read_soft(smc_soft::kAcpiDelay, &value) == AmdR600SmcStatus::Ok && value == times.acpi_delay);
  CHECK(reader.read_soft(smc_soft::kMclkChangeTimeout, &value) == AmdR600SmcStatus::Ok && value == times.mclk_change_timeout);
  // Again: already running (and the clock gating restored when DPM is on but gating is off).
  r.board.bar.poke_bits(r7::kSclkPwrmgtCntl, 0, 1u << 7);
  CHECK(d.enable(ConstByteView(r.image.data(), r.image.size())) == AmdR600DpmStatus::AlreadyRunning);
  CHECK((r.board.reg(r7::kSclkPwrmgtCntl) & (1u << 7)) != 0);
  // Late enable.
  CHECK(d.enable_thermal_interrupt() == AmdR600DpmStatus::Ok);
  CHECK(field(r.board.reg(r7::kCgThermalInt), 8, 8) == 120 && field(r.board.reg(r7::kCgThermalInt), 16, 8) == 90);
  CHECK(field(r.board.reg(r7::kCgThermalCtrl), 14, 8) == 120 && r.host.events.back() == "thermal on");
  CHECK(r.board.smc_model.messages().back() == 0x16);
}

void test_enable_variants() {
  {
    // No SMC image, no voltage control, no sensor, GDDR5 (no MPLL_TIME), RV740 memory spread spectrum.
    Rig r(Family::RV740, 0x94A0);
    r.board.bar.poke(r7::kMcSeqMisc0, 0x50000000u);
    r.bios.gpio_controlled = false;
    r.bios.memory_ss = true;
    r.config.sensor = AmdR600Rv770Sensor::None;
    r.config.mg_clock_gating = false;
    AmdR600Rv770Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable(ConstByteView()) == AmdR600DpmStatus::NoSmcImage && !d.running());
    CHECK(d.enable(ConstByteView(r.image.data(), r.image.size())) == AmdR600DpmStatus::Ok);
    const uint32_t general = r.board.reg(r7::kGeneralPwrmgt);
    CHECK((general & (1u << 10)) == 0 && (general & (1u << 2)) != 0 && (general & (1u << 23)) == 0);
    CHECK((r.board.reg(rv740_pm::kMpllCntlMode) & (1u << 24)) != 0 && r.board.reg(r7::kMpllTime) == 0);
    CHECK(r.board.reg(r7::kCgCgttLocal_0) == 0 && d.state_table().thermal_protect_type == smc_table::kThermalNone);
    CHECK((d.state_table().system_flags & smc_table::kSystemGddr5) != 0);
    CHECK(d.enable_thermal_interrupt() == AmdR600DpmStatus::Ok && r.host.events.empty());   // no internal sensor: nothing to do
  }
  {
    // A VDDC table ATOM cannot build; a boot voltage above the table; an SMC that does not answer.
    Rig r;
    r.bios.fail_step = true;
    CHECK(r.make().init() == AmdR600DpmStatus::Ok);
    CHECK(r.dpm->enable(ConstByteView(r.image.data(), r.image.size())) == AmdR600DpmStatus::NoVoltageGpio && !r.dpm->running());
    Rig h;
    h.bios.range_max = 1000;
    CHECK(h.make().init() == AmdR600DpmStatus::Ok);
    CHECK(h.dpm->enable(ConstByteView(h.image.data(), h.image.size())) == AmdR600DpmStatus::VoltageNotInTable);
    Rig big;
    std::vector<uint8_t> huge(0x10000, 1);
    CHECK(big.make().init() == AmdR600DpmStatus::Ok);
    CHECK(big.dpm->enable(ConstByteView(huge.data(), huge.size())) == AmdR600DpmStatus::SmcFailed &&
          big.dpm->last_smc_status() == AmdR600SmcStatus::BadImage);
    Rig mute;
    mute.board.smc_model.set_answer(0);
    AmdR600Rv770Dpm& d = mute.running();
    CHECK(d.running());
    CHECK(d.enable_thermal_interrupt() == AmdR600DpmStatus::SmcFailed && d.last_smc_status() == AmdR600SmcStatus::Timeout);
  }
}

uint32_t messages_since(const std::vector<uint8_t>& all, size_t from, std::vector<uint8_t>* out) {
  out->assign(all.begin() + static_cast<long>(from), all.end());
  return static_cast<uint32_t>(out->size());
}

void test_set_state() {
  {
    Rig r;
    AmdR600Rv770Dpm& d = r.running();
    const size_t before = r.board.smc_model.messages().size();
    const AmdR600PowerState& next = r.perf();
    CHECK(d.set_state(next) == AmdR600DpmStatus::Ok);
    std::vector<uint8_t> m;
    messages_since(r.board.smc_model.messages(), before, &m);
    CHECK((m == std::vector<uint8_t>{0x41, 0x15, 0x10, 0x11, 0x20}));
    CHECK(r.board.smc_model.violations().empty() && (r.board.reg(r7::kSmcIo) & (1u << 2)) == 0);
    // The driver slot holds the new software state.
    AmdR600SmcSwState want;
    CHECK(rv770_fill_state(r.bios, d.facts(), d.saved(), d.voltages(), next, &want) == AmdR600DpmStatus::Ok);
    std::vector<uint8_t> bytes(kSmcSwStateBytes);
    CHECK(encode_sw_state(want, AmdR600SmcMclkForm::Rv770, ByteView(bytes.data(), bytes.size())));
    bool same = true;
    for (uint32_t i = 0; i < kSmcSwStateBytes; ++i) same &= r.board.smc_model.ram(smc_slot_address(AmdR600SmcSlot::Driver) + i) == bytes[i];
    CHECK(same && d.current().levels[2].sclk == 60000);
    // 7.7 RV770: ATOM asked once with the limited high clock and the high memory clock; SQM and refresh words written.
    CHECK(r.bios.dram_sclk.back() == 60000);
    CHECK(field(r.board.reg(r7::kMcArbSqmRatio), 0, 8) == 64u * 60000 / 50000);
    // The current level: CURRENT_PROFILE_INDEX bits 7:4.
    uint32_t sclk = 0, mclk = 0;
    r.board.bar.poke(r7::kTargetAndCurrentProfileIndex, 1u << 4);
    CHECK(d.current_clocks(&sclk, &mclk) && sclk == 40000 && mclk == 30000);
    r.board.bar.poke(r7::kTargetAndCurrentProfileIndex, 3u << 4);
    CHECK(!d.current_clocks(&sclk, &mclk) && sclk == 0);
    // Back to the UVD state: the high engine clock drops, the UVD clocks change before the switch.
    const AmdR600PowerState& uvd = r.table.state(2);
    CHECK(uvd.vclk != 0 && d.set_state(uvd) == AmdR600DpmStatus::Ok);
    CHECK(r.host.events.size() == 1 && r.host.events.back() == "uvd " + std::to_string(uvd.vclk) + " " + std::to_string(uvd.dclk));
    // And up again: the UVD clocks change after the switch; a failure there is reported after the state took effect.
    r.host.fail_uvd = true;
    CHECK(d.set_state(next) == AmdR600DpmStatus::UvdClocks && d.current().levels[2].sclk == 60000);
    CHECK(d.set_state(uvd) == AmdR600DpmStatus::UvdClocks && d.current().levels[2].sclk == 60000);   // before: nothing changed
  }
  {
    // Halt without the firmware stopping: SmcFailed, and the firmware resumed.
    Rig r;
    r.board.smc_model.halt_sets_stop_mode = false;
    AmdR600Rv770Dpm& d = r.running();
    const size_t before = r.board.smc_model.messages().size();
    CHECK(d.set_state(r.perf()) == AmdR600DpmStatus::SmcFailed && d.last_smc_status() == AmdR600SmcStatus::Timeout);
    std::vector<uint8_t> m;
    messages_since(r.board.smc_model.messages(), before, &m);
    CHECK((m == std::vector<uint8_t>{0x41, 0x15, 0x10, 0x11}) && d.current().boot());
  }
  {
    // A state the dividers cannot program: resumed, the old state kept; ATOM's DRAM timings failing likewise.
    Rig r;
    AmdR600Rv770Dpm& d = r.running();
    r.bios.fail_engine = true;
    CHECK(d.set_state(r.perf()) == AmdR600DpmStatus::NoDividers && d.current().boot());
    CHECK(r.board.smc_model.messages().back() == 0x11);
    r.bios.fail_engine = false;
    r.bios.fail_dram = true;
    CHECK(d.set_state(r.perf()) == AmdR600DpmStatus::BiosFailed && r.board.smc_model.messages().back() == 0x11);
    AmdR600PowerState zero = r.perf();
    zero.levels[0].sclk = 0;
    CHECK(d.set_state(zero) == AmdR600DpmStatus::BadState);
    // SwitchToSwState failing is only counted.
    r.bios.fail_dram = false;
    r.board.smc_model.set_answer(0xFF);
    CHECK(d.set_state(r.perf()) == AmdR600DpmStatus::SmcFailed && d.last_smc_status() == AmdR600SmcStatus::Failed);
  }
  {
    // RV730 with ODT switching: the timing sets copied in order high, medium, low and the saved pair restored; the DC ODT values when the
    // high memory clock drops to the threshold or below, the other values when it rises above.
    PpTableSpec s = spec();
    s.clocks[3].mclk = 35000;   // perf high memory clock above 30000
    s.clocks[0].mclk = 35000;
    Rig r(Family::RV730, 0x9480, s);
    r.config.odt_switching = true;
    r.bios.module_types[0] = AmdR600MemoryType::Ddr3;
    r.board.bar.poke(rv730_pm::kMc4IoDqPadCntlD0I0, 0xAB33);
    r.board.bar.poke(rv730_pm::kMc4IoQsPadCntlD0I0, 0xCD44);
    r.board.bar.poke(rv730_pm::kMcArbDramTiming, 0x1111);
    r.board.bar.poke(rv730_pm::kMcArbDramTiming2, 0x2222);
    r.board.bar.poke(r7::kMcArbRfshRate, 0x000000EE);
    // ATOM's timing table "programs" the live pair with a value derived from the engine clock.
    struct TimingBios final : public IAmdR600DpmBios {
      FakeAmdR600DpmBios& b;
      RegisterModel& bar;
      TimingBios(FakeAmdR600DpmBios& base, RegisterModel& model) : b(base), bar(model) {}
      bool engine_dividers(uint32_t s2, AmdR600EngineDividers* o) override { return b.engine_dividers(s2, o); }
      bool memory_dividers(uint32_t m, AmdR600MemoryDividers* o) override { return b.memory_dividers(m, o); }
      bool engine_dram_timings(uint32_t s2, uint32_t m) override {
        bar.poke(rv730_pm::kMcArbDramTiming, s2);
        bar.poke(rv730_pm::kMcArbDramTiming2, m);
        return b.engine_dram_timings(s2, m);
      }
      bool set_engine_clock(uint32_t s2) override { return b.set_engine_clock(s2); }
      bool set_memory_clock(uint32_t m) override { return b.set_memory_clock(m); }
      bool voltage_is_gpio(AmdR600VoltageType t) override { return b.voltage_is_gpio(t); }
      bool voltage_gpio(AmdR600VoltageType t, uint16_t mv, AmdR600VoltageGpio* o) override { return b.voltage_gpio(t, mv, o); }
      bool voltage_step(AmdR600VoltageType t, uint16_t* mv) override { return b.voltage_step(t, mv); }
      bool voltage_range(AmdR600VoltageType t, uint16_t* lo, uint16_t* hi) override { return b.voltage_range(t, lo, hi); }
      bool set_voltage(AmdR600VoltageType t, uint16_t mv) override { return b.set_voltage(t, mv); }
      bool internal_ss(AmdR600SsClock k, uint32_t c2, AmdR600SpreadSpectrum* o) override { return b.internal_ss(k, c2, o); }
      bool memory_module_type(uint8_t i, AmdR600MemoryType* o) override { return b.memory_module_type(i, o); }
    } timing(r.bios, r.board.bar);
    AmdR600Rv770Dpm d(r.board.mmio, r.board.smc, timing, r.host, r.table, r.config);
    CHECK(d.init() == AmdR600DpmStatus::Ok && d.odt_threshold() == 30000);
    CHECK(d.enable(ConstByteView(r.image.data(), r.image.size())) == AmdR600DpmStatus::Ok);
    // Boot (35000) -> UVD (25000): DC values before the switch.
    CHECK(d.set_state(r.table.state(2)) == AmdR600DpmStatus::Ok);
    CHECK((r.board.reg(rv730_pm::kMc4IoDqPadCntlD0I0) & 0xFF) == 0 && (r.board.reg(rv730_pm::kMc4IoDqPadCntlD0I1) & 0xFF) == 0);
    CHECK((r.board.reg(rv730_pm::kMc4IoQsPadCntlD0I0) & 0xFFFF) == 0xCD80 && (r.board.reg(rv730_pm::kMc4IoQsPadCntlD0I1) & 0xFF) == 0x80);
    CHECK(r.board.reg(rv730_pm::kMcArbDramTiming_3) == 30000 && r.board.reg(rv730_pm::kMcArbDramTiming_1) == 30000);
    CHECK(r.board.reg(rv730_pm::kMcArbDramTiming2_2) == 25000);
    CHECK(r.board.reg(rv730_pm::kMcArbDramTiming) == 0x1111 && r.board.reg(rv730_pm::kMcArbDramTiming2) == 0x2222);
    CHECK(field(r.board.reg(r7::kMcArbRfshRate), 0, 8) == 0xEE);   // POWERMODE0 kept
    // UVD -> perf (high memory 35000): the other values after the switch.
    CHECK(d.set_state(r.perf()) == AmdR600DpmStatus::Ok);
    CHECK((r.board.reg(rv730_pm::kMc4IoDqPadCntlD0I0) & 0xFFFF) == 0xAB33 && (r.board.reg(rv730_pm::kMc4IoQsPadCntlD0I1) & 0xFF) == 0x44);
    CHECK(r.board.reg(rv730_pm::kMcArbDramTiming_3) == 60000 && r.board.reg(rv730_pm::kMcArbDramTiming_2) == 40000 &&
          r.board.reg(rv730_pm::kMcArbDramTiming_1) == 20000);
    CHECK(r.board.reg(rv730_pm::kMcArbDramTiming) == 0x1111);
    CHECK(d.disable() == AmdR600DpmStatus::Ok);
  }
  {
    Rig r;
    AmdR600Rv770Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.set_state(r.perf()) == AmdR600DpmStatus::NotRunning && d.force_level(AmdR600ForcedLevel::High) == AmdR600DpmStatus::NotRunning);
    CHECK(d.disable() == AmdR600DpmStatus::NotRunning && d.enable_thermal_interrupt() == AmdR600DpmStatus::NotRunning);
    uint32_t a = 1, b = 1;
    CHECK(!d.current_clocks(&a, &b) && a == 0);
  }
}

void test_force_and_display() {
  Rig r;
  AmdR600Rv770Dpm& d = r.running();
  size_t before = r.board.smc_model.messages().size();
  std::vector<uint8_t> m;
  CHECK(d.force_level(AmdR600ForcedLevel::High) == AmdR600DpmStatus::Ok && d.forced() == AmdR600ForcedLevel::High);
  messages_since(r.board.smc_model.messages(), before, &m);
  CHECK((m == std::vector<uint8_t>{0x13, 0x42}));
  before = r.board.smc_model.messages().size();
  CHECK(d.force_level(AmdR600ForcedLevel::Low) == AmdR600DpmStatus::Ok);
  messages_since(r.board.smc_model.messages(), before, &m);
  CHECK((m == std::vector<uint8_t>{0x41, 0x15}));
  before = r.board.smc_model.messages().size();
  CHECK(d.force_level(AmdR600ForcedLevel::Auto) == AmdR600DpmStatus::Ok && d.forced() == AmdR600ForcedLevel::Auto);
  messages_since(r.board.smc_model.messages(), before, &m);
  CHECK((m == std::vector<uint8_t>{0x41, 0x13}));
  r.board.smc_model.set_answer(0xFF);
  CHECK(d.force_level(AmdR600ForcedLevel::High) == AmdR600DpmStatus::SmcFailed && d.forced() == AmdR600ForcedLevel::Auto);
  r.board.smc_model.set_answer(1);
  const auto gaps = [&] { return std::pair<uint64_t, uint64_t>{field(r.board.reg(r7::kCgDisplayGapCntl), 24, 2), field(r.board.reg(r7::kCgDisplayGapCntl), 26, 2)}; };
  d.display_configuration(1);
  CHECK((gaps() == std::pair<uint64_t, uint64_t>{1, 3}));
  d.display_configuration(2);
  CHECK((gaps() == std::pair<uint64_t, uint64_t>{3, 1}));
  d.display_configuration(3);
  CHECK((gaps() == std::pair<uint64_t, uint64_t>{1, 3}));
  d.display_configuration(0);
  CHECK((gaps() == std::pair<uint64_t, uint64_t>{3, 3}));
}

void test_disable() {
  {
    Rig r;
    r.bios.engine_ss = true;
    r.board.bar.poke(r7::kS2VidLowerSmioCntl, 0x5555);
    AmdR600Rv770Dpm& d = r.running();
    CHECK(d.enable_thermal_interrupt() == AmdR600DpmStatus::Ok);
    r.board.bar.poke_bits(r7::kCgSpllSpreadSpectrum, 1);
    r.board.bar.poke_bits(r7::kCgMpllSpreadSpectrum, 1);
    r.board.bar.poke_bits(r7::kGeneralPwrmgt, 2u << 6);   // SW_SMIO_INDEX 2
    const size_t before = r.board.smc_model.messages().size();
    CHECK(d.disable() == AmdR600DpmStatus::Ok && !d.running() && d.current().boot());
    std::vector<uint8_t> m;
    messages_since(r.board.smc_model.messages(), before, &m);
    CHECK((m == std::vector<uint8_t>{0x15}));
    const uint32_t general = r.board.reg(r7::kGeneralPwrmgt);
    CHECK((general & 1) == 0 && (general & (1u << 2)) != 0 && (general & (1u << 23)) == 0 && (general & (1u << 4)) == 0);
    CHECK(field(general, 6, 2) == 0 && r.board.reg(r7::kS0VidLowerSmioCntl) == 0x5555);
    CHECK(r.board.reg(r7::kCgFtv) == 0 && (r.board.reg(r7::kCgSpllSpreadSpectrum) & 1) == 0 && (r.board.reg(r7::kCgMpllSpreadSpectrum) & 1) == 0);
    CHECK((r.board.reg(r7::kSclkPwrmgtCntl) & 1) != 0 && (r.board.reg(r7::kMclkPwrmgtCntl) & (1u << 5)) != 0);
    CHECK((r.board.reg(r7::kSclkPwrmgtCntl) & ((1u << 7) | (1u << 8))) == 0);
    CHECK(r.board.reg(r7::kCgCgttLocal_0) == 0xFFFFFFFFu && r.board.reg(r7::kCgCgttLocal_1) == 0xFFFFCFFFu);
    CHECK(!r.board.smc_model.running() && r.host.events.back() == "thermal off");
    // Not booted in gen 2: the gen 2 strap and HW voltage control cleared.
    CHECK((r.board.port[kSpeed] & 1) == 0 && field(r.board.port[kSpeed], 12, 2) == 0);
    CHECK(d.disable() == AmdR600DpmStatus::NotRunning);
    // Enabled again after the disable.
    CHECK(d.enable(ConstByteView(r.image.data(), r.image.size())) == AmdR600DpmStatus::Ok && d.running());
  }
  {
    // Booted in gen 2: the link settings stay; TwoLevelsDisabled failing is counted; SW_SMIO_INDEX 0 leaves S0 alone.
    Rig r;
    r.board.port[kSpeed] = kEverSent | kSupports | kCurrentRate;
    r.board.bar.poke(r7::kS0VidLowerSmioCntl, 0x77);
    AmdR600Rv770Dpm& d = r.running();
    r.board.smc_model.set_answer(0xFF);
    CHECK(d.disable() == AmdR600DpmStatus::Ok && d.logged_failures() == 1);
    CHECK((r.board.port[kSpeed] & 1) != 0 && field(r.board.port[kSpeed], 12, 2) == 1 && r.board.reg(r7::kS0VidLowerSmioCntl) == 0x77);
  }
  {
    // The other side never offered gen 2: PCIE_LC_SPEED_CNTL is not written at all.
    Rig r;
    r.board.port[kSpeed] = 0;
    AmdR600Rv770Dpm& d = r.running();
    CHECK(d.disable() == AmdR600DpmStatus::Ok);
    bool wrote = false;
    for (const auto& w : r.board.port_writes) wrote |= w.first == kSpeed;
    CHECK(!wrote);
  }
}

}  // namespace

int main() {
  test_encodings();
  test_sclk();
  test_mclk_rv770();
  test_mclk_rv740();
  test_mclk_rv730();
  test_states();
  test_init();
  test_setup_asic();
  test_enable();
  test_enable_variants();
  test_set_state();
  test_force_and_display();
  test_disable();
  if (g_failed) {
    printf("AmdR600Rv770DpmTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdR600Rv770DpmTest: all passed\n");
  return 0;
}
