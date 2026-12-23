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

// Radeon pixel PLL limits and divider searches (docs/Hardware/AMD/RadeonKmsCore.md 12.2): the divider ranges of each PLL, the fallback
// limits for a BIOS without a PLL table, the AVIVO search (RS600 and later), the legacy search, and the legacy post-divider code. Pure
// integer computations; frequencies in 10 kHz units unless a name says otherwise.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"

namespace hardware::amd_radeon {

namespace pll_flag {
inline constexpr uint32_t kUseRefDiv = 1u << 0;
inline constexpr uint32_t kUsePostDiv = 1u << 1;
inline constexpr uint32_t kUseFracFbDiv = 1u << 2;
inline constexpr uint32_t kIsLcd = 1u << 3;
inline constexpr uint32_t kPreferMinmOverMaxp = 1u << 4;
inline constexpr uint32_t kNoOddPostDiv = 1u << 5;
inline constexpr uint32_t kLegacy = 1u << 6;
inline constexpr uint32_t kPreferClosestLower = 1u << 7;
inline constexpr uint32_t kPreferLowRefDiv = 1u << 8;
inline constexpr uint32_t kPreferHighRefDiv = 1u << 9;
inline constexpr uint32_t kPreferLowFbDiv = 1u << 10;
inline constexpr uint32_t kPreferHighFbDiv = 1u << 11;
inline constexpr uint32_t kPreferLowPostDiv = 1u << 12;
inline constexpr uint32_t kPreferHighPostDiv = 1u << 13;
}  // namespace pll_flag

struct PllLimits {
  uint32_t reference_freq = 0;   // 10 kHz
  uint32_t reference_div = 0;    // the BIOS value (with kUseRefDiv)
  uint32_t post_div = 0;         // the given post divider (with kUsePostDiv)
  uint32_t min_ref_div = 0, max_ref_div = 0;
  uint32_t min_post_div = 0, max_post_div = 0;
  uint32_t min_feedback_div = 0, max_feedback_div = 0;
  uint32_t min_frac_feedback_div = 0, max_frac_feedback_div = 0;
  uint32_t pll_in_min = 0, pll_in_max = 0;
  uint32_t pll_out_min = 0, pll_out_max = 0;
  uint32_t lcd_pll_out_min = 0, lcd_pll_out_max = 0;
  uint32_t best_vco = 0;         // the preferred VCO of the legacy search (0: none)
  uint32_t flags = 0;
};

enum class PllKind : uint8_t { P1Legacy, P2Legacy, Avivo, Dcpll, EngineMemory };
// The divider ranges of the table in 12.2 (the other fields are left as they are).
void apply_divider_ranges(PllKind kind, PllLimits* limits);
// The fallback for a BIOS without a PLL table. `ref_div_register` is the reference divider read from the PLL's register.
void apply_fallback_limits(const AmdRadeonChip& chip, uint32_t ref_div_register, PllLimits* limits);

struct PllResult {
  uint32_t dot_clock = 0;   // 10 kHz
  uint32_t fb_div = 0;
  uint32_t frac_fb_div = 0;
  uint32_t ref_div = 0;
  uint32_t post_div = 0;
};

// `freq_khz`: the wanted pixel clock in kHz. False when no divider set exists (an empty range, a zero target or reference).
[[nodiscard]] bool compute_pll_avivo(const PllLimits& limits, uint32_t freq_khz, PllResult* result);
[[nodiscard]] bool compute_pll_legacy(const PllLimits& limits, uint32_t freq_khz, PllResult* result);

// The code of a post divider in bits 18:16 of the legacy PLL divider register; false for a divider the legacy PLL does not have.
[[nodiscard]] bool legacy_post_div_code(uint32_t divider, uint32_t* code);

}  // namespace hardware::amd_radeon
