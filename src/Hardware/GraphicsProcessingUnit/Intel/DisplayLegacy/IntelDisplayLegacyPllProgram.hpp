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

// Display PLL programming (docs/Hardware/Intel/DisplayLegacy.md sections 12.5 "Enable and disable", 12.9 and 12.10 "iCLKIP"): the
// register sequences that turn the values of IntelDisplayLegacyPll.hpp into a running clock.
//
//   - GMCH PLLs of Gen2 to Gen4 (DPLL, FP0/FP1, DPLL_MD).
//   - The two PCH PLLs of Ibex Peak and Cougar Point, PCH_DPLL_SEL, and the sharing of one PLL by two transcoders (PchPllPool).
//   - The Valleyview and Cherryview PLLs inside the DPIO PHY (IOSF sideband), with the Cherryview loop filter table and the shared
//     DPLL_MD of pipes B and C (ChvDpllMdShadow).
//   - Haswell/Broadwell SPLL and WRPLL enable/disable, LCPLL disable and restore with D_COMP.
//   - The Lynx Point iCLKIP (VGA pixel clock) over SBI.
//
// Every wait goes through the DisplayIo's time source. A sequence that fails after it turned something on turns it off again before it
// returns (a PLL that does not lock is disabled), so a failed call never leaves a half-programmed clock running.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPll.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// --- Gen2 to Gen4 (section 12.5 "Enable and disable")

// Programs and starts the PLL of `pipe` with the values of encode_dpll(). The transcoder of the pipe must be off (WrongState otherwise;
// not checked on i830, whose pipes never stop); on mobile parts and Pineview the panel power sequencer registers are unlocked first.
[[nodiscard]] DisplayStatus gmch_pll_enable(const DisplayIo& io, uint8_t pipe, const DpllRegisters& values);
// DPLL = DPLL_VGA_MODE_DIS and a posting read. Refused on i830 (section 12.1 step 8: its PLLs keep running a dummy mode).
[[nodiscard]] DisplayStatus gmch_pll_disable(const DisplayIo& io, uint8_t pipe);

// --- Ibex Peak / Cougar Point PLLs (section 12.5)

// Which PCH PLL drives which transcoder. Ibex Peak ties PLL A to transcoder A and PLL B to transcoder B; Cougar Point lets any
// transcoder use either PLL, and two transcoders share one PLL when the FP0, FP1 and DPLL values are identical. Not synchronized: the
// mode-set path that owns the PCH serializes its users.
class PchPllPool {
 public:
  static constexpr uint8_t kPlls = 2;
  static constexpr uint8_t kTranscoders = 3;

  // The PLL `transcoder` gets for these values: the one it already has if the values match, a PLL already running the same values,
  // or a free one. Empty when none is left, when the transcoder holds a PLL with other values (release() it first), on Ibex Peak when
  // the transcoder's own PLL is taken by different values, or for a transcoder or PCH that has no PLL. `first_user` (if given) says whether the PLL must be programmed and enabled.
  [[nodiscard]] Optional<uint8_t> reserve(Pch pch, uint8_t transcoder, const DpllRegisters& values, bool* first_user = nullptr);
  // Records that `transcoder` runs on PLL `pll` with `values` (a PLL the firmware already runs, taken over in the mode set). False when
  // the transcoder already holds a PLL, the PLL runs other values for another transcoder, or Ibex Peak would cross the fixed pairing.
  [[nodiscard]] bool adopt(Pch pch, uint8_t transcoder, uint8_t pll, const DpllRegisters& values);
  // Gives up the transcoder's PLL. True if that was the PLL's last user (it must then be disabled).
  [[nodiscard]] bool release(uint8_t transcoder);
  [[nodiscard]] Optional<uint8_t> pll_of(uint8_t transcoder) const;
  [[nodiscard]] uint8_t users(uint8_t pll) const;
  [[nodiscard]] const DpllRegisters& values(uint8_t pll) const { return slots_[pll < kPlls ? pll : 0].values; }

 private:
  struct Slot {
    DpllRegisters values;
    uint8_t users = 0;   // bit set of transcoders
  };
  Slot slots_[kPlls];
  int8_t of_transcoder_[kTranscoders] = {-1, -1, -1};
};

// Writes PCH_FP0, PCH_FP1, PCH_DPLL (posting read, 150 us) and PCH_DPLL again (posting read, 200 us). WrongPlatform without an IBX
// or CPT PCH.
[[nodiscard]] DisplayStatus pch_pll_enable(const DisplayIo& io, uint8_t pll, const DpllRegisters& values);
// PCH_DPLL = 0, posting read, 200 us.
[[nodiscard]] DisplayStatus pch_pll_disable(const DisplayIo& io, uint8_t pll);
// Cougar Point: sets TRANS_DPLL_ENABLE(transcoder) and TRANS_DPLLB_SEL(transcoder) for PLL B (clears it for A) in PCH_DPLL_SEL.
// Ibex Peak has no selector: Ok only when `pll` is the transcoder's own PLL.
[[nodiscard]] DisplayStatus pch_pll_select(const DisplayIo& io, uint8_t transcoder, uint8_t pll);
// Cougar Point: clears both bits of the transcoder in PCH_DPLL_SEL. Nothing to do on Ibex Peak.
[[nodiscard]] DisplayStatus pch_pll_deselect(const DisplayIo& io, uint8_t transcoder);

// --- Valleyview and Cherryview PHY PLLs (section 12.5)

// Valleyview steps 1 to 10. `port_clock_khz` and `output` choose the analog settings (DP at 162000 differs from DP at 270000);
// `dpll_md` is the DPLL_MD value of encode_dpll(). On a PLL that does not lock in 1 ms the PLL is disabled again and Timeout returned.
[[nodiscard]] DisplayStatus vlv_pll_enable(const DisplayIo& io, uint8_t pipe, const PllDividers& dividers, PllOutput output,
                                           uint32_t port_clock_khz, uint32_t dpll_md);
// DPLL = reference clocks only (section 12.2 disable).
[[nodiscard]] DisplayStatus vlv_pll_disable(const DisplayIo& io, uint8_t pipe);

// Cherryview pipes B and C share DPLL_MD(PIPE_B) behind CBR4_VLV, and pipe C's value cannot be read back: the last value written for
// each pipe is kept here (one per display).
class ChvDpllMdShadow {
 public:
  [[nodiscard]] uint32_t value(uint8_t pipe) const { return pipe < 3 ? values_[pipe] : 0; }
  void set(uint8_t pipe, uint32_t value) {
    if (pipe < 3) values_[pipe] = value;
  }

 private:
  uint32_t values_[3] = {};
};

// The Cherryview loop filter of step 6 for a VCO in kHz.
struct ChvLoopFilter {
  uint8_t prop_coeff, int_coeff, gain_ctrl;
  uint16_t tdc_target;
};
[[nodiscard]] ChvLoopFilter chv_loop_filter(uint32_t vco_khz);
// Which IOSF unit (PHY) and channel the PLL of a Cherryview pipe is in (section 6.2): A PHY0/0, B PHY0/1, C PHY1/0.
struct ChvPhyChannel {
  IosfUnit unit;
  uint8_t phy, channel;
};
[[nodiscard]] Optional<ChvPhyChannel> chv_phy_channel(uint8_t pipe);

// Cherryview steps 1 to 10 (`dividers.m2` in 22-bit fixed point). The DPLL_MD value is stored in `shadow`.
[[nodiscard]] DisplayStatus chv_pll_enable(const DisplayIo& io, uint8_t pipe, const PllDividers& dividers, uint32_t dpll_md,
                                           ChvDpllMdShadow& shadow);
// DPLL = reference clocks only, then DPIO_DCLKP_EN cleared in CHV_CMN_DW14(ch).
[[nodiscard]] DisplayStatus chv_pll_disable(const DisplayIo& io, uint8_t pipe);

// --- Haswell / Broadwell (section 12.9)

// SPLL for the FDI link to the VGA DAC: SPLL_PLL_ENABLE | SPLL_FREQ_1350MHz | SPLL_REF_MUXED_SSC, posting read, 20 us.
[[nodiscard]] DisplayStatus spll_enable(const DisplayIo& io);
[[nodiscard]] DisplayStatus spll_disable(const DisplayIo& io);
// WRPLL `pll` (0 or 1) from the LCPLL reference with these dividers, posting read, 20 us.
[[nodiscard]] DisplayStatus wrpll_enable(const DisplayIo& io, uint8_t pll, const WrpllDividers& dividers);
// Clears WRPLL_PLL_ENABLE. `used_pch_ssc` (if given) tells whether the PLL ran from the PCH SSC reference, in which case the caller
// re-evaluates the Lynx Point CLKOUT_DP (lpt_update_pch_refclk, IntelDisplayLegacyRefClock.hpp).
[[nodiscard]] DisplayStatus wrpll_disable(const DisplayIo& io, uint8_t pll, bool* used_pch_ssc = nullptr);

// Package C8 / runtime suspend. Disable steps 2 to 5 (step 1, the LPT-LP partition bit and CLKOUT_DP, is lpt_lcpll_prepare() in
// IntelDisplayLegacyRefClock.hpp, which the caller runs first); every pipe, port, PLL, panel and PWM must be off before.
[[nodiscard]] DisplayStatus lcpll_disable(const DisplayIo& io);
// Restore. `restored` is set when the LCPLL was actually brought back: the caller must then read the CDCLK again and redo the PCH
// reference clock (section 7.4) and the clock gating (section 7.2), which do not survive package C8.
[[nodiscard]] DisplayStatus lcpll_restore(const DisplayIo& io, bool* restored = nullptr);

// --- Lynx Point iCLKIP (section 12.10)

// Steps 1 to 5 for a VGA pixel clock. `programmed` (if given) receives the dividers; the pipe clock is iclkip_clock_khz() of them.
[[nodiscard]] DisplayStatus iclkip_program(const DisplayIo& io, uint32_t clock_khz, IclkipDividers* programmed = nullptr);
// Gates the pixel clock and disables the iCLKIP synthesiser (step 2 alone).
[[nodiscard]] DisplayStatus iclkip_disable(const DisplayIo& io);

}  // namespace hardware::intel_display_legacy
