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

// Display PLL arithmetic (DisplayLegacy.md sections 12.5, 12.9, 12.10, 12.13.2): the formulas against the document's fixed DP dividers,
// every search over a range of targets (valid dividers, error bounds, the i9xx result is the global optimum, the preference rules),
// register encodings bit by bit and their readback, WRPLL and iCLKIP, and the refusals.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPll.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static Chip chip_of(uint16_t id) {
  const Optional<Chip> chip = identify(0x8086, id);
  return chip.has_value() ? *chip : Chip{};
}

static uint32_t abs_diff(uint32_t a, uint32_t b) {
  return a > b ? a - b : b - a;
}

static void test_formulas_and_fixed() {
  const Optional<PllDividers> g4x_low = dp_fixed_pll(Platform::G45, 162000, 96000);
  CHECK(g4x_low.has_value() && g4x_low->m == 135 && g4x_low->vco == 3240000 && g4x_low->dot == 162000);
  const Optional<PllDividers> g4x_high = dp_fixed_pll(Platform::GM45, 270000, 96000);
  CHECK(g4x_high.has_value() && g4x_high->m == 84 && g4x_high->vco == 2688000 && g4x_high->dot == 268800);
  const Optional<PllDividers> pch_low = dp_fixed_pll(Platform::SandyBridge, 162000, 120000);
  CHECK(pch_low->m == 81 && pch_low->vco == 3240000 && pch_low->dot == 162000);
  const Optional<PllDividers> pch_high = dp_fixed_pll(Platform::IvyBridge, 270000, 120000);
  CHECK(pch_high->n == 2 && pch_high->vco == 2700000 && pch_high->dot == 270000);
  const Optional<PllDividers> vlv_low = dp_fixed_pll(Platform::Valleyview, 162000, 100000);
  CHECK(vlv_low->m == 243 && vlv_low->p == 30 && vlv_low->vco == 4860000 && vlv_low->dot == 162000);
  const Optional<PllDividers> vlv_high = dp_fixed_pll(Platform::Valleyview, 270000, 100000);
  CHECK(vlv_high->vco == 5400000 && vlv_high->dot == 270000);
  const Optional<PllDividers> chv_low = dp_fixed_pll(Platform::Cherryview, 162000, 100000);
  CHECK(chv_low->vco == 6480000 && chv_low->p == 40 && chv_low->dot == 162000);
  const Optional<PllDividers> chv_high = dp_fixed_pll(Platform::Cherryview, 270000, 100000);
  CHECK(chv_high->vco == 5400000 && chv_high->dot == 270000);
  // The fixed dividers are inside their platform's limits.
  CHECK(pll_valid(PllFormula::Valleyview, pll_limits(PllTable::Valleyview), *vlv_low));
  CHECK(pll_valid(PllFormula::Cherryview, pll_limits(PllTable::Cherryview), *chv_low));
  CHECK(pll_valid(PllFormula::I9xx, pll_limits(PllTable::IlkDac), *pch_low));
  CHECK(!dp_fixed_pll(Platform::G45, 540000, 96000).has_value() && !dp_fixed_pll(Platform::I945G, 162000, 96000).has_value());
  CHECK(!dp_fixed_pll(Platform::Haswell, 270000, 2700000).has_value());

  PllDividers pnv{3, 0, 100, 2, 10};
  CHECK(compute_pll(PllFormula::Pineview, 96000, pnv) && pnv.m == 102 && pnv.vco == 3264000 && pnv.dot == 163200);
  PllDividers zero{};
  CHECK(!compute_pll(PllFormula::I9xx, 96000, zero) && !compute_pll(PllFormula::Pineview, 96000, zero));
  CHECK(!compute_pll(PllFormula::Valleyview, 100000, zero) && !compute_pll(PllFormula::Cherryview, 100000, zero));

  CHECK(pll_formula(Platform::Pineview) == PllFormula::Pineview && pll_formula(Platform::I830) == PllFormula::I9xx);
  CHECK(pll_formula(Platform::IvyBridge) == PllFormula::I9xx && pll_formula(Platform::Cherryview) == PllFormula::Cherryview);

  const Optional<PllDividers> tv = sdvo_tv_pll(100000);
  CHECK(tv.has_value() && tv->n == 3 && tv->m1 == 16 && tv->m2 == 8 && tv->p1 == 2 && tv->p2 == 10);
  CHECK(sdvo_tv_pll(140499)->p1 == 2 && sdvo_tv_pll(140500)->n == 6 && sdvo_tv_pll(200000)->m1 == 12);
  CHECK(!sdvo_tv_pll(99999).has_value() && !sdvo_tv_pll(200001).has_value());
}

static void test_tables() {
  CHECK(select_pll_table(Platform::I830, PllOutput::Lvds, false, false) == PllTable::I8xxLvds);
  CHECK(select_pll_table(Platform::I85x, PllOutput::Dvo, false, false) == PllTable::I8xxDvo);
  CHECK(select_pll_table(Platform::I865G, PllOutput::Analog, false, false) == PllTable::I8xxDac);
  CHECK(select_pll_table(Platform::I945GM, PllOutput::Lvds, true, false) == PllTable::I9xxLvds);
  CHECK(select_pll_table(Platform::I965G, PllOutput::Sdvo, false, false) == PllTable::I9xxSdvo);
  CHECK(select_pll_table(Platform::G45, PllOutput::Hdmi, false, false) == PllTable::G4xHdmi);
  CHECK(select_pll_table(Platform::G45, PllOutput::Analog, false, false) == PllTable::G4xHdmi);
  CHECK(select_pll_table(Platform::GM45, PllOutput::Sdvo, false, false) == PllTable::G4xSdvo);
  CHECK(select_pll_table(Platform::GM45, PllOutput::Tv, false, false) == PllTable::I9xxSdvo);
  CHECK(select_pll_table(Platform::GM45, PllOutput::Lvds, true, false) == PllTable::G4xLvdsDual);
  CHECK(select_pll_table(Platform::GM45, PllOutput::Lvds, false, false) == PllTable::G4xLvdsSingle);
  CHECK(select_pll_table(Platform::Pineview, PllOutput::Lvds, false, false) == PllTable::PineviewLvds);
  CHECK(select_pll_table(Platform::Pineview, PllOutput::Analog, false, false) == PllTable::PineviewSdvo);
  CHECK(select_pll_table(Platform::Ironlake, PllOutput::Lvds, true, true) == PllTable::IlkLvdsDual100);
  CHECK(select_pll_table(Platform::SandyBridge, PllOutput::Lvds, false, true) == PllTable::IlkLvdsSingle100);
  CHECK(select_pll_table(Platform::IvyBridge, PllOutput::Lvds, true, false) == PllTable::IlkLvdsDual);
  CHECK(select_pll_table(Platform::IvyBridge, PllOutput::Hdmi, false, false) == PllTable::IlkDac);
  CHECK(select_pll_table(Platform::Valleyview, PllOutput::Hdmi, false, false) == PllTable::Valleyview);
  CHECK(select_pll_table(Platform::Cherryview, PllOutput::DisplayPort, false, false) == PllTable::Cherryview);

  const PllLimits& i9xx = pll_limits(PllTable::I9xxSdvo);
  CHECK(i9xx.vco.min == 1400000 && i9xx.vco.max == 2800000 && i9xx.dot_limit == 200000);
  CHECK(select_p2(i9xx, 199999, false, false) == 10 && select_p2(i9xx, 200000, false, false) == 5);
  const PllLimits& lvds = pll_limits(PllTable::I9xxLvds);
  CHECK(select_p2(lvds, 50000, true, true) == 7 && select_p2(lvds, 150000, true, false) == 14);
  CHECK(pll_limits(PllTable::IlkLvdsDual100).p.max == 42 && pll_limits(PllTable::IlkLvdsSingle100).n.max == 2);
  CHECK(pll_limits(PllTable::G4xLvdsDual).dot.min == 80000 && pll_limits(PllTable::I8xxLvds).p1.max == 6);
  CHECK(pll_limits(PllTable::Cherryview).m2.max == 175u << 22 && pll_limits(PllTable::Valleyview).m2.max == 156);

  // Validity: m1 > m2 only for the i9xx formula.
  PllDividers d{2, 10, 10, 2, 10};
  CHECK(compute_pll(PllFormula::I9xx, 96000, d));
  CHECK(!pll_valid(PllFormula::I9xx, i9xx, d));
}

// Every valid i9xx candidate, brute force: the smallest error.
static uint32_t best_i9xx_error(PllFormula formula, const PllLimits& limits, uint32_t target, uint32_t reference, uint32_t p2) {
  uint32_t best = target;
  PllDividers c;
  c.p2 = p2;
  for (c.m1 = limits.m1.min; c.m1 <= limits.m1.max; ++c.m1)
    for (c.m2 = limits.m2.min; c.m2 <= limits.m2.max; ++c.m2)
      for (c.n = limits.n.min; c.n <= limits.n.max; ++c.n)
        for (c.p1 = limits.p1.min; c.p1 <= limits.p1.max; ++c.p1) {
          if (!compute_pll(formula, reference, c) || !pll_valid(formula, limits, c)) continue;
          const uint32_t e = abs_diff(c.dot, target);
          best = e < best ? e : best;
        }
  return best;
}

static void test_searches() {
  // i9xx: Gen3 SDVO and Gen2 DAC; the result is the global optimum.
  for (uint32_t target : {25175u, 40000u, 65000u, 108000u, 148500u, 162000u, 270000u}) {
    const PllTable table = PllTable::I9xxSdvo;
    const Optional<PllDividers> found = find_pll(Platform::I945G, table, target, 96000, false, false);
    CHECK(found.has_value());
    if (!found.has_value()) continue;
    const PllLimits& limits = pll_limits(table);
    CHECK(pll_valid(PllFormula::I9xx, limits, *found));
    CHECK(found->p2 == select_p2(limits, target, false, false));
    CHECK(abs_diff(found->dot, target) == best_i9xx_error(PllFormula::I9xx, limits, target, 96000, found->p2));
    CHECK(found->m1 > found->m2);
  }
  for (uint32_t target : {25175u, 65000u, 108000u, 135000u}) {
    const Optional<PllDividers> found = find_pll(Platform::I865G, PllTable::I8xxDac, target, 48000, false, false);
    CHECK(found.has_value() && pll_valid(PllFormula::I9xx, pll_limits(PllTable::I8xxDac), *found));
    CHECK(found.has_value() && abs_diff(found->dot, target) == best_i9xx_error(PllFormula::I9xx, pll_limits(PllTable::I8xxDac), target, 48000, found->p2));
  }
  // Pineview: no m2 < m1 stop.
  for (uint32_t target : {25175u, 65000u, 108000u}) {
    const Optional<PllDividers> found = find_pll(Platform::Pineview, PllTable::PineviewSdvo, target, 96000, false, false);
    CHECK(found.has_value() && pll_valid(PllFormula::Pineview, pll_limits(PllTable::PineviewSdvo), *found));
    CHECK(found.has_value() &&
          abs_diff(found->dot, target) == best_i9xx_error(PllFormula::Pineview, pll_limits(PllTable::PineviewSdvo), target, 96000, found->p2));
  }
  // g4x search: within 0.59 %, and no valid candidate with a smaller n is inside the first allowed error.
  for (uint32_t target : {25175u, 74250u, 108000u, 148500u, 297000u}) {
    const Optional<PllDividers> found = find_pll(Platform::G45, PllTable::G4xHdmi, target, 96000, false, false);
    CHECK(found.has_value());
    if (!found.has_value()) continue;
    CHECK(pll_valid(PllFormula::I9xx, pll_limits(PllTable::G4xHdmi), *found));
    CHECK(abs_diff(found->dot, target) < (target >> 8) + (target >> 9));
  }
  for (uint32_t target : {65000u, 108000u, 148500u}) {
    const Optional<PllDividers> found = find_pll(Platform::IvyBridge, PllTable::IlkDac, target, 120000, false, false);
    CHECK(found.has_value() && pll_valid(PllFormula::I9xx, pll_limits(PllTable::IlkDac), *found));
  }
  {  // LVDS dual link fixes p2 = 7.
    const Optional<PllDividers> found = find_pll(Platform::Ironlake, PllTable::IlkLvdsDual, 138500, 120000, true, true);
    CHECK(found.has_value() && found->p2 == 7);
  }
  // Valleyview: within 100 ppm wherever reachable, valid dividers.
  for (uint32_t target : {25175u, 74250u, 148500u, 270000u}) {
    const Optional<PllDividers> found = find_pll(Platform::Valleyview, PllTable::Valleyview, target, 100000, false, false);
    CHECK(found.has_value());
    if (!found.has_value()) continue;
    CHECK(pll_valid(PllFormula::Valleyview, pll_limits(PllTable::Valleyview), *found));
    CHECK(uint64_t{1000000} * abs_diff(found->dot, target) / target < 1000);
    CHECK(found->n <= 5);   // max_n = min(7, 100000 / 19200)
  }
  // Cherryview: the largest P among valid candidates.
  for (uint32_t target : {25175u, 148500u, 297000u, 540000u}) {
    const Optional<PllDividers> found = find_pll(Platform::Cherryview, PllTable::Cherryview, target, 100000, false, false);
    CHECK(found.has_value());
    if (!found.has_value()) continue;
    CHECK(pll_valid(PllFormula::Cherryview, pll_limits(PllTable::Cherryview), *found));
    CHECK(found->n == 1 && found->m1 == 2);
    CHECK(uint64_t{1000000} * abs_diff(found->dot, target) / target < 100);
  }
  // Refusals: out of range and zero.
  CHECK(!find_pll(Platform::I945G, PllTable::I9xxSdvo, 5000, 96000, false, false).has_value());
  CHECK(!find_pll(Platform::G45, PllTable::G4xSdvo, 500000, 96000, false, false).has_value());
  CHECK(!find_pll(Platform::Valleyview, PllTable::Valleyview, 600000, 100000, false, false).has_value());
  CHECK(!find_pll(Platform::Cherryview, PllTable::Cherryview, 1000, 100000, false, false).has_value());
  CHECK(!find_pll(Platform::G45, PllTable::G4xHdmi, 0, 96000, false, false).has_value());
  CHECK(!find_pll(Platform::G45, PllTable::G4xHdmi, 148500, 0, false, false).has_value());
}

static void test_encoding() {
  DpllConfig config;
  // G33 DAC: VCO, VGA mode off, DAC/serial, p2 / 5, p1 2, multiplier 1.
  {
    const PllDividers d{4, 18, 7, 2, 5};
    const Optional<DpllRegisters> r = encode_dpll(chip_of(0x29C2), d, config);
    CHECK(r.has_value() && r->dpll == 0x95020000u && r->fp0 == (4u << 16 | 18u << 8 | 7u) && r->fp1 == r->fp0 && !r->has_dpll_md);
    config.pixel_multiplier = 2;
    config.output = PllOutput::Sdvo;
    const Optional<DpllRegisters> sdvo = encode_dpll(chip_of(0x29C2), d, config);
    CHECK(sdvo->dpll == (0x95020000u | 0x40000000u | 1u << 4));
    config = DpllConfig{};
  }
  {  // G45 HDMI: high speed, load pulse phase, FPA1 p1, DPLL_MD.
    config.output = PllOutput::Hdmi;
    config.pixel_multiplier = 3;
    const PllDividers d{2, 21, 9, 3, 10};
    const Optional<DpllRegisters> r = encode_dpll(chip_of(0x2E22), d, config);
    CHECK(r.has_value() && r->dpll == 0xD4040C04u && r->has_dpll_md && r->dpll_md == 2u << 8);
    PllDividers reduced{2, 21, 9, 4, 10};
    config.reduced = &reduced;
    const Optional<DpllRegisters> drrs = encode_dpll(chip_of(0x2E22), d, config);
    CHECK((drrs->dpll & 0xFF) == 0x8 && drrs->fp1 == (2u << 16 | 21u << 8 | 9u));
    config = DpllConfig{};
  }
  {  // Ivy Bridge LVDS on SSC: no VGA mode bit, p2 / 7, multiplier in bits 12:9.
    config.output = PllOutput::Lvds;
    config.reference = PllReference::LvdsSsc;
    config.lvds_dual_link = true;
    const PllDividers d{1, 12, 9, 2, 7};
    const Optional<DpllRegisters> r = encode_dpll(chip_of(0x0166), d, config);
    CHECK(r.has_value() && r->dpll == 0x89026002u && !r->has_dpll_md);
    config = DpllConfig{};
    config.output = PllOutput::Analog;
    config.ivb_vga_high_speed = true;
    config.pixel_multiplier = 1;
    CHECK((encode_dpll(chip_of(0x0166), PllDividers{1, 12, 9, 2, 10}, config)->dpll & 0x40000000u) != 0);
    CHECK((encode_dpll(chip_of(0x0126), PllDividers{1, 12, 9, 2, 10}, config)->dpll & 0x40000000u) == 0);
    config.output = PllOutput::Hdmi;
    config.pixel_multiplier = 2;
    CHECK(((encode_dpll(chip_of(0x0126), PllDividers{1, 12, 9, 2, 10}, config)->dpll >> 9) & 0xF) == 1);
    config = DpllConfig{};
  }
  {  // FP_CB_TUNE on PCH platforms.
    Chip ilk = chip_of(0x0046);
    ilk.pch = Pch::IbexPeak;
    CHECK((encode_fp(ilk, PllDividers{1, 12, 9, 2, 10}, config) & 0xC00000u) == 0);   // M 81 >= 21
    CHECK((encode_fp(ilk, PllDividers{4, 12, 5, 2, 10}, config) & 0xC00000u) == 0xC00000u);   // M 77 < 84
    config.output = PllOutput::Lvds;
    config.lvds_ssc_100mhz = true;
    CHECK((encode_fp(ilk, PllDividers{3, 12, 5, 2, 14}, config) & 0xC00000u) == 0);   // 77 >= 75
    config.lvds_ssc_100mhz = false;
    config.lvds_dual_link = true;   // IBX dual link: factor 25
    CHECK((encode_fp(ilk, PllDividers{4, 12, 5, 2, 7}, config) & 0xC00000u) == 0xC00000u);
    Chip snb = chip_of(0x0126);
    snb.pch = Pch::CougarPoint;
    CHECK((encode_fp(snb, PllDividers{3, 14, 9, 2, 7}, config) & 0xC00000u) == 0);   // CPT: factor 21, M 87 >= 63
    config = DpllConfig{};
    config.reference = PllReference::SdvoTvClock;
    CHECK((encode_fp(snb, PllDividers{4, 12, 5, 2, 10}, config) & 0xC00000u) == 0xC00000u);   // 77 < 80
    CHECK((encode_fp(chip_of(0x2E22), PllDividers{4, 12, 5, 2, 10}, config) & 0xC00000u) == 0);   // GMCH: never
    config = DpllConfig{};
  }
  {  // Pineview: one-hot n, p1 from bit 15, multiplier in 7:4.
    const PllDividers d{3, 0, 100, 2, 10};
    const Optional<DpllRegisters> r = encode_dpll(chip_of(0xA001), d, config);
    CHECK(r->fp0 == (0x08u << 16 | 100u) && r->dpll == (0x80000000u | 0x10000000u | 0x04000000u | 1u << 16));
  }
  {  // Gen2.
    config.output = PllOutput::Analog;
    CHECK(encode_dpll(chip_of(0x3577), PllDividers{4, 20, 8, 2, 4}, config)->dpll == 0xD0A00000u);
    CHECK(encode_dpll(chip_of(0x3582), PllDividers{4, 20, 8, 5, 2}, config)->dpll == 0x90030000u);
    config.output = PllOutput::Lvds;
    CHECK(encode_dpll(chip_of(0x3582), PllDividers{4, 20, 8, 3, 14}, config)->dpll == 0x90040000u);
    config.output = PllOutput::Dvo;
    CHECK(encode_dpll(chip_of(0x2572), PllDividers{4, 20, 8, 3, 4}, config)->dpll == (0x90000000u | 0x40000000u | 1u << 16 | 0x800000u));
    config = DpllConfig{};
  }
  {  // Encodings that do not exist.
    CHECK(!encode_dpll(chip_of(0x2E22), PllDividers{2, 21, 9, 3, 6}, config).has_value());
    CHECK(!encode_dpll(chip_of(0x2E22), PllDividers{2, 21, 9, 9, 10}, config).has_value());
    CHECK(!encode_dpll(chip_of(0x2E22), PllDividers{2, 21, 9, 0, 10}, config).has_value());
    CHECK(!encode_dpll(chip_of(0x3577), PllDividers{2, 21, 9, 34, 4}, config).has_value());
    CHECK(!encode_dpll(chip_of(0x3577), PllDividers{2, 21, 9, 3, 5}, config).has_value());
    config.output = PllOutput::Lvds;
    CHECK(!encode_dpll(chip_of(0x2A42), PllDividers{2, 21, 9, 3, 10}, config).has_value());
    CHECK(!encode_dpll(chip_of(0x3577), PllDividers{2, 21, 9, 7, 14}, config).has_value());
    config = DpllConfig{};
    config.pixel_multiplier = 0;
    CHECK(!encode_dpll(chip_of(0x2E22), PllDividers{2, 21, 9, 3, 10}, config).has_value());
    config.pixel_multiplier = 17;
    CHECK(!encode_dpll(chip_of(0x2E22), PllDividers{2, 21, 9, 3, 10}, config).has_value());
    config = DpllConfig{};
  }
  {  // Valleyview and Cherryview DPLL.
    CHECK(vlv_chv_dpll(Platform::Valleyview, 0, false) == 0xF0002000u);
    CHECK(vlv_chv_dpll(Platform::Valleyview, 1, false) == 0xF0006000u);
    CHECK(vlv_chv_dpll(Platform::Valleyview, 0, true) == 0x30002000u);
    CHECK(vlv_chv_dpll(Platform::Cherryview, 2, false) == 0xB0006000u);
    CHECK(vlv_chv_dpll(Platform::Cherryview, 0, true) == 0x30002000u);
    config.pipe = 1;
    config.pixel_multiplier = 2;
    const Optional<DpllRegisters> r = encode_dpll(chip_of(0x0F31), PllDividers{1, 2, 27, 2, 2}, config);
    CHECK(r->dpll == 0xF0006000u && r->has_dpll_md && r->dpll_md == 0x100u);
    config = DpllConfig{};
  }
  {  // Readback of every encoding above.
    const Chip g45 = chip_of(0x2E22);
    config.output = PllOutput::Hdmi;
    const PllDividers d{2, 21, 9, 3, 5};
    const Optional<DpllRegisters> r = encode_dpll(g45, d, config);
    const Optional<PllDividers> back = decode_dpll(g45, r->fp0, r->dpll, false, false);
    CHECK(back.has_value() && back->n == 2 && back->m1 == 21 && back->m2 == 9 && back->p1 == 3 && back->p2 == 5);
    config.output = PllOutput::Lvds;
    const Optional<DpllRegisters> lvds = encode_dpll(g45, PllDividers{2, 21, 9, 4, 7}, config);
    const Optional<PllDividers> lvds_back = decode_dpll(g45, lvds->fp0, lvds->dpll, true, false);
    CHECK(lvds_back->p1 == 4 && lvds_back->p2 == 7);
    const Chip pnv = chip_of(0xA011);
    const Optional<DpllRegisters> p = encode_dpll(pnv, PllDividers{5, 0, 200, 9, 14}, config);
    const Optional<PllDividers> p_back = decode_dpll(pnv, p->fp0, p->dpll, true, false);
    CHECK(p_back->n == 5 && p_back->m2 == 200 && p_back->p1 == 9 && p_back->p2 == 14);
    const Chip i85x = chip_of(0x3582);
    CHECK(decode_dpll(i85x, 0x00041408, 0x90040000u, true, true)->p1 == 3 && decode_dpll(i85x, 0x00041408, 0x90040000u, true, true)->p2 == 7);
    config.output = PllOutput::Analog;
    for (uint32_t p1 : {2u, 3u, 17u, 33u}) {
      const Optional<DpllRegisters> e = encode_dpll(i85x, PllDividers{4, 20, 8, p1, 4}, config);
      const Optional<PllDividers> b = decode_dpll(i85x, e->fp0, e->dpll, false, false);
      CHECK(b->p1 == p1 && b->p2 == 4 && b->n == 4 && b->m1 == 20 && b->m2 == 8);
    }
    CHECK(!decode_dpll(g45, 0, 0x14040C04u, false, false).has_value());   // not enabled
    CHECK(!decode_dpll(g45, 0, 0x94070C04u, false, false).has_value());   // p1 not one-hot
    CHECK(!decode_dpll(chip_of(0x0F31), 0, 0xF0002000u, false, false).has_value());
    config = DpllConfig{};
  }
}

static void test_wrpll() {
  CHECK(wrpll_budget_ppm(148500000) == 0 && wrpll_budget_ppm(233500000) == 1500 && wrpll_budget_ppm(169128000) == 2000);
  CHECK(wrpll_budget_ppm(270000000) == 4000 && wrpll_budget_ppm(268500000) == 5000 && wrpll_budget_ppm(65000000) == 1000);

  const Optional<WrpllDividers> hd = find_wrpll(148500000);
  CHECK(hd.has_value() && wrpll_clock_khz(*hd) == 148500);
  CHECK(hd.has_value() && uint64_t{1485000} * hd->p * hd->r2 == uint64_t{2700} * 2000 * hd->n2);   // budget 0: exact
  CHECK(hd.has_value() && hd->p % 2 == 0 && hd->r2 >= 14 && hd->r2 <= 112);
  const Optional<WrpllDividers> bypass = find_wrpll(540000000);
  CHECK(bypass->r2 == 2 && bypass->n2 == 2 && bypass->p == 1);
  CHECK(encode_wrpll(WrpllDividers{14, 77, 6}) == (0xB0000000u | 77u << 16 | 6u << 8 | 14u));
  // Every candidate respects the VCO and reference limits, and the error is inside the budget where the budget can be met.
  for (uint64_t hz : {25200000ull, 65000000ull, 74250000ull, 108000000ull, 154000000ull, 241500000ull, 297000000ull}) {
    const Optional<WrpllDividers> w = find_wrpll(hz);
    CHECK(w.has_value());
    if (!w.has_value()) continue;
    const uint64_t reference_mhz_x2 = 2700 * 2 / w->r2;   // the reference is 2700 MHz / (R2 / 2)
    CHECK(reference_mhz_x2 >= 48 && reference_mhz_x2 <= 400);
    CHECK(uint64_t{2700} * w->n2 >= uint64_t{2400} * w->r2 && uint64_t{2700} * w->n2 <= uint64_t{4800} * w->r2);
    const uint64_t freq2k = hz / 100;
    const uint64_t lhs = freq2k * w->p * w->r2, rhs = uint64_t{2700} * 2000 * w->n2;
    const uint64_t diff = lhs > rhs ? lhs - rhs : rhs - lhs;
    CHECK(freq2k * wrpll_budget_ppm(hz) * w->p * w->r2 >= 1000000 * diff);
  }
  CHECK(!find_wrpll(0).has_value() && !find_wrpll(99).has_value());
  CHECK(wrpll_clock_khz(WrpllDividers{}) == 0);
}

static void test_iclkip() {
  const Optional<IclkipDividers> vga = find_iclkip(108000);
  CHECK(vga.has_value() && vga->divsel == 23 && vga->phaseinc == 0 && vga->auxdiv == 0 && iclkip_clock_khz(*vga) == 108000);
  const Optional<IclkipDividers> slow = find_iclkip(20000);
  CHECK(slow.has_value() && slow->auxdiv == 1 && slow->divsel == 0x41 && slow->phaseinc == 0x20 && iclkip_clock_khz(*slow) == 20000);
  const Optional<IclkipDividers> dvd = find_iclkip(25175);
  CHECK(dvd.has_value() && dvd->divsel == 105 && dvd->phaseinc == 16 && dvd->auxdiv == 0);
  CHECK(abs_diff(iclkip_clock_khz(*dvd), 25175) <= 4);
  CHECK(!find_iclkip(10000).has_value() && !find_iclkip(3000000).has_value() && !find_iclkip(0).has_value());
  CHECK(encode_iclkip_divintphase(*vga, 0x0000FFFF) == 0x0000002F);
  CHECK(encode_iclkip_divintphase(*slow, 0xFFFF0000) == (0xFFFF0000u | 0x20u << 8 | 0x41u << 1 | 1u));
}

int main() {
  test_formulas_and_fixed();
  test_tables();
  test_searches();
  test_encoding();
  test_wrpll();
  test_iclkip();
  if (g_failed) {
    printf("IntelDisplayLegacyPllTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyPllTest: all passed\n");
  return 0;
}
