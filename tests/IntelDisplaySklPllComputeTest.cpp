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

// Display PLL states (document 12.4): hand-computed Skylake, Broxton, combo and MG/Dekel states; every table state of the PllTables
// and Dg2SnpsPhy companions decoded back to its own clock; the HDMI algorithms against the table entries they must reproduce; the
// C20 and LT HDMI computations against the table states of the same clocks; rate codes and symbol clocks; the failure paths.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"

using namespace hardware::intel_display_skl;
namespace pt = hardware::intel_display_skl::pll_tables;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint32_t reference_khz, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.reference_khz = reference_khz;
  return info;
}

uint32_t diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

void test_skylake() {
  SklDpllState s;
  CHECK(skl_dp_state(540000, false, &s) && s.link_rate == 0 && s.ctrl1_bits() == 0x01);
  CHECK(skl_dp_state(270000, true, &s) && s.link_rate == 1 && s.ctrl1_bits() == (0x01 | 1u << 1 | 1u << 4));
  CHECK(skl_dp_state(432000, false, &s) && s.link_rate == 5 && skl_port_clock(s, 24000) == 432000);
  CHECK(!skl_dp_state(810000, false, &s));   // no HBR3 code on these parts
  // 148.5 MHz: AFE 742.5 MHz; p = 12 at the 9.0 GHz centre (deviation 100 below it); p0 2, p1 3, p2 2.
  CHECK(skl_hdmi_state(148500, 24000, &s));
  CHECK(s.hdmi && s.ctrl1_bits() == (0x01 | 1u << 5));
  CHECK(s.cfgcr1 == (1u << 31 | 8192u << 9 | 371u));
  CHECK(s.cfgcr2 == (3u << 8 | 1u << 7 | 1u << 5 | 1u << 2 | 1u));
  CHECK(skl_port_clock(s, 24000) == 148500);
  // Round trip through the registers.
  const SklDpllState r = skl_state_from_registers(s.ctrl1_bits(), s.cfgcr1, s.cfgcr2);
  CHECK(r == s);
  // Every common HDMI clock lands within 0.1 % (the deviation rule bounds the DCO, not the output).
  for (const uint32_t clock : {25175u, 27000u, 65000u, 74250u, 108000u, 162000u, 297000u, 594000u}) {
    CHECK(skl_hdmi_state(clock, 24000, &s));
    CHECK(diff(skl_port_clock(s, 24000), clock) * 1000 <= clock);
  }
  // 25 MHz: DCO 9.0 GHz exactly with p = 72 (deviation 0 stops the search); p/2 = 36 is even: p0 2, p1 18, p2 2.
  CHECK(skl_hdmi_state(25000, 24000, &s) && ((s.cfgcr2 >> 2) & 7) == 1 && ((s.cfgcr2 >> 8) & 0xFF) == 18 && ((s.cfgcr2 >> 5) & 3) == 1 &&
        (s.cfgcr2 & 3) == 1);
  CHECK(skl_port_clock(s, 24000) == 25000);
  CHECK(!skl_hdmi_state(0, 24000, &s));
  CHECK(!skl_hdmi_state(148500, 19200 + 1, &s));   // not a whole MHz
  CHECK(!skl_hdmi_state(5000000, 24000, &s));      // no divider brings the DCO near a centre
}

void test_broxton() {
  BxtPllState s;
  for (const uint32_t clock : {162000u, 216000u, 243000u, 270000u, 324000u, 432000u, 540000u}) {
    CHECK(bxt_dp_state(clock, &s));
    CHECK(s.port_clock == clock && s.n == 1 && s.m1 == 2);
  }
  CHECK(bxt_dp_state(162000, &s) && s.vco_khz == 6480000 && s.prop_coef == 4 && s.int_coef == 9 && s.gain_ctl == 3 && s.target_cnt == 8 &&
        s.lanestagger == 0x0D);
  CHECK(bxt_dp_state(270000, &s) && s.vco_khz == 5400000 && s.prop_coef == 3 && s.int_coef == 8 && s.gain_ctl == 1 && s.target_cnt == 9 &&
        s.lanestagger == 0x0D);
  CHECK(bxt_dp_state(243000, &s) && s.vco_khz == 4860000 && s.prop_coef == 5 && s.int_coef == 11 && s.gain_ctl == 3 && s.target_cnt == 9);
  CHECK(bxt_dp_state(540000, &s) && s.lanestagger == 0x18 && s.p1 == 2 && s.p2 == 1 && s.m2 == 0x6C00000);
  CHECK(!bxt_dp_state(810000, &s));
  // HDMI: the first candidate under 100 ppm with the largest P wins.
  CHECK(bxt_hdmi_state(148500, &s));
  CHECK(diff(s.port_clock, 148500) * 10000 <= 148500 && s.vco_khz >= 4800000 && s.vco_khz <= 6700000);
  CHECK(s.m2 >= (2u << 22) && s.m2 <= (255u << 22));
  for (const uint32_t clock : {25200u, 27000u, 74250u, 297000u, 594000u}) {
    CHECK(bxt_hdmi_state(clock, &s));
    CHECK(diff(s.port_clock, clock) * 10000 <= clock);
  }
  CHECK(bxt_hdmi_state(25200, &s) && s.lanestagger == 0x02);
  CHECK(bxt_hdmi_state(74250, &s) && s.lanestagger == 0x07);
  CHECK(!bxt_hdmi_state(0, &s));
  CHECK(!bxt_hdmi_state(10000, &s));   // below the 25 MHz dot-clock limit
  BxtPllState bad;
  bad.p1 = 0;
  CHECK(!bxt_clocks(&bad));
  bad.p1 = 2, bad.p2 = 1, bad.m2 = 0x100000;   // VCO 50 MHz
  CHECK(bxt_clocks(&bad) && !bxt_loop_parameters(&bad));
}

void test_combo() {
  const DisplayInfo icl24 = info_of(Platform::IceLake, 11, 24000), icl19 = info_of(Platform::IceLake, 11, 19200),
                    tgl38 = info_of(Platform::TigerLake, 12, 38400), tgl24 = info_of(Platform::TigerLake, 12, 24000),
                    icl38 = info_of(Platform::IceLake, 11, 38400);
  ComboPllState s;
  CHECK(combo_dp_state(icl24, 540000, &s) && s.cfgcr0 == (0x4000u << 10 | 0x151u) && s.cfgcr1 == (2u << 2 | 1u << 6 | 3u));
  CHECK(combo_port_clock(icl24, s.cfgcr0, s.cfgcr1) == 540000);
  CHECK(combo_dp_state(icl19, 216000, &s) && s.cfgcr0 == 0x1C2u && s.cfgcr1 == (2u << 10 | 1u << 9 | 2u << 6 | 1u << 2 | 3u));
  for (const uint32_t clock : {162000u, 216000u, 270000u, 324000u, 432000u, 540000u, 648000u, 810000u}) {
    for (const DisplayInfo* info : {&icl24, &icl19, &tgl38, &tgl24, &icl38}) {
      CHECK(combo_dp_state(*info, clock, &s));
      CHECK(diff(combo_port_clock(*info, s.cfgcr0, s.cfgcr1), clock) <= 1);
    }
  }
  CHECK(combo_dp_state(tgl24, 162000, &s) && (s.cfgcr1 & 3u) == 0);   // 12+: normal crystal
  // The 38.4 MHz fraction work-around: TGL halves, ICL does not; EHL from B0.
  CHECK(combo_fraction_halved(tgl38) && !combo_fraction_halved(icl38) && !combo_fraction_halved(tgl24));
  DisplayInfo ehl = info_of(Platform::ElkhartLake, 11, 38400);
  ehl.stepping = step('A', 0);
  CHECK(!combo_fraction_halved(ehl));
  ehl.stepping = step('B', 0);
  CHECK(combo_fraction_halved(ehl));
  CHECK(combo_dp_state(tgl38, 162000, &s) && s.dco_fraction == 0x7000 && ((s.cfgcr0 >> 10) & 0x7FFF) == 0x3800);
  CHECK(combo_dp_state(icl38, 162000, &s) && ((s.cfgcr0 >> 10) & 0x7FFF) == 0x7000);
  // HDMI 148.5 MHz at 24 MHz: divider 12 (DCO 8910000), P2 Q3 K2.
  CHECK(combo_hdmi_state(icl24, 148500, &s));
  CHECK(s.pdiv == 2 && s.qdiv_ratio == 3 && s.kdiv == 2 && s.qdiv_mode == 1 && s.dco_integer == 371 && s.dco_fraction == 8192);
  CHECK(s.cfgcr1 == (3u << 10 | 1u << 9 | 2u << 6 | 1u << 2 | 3u));
  CHECK(combo_port_clock(icl24, s.cfgcr0, s.cfgcr1) == 148500);
  CHECK(combo_hdmi_state(tgl38, 148500, &s) && s.dco_integer == 464 && s.dco_fraction == 2048 && ((s.cfgcr0 >> 10) & 0x7FFF) == 1024);
  CHECK(combo_port_clock(tgl38, s.cfgcr0, s.cfgcr1) == 148500);
  // Odd dividers: 9 -> P3 Q1 K3; 7 -> P7.
  for (const uint32_t clock : {25175u, 27000u, 74250u, 222750u, 297000u, 594000u, 500000u}) {
    CHECK(combo_hdmi_state(icl24, clock, &s));
    CHECK(diff(combo_port_clock(icl24, s.cfgcr0, s.cfgcr1), clock) * 10000 <= clock);
  }
  CHECK(combo_hdmi_state(icl24, 198000, &s) && s.pdiv == 3 && s.kdiv == 3 && s.qdiv_ratio == 1 && s.qdiv_mode == 0);   // 9 x 990000
  CHECK(combo_hdmi_state(icl24, 222750, &s) && s.pdiv == 2 && s.kdiv == 2 && s.qdiv_ratio == 2);   // 8 x 1113750 beats 9 (out of range)
  CHECK(!combo_hdmi_state(icl24, 2500000, &s));   // no divider puts the DCO in range
  CHECK(!combo_dp_state(icl24, 100000, &s));
  CHECK(!combo_dp_state(info_of(Platform::IceLake, 11, 25000), 162000, &s));
  // TBT PLL.
  CHECK(combo_tbt_state(icl24, &s) && s.cfgcr0 == (0x4000u << 10 | 0x151u) && s.pdiv == 5 && s.kdiv == 1);
  CHECK(combo_tbt_state(tgl24, &s) && s.cfgcr0 == (0x4000u << 10 | 0x43u) && s.cfgcr1 == 0);
  CHECK(combo_tbt_state(tgl38, &s) && s.cfgcr0 == (0x1800u << 10 | 0x54u));
  CHECK(combo_port_clock(tgl24, 0x43, 0) == 0);   // no dividers: no port clock
}

void test_type_c() {
  TcPllState s;
  // DP 270000 on MG with 24 MHz: div1 3, div2 2 (DCO 8.1 GHz); M2 168.75.
  CHECK(tc_pll_state(false, 24000, 270000, false, -1, &s));
  CHECK(s.div1 == 3 && s.div2 == 2 && s.m1 == 2 && s.m2_int == 168 && s.m2_frac == 3145728 && s.dco_khz == 8100000);
  CHECK(s.hsclkctl == (0u << 16 | 2u << 14 | 1u << 12 | 2u << 8) && s.coreclkctl1 == 10u << 8 && s.refclkin == 1u << 8);
  CHECK(s.div0 == (1u << 30 | 3145728u << 8 | 168u));
  CHECK(s.div1_reg == (1u << 16 | 1u << 12 | 1u << 4 | 2u));
  const uint32_t tdc = (2000000000u / (132u * 24000u) + 5) / 10;
  CHECK(s.lf == (tdc << 24 | 1u << 20 | 1u << 16 | 8u << 8 | 4u));
  const uint32_t gain = uint32_t(2ull * 100000000ull / (8100000ull * 3 / 10));
  CHECK(s.frac_lock == (1u << 18 | 1u << 16 | 10u << 11 | 1u << 10 | gain | 1u << 8));
  CHECK(s.ssc == (2u << 26 | 4u << 10 | 1u << 9));
  CHECK(s.bias == (3u << 30 | 0x3Fu << 24 | 10u << 16 | 1u << 15 | 12u << 8 | 4u << 5 | 25u) && s.bias_mask == ~0u);
  CHECK(s.tdc_coldst_bias == (1u << 16 | 1u << 27 | 2u << 17 | 1u << 2 | 3u) && s.tdc_mask == ~0u);
  CHECK(tc_pll_port_clock(s, 24000) == 270000);
  // 38.4 MHz MG: BIAS untouched, only COLDSTART of TDC.
  CHECK(tc_pll_state(false, 38400, 540000, false, -1, &s) && s.bias_mask == 0 && s.tdc_mask == 1u << 16 && tc_pll_port_clock(s, 38400) == 540000);
  // Dekel, with the VBT AFC start-up value.
  CHECK(tc_pll_state(true, 19200, 810000, false, 5, &s));
  CHECK(s.dekel && s.div1 == 2 && s.div2 == 1 && s.hsclkctl == (0u << 14 | 0u << 12 | 1u << 8) && s.coreclkctl1 == 5u << 8);
  CHECK((s.div0 & (7u << 25)) == 5u << 25 && s.div0_mask == (0x1FFFFFu | 7u << 25));
  CHECK(((s.div0 >> 8) & 0xF) == 2 && (s.div0 & 0xFF) == 8100000u / (19200u * 2) && ((s.div0 >> 16) & 0x1F) == 8 && ((s.div0 >> 12) & 0xF) == 4);
  CHECK(s.div1_reg == (28u << 16 | (2000000000u / (132u * 19200u) + 5) / 10) && s.ssc == (1u << 29 | 4u << 11));
  CHECK((s.bias >> 30) == 1 && tc_pll_port_clock(s, 19200) == 810000);
  CHECK(tc_pll_state(true, 19200, 162000, false, -1, &s) && s.div0_mask == 0x1FFFFFu && tc_pll_port_clock(s, 19200) == 162000);
  // HDMI: the first divider pair in range; INPUTSEL 1, A divider 5.
  for (const uint32_t clock : {25200u, 74250u, 148500u, 297000u, 594000u}) {
    CHECK(tc_pll_state(true, 38400, clock, true, -1, &s));
    CHECK(diff(tc_pll_port_clock(s, 38400), clock) <= 1);
    CHECK(((s.hsclkctl >> 16) & 1) == 1);
  }
  CHECK(tc_pll_state(false, 24000, 594000, true, -1, &s) && s.div1 == 3 && s.div2 == 1 && s.coreclkctl1 == 5u << 8);
  // MG falls back to M1 = 4 when M2 would pass 255 (19.2 MHz, DCO 9.99 GHz: 260); Dekel fails instead.
  CHECK(tc_pll_state(false, 19200, 199800, true, -1, &s) && s.m1 == 4);
  CHECK(!tc_pll_state(true, 19200, 199800, true, -1, &s));
  CHECK(!tc_pll_state(false, 24000, 300000, false, -1, &s));   // no exact 8.1 GHz DP DCO
  CHECK(!tc_pll_state(false, 25000, 270000, false, -1, &s));
}

// Synopsys / C10 HDMI algorithm against every table entry that the algorithm reproduces (the 65535-denominator entries).
void test_hdmi_algorithm() {
  uint32_t compared = 0;
  for (const uint16_t i : pt::kDg2HdmiTables) {
    const pt::SnpsState& t = pt::kSnpsStates[i];
    if ((t.fracn1 & 0xFFFF) != 0xFFFF) continue;   // the PRM's own entries (25.175, 27, 74.25, 148.5, 594 MHz)
    HdmiPllParams p;
    CHECK(hdmi_tmds_params(HdmiPllPhy::Dg2Mpllb, t.clock, &p));
    pt::SnpsState c;
    // Build the computed state directly (the table lookup would return the entry itself).
    c.clock = t.clock;
    c.ref_control = 3u << 27;
    c.cp = p.cp_int << 25 | 64u << 17 | p.cp_prop << 9 | 124u << 1;
    c.div = 1u << 29 | p.v2i << 26 | p.freq_vco << 24 | p.pmix_en << 10 | p.tx_clk_div << 5;
    c.div2 = 1u << 15 | 1u << 12 | p.multiplier;
    c.fracn1 = p.fracn_en << 31 | 1u << 30 | p.fracn_den;
    c.fracn2 = p.fracn_rem << 16 | p.fracn_quot;
    c.sscen = 1u << 30;
    c.sscstep = 0;
    const bool same = c.ref_control == t.ref_control && c.cp == t.cp && c.div == t.div && c.div2 == t.div2 && c.fracn1 == t.fracn1 &&
                      c.fracn2 == t.fracn2 && c.sscen == t.sscen && c.sscstep == t.sscstep;
    if (!same) printf("  dg2 %u: cp %08x/%08x div %08x/%08x div2 %08x/%08x\n", t.clock, c.cp, t.cp, c.div, t.div, c.div2, t.div2);
    CHECK(same);
    ++compared;
  }
  CHECK(compared == 39);
  // A clock no table lists: the computed state decodes back to the clock.
  pt::SnpsState s;
  for (const uint32_t clock : {25000u, 33750u, 99000u, 125000u, 200000u, 333333u, 450000u, 600000u}) {
    CHECK(snps_state(PllOutput::Hdmi, clock, false, false, &s));
    CHECK(diff(snps_port_clock(s, false), clock) <= 1);
  }
  // C10: the divider bytes of every HDMI table entry are reproduced; the charge-pump bytes (16-18) are not (status file gap).
  compared = 0;
  for (const pt::RateEntry& e : pt::kMtlC10HdmiTables) {
    const pt::C10State& t = pt::kC10States[e.state];
    if (t.pll[9] != 0xFF) continue;   // the original entries with a denominator of 1
    HdmiPllParams p;
    CHECK(hdmi_tmds_params(HdmiPllPhy::C10, e.clock, &p));
    const uint32_t multiplier = (uint32_t(t.pll[3] & 0xF) << 8) | t.pll[2];
    CHECK(p.multiplier == multiplier);
    CHECK(p.fracn_quot == (uint32_t(t.pll[12]) << 8 | t.pll[11]));
    CHECK(p.fracn_rem == (uint32_t(t.pll[14]) << 8 | t.pll[13]));
    CHECK(p.tx_clk_div == (t.pll[15] & 7u));
    CHECK(p.freq_vco == uint32_t(t.pll[0] >> 6));
    CHECK(p.v2i == uint32_t((t.pll[19] >> 4) & 3));
    CHECK(diff(p.cp_int, t.pll[16] & 0x7Fu) <= 2);
    ++compared;
  }
  CHECK(compared == 40);
  pt::C10State c10;
  for (const uint32_t clock : {25000u, 33750u, 99000u, 200000u, 450000u}) {
    CHECK(c10_state(PllOutput::Hdmi, clock, &c10));
    CHECK(diff(c10_port_clock(c10), clock) <= 1);
  }
  HdmiPllParams p;
  CHECK(!hdmi_tmds_params(HdmiPllPhy::C10, 0, &p));
  CHECK(!hdmi_tmds_params(HdmiPllPhy::Dg2Mpllb, 2000000, &p));   // past 16 Gbit/s
}

void test_table_clocks() {
  // Every state decodes to the clock its table gives it.
  for (const pt::RateEntry& e : pt::kMtlC10DpTables) CHECK(c10_port_clock(pt::kC10States[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kMtlC10EdpTables) CHECK(c10_port_clock(pt::kC10States[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kMtlC10HdmiTables) CHECK(diff(c10_port_clock(pt::kC10States[e.state]), e.clock) <= 1);
  for (const pt::RateEntry& e : pt::kMtlC20DpTables) CHECK(c20_port_clock(pt::kC20States[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kXe2hpdC20EdpTables) CHECK(c20_port_clock(pt::kC20States[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kXe2hpdC20DpTables) CHECK(c20_port_clock(pt::kC20States[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kXe3lpdC20DpEdpTables) CHECK(c20_port_clock(pt::kC20States[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kMtlC20HdmiTables) {
    const uint32_t got = c20_port_clock(pt::kC20States[e.state]);
    if (got != e.clock) printf("  c20 hdmi %u -> %u\n", e.clock, got);
    CHECK(got == e.clock);
  }
  for (const pt::SnpsState& s : pt::kSnpsStates) CHECK(diff(snps_port_clock(s, false), s.clock) <= 1);
  for (const pt::SnpsPrmEntry& e : pt::kSnpsPrmStates) CHECK(snps_port_clock(e.state, e.ref_38_4) == e.clock);
  for (const pt::RateEntry& e : pt::kXe3plpdLtDpTables) CHECK(lt_port_clock(pt::kLtStates[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kXe3plpdLtEdpTables) CHECK(lt_port_clock(pt::kLtStates[e.state]) == e.clock);
  for (const pt::RateEntry& e : pt::kXe3plpdLtHdmiTables) {
    const uint32_t got = lt_port_clock(pt::kLtStates[e.state]);
    if (diff(got, e.clock) > 1) printf("  lt hdmi %u -> %u\n", e.clock, got);
    CHECK(diff(got, e.clock) <= 1);
  }
  // The PRM's non-SSC 100 MHz 8b/10b columns are the Linux states field for field.
  uint32_t same = 0;
  for (const pt::SnpsPrmEntry& e : pt::kSnpsPrmStates) {
    if (e.ref_38_4 || e.ssc || e.clock >= 1000000) continue;
    for (const uint16_t i : pt::kDg2Dp100Tables) {
      const pt::SnpsState& l = pt::kSnpsStates[i];
      if (l.clock != e.clock) continue;
      CHECK(l.cp == e.state.cp && l.div == e.state.div && l.div2 == e.state.div2 && l.fracn1 == e.state.fracn1 && l.fracn2 == e.state.fracn2 &&
            l.sscen == e.state.sscen && l.ref_control == e.state.ref_control);
      ++same;
    }
  }
  CHECK(same == 4);
}

void test_selection() {
  pt::SnpsState s;
  // DP on ports A-D: the Linux table, no DP2 bits; SSC: the PRM column; TC1 DP-alt: the 38.4 MHz tables.
  CHECK(snps_state(PllOutput::Dp, 270000, false, false, &s) && s.clock == 270000 && (s.sscen >> 31) == 0 && (s.div & (1u << 9 | 1u)) == 0);
  CHECK(snps_state(PllOutput::Dp, 270000, false, true, &s) && (s.sscen >> 31) == 1 && snps_port_clock(s, false) == 270000);
  CHECK(snps_state(PllOutput::Dp, 270000, true, false, &s) && (s.ref_control >> 27) == 1 && (s.sscen >> 31) == 0 && snps_port_clock(s, true) == 270000);
  CHECK(snps_state(PllOutput::Dp, 1000000, false, false, &s) && (s.div & (1u << 9 | 1u)) == (1u << 9 | 1u));
  CHECK(snps_state(PllOutput::Dp, 1350000, false, false, &s) && (s.div & (1u << 9 | 1u)) == (1u << 9 | 1u));   // the PRM rule over Linux's
  CHECK(snps_state(PllOutput::Dp, 1350000, true, false, &s) && (s.sscen >> 31) == 1 && snps_port_clock(s, true) == 1350000);
  CHECK(snps_state(PllOutput::Edp, 216000, false, false, &s) && snps_port_clock(s, false) == 216000);
  CHECK(snps_state(PllOutput::Edp, 270000, false, true, &s) && (s.sscen >> 31) == 1);
  CHECK(!snps_state(PllOutput::Dp, 216000, false, false, &s));   // eDP-only rate
  CHECK(!snps_state(PllOutput::Edp, 216000, true, false, &s));   // eDP is never on TC1
  CHECK(!snps_state(PllOutput::Dp, 2000000, false, false, &s));
  CHECK(!snps_state(PllOutput::HdmiFrl, 600000, false, false, &s));
  CHECK(snps_state(PllOutput::Hdmi, 148500, false, false, &s) && s.clock == 148500 && (s.fracn1 & 0xFFFF) == 5);   // the table entry

  pt::C10State c10;
  CHECK(c10_state(PllOutput::Dp, 810000, &c10) && c10_port_clock(c10) == 810000);
  CHECK(!c10_state(PllOutput::Dp, 216000, &c10) && c10_state(PllOutput::Edp, 216000, &c10));
  CHECK(!c10_state(PllOutput::Dp, 1000000, &c10) && !c10_state(PllOutput::HdmiFrl, 300000, &c10));

  const DisplayInfo mtl = info_of(Platform::MeteorLake, 14, 38400), bmg = info_of(Platform::Battlemage, 14, 38400, 1),
                    lnl = info_of(Platform::LunarLake, 20, 38400), ptl = info_of(Platform::PantherLake, 30, 38400);
  DisplayInfo ptl_tc = ptl;
  ptl_tc.edp_on_type_c = true;
  const C20Variant v;
  pt::C20State c20;
  CHECK(c20_state(mtl, v, PllOutput::Dp, 2000000, &c20) && c20_port_clock(c20) == 2000000);
  CHECK(!c20_state(bmg, v, PllOutput::Dp, 2000000, &c20));   // Battlemage has no UHBR20
  CHECK(c20_state(bmg, v, PllOutput::Dp, 1350000, &c20) && c20.pll[4] == 0xBD00);   // xe2hpd UHBR13.5
  CHECK(c20_state(mtl, v, PllOutput::Dp, 1350000, &c20) && c20.pll[4] == 0xE100);
  CHECK(!c20_state(mtl, v, PllOutput::Edp, 216000, &c20));   // MTL eDP: the DP column
  CHECK(c20_state(bmg, v, PllOutput::Edp, 216000, &c20) && c20_port_clock(c20) == 216000);
  CHECK(c20_state(ptl, v, PllOutput::Edp, 675000, &c20) && c20_port_clock(c20) == 675000);
  CHECK(c20_state(lnl, v, PllOutput::Edp, 162000, &c20) && !c20_state(lnl, v, PllOutput::Edp, 675000, &c20));
  CHECK(c20_state(ptl_tc, v, PllOutput::Edp, 2000000, &c20));
  CHECK(c20_state(mtl, v, PllOutput::HdmiFrl, 600000, &c20) && c20.tx[0] == 0xBE98);
  CHECK(!c20_state(mtl, v, PllOutput::HdmiFrl, 594000, &c20));
  CHECK(c20_state(mtl, v, PllOutput::Hdmi, 594000, &c20) && c20.tx[0] == 0xBE88 && c20.pll[0] == 0x009A);   // the table entry
  CHECK(c20_state(mtl, v, PllOutput::Hdmi, 300000, &c20) && c20.tx[0] == 0xBE88);   // TMDS 300 MHz: computed, not the FRL state
}

void test_c20_hdmi() {
  const DisplayInfo mtl = info_of(Platform::MeteorLake, 14, 38400), bmg = info_of(Platform::Battlemage, 14, 38400, 1),
                    lnl = info_of(Platform::LunarLake, 20, 38400);
  pt::C20State s;
  // 74.25 MHz against the table state: the divider, fraction and VCO-band words agree.
  CHECK(c20_hdmi_compute(mtl, C20Variant{}, 74250, &s));
  pt::C20State t;
  CHECK(c20_state(mtl, C20Variant{}, PllOutput::Hdmi, 74250, &t));   // the table state
  CHECK(s.mpllb && s.pll[0] == t.pll[0] && s.pll[1] == t.pll[1] && s.pll[2] == t.pll[2] && s.pll[8] == t.pll[8] && s.pll[9] == t.pll[9]);
  CHECK(s.pll[3] == (2u << 14 | 30u << 7 | 28u) && s.pll[6] == 0x2200 && s.pll[7] == 0xFFFF && s.pll[10] == 1);
  CHECK(s.tx[0] == 0xBE88 && s.tx[1] == (7u | 8u << 8 | 1u << 12 | 2u << 13) && s.cmn[0] == 0x0500 && s.cmn[1] == 0x0005);
  CHECK(diff(c20_port_clock(s), 74250) <= 1);
  CHECK(c20_hdmi_compute(bmg, C20Variant{}, 74250, &s) && (s.tx[1] & 0xFF) == 0 && (s.tx[1] >> 13) == 2);
  CHECK(c20_hdmi_compute(lnl, C20Variant{}, 74250, &s) && (s.tx[1] & 0xFF) == 5 && (s.tx[1] >> 13) == 4);
  CHECK(c20_hdmi_compute(mtl, C20Variant{true}, 74250, &s) && (s.tx[1] & 0xFF) == 3);
  for (const uint32_t clock : {25175u, 33750u, 99000u, 162000u, 241500u, 340000u, 600000u}) {
    CHECK(c20_hdmi_compute(mtl, C20Variant{}, clock, &s));
    CHECK(diff(c20_port_clock(s), clock) * 10000 <= clock);
  }
  CHECK(!c20_hdmi_compute(mtl, C20Variant{}, 25000, &s) && !c20_hdmi_compute(mtl, C20Variant{}, 600001, &s));
}

void test_lt() {
  pt::LtState s;
  // 25.2 MHz against the table state. The table was not made by this computation: the divider words (reg3: y 96, M2 315; reg57;
  // bias2, bias_trim, ssc_inj, surv_bonus) agree, reg4 differs by the constant bit 4 the computation sets, and the rest follow from
  // the Q32 rounding giving a fraction (frac_en) where the table has none (status file gap).
  pt::LtState t;
  CHECK(lt_state(PllOutput::Hdmi, 25200, &t));   // xe3plpd_lt_hdmi_252
  CHECK(lt_hdmi_compute(25200, &s));
  CHECK(s.config[0] == t.config[0] && s.config[1] == t.config[1] && s.config[2] == 0);
  const auto group_value = [](const pt::LtGroup& g) {
    return uint32_t(g.data[0]) << 24 | uint32_t(g.data[1]) << 16 | uint32_t(g.data[2]) << 8 | g.data[3];
  };
  for (uint32_t i = 0; i < 13; ++i) CHECK(s.group[i].address == t.group[i].address);
  CHECK(group_value(s.group[0]) == (group_value(t.group[0]) | 1u << 4));
  for (const uint32_t i : {1u, 3u, 7u, 8u, 11u, 12u}) CHECK(group_value(s.group[i]) == group_value(t.group[i]));
  CHECK(group_value(s.group[2]) != 0 && (group_value(s.group[4]) >> 31) == 1);   // frac_en
  CHECK(group_value(s.group[6]) == (1u << 31 | 8u << 24));                       // DCO 12096 MHz >= 11850: ana_cfg 8
  CHECK(lt_port_clock(s) == 25200);
  for (const uint32_t clock : {27000u, 65000u, 148500u, 297000u, 594000u}) {
    CHECK(lt_hdmi_compute(clock, &s));
    CHECK(diff(lt_port_clock(s), clock) * 10000 <= clock);
  }
  CHECK(lt_state(PllOutput::Dp, 1350000, &s) && lt_port_clock(s) == 1350000);
  CHECK(lt_state(PllOutput::Edp, 675000, &s) && s.config[2] == 1 && lt_port_clock(s) == 675000);
  CHECK(!lt_state(PllOutput::Dp, 675000, &s) && !lt_state(PllOutput::HdmiFrl, 600000, &s));
  CHECK(lt_state(PllOutput::Hdmi, 594000, &s) && s.config[0] == 0x84);
  CHECK(!lt_hdmi_compute(0, &s));
  pt::LtState frl = pt::kLtStates[0];
  frl.config[0] = 0x85;
  CHECK(lt_port_clock(frl) == 0);
}

void test_codes() {
  CHECK(c20_dp_rate_code(162000) == 0 && c20_dp_rate_code(2000000) == 10 && c20_dp_rate_code(648000) == 11 && c20_dp_rate_code(675000) == 12);
  CHECK(c20_dp_rate_code(100000) == 0xFF);
  CHECK(lt_dp_rate_code(675000) == 11 && lt_dp_rate_code(648000) == 0xFF && lt_dp_rate_clock(9) == 1350000 && lt_dp_rate_clock(12) == 0);
  CHECK(cx0_symbol_clock(PllOutput::Dp, 810000) == 810000 && cx0_symbol_clock(PllOutput::Dp, 1000000) == 312500 &&
        cx0_symbol_clock(PllOutput::Dp, 1350000) == 421875 && cx0_symbol_clock(PllOutput::Dp, 2000000) == 625000);
  CHECK(cx0_symbol_clock(PllOutput::HdmiFrl, 600000) == 333333 && cx0_symbol_clock(PllOutput::Hdmi, 594000) == 594000);
  CHECK(is_hdmi_frl_rate(800000) && !is_hdmi_frl_rate(594000));
}

// Register words read back from hardware are untrusted: every decoder must survive any value (zero dividers, all ones, bit flips of
// real states) without a division by zero or an out-of-range shift (UBSan).
void test_garbage_readout() {
  uint64_t x = 0x9E3779B97F4A7C15ull;
  const auto next = [&x] {
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return uint32_t(x >> 16);
  };
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12, 38400);
  uint64_t sink = 0;
  for (uint32_t round = 0; round < 20000; ++round) {
    const uint32_t a = round < 2 ? (round ? ~0u : 0u) : next(), b = round < 2 ? a : next();
    sink += skl_port_clock(skl_state_from_registers(a & 0x3F, a, b), 24000);
    sink += combo_port_clock(tgl, a, b);
    TcPllState t;
    t.dekel = (a & 1) != 0;
    t.hsclkctl = a, t.div0 = b, t.div1_reg = next(), t.bias = next();
    sink += tc_pll_port_clock(t, 19200);
    pt::SnpsState sn{};
    sn.div = a, sn.div2 = b, sn.fracn1 = next(), sn.fracn2 = next();
    sink += snps_port_clock(sn, (a & 2) != 0);
    // Bit flips of real table states.
    pt::C10State c10 = pt::kC10States[round % (sizeof(pt::kC10States) / sizeof(pt::kC10States[0]))];
    c10.pll[a % 20] ^= uint8_t(1u << (b % 8));
    sink += c10_port_clock(c10);
    pt::C20State c20 = pt::kC20States[round % (sizeof(pt::kC20States) / sizeof(pt::kC20States[0]))];
    c20.pll[a % 11] ^= uint16_t(1u << (b % 16));
    c20.tx[0] ^= uint16_t((a & 0x10) ? 0x7 : 0);
    sink += c20_port_clock(c20);
    pt::LtState lt = pt::kLtStates[round % (sizeof(pt::kLtStates) / sizeof(pt::kLtStates[0]))];
    lt.group[a % 13].data[b % 4] ^= uint8_t(1u << (a % 8));
    lt.config[0] ^= uint8_t((b & 0x100) ? 0xFF : 0);
    sink += lt_port_clock(lt);
    BxtPllState bx;
    bx.p1 = uint8_t(a & 7), bx.p2 = uint8_t(b & 0x1F), bx.n = uint8_t((a >> 8) & 0xF), bx.m2 = b;
    if (bxt_clocks(&bx)) sink += bx.port_clock;
  }
  CHECK(sink != 1);   // keeps the loop
}

}  // namespace

int main() {
  test_skylake();
  test_broxton();
  test_combo();
  test_type_c();
  test_hdmi_algorithm();
  test_table_clocks();
  test_selection();
  test_c20_hdmi();
  test_lt();
  test_codes();
  test_garbage_readout();
  if (g_failed) {
    printf("IntelDisplaySklPllComputeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklPllComputeTest: all passed\n");
  return 0;
}
