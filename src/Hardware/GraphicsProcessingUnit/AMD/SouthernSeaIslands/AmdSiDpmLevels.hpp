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

// The per-level arithmetic of the GFX6 SMC state table (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 1.4 steps 2-5, 1.5, 1.6 and 1.7):
//   - the engine-PLL words of a level from the AtomBIOS dividers (fbdiv, CG_SPLL_FUNC_CNTL .. _3, the engine spread spectrum);
//   - mcFlags (stutter, EDC read / write), strobeMode (the frequency-ratio index of GDDR5 and DDR3, strobe bit) and the DLL state;
//   - the activity thresholds aT of neighbouring levels (r600_calculate_at with the failure fallback), bSP, displayWatermark,
//     arbRefreshState, the level-0 deep-sleep flag and the watermark_threshold soft register;
//   - the arbiter refresh rate of 1.6;
//   - one SPLL table entry of 1.7, with the fits that fail the table.
// Clocks are in 10 kHz units. Pure functions over values the caller read; nothing here touches a register.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// Dpm.md 1.1.
inline constexpr uint32_t kDpmStrobeThreshold = 40000;
inline constexpr uint32_t kDpmEdcReadThreshold = 40000;
inline constexpr uint32_t kDpmEdcWriteThreshold = 40000;
inline constexpr uint32_t kDpmMaxLevels = 5;
inline constexpr uint32_t kDpmDriverArbBase = 3;          // SISLANDS_DRIVER_STATE_ARB_INDEX

// SMC level flags (Dpm.md 1.4, 1.5).
inline constexpr uint8_t kMcFlagEdcRead = 0x01, kMcFlagEdcWrite = 0x02, kMcFlagStutter = 0x08;
inline constexpr uint8_t kStrobeModeFlag = 0x10;
inline constexpr uint8_t kLevelFlagDeepSleepBypass = 0x40;

// MC_SEQ_MISC0 bits 31:28.
enum class DpmMemoryType : uint8_t { Gddr5, Ddr3 };
DpmMemoryType dpm_memory_type(uint32_t mc_seq_misc0);

// --- 1.4 step 2: the engine-PLL words.
struct SpllWords {
  uint32_t func_cntl = 0, func_cntl_2 = 0, func_cntl_3 = 0, func_cntl_4 = 0, spread = 0, spread_2 = 0;
};
// An ASIC_INTERNAL_ENGINE_SS entry for vco = sclk * post divider (the caller looks it up).
struct EngineSpread {
  uint32_t rate = 0;
  uint32_t percentage = 0;
};
struct SclkParams {
  SpllWords words;
  uint32_t fbdiv = 0;
  uint32_t post_div = 0;
  uint32_t clk_s = 0, clk_v = 0;   // 0 without spread spectrum
};
enum class DpmLevelStatus : uint8_t {
  Ok,
  BadClock,      // a reference clock of 0 or a post divider of 0 (an engine clock of 0 gives fbdiv 0, the SPLL table's first entry)
  DoesNotFit,    // fbdiv, a divider or a spread value beyond its field
  BadSpread,     // a spread entry with a rate of 0, or one that gives clk_s = 0
};
const char* dpm_level_status_name(DpmLevelStatus status);
// From the words read at init: SPLL_REF_DIV = ref_div, SPLL_PDIV_A = post_div, SCLK_MUX_SEL = 2, SPLL_FB_DIV = sclk * (1 + ref_div) *
// post_div * 16384 / reference, SPLL_DITHEN; with `spread`: CLK_S = reference * 5 / ((1 + ref_div) * rate), SSEN, CLK_V = 4 * percentage
// * fbdiv / (clk_s * 10000). FUNC_CNTL_4 unchanged; without spread both spread words unchanged.
[[nodiscard]] DpmLevelStatus sclk_params(uint32_t sclk_10khz, uint32_t reference_10khz, uint32_t ref_div, uint32_t post_div,
                                         const SpllWords& initial, const EngineSpread* spread, SclkParams* out);

// --- 1.4 steps 3-5.
struct McFlagInputs {
  DpmMemoryType memory = DpmMemoryType::Gddr5;
  uint32_t mclk_10khz = 0;
  uint32_t stutter_threshold = 0;   // mclk_stutter_threshold() (0: stutter off)
  bool uvd_active = false;
  uint32_t dpg_pipe_stutter_control = 0;   // DPG_PIPE_STUTTER_CONTROL as read (STUTTER_ENABLE bit 0)
  uint32_t active_crtcs = 0;
};
uint8_t dpm_mc_flags(const McFlagInputs& in);
// The frequency-ratio index (0 to 15): GDDR5 strobe 0 below 12500, 15 above 47500, else (mclk - 10000) / 2500; GDDR5 non-strobe 0
// below 65000, 15 above 135000, else (mclk - 60000) / 5000; DDR3 0 below 10000, 15 from 80000, else (mclk - 10000) / 5000 + 1.
uint8_t mclk_ratio_index(DpmMemoryType memory, bool strobe, uint32_t mclk_10khz);
// strobeMode: the index, plus 0x10 when mclk is at most the strobe threshold.
uint8_t dpm_strobe_mode(DpmMemoryType memory, uint32_t mclk_10khz);
// The DLL state: GDDR5 in strobe mode: bit 1 of MC_SEQ_MISC5 when the strobe index is at least MC_SEQ_MISC7 bits 19:16, else bit 1 of
// MC_SEQ_MISC6; GDDR5 otherwise off; DDR3 bit 1 of MC_SEQ_MISC5.
bool dpm_dll_on(DpmMemoryType memory, uint32_t mclk_10khz, uint32_t misc5, uint32_t misc6, uint32_t misc7);

// --- 1.5.
struct AtResult {
  uint32_t th = 0, tl = 0;
  bool calculated = false;   // false: the fallback (i + 1) * 1000 -/+ 250 was used
};
// r600_calculate_at(t, h, fh, fl): false (no thresholds) for a clock of 0 or fl > fh.
[[nodiscard]] bool calculate_at(uint32_t t, uint32_t h, uint32_t fh, uint32_t fl, uint32_t* th, uint32_t* tl);
// The thresholds of pair i (levels i, i + 1): t = 1000 * (i + 1), h = 500, with the fallback.
AtResult pair_thresholds(uint32_t pair, uint32_t sclk_low, uint32_t sclk_high);

struct LevelControl {
  uint32_t at = 0;            // CG_R bits 15:0, CG_L bits 31:16
  uint32_t bsp = 0;           // the bSP word (dsp or psp)
  uint8_t display_watermark = 0;
  uint8_t arb_refresh_state = 0;
  uint8_t flags = 0;          // level 0: DEEPSLEEP_BYPASS
};
struct StateControlInputs {
  ArrayView<const uint32_t> sclk_10khz;   // the levels' engine clocks, 1 to kDpmMaxLevels
  uint32_t bsp = 0, pbsp = 0;             // calculate_u_and_p's p of ASI and PASI
  uint32_t dsp = 0, psp = 0;              // the CG_BSP words
  bool power_containment = false;
};
// Fills one LevelControl per level. False (nothing written) for 0 or more than kDpmMaxLevels levels or a short output.
[[nodiscard]] bool dpm_state_control(const StateControlInputs& in, ArrayView<LevelControl> out);
// The watermark_threshold soft register: the top level's engine clock / 512.
inline uint32_t dpm_watermark_threshold(uint32_t top_sclk_10khz) { return top_sclk_10khz / 512; }

// --- 1.6: ((sclk * 10) * dram_refresh / dram_rows - 32) / 64, dram_rows = 16384 when MC_ARB_RAMCFG NOOFROWS (bits 5:3) >= 4 else
// 1 << (NOOFROWS + 10), dram_refresh = 1 << ((MC_SEQ_MISC0 bits 1:0) + 3). False when it would be negative or does not fit the 8-bit
// mc_arb_rfsh_rate.
[[nodiscard]] bool dpm_refresh_rate(uint32_t sclk_10khz, uint32_t mc_arb_ramcfg, uint32_t mc_seq_misc0, uint8_t* rate);

// --- 1.7: one entry: word 0 = (fbdiv with bits 12:0 cleared) >> 1 in bits 24:0 | post divider in bits 31:25; word 1 = clk_v >> 6 in
// bits 19:0 | clk_s in bits 31:20. False for a value that does not fit.
inline constexpr uint32_t kSpllTableEntries = 256;
inline constexpr uint32_t kSpllTableStep = 512;
struct SpllTableEntry {
  uint32_t freq = 0;   // word 0
  uint32_t ss = 0;     // word 1
};
[[nodiscard]] bool spll_table_entry(const SclkParams& params, SpllTableEntry* out);

}  // namespace hardware::amd_si
