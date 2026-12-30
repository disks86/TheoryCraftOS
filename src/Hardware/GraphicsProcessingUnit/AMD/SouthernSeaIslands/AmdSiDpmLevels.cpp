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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLevels.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;

namespace {

constexpr uint32_t kMemoryGddr5 = 5;
constexpr uint32_t kFbdivScale = 16384;
constexpr uint32_t kSclkMuxSelSpll = 2;
constexpr uint32_t kAtHeight = 500;            // R600_AH_DFLT * 100
constexpr uint32_t kAtFallbackOffset = 250;    // 50 * R600_AH_DFLT
constexpr uint32_t kCgRMask = 0xFFFF;

constexpr bool fits(uint64_t value, uint32_t bits) { return bits >= 64 || (value >> bits) == 0; }

}  // namespace

DpmMemoryType dpm_memory_type(uint32_t mc_seq_misc0) {
  return (mc_seq_misc0 >> 28) == kMemoryGddr5 ? DpmMemoryType::Gddr5 : DpmMemoryType::Ddr3;
}

const char* dpm_level_status_name(DpmLevelStatus status) {
  switch (status) {
    case DpmLevelStatus::Ok: return "ok";
    case DpmLevelStatus::BadClock: return "clock or divider of 0";
    case DpmLevelStatus::DoesNotFit: return "value beyond its field";
    case DpmLevelStatus::BadSpread: return "unusable spread-spectrum entry";
  }
  return "unknown";
}

DpmLevelStatus sclk_params(uint32_t sclk_10khz, uint32_t reference_10khz, uint32_t ref_div, uint32_t post_div, const SpllWords& initial,
                           const EngineSpread* spread, SclkParams* out) {
  if (!out) [[unlikely]] return DpmLevelStatus::BadClock;
  // An engine clock of 0 is valid: the SPLL table of 1.7 starts at 0 (fbdiv 0).
  if (reference_10khz == 0 || post_div == 0) [[unlikely]] return DpmLevelStatus::BadClock;
  if (!fits(ref_div, g6::kCgSpllFuncCntl_SpllRefDiv.bits) || !fits(post_div, g6::kCgSpllFuncCntl_SpllPdivA.bits)) [[unlikely]] {
    return DpmLevelStatus::DoesNotFit;
  }
  const uint64_t r = uint64_t{ref_div} + 1;
  // sclk < 2^32, r <= 64, pd <= 127, 16384 = 2^14: the product stays below 2^59.
  const uint64_t fbdiv = uint64_t{sclk_10khz} * r * post_div * kFbdivScale / reference_10khz;
  if (!fits(fbdiv, g6::kCgSpllFuncCntl3_SpllFbDiv.bits)) [[unlikely]] return DpmLevelStatus::DoesNotFit;
  SclkParams p;
  p.fbdiv = static_cast<uint32_t>(fbdiv);
  p.post_div = post_div;
  p.words = initial;
  constexpr uint32_t cntl_mask = g6::kCgSpllFuncCntl_SpllRefDiv.mask() | g6::kCgSpllFuncCntl_SpllPdivA.mask();
  p.words.func_cntl = (initial.func_cntl & ~cntl_mask) | g6::kCgSpllFuncCntl_SpllRefDiv.place(ref_div) |
                      g6::kCgSpllFuncCntl_SpllPdivA.place(post_div);
  p.words.func_cntl_2 = (initial.func_cntl_2 & ~g6::kCgSpllFuncCntl2_SclkMuxSel.mask()) | g6::kCgSpllFuncCntl2_SclkMuxSel.place(kSclkMuxSelSpll);
  constexpr uint32_t cntl3_mask = g6::kCgSpllFuncCntl3_SpllFbDiv.mask() | g6::kCgSpllFuncCntl3_SpllDithen.mask();
  p.words.func_cntl_3 = (initial.func_cntl_3 & ~cntl3_mask) | g6::kCgSpllFuncCntl3_SpllFbDiv.place(p.fbdiv) |
                        g6::kCgSpllFuncCntl3_SpllDithen.mask();
  if (spread) {
    if (spread->rate == 0) [[unlikely]] return DpmLevelStatus::BadSpread;
    const uint64_t clk_s = uint64_t{reference_10khz} * 5 / (r * spread->rate);
    if (clk_s == 0) [[unlikely]] return DpmLevelStatus::BadSpread;
    const uint64_t clk_v = 4 * uint64_t{spread->percentage} * fbdiv / (clk_s * 10000);
    if (!fits(clk_s, g6::kCgSpllSpreadSpectrum_ClkS.bits) || !fits(clk_v, g6::kCgSpllSpreadSpectrum2_ClkV.bits)) [[unlikely]] {
      return DpmLevelStatus::DoesNotFit;
    }
    p.clk_s = static_cast<uint32_t>(clk_s);
    p.clk_v = static_cast<uint32_t>(clk_v);
    constexpr uint32_t ss_mask = g6::kCgSpllSpreadSpectrum_ClkS.mask() | g6::kCgSpllSpreadSpectrum_Ssen.mask();
    p.words.spread = (initial.spread & ~ss_mask) | g6::kCgSpllSpreadSpectrum_ClkS.place(p.clk_s) | g6::kCgSpllSpreadSpectrum_Ssen.mask();
    p.words.spread_2 = (initial.spread_2 & ~g6::kCgSpllSpreadSpectrum2_ClkV.mask()) | g6::kCgSpllSpreadSpectrum2_ClkV.place(p.clk_v);
  }
  *out = p;
  return DpmLevelStatus::Ok;
}

uint8_t dpm_mc_flags(const McFlagInputs& in) {
  uint8_t flags = 0;
  const bool stutter = in.mclk_10khz <= in.stutter_threshold && !in.uvd_active &&
                       g6::kDpgPipeStutterControl_StutterEnable.take(in.dpg_pipe_stutter_control) != 0 && in.active_crtcs <= 2;
  flags |= stutter ? kMcFlagStutter : 0;
  if (in.memory == DpmMemoryType::Gddr5) {
    flags |= in.mclk_10khz > kDpmEdcReadThreshold ? kMcFlagEdcRead : 0;
    flags |= in.mclk_10khz > kDpmEdcWriteThreshold ? kMcFlagEdcWrite : 0;
  }
  return flags;
}

uint8_t mclk_ratio_index(DpmMemoryType memory, bool strobe, uint32_t mclk) {
  if (memory == DpmMemoryType::Gddr5) {
    if (strobe) {
      if (mclk < 12500) return 0;
      if (mclk > 47500) return 15;
      return static_cast<uint8_t>((mclk - 10000) / 2500);
    }
    if (mclk < 65000) return 0;
    if (mclk > 135000) return 15;
    return static_cast<uint8_t>((mclk - 60000) / 5000);
  }
  if (mclk < 10000) return 0;
  if (mclk >= 80000) return 15;
  return static_cast<uint8_t>((mclk - 10000) / 5000 + 1);
}

uint8_t dpm_strobe_mode(DpmMemoryType memory, uint32_t mclk_10khz) {
  const bool strobe = mclk_10khz <= kDpmStrobeThreshold;
  return static_cast<uint8_t>(mclk_ratio_index(memory, strobe, mclk_10khz) | (strobe ? kStrobeModeFlag : 0));
}

bool dpm_dll_on(DpmMemoryType memory, uint32_t mclk_10khz, uint32_t misc5, uint32_t misc6, uint32_t misc7) {
  constexpr uint32_t kDllBit = 1u << 1;
  if (memory == DpmMemoryType::Ddr3) return (misc5 & kDllBit) != 0;
  const bool strobe = mclk_10khz <= kDpmStrobeThreshold;
  if (!strobe) return false;
  const uint32_t index = mclk_ratio_index(memory, true, mclk_10khz);
  return ((index >= ((misc7 >> 16) & 0xF) ? misc5 : misc6) & kDllBit) != 0;
}

bool calculate_at(uint32_t t, uint32_t h, uint32_t fh, uint32_t fl, uint32_t* th, uint32_t* tl) {
  if (!th || !tl) [[unlikely]] return false;
  if (fl == 0 || fh == 0 || fl > fh) [[unlikely]] return false;
  // 64-bit throughout (the drivers' 32-bit products wrap for clock ratios above about 9 at t = 5000: status file, open gaps).
  const uint64_t k = 100 * uint64_t{fh} / fl;
  const uint64_t t1 = uint64_t{t} * (k - 100);
  uint64_t a = (1000 * (100 * uint64_t{h} + t1)) / (10000 + t1 / 100);
  a = (a + 5) / 10;
  const uint64_t ah = (a * t + 5000) / 10000;
  // Neither happens for the pairs of 1.5 (h = 500, t <= 5000: a stays at most 10000); only other arguments reach them.
  if (ah > t || ah > a) [[unlikely]] return false;
  const uint64_t al = a - ah;
  *th = static_cast<uint32_t>(t - ah);
  *tl = static_cast<uint32_t>(t + al);
  return true;
}

AtResult pair_thresholds(uint32_t pair, uint32_t sclk_low, uint32_t sclk_high) {
  AtResult result;
  const uint32_t t = 1000 * (pair + 1);
  result.calculated = calculate_at(t, kAtHeight, sclk_high, sclk_low, &result.th, &result.tl);
  if (!result.calculated) {
    result.th = t - kAtFallbackOffset;
    result.tl = t + kAtFallbackOffset;
  }
  return result;
}

bool dpm_state_control(const StateControlInputs& in, ArrayView<LevelControl> out) {
  const uint64_t count = in.sclk_10khz.size();
  if (count == 0 || count > kDpmMaxLevels || out.size() < count) [[unlikely]] return false;
  const uint32_t top = in.sclk_10khz[count - 1];
  for (uint64_t i = 0; i < count; ++i) {
    LevelControl& level = out[i];
    level = LevelControl();
    level.arb_refresh_state = static_cast<uint8_t>(kDpmDriverArbBase + i);
    level.bsp = i + 1 == count ? in.psp : in.dsp;
    level.display_watermark = in.power_containment ? (in.sclk_10khz[i] >= top ? 1 : 0) : (i >= 2 ? 1 : 0);
  }
  out[0].flags = kLevelFlagDeepSleepBypass;
  out[0].at = 0;
  if (count == 1) {
    out[0].at = g6::kCgAt_CgR.place(kCgRMask) | g6::kCgAt_CgL.place(0);
    return true;
  }
  for (uint64_t i = 0; i + 1 < count; ++i) {
    const AtResult at = pair_thresholds(static_cast<uint32_t>(i), in.sclk_10khz[i], in.sclk_10khz[i + 1]);
    const uint32_t high_bsp = i + 2 == count ? in.pbsp : in.bsp;
    const uint64_t r = uint64_t{at.tl} * in.bsp / 20000;
    const uint64_t l = uint64_t{at.th} * high_bsp / 20000;
    out[i].at = (out[i].at & ~g6::kCgAt_CgR.mask()) | g6::kCgAt_CgR.place(static_cast<uint32_t>(r));
    out[i + 1].at = g6::kCgAt_CgR.place(kCgRMask) | g6::kCgAt_CgL.place(static_cast<uint32_t>(l));
  }
  return true;
}

bool dpm_refresh_rate(uint32_t sclk_10khz, uint32_t mc_arb_ramcfg, uint32_t mc_seq_misc0, uint8_t* rate) {
  if (!rate) [[unlikely]] return false;
  const uint32_t rows_code = (mc_arb_ramcfg >> 3) & 0x7;
  const uint64_t dram_rows = rows_code >= 4 ? 16384 : uint64_t{1} << (rows_code + 10);
  const uint64_t dram_refresh = uint64_t{1} << ((mc_seq_misc0 & 0x3) + 3);
  const uint64_t scaled = uint64_t{sclk_10khz} * 10 * dram_refresh / dram_rows;
  if (scaled < 32) [[unlikely]] return false;
  const uint64_t value = (scaled - 32) / 64;
  if (value > 0xFF) [[unlikely]] return false;
  *rate = static_cast<uint8_t>(value);
  return true;
}

bool spll_table_entry(const SclkParams& params, SpllTableEntry* out) {
  if (!out) [[unlikely]] return false;
  const uint32_t fb = (params.fbdiv & ~0x1FFFu) >> 1;
  const uint32_t clk_v = params.clk_v >> 6;
  if (!fits(fb, 25) || !fits(params.post_div, 7) || !fits(clk_v, 20) || !fits(params.clk_s, 12)) [[unlikely]] return false;
  out->freq = fb | (params.post_div << 25);
  out->ss = clk_v | (params.clk_s << 20);
  return true;
}

}  // namespace hardware::amd_si
