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

// The part of the RP1 clock generator the display outputs use (docs/Hardware/Broadcom/Vc4Display.Rp1.md section 7): the VCO, primary and secondary
// dividers of PLL_VIDEO and PLL_SYS, and the clock channels CLK_VEC, CLK_DPI, CLK_MIPIx_DPI and CLK_MIPIx_CFG (source, divider, enable).
//
// No platform unit drives the RP1 clock generator, so the display unit carries this class over the generator's register window (as the RKNN unit
// carries its own power control). The DPI and VEC own the video PLL; PLL_SYS is the firmware's (the devicetree fixes it at 200 MHz) and is only read.
//
// Not synchronized: the display device serializes calls. set_pll_core and set_pll_secondary may sleep (the lock poll, the reset pulse).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Registers.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_display {

enum class Rp1Pll : uint8_t { Sys, Video };

enum class Rp1ClockStatus : uint8_t {
  Ok,
  BadRate,       // zero, above the clock's limit, or a VCO below 16 times the crystal (the reference must be at most fvco / 16)
  NoLock,        // CS.LOCK did not come up within 100 ms
  NotASource,    // the source cannot feed that clock channel
  NoSecondary,   // SEC.IMPL clear: the PLL has no secondary output
};
const char* rp1_clock_status_name(Rp1ClockStatus status);

// The rates the devicetree fixes for the firmware's PLL_SYS outputs (section 7).
inline constexpr uint64_t kRp1PllSysHz = 200'000'000, kRp1PllSysPriPhHz = 100'000'000;
inline constexpr uint64_t kRp1LockTimeoutUs = 100'000;
// The VCO this class accepts: the reference (xosc) at most fvco / 16, and below 2^32 Hz (the 32.32 ratio).
inline constexpr uint64_t kRp1MinVcoHz = 16 * rp1reg::kXoscHz, kRp1MaxVcoHz = 0xffffffffull;
// A clock channel's divider in 16.16: 1.0 to 255.0.
inline constexpr uint64_t kRp1MinDivider = 1ull << 16, kRp1MaxDivider = 255ull << 16;

// FBDIV_INT and FBDIV_FRAC for a VCO rate: the 32.32 ratio fvco / xosc rounded to nearest, plus 2^7, split into the integer and the top 24 fraction
// bits.
struct Rp1Feedback {
  uint32_t integer, fraction;
};
Rp1Feedback rp1_feedback(uint64_t vco_hz);
uint64_t rp1_vco_of(uint32_t integer, uint32_t fraction);

// The primary divider pair (DIV1 1..7, DIV2 1..DIV1) whose rounded VCO / (DIV1 * DIV2) is nearest the target; the first exact match wins.
struct Rp1PrimaryDivider {
  uint8_t div1, div2;
  uint64_t rate;
};
Rp1PrimaryDivider rp1_primary_divider(uint64_t vco_hz, uint64_t target_hz);
// The secondary divider: clamp(ceil(fvco / rate), 8, 19).
uint32_t rp1_secondary_divider(uint64_t vco_hz, uint64_t target_hz);
// A channel divider in 16.16 for a parent and a rate, clamped to 1.0..255.0; without a fraction register the fraction is 0.
uint64_t rp1_channel_divider(uint64_t parent_hz, uint64_t rate_hz, bool has_fraction);
uint64_t rp1_channel_rate(uint64_t parent_hz, uint64_t divider);

class Rp1ClockGenerator {
 public:
  Rp1ClockGenerator(driver::IRegisterSpace& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  // The VCO (PLL core). A PLL not locked is first put into a known state (PWR 0x3f, FBDIV_INT 20, FBDIV_FRAC 0, CS 1); then FBDIV_INT and FBDIV_FRAC
  // are cleared, PWR is written (0, or DSMPD for an integer ratio), the dividers written, CS.REFDIV set, and CS.LOCK polled for up to 100 ms.
  [[nodiscard]] Rp1ClockStatus set_pll_core(Rp1Pll pll, uint64_t vco_hz);
  uint64_t pll_core_rate(Rp1Pll pll);
  // The primary output divider: only DIV1 and DIV2 of PRIM change. `actual` gets the rate reached.
  [[nodiscard]] Rp1ClockStatus set_pll_primary(Rp1Pll pll, uint64_t hz, uint64_t* actual = nullptr);
  uint64_t pll_primary_rate(Rp1Pll pll);
  // The secondary output divider, written with RST set and then RST cleared.
  [[nodiscard]] Rp1ClockStatus set_pll_secondary(Rp1Pll pll, uint64_t hz, uint64_t* actual = nullptr);
  uint64_t pll_secondary_rate(Rp1Pll pll);

  // The rate a source feeds: the video PLL outputs from their registers, PLL_SYS and its phase output as the devicetree fixes them, the crystal, and
  // the D-PHY's byte clock as the caller states it.
  uint64_t source_rate(rp1reg::ClockSource source, uint64_t dsi_byte_clock_hz = 0);

  // A clock channel: AUXSRC, then DIV_INT and DIV_FRAC. `parent_hz` is the source's rate (source_rate()).
  [[nodiscard]] Rp1ClockStatus set_rate(rp1reg::Clock clock, rp1reg::ClockSource source, uint64_t parent_hz, uint64_t hz, uint64_t* actual = nullptr);
  void enable(rp1reg::Clock clock);
  void disable(rp1reg::Clock clock);
  bool enabled(rp1reg::Clock clock);
  // SEL: one-hot, the source selected (0: the clock has not switched yet).
  uint32_t selected(rp1reg::Clock clock);

  driver::IRegisterSpace& registers() { return regs_; }

 private:
  static uint32_t base(Rp1Pll pll) { return pll == Rp1Pll::Video ? rp1reg::kPllVideoBase : rp1reg::kPllSysBase; }

  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::vc4_display
