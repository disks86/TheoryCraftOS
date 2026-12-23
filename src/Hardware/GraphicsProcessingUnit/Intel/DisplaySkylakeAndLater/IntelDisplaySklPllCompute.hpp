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

// Display PLL states: what each PLL of 12.4 is programmed with for a port clock, and the port clock a programmed state gives
// (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.4.1-12.4.6, 12.6.5, 12.6.6, and the PllTables and Dg2SnpsPhy companions):
//
//   Skylake DPLLs        DP link-rate codes of DPLL_CTRL1, the HDMI WRPLL divider search and DPLL_CFGCR1/2 (12.4.1)
//   Broxton port PLLs    the DP dividers, the HDMI search, the loop parameters by VCO and the lane stagger (12.4.2)
//   combo PLLs (11-13)   the DP tables per reference, the HDMI/DSI divider search, CFGCR0/1 with the fraction work-around, the TBT PLL
//   MG / Dekel PLLs      the Type-C divider search, the feedback dividers and every register value of the 12.4.4 table
//   DG2 MPLLB            the Linux and PRM tables (38.4 MHz TC1, SSC columns) and the HDMI algorithm of the PllTables companion
//   C10, C20, LT         the rate tables, the HDMI computations, and the port clock of a state (for read-out)
//
// Pure functions of their inputs: no registers, no waits. Programming them is IntelDisplaySklPll (12.4.1-12.4.5) and the C10/C20/LT
// PHY code (12.6.5, 12.6.6).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

// What a port clock drives.
enum class PllOutput : uint8_t { Dp, Edp, Hdmi, HdmiFrl, Dsi };

// ---- 12.4.1 Skylake class DPLLs
struct SklDpllState {
  bool hdmi = false;
  bool ssc = false;
  uint8_t link_rate = 0;            // DPLL_CTRL1 [3:1] (DP)
  uint32_t cfgcr1 = 0, cfgcr2 = 0;  // HDMI
  // The six DPLL_CTRL1 bits of this PLL, unshifted: [0] override, [3:1] link rate, [4] SSC, [5] HDMI mode.
  [[nodiscard]] constexpr uint32_t ctrl1_bits() const {
    return 1u | (hdmi ? 0u : uint32_t(link_rate & 7u) << 1) | (ssc ? 1u << 4 : 0u) | (hdmi ? 1u << 5 : 0u);
  }
  constexpr bool operator==(const SklDpllState& o) const {
    return hdmi == o.hdmi && ssc == o.ssc && link_rate == o.link_rate && cfgcr1 == o.cfgcr1 && cfgcr2 == o.cfgcr2;
  }
};
[[nodiscard]] bool skl_dp_state(uint32_t port_clock, bool ssc, SklDpllState* out);
// `reference_khz` is the CD clock reference (24000 on version 9).
[[nodiscard]] bool skl_hdmi_state(uint32_t port_clock, uint32_t reference_khz, SklDpllState* out);
// The port clock (kHz) of a state; 0 for one that does not decode.
[[nodiscard]] uint32_t skl_port_clock(const SklDpllState& state, uint32_t reference_khz);
// Decodes the PLL's six DPLL_CTRL1 bits and its CFGCR registers back into a state.
[[nodiscard]] SklDpllState skl_state_from_registers(uint32_t ctrl1_bits, uint32_t cfgcr1, uint32_t cfgcr2);

// ---- 12.4.2 Broxton / Gemini Lake port PLLs
struct BxtPllState {
  uint8_t p1 = 0, p2 = 0, n = 1, m1 = 2;
  uint32_t m2 = 0;                 // 10.22 fixed point
  uint32_t vco_khz = 0, port_clock = 0;
  uint8_t prop_coef = 0, int_coef = 0, gain_ctl = 0;
  uint16_t target_cnt = 0;
  uint8_t lanestagger = 0;
  constexpr bool operator==(const BxtPllState& o) const {
    return p1 == o.p1 && p2 == o.p2 && n == o.n && m1 == o.m1 && m2 == o.m2 && prop_coef == o.prop_coef && int_coef == o.int_coef &&
           gain_ctl == o.gain_ctl && target_cnt == o.target_cnt && lanestagger == o.lanestagger;
  }
};
inline constexpr uint32_t kBxtReferenceKhz = 100000;
[[nodiscard]] bool bxt_dp_state(uint32_t port_clock, BxtPllState* out);
[[nodiscard]] bool bxt_hdmi_state(uint32_t port_clock, BxtPllState* out);
// The VCO and dot clock of dividers: dot = round(round(ref x M1 x M2 / (N << 22)) / (P1 x P2 x 5)). False on a zero divider.
[[nodiscard]] bool bxt_clocks(BxtPllState* state);
// The loop parameters of the VCO and the lane stagger of the port clock. False for a VCO outside 4.8-6.7 GHz.
[[nodiscard]] bool bxt_loop_parameters(BxtPllState* state);

// ---- 12.4.3 combo PHY PLLs (versions 11-13)
struct ComboPllState {
  uint16_t dco_integer = 0, dco_fraction = 0;   // the computed values (the register gets the fraction work-around)
  uint8_t pdiv = 0, kdiv = 0, qdiv_mode = 0, qdiv_ratio = 0;   // divider values (0: unused, TBT PLL)
  uint32_t cfgcr0 = 0, cfgcr1 = 0;
  constexpr bool operator==(const ComboPllState& o) const { return cfgcr0 == o.cfgcr0 && cfgcr1 == o.cfgcr1; }
};
// The reference the combo computation uses (38.4 MHz runs as 19.2).
[[nodiscard]] constexpr uint32_t combo_reference_khz(uint32_t reference_khz) { return reference_khz == 38400 ? 19200 : reference_khz; }
// Elkhart Lake B0+ and version 12+ with a 38.4 MHz reference: the fraction is programmed halved (and doubled on read-out).
[[nodiscard]] bool combo_fraction_halved(const DisplayInfo& info);
[[nodiscard]] bool combo_dp_state(const DisplayInfo& info, uint32_t port_clock, ComboPllState* out);
// HDMI and DSI: the divider search.
[[nodiscard]] bool combo_hdmi_state(const DisplayInfo& info, uint32_t port_clock, ComboPllState* out);
[[nodiscard]] bool combo_tbt_state(const DisplayInfo& info, ComboPllState* out);
// The port clock of CFGCR0/1 (0 when the dividers do not decode).
[[nodiscard]] uint32_t combo_port_clock(const DisplayInfo& info, uint32_t cfgcr0, uint32_t cfgcr1);

// ---- 12.4.4 MG (version 11) and Dekel (12, 13) PLLs
struct TcPllState {
  bool dekel = false, hdmi = false;
  uint8_t div1 = 0, div2 = 0, m1 = 0;
  uint32_t m2_int = 0, m2_frac = 0, m2_rem = 0;
  uint32_t dco_khz = 0;
  // Register values (12.4.4 table). MG writes DIV0, DIV1, LF, FRAC_LOCK and SSC whole; every other register (and every Dekel
  // register) is a read-modify-write of the masks below.
  uint32_t refclkin = 0, coreclkctl1 = 0, hsclkctl = 0;
  uint32_t div0 = 0, div1_reg = 0, lf = 0, frac_lock = 0, ssc = 0, bias = 0, tdc_coldst_bias = 0;
  uint32_t div0_mask = 0, div1_mask = 0, ssc_mask = 0, bias_mask = 0, tdc_mask = 0;
  constexpr bool operator==(const TcPllState& o) const {
    return dekel == o.dekel && refclkin == o.refclkin && coreclkctl1 == o.coreclkctl1 && hsclkctl == o.hsclkctl && div0 == o.div0 &&
           div1_reg == o.div1_reg && lf == o.lf && frac_lock == o.frac_lock && ssc == o.ssc && bias == o.bias &&
           tdc_coldst_bias == o.tdc_coldst_bias;
  }
};
// `afc_startup`: the VBT's AFC start-up value for Dekel DIV0 [27:25], or a negative value for none.
[[nodiscard]] bool tc_pll_state(bool dekel, uint32_t reference_khz, uint32_t port_clock, bool hdmi, int afc_startup, TcPllState* out);
// The port clock of the register values (MG: DIV0/DIV1; Dekel: DIV0/BIAS; both HSCLKCTL).
[[nodiscard]] uint32_t tc_pll_port_clock(const TcPllState& state, uint32_t reference_khz);

// ---- HDMI TMDS computation shared by the DG2 MPLLB and the C10 PLL (PllTables companion)
struct HdmiPllParams {
  uint32_t v2i = 0, tx_clk_div = 0, multiplier = 0, fracn_quot = 0, fracn_rem = 0, fracn_den = 0, fracn_en = 0, pmix_en = 0;
  uint32_t freq_vco = 0, cp_int = 0, cp_prop = 0;
};
enum class HdmiPllPhy : uint8_t { Dg2Mpllb, C10 };
[[nodiscard]] bool hdmi_tmds_params(HdmiPllPhy phy, uint32_t clock_khz, HdmiPllParams* out);

// ---- 12.4.5 DG2 Synopsys MPLLB
// Finds or computes the state: DP and eDP from the tables only (`ref_38_4`: TC1 in DP-alt mode, the PRM's 38.4 MHz tables; `ssc`
// selects the PRM's SSC column of an 8b/10b rate), HDMI from the Linux table, else from the HDMI algorithm. UHBR states get
// DP2_MODE and SHIM_DIV32_CLK_SEL, every other state neither (12.6.4).
[[nodiscard]] bool snps_state(PllOutput output, uint32_t port_clock, bool ref_38_4, bool ssc, pll_tables::SnpsState* out);
[[nodiscard]] uint32_t snps_port_clock(const pll_tables::SnpsState& state, bool ref_38_4);

// ---- 12.4.6 C10 / C20 / LT
// C10 (versions 14-30): DP, eDP and HDMI tables, then the HDMI algorithm.
[[nodiscard]] bool c10_state(PllOutput output, uint32_t port_clock, pll_tables::C10State* out);
[[nodiscard]] uint32_t c10_port_clock(const pll_tables::C10State& state);
// What the C20 HDMI computation needs about the part beyond DisplayInfo: Meteor Lake-U and Arrow Lake-S are told by the host bridge ID.
struct C20Variant {
  bool mtl_u_or_arl_s = false;
};
[[nodiscard]] bool c20_state(const DisplayInfo& info, const C20Variant& variant, PllOutput output, uint32_t port_clock, pll_tables::C20State* out);
[[nodiscard]] bool c20_hdmi_compute(const DisplayInfo& info, const C20Variant& variant, uint32_t clock_khz, pll_tables::C20State* out);
[[nodiscard]] uint32_t c20_port_clock(const pll_tables::C20State& state);
// LT (version 35).
[[nodiscard]] bool lt_state(PllOutput output, uint32_t port_clock, pll_tables::LtState* out);
[[nodiscard]] bool lt_hdmi_compute(uint32_t clock_khz, pll_tables::LtState* out);
[[nodiscard]] uint32_t lt_port_clock(const pll_tables::LtState& state);
// The DP rate code of the C20 serdes-rate field (12.6.5) and of the LT VDR_0_CONFIG [6:3] (12.6.6): 0xFF for a rate without one.
[[nodiscard]] uint8_t c20_dp_rate_code(uint32_t port_clock);
[[nodiscard]] uint8_t lt_dp_rate_code(uint32_t port_clock);
[[nodiscard]] uint32_t lt_dp_rate_clock(uint8_t code);
// The link symbol clock DDI_CLK_VALFREQ takes (12.6.5 step 8).
[[nodiscard]] uint32_t cx0_symbol_clock(PllOutput output, uint32_t port_clock);
// HDMI FRL port clocks (3, 6, 8, 10 and 12 Gbit/s per lane).
[[nodiscard]] bool is_hdmi_frl_rate(uint32_t port_clock);

}  // namespace hardware::intel_display_skl
