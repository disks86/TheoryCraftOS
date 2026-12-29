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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv770Dpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

namespace {

namespace r730 = rv730_pm;
namespace r740 = rv740_pm;

// Fields the register companion does not name. CG_MPLL_SPREAD_SPECTRUM (0x798) and CG_TCI_MPLL_SPREAD_SPECTRUM (0x634) are listed
// without fields: they are taken to have the layout of CG_SPLL_SPREAD_SPECTRUM (SSEN bit 0, CLKS 15:4) and its second register
// (CLKV 25:0); see the status file.
inline constexpr Field kMpllSsSsen{0, 1};
inline constexpr Field kMpllSsClks{4, 12};
inline constexpr Field kMpllSs2Clkv{0, 26};
inline constexpr uint32_t kDisallowOnDc = 0x4000;   // ATOM_PPLIB_DISALLOW_ON_DC (AtomBios.PowerPlay.md), non-clock caps

inline constexpr uint32_t kFbScale = 16384;           // 7.3 step 2
inline constexpr uint32_t kSclkMuxLevel = 2, kSclkMuxAcpi = 4, kMclkMuxAcpi = 1;
inline constexpr uint8_t kArbInitial = 0x0A, kArbLow = 0x0B;
inline constexpr uint8_t kSeqLowPower = 5, kSeqNormal = 6;
inline constexpr uint32_t kMrdckResetBits = 0x00FF0000;          // MRDCK*0/1_RESET, A to D (RV770, RV740)
inline constexpr uint32_t kMrdckResetSleepBits = 0x00FFFF00;     // MRDCK*_RESET and _SLEEP, A to H (RV730, RV710)
inline constexpr uint32_t kDllAcpi = 0xFF000000;                 // DLL_CNTL of the ACPI state: the eight MRDCK*_BYPASS bits
inline constexpr uint32_t kOdtThreshold = 30000;
inline constexpr uint8_t kOdtQsDc = 0x80;
inline constexpr uint32_t kGapVblank = 1, kGapIgnore = 3;
inline constexpr uint32_t kThermalSourceDigital = 2;
inline constexpr uint32_t kL0sInactivity = 3, kL1Inactivity = 4, kL1InactivityPllOff = 8;
inline constexpr uint32_t kMgcgLocal1Mask = 0xFFFFCFFF;
inline constexpr uint32_t kAllOnes = 0xFFFFFFFF;

constexpr bool fits(const Field& f, uint64_t value) { return value <= (f.mask() >> f.shift); }
constexpr uint32_t replace(uint32_t word, const Field& f, uint32_t value) { return (word & ~f.mask()) | f.place(value); }
constexpr uint32_t set_if(uint32_t word, const Field& f, bool on) { return on ? (word | f.mask()) : (word & ~f.mask()); }

AmdR600DpmStatus from_voltage(AmdR600Rv770VoltageStatus s) {
  switch (s) {
    case AmdR600Rv770VoltageStatus::Ok: return AmdR600DpmStatus::Ok;
    case AmdR600Rv770VoltageStatus::NotInTable: return AmdR600DpmStatus::VoltageNotInTable;
    case AmdR600Rv770VoltageStatus::TooManySteps: return AmdR600DpmStatus::FieldOverflow;
    case AmdR600Rv770VoltageStatus::NoRange:
    case AmdR600Rv770VoltageStatus::NoGpio: return AmdR600DpmStatus::NoVoltageGpio;
  }
  return AmdR600DpmStatus::NoVoltageGpio;
}

// The MPLL_AD / MPLL_DQ word of RV770 and RV740 with the five divider fields replaced.
uint32_t mpll_word(uint32_t saved, uint32_t clkr, uint32_t post, uint32_t clkf, uint32_t frac, uint32_t ibias) {
  uint32_t w = saved;
  w = replace(w, r7::kMpllAdFuncCntl_Clkr, clkr);
  w = replace(w, r7::kMpllAdFuncCntl_YclkPostDiv, post);
  w = replace(w, r7::kMpllAdFuncCntl_Clkf, clkf);
  w = replace(w, r7::kMpllAdFuncCntl_Clkfrac, frac);
  w = replace(w, r7::kMpllAdFuncCntl_Ibias, ibias);
  return w;
}

// The `_2` word: VCO_MODE from ATOM.
uint32_t mpll_word_2(uint32_t saved, bool vco_mode) { return set_if(saved, r7::kMpllAdFuncCntl_2_VcoMode, vco_mode); }

}  // namespace

bool rv770_form(const AmdR600Chip& chip, AmdR600Rv770Form* out) {
  switch (chip.family()) {
    case Family::RV770: *out = AmdR600Rv770Form::Rv770; return true;
    case Family::RV730:
    case Family::RV710: *out = AmdR600Rv770Form::Rv730; return true;
    case Family::RV740: *out = AmdR600Rv770Form::Rv740; return true;
    default: return false;
  }
}

void rv770_save_clocks(AmdR600Mmio& mmio, AmdR600Rv770Form form, AmdR600Rv770Saved* out) {
  *out = AmdR600Rv770Saved();
  AmdR600Rv770Saved& s = *out;
  s.spll_func_cntl = mmio.read(r7::kCgSpllFuncCntl);
  s.spll_func_cntl_2 = mmio.read(r7::kCgSpllFuncCntl_2);
  s.spll_func_cntl_3 = mmio.read(r7::kCgSpllFuncCntl_3);
  s.spll_ss = mmio.read(r7::kCgSpllSpreadSpectrum);
  s.spll_ss2 = mmio.read(r7::kCgSpllSpreadSpectrum_2);
  s.mclk_pwrmgt_cntl = mmio.read(r7::kMclkPwrmgtCntl);   // TCI_MCLK_PWRMGT_CNTL on RV730/RV710, the same offset
  s.dll_cntl = mmio.read(r7::kDllCntl);                  // TCI_DLL_CNTL likewise
  if (form == AmdR600Rv770Form::Rv730) {
    s.cg_mpll_func_cntl = mmio.read(r730::kCgMpllFuncCntl);
    s.cg_mpll_func_cntl_2 = mmio.read(r730::kCgMpllFuncCntl_2);
    s.cg_mpll_func_cntl_3 = mmio.read(r730::kCgMpllFuncCntl_3);
    s.cg_mpll_ss = mmio.read(r730::kCgTciMpllSpreadSpectrum);
    s.cg_mpll_ss2 = mmio.read(r730::kCgTciMpllSpreadSpectrum_2);
  } else {
    s.mpll_ad_func_cntl = mmio.read(r7::kMpllAdFuncCntl);
    s.mpll_ad_func_cntl_2 = mmio.read(r7::kMpllAdFuncCntl_2);
    s.mpll_dq_func_cntl = mmio.read(r7::kMpllDqFuncCntl);
    s.mpll_dq_func_cntl_2 = mmio.read(r7::kMpllDqFuncCntl_2);
    if (form == AmdR600Rv770Form::Rv740) {
      s.mpll_ss1 = mmio.read(r740::kMpllSs1);
      s.mpll_ss2 = mmio.read(r740::kMpllSs2);
    }
  }
  s.s0_vid_lower_smio = mmio.read(r7::kS0VidLowerSmioCntl);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.3

AmdR600DpmStatus rv770_sclk_value(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, uint32_t sclk,
                                  AmdR600SmcEngineClock* out) {
  *out = AmdR600SmcEngineClock();
  AmdR600EngineDividers d;
  if (!bios.engine_dividers(sclk, &d)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  if (facts.sclk_reference_10khz == 0) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  const bool rv740 = facts.form == AmdR600Rv770Form::Rv740;
  const uint64_t ref = uint64_t{d.ref_div} + 1;
  uint64_t post = 1;
  if (rv740) {
    post = (uint64_t{d.post_div_high} << 4) | d.post_div_low;   // ATOM's post divider byte as one value
    if (post == 0 || !fits(r740::kCgSpllFuncCntl_SpllPdivA, post)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  } else {
    if (!fits(r7::kCgSpllFuncCntl_SpllHilen, d.post_div_high) || !fits(r7::kCgSpllFuncCntl_SpllLolen, d.post_div_low)) [[unlikely]] {
      return AmdR600DpmStatus::FieldOverflow;
    }
    post = d.post_div_enabled ? 2 + uint64_t{d.post_div_high} + d.post_div_low : 1;
  }
  const uint64_t fb = uint64_t{sclk} * ref * post * kFbScale / facts.sclk_reference_10khz;
  if (!fits(r7::kCgSpllFuncCntl_SpllRefDiv, d.ref_div) || !fits(r7::kCgSpllFuncCntl_3_SpllFbDiv, fb)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }

  uint32_t func = saved.spll_func_cntl;
  func = replace(func, r7::kCgSpllFuncCntl_SpllRefDiv, d.ref_div);
  if (rv740) {
    func = replace(func, r740::kCgSpllFuncCntl_SpllPdivA, static_cast<uint32_t>(post));
  } else {
    func = set_if(func, r7::kCgSpllFuncCntl_SpllDiven, d.post_div_enabled);
    func = replace(func, r7::kCgSpllFuncCntl_SpllHilen, d.post_div_high);
    func = replace(func, r7::kCgSpllFuncCntl_SpllLolen, d.post_div_low);
  }
  out->spll_func_cntl = func;
  out->spll_func_cntl_2 = replace(saved.spll_func_cntl_2, r7::kCgSpllFuncCntl_2_SclkMuxSel, kSclkMuxLevel);
  out->spll_func_cntl_3 = replace(saved.spll_func_cntl_3, r7::kCgSpllFuncCntl_3_SpllFbDiv, static_cast<uint32_t>(fb)) |
                          r7::kCgSpllFuncCntl_3_SpllDithen.mask();
  out->spll_spread_spectrum = saved.spll_ss;
  out->spll_spread_spectrum_2 = saved.spll_ss2;

  // Step 6: spread spectrum when ATOM has an internal engine entry for the VCO.
  AmdR600SpreadSpectrum ss;
  const uint64_t vco = uint64_t{sclk} * post;
  if (facts.sclk_ss && vco <= UINT32_MAX && bios.internal_ss(AmdR600SsClock::Engine, static_cast<uint32_t>(vco), &ss) && ss.rate != 0) {
    const uint64_t clk_s = uint64_t{facts.sclk_reference_10khz} * 5 / (ref * ss.rate);
    if (clk_s != 0) {
      const uint64_t clk_v = (rv740 ? 4u : 1u) * uint64_t{ss.percentage} * fb / (clk_s * 10000);
      if (!fits(r7::kCgSpllSpreadSpectrum_Clks, clk_s) || !fits(r7::kCgSpllSpreadSpectrum_2_Clkv, clk_v)) [[unlikely]] {
        return AmdR600DpmStatus::FieldOverflow;
      }
      out->spll_spread_spectrum = replace(saved.spll_ss, r7::kCgSpllSpreadSpectrum_Clks, static_cast<uint32_t>(clk_s)) |
                                  r7::kCgSpllSpreadSpectrum_Ssen.mask();
      out->spll_spread_spectrum_2 = replace(saved.spll_ss2, r7::kCgSpllSpreadSpectrum_2_Clkv, static_cast<uint32_t>(clk_v));
    }
  }
  out->sclk_value = sclk;
  return AmdR600DpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.4

uint32_t rv770_ibias(uint32_t clkf) {
  // A short ordered table: the bias current of the first row whose upper bound the feedback divider does not exceed.
  constexpr uint32_t kBound[5] = {0x10, 0x19, 0x21, 0x27, 0x31};
  constexpr uint32_t kBias[6] = {0x4B, 0x5B, 0x2B, 0x6C, 0x9D, 0xC6};
  uint32_t row = 0;
  for (uint32_t bound : kBound) row += clkf > bound;
  return kBias[row];
}

bool rv770_yclk_post_div(uint32_t post_div, uint32_t* code) {
  *code = 0;
  if (post_div == 0 || post_div > 16 || (post_div & (post_div - 1)) != 0) [[unlikely]] return false;
  *code = static_cast<uint32_t>(__builtin_ctz(post_div));
  return true;
}

bool rv770_clkr(uint32_t ref_div, uint32_t* code) {
  constexpr uint32_t kCodes[6] = {0, 0, 16, 17, 20, 21};
  *code = 0;
  if (ref_div < 1 || ref_div > 5) [[unlikely]] return false;
  *code = kCodes[ref_div];
  return true;
}

bool rv740_decode_clkr(uint32_t clkr, uint32_t* ref_div) {
  *ref_div = 0;
  if (clkr == 0) {
    *ref_div = 1;
    return true;
  }
  constexpr uint32_t kDecoded[6] = {2, 3, 2, 3, 4, 5};   // 16 to 21
  if (clkr < 16 || clkr > 21) [[unlikely]] return false;
  *ref_div = kDecoded[clkr - 16];
  return true;
}

uint32_t rv740_dll_speed(uint32_t mclk, bool gddr5) {
  const uint64_t rate = uint64_t{mclk} * (gddr5 ? 4 : 2) / 1000;
  if (rate == 0 || rate >= 320) return 0x0F;
  // Upper bounds of the rows 0x00 to 0x0F (each row covers bound[code - 1] < rate <= bound[code]).
  constexpr uint32_t kUpper[16] = {42, 60, 65, 70, 78, 85, 95, 110, 120, 140, 160, 180, 200, 240, 270, 320};
  uint32_t code = 0;
  for (uint32_t bound : kUpper) code += rate > bound;
  return code;
}

uint8_t rv740_strobe_mode(uint32_t mclk) {
  if (mclk > kRv740StrobeThreshold) return 0;
  const uint32_t ratio = (mclk < 10000 || mclk > 47500) ? 0 : (mclk - 10000) / 2500;
  return static_cast<uint8_t>(ratio | kRv740StrobeEnable);
}

uint8_t rv740_mc_flags(uint32_t mclk, bool initial) {
  const bool edc = initial ? mclk >= kRv740EdcThreshold : mclk > kRv740EdcThreshold;
  return edc ? static_cast<uint8_t>(kRv740EdcRead | kRv740EdcWrite) : 0;
}

namespace {

AmdR600DpmStatus mclk_rv770(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, uint32_t mclk,
                            AmdR600SmcMclk770* out) {
  AmdR600MemoryDividers d;
  if (!bios.memory_dividers(mclk, &d)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  uint32_t clkr = 0, post = 0;
  if (!rv770_clkr(d.ref_div, &clkr) || !rv770_yclk_post_div(d.post_div, &post)) [[unlikely]] return AmdR600DpmStatus::BadDividers;
  if (facts.mclk_reference_10khz == 0) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
  // Step 2: the fractional feedback divider in eighths.
  const uint64_t fy = uint64_t{mclk} * (facts.gddr5 ? 8 : 4) / 2;
  const uint64_t fb8 = 8 * fy * d.ref_div * d.post_div / facts.mclk_reference_10khz;
  const uint64_t clkf = fb8 / 8, frac = fb8 % 8;
  // YCLK_POST_DIV is two bits wide: the code 4 of post divider 16 does not fit (status file).
  if (!fits(r7::kMpllAdFuncCntl_Clkf, clkf) || !fits(r7::kMpllAdFuncCntl_YclkPostDiv, post)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  const uint32_t ibias = rv770_ibias(static_cast<uint32_t>(clkf));
  out->mpll_ad_func_cntl = mpll_word(saved.mpll_ad_func_cntl, clkr, post, static_cast<uint32_t>(clkf), static_cast<uint32_t>(frac), ibias);
  out->mpll_ad_func_cntl_2 = mpll_word_2(saved.mpll_ad_func_cntl_2, d.vco_mode);
  out->mpll_dq_func_cntl = saved.mpll_dq_func_cntl;
  out->mpll_dq_func_cntl_2 = saved.mpll_dq_func_cntl_2;
  if (facts.gddr5) {
    out->mpll_dq_func_cntl = mpll_word(saved.mpll_dq_func_cntl, clkr, post, static_cast<uint32_t>(clkf), static_cast<uint32_t>(frac), ibias);
    out->mpll_dq_func_cntl_2 = mpll_word_2(saved.mpll_dq_func_cntl_2, d.vco_mode);
  }
  out->mclk_pwrmgt_cntl = saved.mclk_pwrmgt_cntl;
  out->dll_cntl = saved.dll_cntl;
  out->mpll_ss = 0;
  out->mpll_ss2 = 0;
  out->mclk_value = mclk;
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus mclk_rv740(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, uint32_t mclk,
                            AmdR600SmcLevel* level) {
  AmdR600SmcMclk770& out = level->mclk770;
  AmdR600MemoryDividers d;
  if (!bios.memory_dividers(mclk, &d)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  if (!fits(r7::kMpllAdFuncCntl_Clkr, d.ref_div) || !fits(r7::kMpllAdFuncCntl_YclkPostDiv, d.post_div) ||
      !fits(r7::kMpllAdFuncCntl_Clkf, d.fb_div) || !fits(r7::kMpllAdFuncCntl_Clkfrac, d.fb_div_frac)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  const uint32_t ibias = rv770_ibias(d.fb_div);
  out.mpll_ad_func_cntl = mpll_word(saved.mpll_ad_func_cntl, d.ref_div, d.post_div, d.fb_div, d.fb_div_frac, ibias);
  out.mpll_ad_func_cntl_2 = mpll_word_2(saved.mpll_ad_func_cntl_2, d.vco_mode);
  out.mpll_dq_func_cntl = saved.mpll_dq_func_cntl;
  out.mpll_dq_func_cntl_2 = saved.mpll_dq_func_cntl_2;
  if (facts.gddr5) {
    out.mpll_dq_func_cntl = mpll_word(saved.mpll_dq_func_cntl, d.ref_div, d.post_div, d.fb_div, d.fb_div_frac, ibias);
    out.mpll_dq_func_cntl_2 = mpll_word_2(saved.mpll_dq_func_cntl_2, d.vco_mode);
  }
  out.mpll_ss = saved.mpll_ss1;
  out.mpll_ss2 = saved.mpll_ss2;
  // Step 2: spread spectrum.
  AmdR600SpreadSpectrum ss;
  const uint64_t vco = uint64_t{mclk} * d.post_div;
  if (facts.mclk_ss && vco <= UINT32_MAX && bios.internal_ss(AmdR600SsClock::Memory, static_cast<uint32_t>(vco), &ss) && ss.rate != 0) {
    uint32_t ref = 0;
    if (!rv740_decode_clkr(d.ref_div, &ref)) [[unlikely]] return AmdR600DpmStatus::BadDividers;
    const uint64_t clks = uint64_t{facts.mclk_reference_10khz} * 5 / (uint64_t{ref} * ss.rate);
    if (clks != 0) {
      // The evident intent of section 8: the fraction (in eighths) is part of the divider.
      const uint64_t clkv = uint64_t{0x40000} * ss.percentage * (uint64_t{d.fb_div} * 8 + d.fb_div_frac) / (8 * clks * 10000);
      if (!fits(r740::kMpllSs1_Clkv, clkv) || !fits(r740::kMpllSs2_Clks, clks)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
      out.mpll_ss = replace(saved.mpll_ss1, r740::kMpllSs1_Clkv, static_cast<uint32_t>(clkv));
      out.mpll_ss2 = replace(saved.mpll_ss2, r740::kMpllSs2_Clks, static_cast<uint32_t>(clks));
    }
  }
  // Step 3.
  out.mclk_pwrmgt_cntl = replace(saved.mclk_pwrmgt_cntl, r740::kMclkPwrmgtCntl_DllSpeed, rv740_dll_speed(mclk, facts.gddr5));
  out.dll_cntl = saved.dll_cntl;
  out.mclk_value = mclk;
  // Step 4.
  if (facts.gddr5) {
    level->strobe_mode = rv740_strobe_mode(mclk);
    level->mc_flags = rv740_mc_flags(mclk, false);
  }
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus mclk_rv730(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, uint32_t mclk,
                            AmdR600SmcMclk730* out) {
  AmdR600MemoryDividers d;
  if (!bios.memory_dividers(mclk, &d)) [[unlikely]] return AmdR600DpmStatus::NoDividers;
  const uint32_t high = d.post_div >> 4, low = d.post_div & 0xF;
  if (!fits(r730::kCgMpllFuncCntl_MpllRefDiv, d.ref_div) || !fits(r730::kCgMpllFuncCntl_MpllHilen, high) ||
      !fits(r730::kCgMpllFuncCntl_3_MpllFbDiv, d.fb_div)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  const uint64_t ref = uint64_t{d.ref_div} + 1;
  const uint64_t post = d.post_div_enabled ? 2 + uint64_t{high} + low : 1;
  uint32_t func = saved.cg_mpll_func_cntl;
  func = set_if(func, r730::kCgMpllFuncCntl_MpllDiven, d.post_div_enabled);
  func = replace(func, r730::kCgMpllFuncCntl_MpllRefDiv, d.ref_div);
  func = replace(func, r730::kCgMpllFuncCntl_MpllHilen, high);
  func = replace(func, r730::kCgMpllFuncCntl_MpllLolen, low);
  out->mpll_func_cntl = func;
  out->mpll_func_cntl_2 = saved.cg_mpll_func_cntl_2;
  out->mpll_func_cntl_3 = set_if(replace(saved.cg_mpll_func_cntl_3, r730::kCgMpllFuncCntl_3_MpllFbDiv, d.fb_div), r730::kCgMpllFuncCntl_3_MpllDithen,
                                 d.dithering);
  out->mpll_ss = saved.cg_mpll_ss;
  out->mpll_ss2 = saved.cg_mpll_ss2;
  AmdR600SpreadSpectrum ss;
  const uint64_t vco = uint64_t{mclk} * post;
  if (facts.mclk_ss && vco <= UINT32_MAX && bios.internal_ss(AmdR600SsClock::Memory, static_cast<uint32_t>(vco), &ss) && ss.rate != 0) {
    const uint64_t clk_s = uint64_t{facts.mclk_reference_10khz} * 5 / (ref * ss.rate);
    if (clk_s != 0) {
      const uint64_t clk_v = uint64_t{ss.percentage} * d.fb_div / (clk_s * 10000);
      if (!fits(kMpllSsClks, clk_s) || !fits(kMpllSs2Clkv, clk_v)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
      // CLK_S and SSEN in the first register; CLK_V in the second (the evident intent of section 8).
      out->mpll_ss = replace(saved.cg_mpll_ss, kMpllSsClks, static_cast<uint32_t>(clk_s)) | kMpllSsSsen.mask();
      out->mpll_ss2 = replace(saved.cg_mpll_ss2, kMpllSs2Clkv, static_cast<uint32_t>(clk_v));
    }
  }
  out->mclk_pwrmgt_cntl = saved.mclk_pwrmgt_cntl;
  out->dll_cntl = saved.dll_cntl;
  out->mclk_value = mclk;
  return AmdR600DpmStatus::Ok;
}

}  // namespace

AmdR600DpmStatus rv770_mclk_value(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, uint32_t mclk,
                                  AmdR600SmcLevel* level) {
  level->mclk770 = AmdR600SmcMclk770();
  level->mclk730 = AmdR600SmcMclk730();
  level->strobe_mode = 0;
  level->mc_flags = 0;
  switch (facts.form) {
    case AmdR600Rv770Form::Rv770: return mclk_rv770(bios, facts, saved, mclk, &level->mclk770);
    case AmdR600Rv770Form::Rv740: return mclk_rv740(bios, facts, saved, mclk, level);
    case AmdR600Rv770Form::Rv730: return mclk_rv730(bios, facts, saved, mclk, &level->mclk730);
  }
  return AmdR600DpmStatus::WrongEngine;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.5, 7.6

uint32_t rv770_level_at(const AmdR600ActivityThresholds& thresholds, uint32_t level, const AmdR600Rv770Facts& facts) {
  const uint32_t i = level < 3 ? level : 2;
  const uint32_t bsp = i < 2 ? facts.bsp.bsp : facts.bsp_high.bsp;
  return r7::kCgAt_CgR.place(dpm_threshold_units(static_cast<uint32_t>(thresholds.rp[i]), bsp)) |
         r7::kCgAt_CgL.place(dpm_threshold_units(static_cast<uint32_t>(thresholds.lp[i]), bsp));
}

AmdR600DpmStatus rv770_fill_state(IAmdR600DpmBios& bios, const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved,
                                  const AmdR600Rv770Voltages& voltages, const AmdR600PowerState& state, AmdR600SmcSwState* out) {
  *out = AmdR600SmcSwState();
  for (const AmdR600PowerLevel& l : state.levels) {
    if (l.sclk == 0 || l.mclk == 0) [[unlikely]] return AmdR600DpmStatus::BadState;
  }
  const AmdR600ActivityThresholds thresholds = rv770_activity_thresholds(state.levels[0].sclk, state.levels[1].sclk, state.levels[2].sclk);
  AmdR600SmcSwState s;
  s.flags = (state.caps & kDisallowOnDc) != 0 ? 0 : smc_table::kSwStateDc;
  for (uint32_t i = 0; i < kDpmLevels; ++i) {
    const AmdR600PowerLevel& l = state.levels[i];
    AmdR600SmcLevel& level = s.levels[i];
    const bool gen2 = (l.flags & dpm_flags::kPcieGen2) != 0;
    level.gen2_pcie = static_cast<uint8_t>(facts.pcie_gen2 && gen2);
    level.gen2_xsp = static_cast<uint8_t>(gen2);
    level.backbias = static_cast<uint8_t>((l.flags & dpm_flags::kBackBias) != 0);
    level.display_watermark = static_cast<uint8_t>(i == 2);
    if (const AmdR600DpmStatus st = rv770_sclk_value(bios, facts, saved, l.sclk, &level.sclk); st != AmdR600DpmStatus::Ok) [[unlikely]] {
      return st;
    }
    if (const AmdR600DpmStatus st = rv770_mclk_value(bios, facts, saved, l.mclk, &level); st != AmdR600DpmStatus::Ok) [[unlikely]] return st;
    if (const AmdR600DpmStatus st = from_voltage(voltages.vddc(l.vddc, &level.vddc)); st != AmdR600DpmStatus::Ok) [[unlikely]] return st;
    level.mvdd = voltages.mvdd(l.mclk);
    level.arb_value = static_cast<uint8_t>(kArbLow + i);
    level.seq_value = (l.flags & dpm_flags::kLowPower) != 0 ? kSeqLowPower : kSeqNormal;
    level.b_sp = (i < 2 ? facts.bsp : facts.bsp_high).register_value();
    level.a_t = rv770_level_at(thresholds, i, facts);
  }
  *out = s;
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus rv770_initial_state(const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, const AmdR600Rv770Voltages& voltages,
                                     const AmdR600PowerState& boot, AmdR600SmcSwState* out) {
  *out = AmdR600SmcSwState();
  const AmdR600PowerLevel& low = boot.levels[0];
  AmdR600SmcLevel level;
  level.sclk.spll_func_cntl = saved.spll_func_cntl;
  level.sclk.spll_func_cntl_2 = saved.spll_func_cntl_2;
  level.sclk.spll_func_cntl_3 = saved.spll_func_cntl_3;
  level.sclk.spll_spread_spectrum = saved.spll_ss;
  level.sclk.spll_spread_spectrum_2 = saved.spll_ss2;
  level.sclk.sclk_value = low.sclk;
  if (facts.form == AmdR600Rv770Form::Rv730) {
    AmdR600SmcMclk730& m = level.mclk730;
    m.mpll_func_cntl = saved.cg_mpll_func_cntl;
    m.mpll_func_cntl_2 = saved.cg_mpll_func_cntl_2;
    m.mpll_func_cntl_3 = saved.cg_mpll_func_cntl_3;
    m.mpll_ss = saved.cg_mpll_ss;
    m.mpll_ss2 = saved.cg_mpll_ss2;
    m.mclk_pwrmgt_cntl = saved.mclk_pwrmgt_cntl;
    m.dll_cntl = saved.dll_cntl;
    m.mclk_value = low.mclk;
  } else {
    AmdR600SmcMclk770& m = level.mclk770;
    m.mpll_ad_func_cntl = saved.mpll_ad_func_cntl;
    m.mpll_ad_func_cntl_2 = saved.mpll_ad_func_cntl_2;
    m.mpll_dq_func_cntl = saved.mpll_dq_func_cntl;
    m.mpll_dq_func_cntl_2 = saved.mpll_dq_func_cntl_2;
    m.mpll_ss = saved.mpll_ss1;   // 0 on RV770, which keeps no MPLL_SS registers
    m.mpll_ss2 = saved.mpll_ss2;
    m.mclk_pwrmgt_cntl = saved.mclk_pwrmgt_cntl;
    m.dll_cntl = saved.dll_cntl;
    m.mclk_value = low.mclk;
  }
  level.arb_value = kArbInitial;
  level.seq_value = (low.flags & dpm_flags::kLowPower) != 0 ? kSeqLowPower : kSeqNormal;
  if (const AmdR600DpmStatus st = from_voltage(voltages.vddc(low.vddc, &level.vddc)); st != AmdR600DpmStatus::Ok) [[unlikely]] return st;
  level.mvdd = voltages.initial_mvdd(saved.s0_vid_lower_smio);
  level.a_t = r7::kCgAt_CgR.place(0xFFFF) | r7::kCgAt_CgL.place(0);
  level.b_sp = facts.bsp.register_value();
  level.gen2_pcie = static_cast<uint8_t>(facts.booted_gen2);
  level.gen2_xsp = static_cast<uint8_t>((low.flags & dpm_flags::kPcieGen2) != 0);
  if (facts.form == AmdR600Rv770Form::Rv740 && facts.gddr5) {
    level.strobe_mode = rv740_strobe_mode(low.mclk);
    level.mc_flags = rv740_mc_flags(low.mclk, true);
  }
  for (AmdR600SmcLevel& l : out->levels) l = level;
  out->flags = smc_table::kSwStateDc;
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus rv770_acpi_state(const AmdR600Rv770Facts& facts, const AmdR600Rv770Saved& saved, const AmdR600Rv770Voltages& voltages,
                                  const AmdR600PowerTable& table, const AmdR600SmcSwState& initial, AmdR600SmcSwState* out) {
  AmdR600SmcSwState s = initial;
  s.flags = static_cast<uint8_t>(s.flags & ~smc_table::kSwStateDc);
  AmdR600SmcLevel& level = s.levels[0];
  if (table.has_acpi()) {
    if (const AmdR600DpmStatus st = from_voltage(voltages.vddc(table.acpi_vddc(), &level.vddc)); st != AmdR600DpmStatus::Ok) [[unlikely]] {
      return st;
    }
    level.gen2_pcie = static_cast<uint8_t>(facts.pcie_gen2 && table.acpi_pcie_gen2());
    level.gen2_xsp = static_cast<uint8_t>(table.acpi_pcie_gen2());
  } else {
    if (const AmdR600DpmStatus st = from_voltage(voltages.vddc(table.min_vddc_in_table(), &level.vddc)); st != AmdR600DpmStatus::Ok)
        [[unlikely]] {
      return st;
    }
    level.gen2_pcie = 0;
  }
  const uint32_t spll_mux = replace(saved.spll_func_cntl_2, r7::kCgSpllFuncCntl_2_SclkMuxSel, kSclkMuxAcpi);
  if (facts.form == AmdR600Rv770Form::Rv730) {
    AmdR600SmcMclk730& m = level.mclk730;
    m.mpll_func_cntl = (saved.cg_mpll_func_cntl | r730::kCgMpllFuncCntl_MpllReset.mask() | r730::kCgMpllFuncCntl_MpllBypassEn.mask()) &
                       ~r730::kCgMpllFuncCntl_MpllSleep.mask();
    m.mpll_func_cntl_2 = replace(saved.cg_mpll_func_cntl_2, r730::kCgMpllFuncCntl_2_MclkMuxSel, kMclkMuxAcpi);
    m.mclk_pwrmgt_cntl = kMrdckResetSleepBits;
    m.dll_cntl = kDllAcpi;
    m.mclk_value = 0;
    level.sclk.spll_func_cntl = (saved.spll_func_cntl | r7::kCgSpllFuncCntl_SpllReset.mask() | r7::kCgSpllFuncCntl_SpllBypassEn.mask()) &
                                ~r7::kCgSpllFuncCntl_SpllSleep.mask();
  } else {
    const bool rv740 = facts.form == AmdR600Rv770Form::Rv740;
    AmdR600SmcMclk770& m = level.mclk770;
    const uint32_t power_up = r7::kMpllAdFuncCntl_2_BiasGenPdnb.mask() | r7::kMpllAdFuncCntl_2_ResetEn.mask();
    m.mpll_ad_func_cntl_2 = saved.mpll_ad_func_cntl_2 | power_up;
    m.mpll_dq_func_cntl_2 = saved.mpll_dq_func_cntl_2 | power_up | (rv740 ? r7::kMpllAdFuncCntl_2_Bypass.mask() : 0u);
    m.mclk_pwrmgt_cntl = (rv740 ? saved.mclk_pwrmgt_cntl : 0u) | kMrdckResetBits;
    m.dll_cntl = (rv740 ? saved.dll_cntl : 0u) | kDllAcpi;
    m.mclk_value = 0;
    level.sclk.spll_func_cntl = saved.spll_func_cntl | r7::kCgSpllFuncCntl_SpllReset.mask() | r7::kCgSpllFuncCntl_SpllSleep.mask() |
                                r7::kCgSpllFuncCntl_SpllBypassEn.mask();
  }
  level.sclk.spll_func_cntl_2 = spll_mux;
  level.sclk.sclk_value = 0;
  // MVDD for memory clock 0, then levels 1 and 2 copy level 0 (RV740 too: section 8, the evident intent).
  level.mvdd = voltages.mvdd(0);
  s.levels[1] = level;
  s.levels[2] = level;
  *out = s;
  return AmdR600DpmStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 7.7

uint32_t rv770_refresh_value(uint32_t sclk, uint32_t ramcfg, uint32_t mc_seq_misc0) {
  const uint32_t rows_log2 = r7::kMcArbRamcfg_NoofrowsMask.take(ramcfg) + 10;
  const uint32_t rate_log2 = (mc_seq_misc0 & 3) + 3;
  const uint64_t per_row = ((uint64_t{sclk} * 10) << rate_log2) >> rows_log2;
  // As for RV6xx (AmdR600DpmMath): below the offset 0, above the 8-bit field saturated.
  if (per_row < 32) return 0;
  const uint64_t value = (per_row - 32) / 64;
  return value > 0xFF ? 0xFF : static_cast<uint32_t>(value);
}

bool rv770_memory_timing(uint32_t boot_sclk, const uint32_t (&sclk)[3], uint32_t ramcfg, uint32_t mc_seq_misc0, AmdR600Rv770MemoryTiming* out) {
  *out = AmdR600Rv770MemoryTiming();
  if (boot_sclk == 0 || sclk[0] == 0 || sclk[1] == 0 || sclk[2] == 0) [[unlikely]] return false;
  const uint64_t limit = uint64_t{sclk[0]} * 0xFF / 0x40;
  const uint32_t high = sclk[2] < limit ? sclk[2] : static_cast<uint32_t>(limit);
  const uint32_t clocks[4] = {boot_sclk, sclk[0], sclk[1], sclk[2]};
  const Field sqm[4] = {r7::kMcArbSqmRatio_State0, r7::kMcArbSqmRatio_State1, r7::kMcArbSqmRatio_State2, r7::kMcArbSqmRatio_State3};
  const Field rfsh[4] = {r7::kMcArbRfshRate_Powermode0, r7::kMcArbRfshRate_Powermode1, r7::kMcArbRfshRate_Powermode2,
                         r7::kMcArbRfshRate_Powermode3};
  uint32_t ratio = 0, refresh = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t r = uint64_t{64} * high / clocks[i];
    if (!fits(sqm[i], r)) [[unlikely]] return false;
    ratio |= sqm[i].place(static_cast<uint32_t>(r));
    refresh |= rfsh[i].place(rv770_refresh_value(clocks[i], ramcfg, mc_seq_misc0));
  }
  out->high_clock = high;
  out->sqm_ratio = ratio;
  out->refresh_rate = refresh;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The sequences.

AmdR600DpmStatus AmdR600Rv770Dpm::init() {
  initialised_ = false;
  running_ = false;
  const AmdR600Chip& chip = mmio_.chip();
  AmdR600Rv770Form form = AmdR600Rv770Form::Rv770;
  if (!rv770_form(chip, &form) || table_.engine() != AmdR600DpmEngine::Rv770 || table_.count() == 0 || !tables_.present()) [[unlikely]] {
    return AmdR600DpmStatus::WrongEngine;
  }
  if (config_.xclk_10khz == 0 || config_.sclk_reference_10khz == 0 || config_.mclk_reference_10khz == 0) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  for (const AmdR600PowerLevel& l : table_.boot_state().levels) {
    if (l.sclk == 0 || l.mclk == 0) [[unlikely]] return AmdR600DpmStatus::BadState;
  }
  facts_ = AmdR600Rv770Facts();
  facts_.form = form;
  facts_.sclk_reference_10khz = config_.sclk_reference_10khz;
  facts_.mclk_reference_10khz = config_.mclk_reference_10khz;
  if (!dpm_period(dpm_default::kRv770Asi, config_.xclk_10khz, &facts_.bsp) ||
      !dpm_period(dpm_default::kRv770Hasi, config_.xclk_10khz, &facts_.bsp_high)) [[unlikely]] {
    return AmdR600DpmStatus::FieldOverflow;
  }
  // Driver defaults: the reference divider (5.1, the evident intent of section 8), voltage and MVDD control, spread spectrum.
  AmdR600EngineDividers engine;
  ref_div_ = bios_.engine_dividers(0, &engine) ? engine.ref_div + 1 : dpm_default::kReferenceDivider;
  voltage_control_ = bios_.voltage_is_gpio(AmdR600VoltageType::Vddc);
  mvdd_requested_ = bios_.voltage_is_gpio(AmdR600VoltageType::Mvddc);
  AmdR600SpreadSpectrum ss;
  facts_.sclk_ss = bios_.internal_ss(AmdR600SsClock::Engine, 0, &ss);
  facts_.mclk_ss = bios_.internal_ss(AmdR600SsClock::Memory, 0, &ss);
  backbias_ = table_.has_cap(dpm_caps::kBackBias);
  thermal_protection_ = config_.sensor != AmdR600Rv770Sensor::None;
  // Steps 1 and 2.
  rv770_save_clocks(mmio_, form, &saved_);
  // Step 3.
  facts_.gddr5 = (mmio_.read(r7::kMcSeqMisc0) >> 28) == r7::kMcSeqMisc0_McSeqMisc0Gddr5Value;
  // Step 4: the module type (also the MVDD rule of 7.2); a BIOS without an answer leaves it unknown, so neither rule applies.
  const uint8_t module = static_cast<uint8_t>((mmio_.read(r7::kBiosScratch_4) >> 16) & 0xFF);
  if (!bios_.memory_module_type(module, &memory_type_)) memory_type_ = AmdR600MemoryType::Unknown;
  odt_threshold_ = config_.odt_switching && form == AmdR600Rv770Form::Rv730 &&
                           (memory_type_ == AmdR600MemoryType::Ddr2 || memory_type_ == AmdR600MemoryType::Ddr3)
                       ? kOdtThreshold
                       : 0;
  // Step 5.
  if (chip.pcie()) {
    const uint32_t speed = mmio_.pcie_port_read(r7::kPcieLcSpeedCntl);
    facts_.pcie_gen2 = r7::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.take(speed) != 0 && r7::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.take(speed) != 0;
    facts_.booted_gen2 = facts_.pcie_gen2 && r7::kPcieLcSpeedCntl_LcCurrentDataRate.take(speed) != 0;
  }
  current_ = table_.boot_state();
  forced_ = AmdR600ForcedLevel::Auto;
  logged_failures_ = 0;
  initialised_ = true;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv770Dpm::setup_asic() {
  mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_StaticPmEn.mask());   // ACPI power management
  if (!config_.aspm || !mmio_.chip().pcie()) return;
  if (table_.has_cap(dpm_caps::kAspmL0s)) {
    (void)mmio_.pcie_port_update(r7::kPcieLcCntl, r7::kPcieLcCntl_LcL0sInactivity.mask(), r7::kPcieLcCntl_LcL0sInactivity.place(kL0sInactivity));
  }
  if (table_.has_cap(dpm_caps::kAspmL1)) {
    (void)mmio_.pcie_port_update(r7::kPcieLcCntl,
                                 r7::kPcieLcCntl_LcL1Inactivity.mask() | r7::kPcieLcCntl_LcPmiToL1Dis.mask() | r7::kPcieLcCntl_LcAspmToL1Dis.mask(),
                                 r7::kPcieLcCntl_LcL1Inactivity.place(kL1Inactivity));
  }
  if (table_.has_cap(dpm_caps::kTurnOffPllAspmL1)) {
    (void)mmio_.pcie_port_update(r7::kPcieLcCntl, r7::kPcieLcCntl_LcL1Inactivity.mask(), r7::kPcieLcCntl_LcL1Inactivity.place(kL1InactivityPllOff));
    const uint32_t set = r7::kPciePCntl_PPllPwrdnInL1l23.mask() | r7::kPciePCntl_PAllowPrxFrontendShutoff.mask();
    const uint32_t clear = r7::kPciePCntl_PPllBufPdnb.mask() | r7::kPciePCntl_PPllPdnb.mask();
    (void)mmio_.radeon().indexed_update(amd_radeon::IndexSpace::Pcie, r7::kPciePCntl, set | clear, set);
  }
}

AmdR600DpmStatus AmdR600Rv770Dpm::send(AmdR600SmcMessage message) {
  last_smc_ = smc_.send(message, config_.timeout_us);
  return last_smc_ == AmdR600SmcStatus::Ok ? AmdR600DpmStatus::Ok : AmdR600DpmStatus::SmcFailed;
}

void AmdR600Rv770Dpm::bif_dynamic_gen2(bool on) {
  const uint32_t v = mmio_.pcie_port_read(r7::kPcieLcSpeedCntl);
  const bool other = r7::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.take(v) != 0 || r7::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.take(v) != 0;
  uint32_t w = v;
  if (on) {
    w = replace(w, r7::kPcieLcSpeedCntl_LcHwVoltageIfControl, 1) | r7::kPcieLcSpeedCntl_LcGen2EnStrap.mask();
  } else if (!facts_.booted_gen2) {
    w &= ~(r7::kPcieLcSpeedCntl_LcHwVoltageIfControl.mask() | r7::kPcieLcSpeedCntl_LcGen2EnStrap.mask());
  }
  if (other) mmio_.pcie_port_write(r7::kPcieLcSpeedCntl, w);
}

void AmdR600Rv770Dpm::odt_values(bool dc) {
  const uint32_t dq = dc ? odt_dq_dc_ : odt_dq_ac_, qs = dc ? odt_qs_dc_ : odt_qs_ac_;
  (void)mmio_.update(r730::kMc4IoDqPadCntlD0I0, 0xFF, dq);
  (void)mmio_.update(r730::kMc4IoDqPadCntlD0I1, 0xFF, dq);
  (void)mmio_.update(r730::kMc4IoQsPadCntlD0I0, 0xFF, qs);
  (void)mmio_.update(r730::kMc4IoQsPadCntlD0I1, 0xFF, qs);
}

void AmdR600Rv770Dpm::start_dpm() {
  mmio_.clear_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
  mmio_.clear_bits(r7::kMclkPwrmgtCntl, r7::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());   // TCI_MCLK_PWRMGT_CNTL bit 5 on RV730/RV710
  mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
}

void AmdR600Rv770Dpm::stop_dpm() {
  mmio_.clear_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_GlobalPwrmgtEn.mask());
  mmio_.set_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_SclkPwrmgtOff.mask());
  mmio_.set_bits(r7::kMclkPwrmgtCntl, r7::kMclkPwrmgtCntl_MpllPwrmgtOff.mask());
}

void AmdR600Rv770Dpm::thermal_source() {
  if (!thermal_protection_) {
    mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_ThermalProtectionDis.mask());
    return;
  }
  (void)mmio_.update(r7::kCgThermalCtrl, r7::kCgThermalCtrl_DpmEventSrc.mask(), r7::kCgThermalCtrl_DpmEventSrc.place(kThermalSourceDigital));
  mmio_.clear_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_ThermalProtectionDis.mask());
}

void AmdR600Rv770Dpm::gfx_clock_gating(bool on) {
  if (on) {
    mmio_.set_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_DynGfxClkOffEn.mask());
    return;
  }
  mmio_.clear_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_DynGfxClkOffEn.mask());
  mmio_.set_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_GfxClkForceOn.mask());
  mmio_.clear_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_GfxClkForceOn.mask());
  mmio_.posting_read(r7::kGbTilingConfig);
}

void AmdR600Rv770Dpm::mg_clock_gating(bool on) {
  if (on) {
    const bool rv770 = facts_.form == AmdR600Rv770Form::Rv770;
    mmio_.write(r7::kCgCgttLocal_0, rv770 ? dpm_default::kRv770MgcgttLocal0 : dpm_default::kRv7xxMgcgttLocal0);
    mmio_.write(r7::kCgCgttLocal_1, dpm_default::kRv770MgcgttLocal1 & kMgcgLocal1Mask);
    mmio_.write(r7::kCgtsSmCtrlReg, dpm_default::kRv770MgcgCgtsSmCtrl);
    return;
  }
  mmio_.write(r7::kCgCgttLocal_0, kAllOnes);
  mmio_.write(r7::kCgCgttLocal_1, kMgcgLocal1Mask);
}

void AmdR600Rv770Dpm::spread_spectrum(bool on) {
  if (on) {
    if (facts_.sclk_ss) mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask());
    if (facts_.form == AmdR600Rv770Form::Rv740 && facts_.mclk_ss) mmio_.set_bits(r740::kMpllCntlMode, r740::kMpllCntlMode_SsSsen.mask());
    return;
  }
  mmio_.clear_bits(r7::kCgSpllSpreadSpectrum, r7::kCgSpllSpreadSpectrum_Ssen.mask());
  mmio_.clear_bits(r7::kCgMpllSpreadSpectrum, kMpllSsSsen.mask());
  mmio_.clear_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_DynSpreadSpectrumEn.mask());
  if (facts_.form == AmdR600Rv770Form::Rv740) mmio_.clear_bits(r740::kMpllCntlMode, r740::kMpllCntlMode_SsSsen.mask());
}

void AmdR600Rv770Dpm::restore_sw_smio() {
  const uint32_t index = r7::kGeneralPwrmgt_SwSmioIndex.take(mmio_.read(r7::kGeneralPwrmgt));
  if (index == 0) return;
  constexpr uint32_t kSources[4] = {0, r7::kS1VidLowerSmioCntl, r7::kS2VidLowerSmioCntl, r7::kS3VidLowerSmioCntl};
  mmio_.write(r7::kS0VidLowerSmioCntl, mmio_.read(kSources[index & 3]));
  (void)mmio_.update(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_SwSmioIndex.mask(), 0);
}

AmdR600DpmStatus AmdR600Rv770Dpm::build_table() {
  smc_table_ = AmdR600SmcStateTable();
  AmdR600Rv770HeaderInputs in;
  in.max_vddc_in_table = table_.max_vddc_in_table();
  in.platform_caps = table_.platform_caps();
  in.sensor = config_.sensor;
  in.gddr5 = facts_.gddr5;
  if (const AmdR600DpmStatus s = from_voltage(voltages_.fill_header(in, &smc_table_)); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  AmdR600SmcSwState& initial = smc_table_.states[static_cast<uint8_t>(AmdR600SmcSlot::Initial)];
  if (const AmdR600DpmStatus s = rv770_initial_state(facts_, saved_, voltages_, table_.boot_state(), &initial); s != AmdR600DpmStatus::Ok)
      [[unlikely]] {
    return s;
  }
  AmdR600SmcSwState& acpi = smc_table_.states[static_cast<uint8_t>(AmdR600SmcSlot::Acpi)];
  if (const AmdR600DpmStatus s = rv770_acpi_state(facts_, saved_, voltages_, table_, initial, &acpi); s != AmdR600DpmStatus::Ok) [[unlikely]] {
    return s;
  }
  smc_table_.states[static_cast<uint8_t>(AmdR600SmcSlot::Driver)] = initial;
  last_smc_ = tables_.upload(smc_table_);
  return last_smc_ == AmdR600SmcStatus::Ok ? AmdR600DpmStatus::Ok : AmdR600DpmStatus::SmcFailed;
}

AmdR600DpmStatus AmdR600Rv770Dpm::memory_timing(const AmdR600PowerState& state) {
  const uint32_t sclk[3] = {state.levels[0].sclk, state.levels[1].sclk, state.levels[2].sclk};
  const uint32_t ramcfg = mmio_.read(r7::kMcArbRamcfg), misc0 = mmio_.read(r7::kMcSeqMisc0);
  if (facts_.form == AmdR600Rv770Form::Rv770) {
    AmdR600Rv770MemoryTiming t;
    if (!rv770_memory_timing(table_.boot_state().levels[0].sclk, sclk, ramcfg, misc0, &t)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
    if (!bios_.engine_dram_timings(t.high_clock, state.levels[2].mclk)) [[unlikely]] return AmdR600DpmStatus::BiosFailed;
    mmio_.write(r7::kMcArbSqmRatio, t.sqm_ratio);
    mmio_.write(r7::kMcArbRfshRate, t.refresh_rate);
    return AmdR600DpmStatus::Ok;
  }
  // RV730, RV710, RV740.
  uint32_t refresh = mmio_.read(r7::kMcArbRfshRate);
  refresh = replace(refresh, r7::kMcArbRfshRate_Powermode1, rv770_refresh_value(sclk[0], ramcfg, misc0));
  refresh = replace(refresh, r7::kMcArbRfshRate_Powermode2, rv770_refresh_value(sclk[1], ramcfg, misc0));
  refresh = replace(refresh, r7::kMcArbRfshRate_Powermode3, rv770_refresh_value(sclk[2], ramcfg, misc0));
  mmio_.write(r7::kMcArbRfshRate, refresh);
  const uint32_t timing = mmio_.read(r730::kMcArbDramTiming), timing2 = mmio_.read(r730::kMcArbDramTiming2);
  struct Set {
    uint32_t level, timing, timing2;
  };
  constexpr Set kSets[3] = {{2, r730::kMcArbDramTiming_3, r730::kMcArbDramTiming2_3},
                            {1, r730::kMcArbDramTiming_2, r730::kMcArbDramTiming2_2},
                            {0, r730::kMcArbDramTiming_1, r730::kMcArbDramTiming2_1}};
  AmdR600DpmStatus result = AmdR600DpmStatus::Ok;
  for (const Set& set : kSets) {
    const AmdR600PowerLevel& l = state.levels[set.level];
    if (!bios_.engine_dram_timings(l.sclk, l.mclk)) [[unlikely]] {
      result = AmdR600DpmStatus::BiosFailed;
      break;
    }
    mmio_.write(set.timing, mmio_.read(r730::kMcArbDramTiming));
    mmio_.write(set.timing2, mmio_.read(r730::kMcArbDramTiming2));
  }
  mmio_.write(r730::kMcArbDramTiming, timing);
  mmio_.write(r730::kMcArbDramTiming2, timing2);
  return result;
}

AmdR600DpmStatus AmdR600Rv770Dpm::enable(ConstByteView smc_image) {
  if (!initialised_) [[unlikely]] return AmdR600DpmStatus::NotInitialised;
  // Step 1.
  const uint32_t general = mmio_.read(r7::kGeneralPwrmgt);
  if (config_.gfx_clock_gating && r7::kGeneralPwrmgt_GlobalPwrmgtEn.take(general) != 0 &&
      r7::kSclkPwrmgtCntl_DynGfxClkOffEn.take(mmio_.read(r7::kSclkPwrmgtCntl)) == 0) {
    gfx_clock_gating(true);
  }
  // Step 2.
  if (r7::kGeneralPwrmgt_GlobalPwrmgtEn.take(general) != 0) [[unlikely]] return AmdR600DpmStatus::AlreadyRunning;
  if (smc_image.size() == 0) [[unlikely]] return AmdR600DpmStatus::NoSmcImage;
  // Step 3.
  if (voltage_control_) {
    mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_VoltPwrmgtEn.mask());
    if (const AmdR600DpmStatus s = from_voltage(voltages_.build_vddc(bios_)); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  } else {
    voltages_.set_voltage_control(false);
  }
  // Step 4.
  if (odt_threshold_ != 0) {
    odt_dq_dc_ = 0;
    odt_dq_ac_ = static_cast<uint8_t>(mmio_.read(r730::kMc4IoDqPadCntlD0I0) & 0xFF);
    odt_qs_dc_ = kOdtQsDc;
    odt_qs_ac_ = static_cast<uint8_t>(mmio_.read(r730::kMc4IoQsPadCntlD0I0) & 0xFF);
  }
  // Step 5: without pins for MVDD high and low the control stays off (7.2) and DPM goes on with MVDD high everywhere.
  if (mvdd_requested_) (void)voltages_.build_mvdd(bios_, memory_type_ == AmdR600MemoryType::Gddr3);
  // Step 6.
  if (backbias_) mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_BackbiasPadEn.mask());
  spread_spectrum(true);
  // Step 7.
  if (thermal_protection_) mmio_.clear_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_ThermalProtectionDis.mask());
  // Step 8.
  if (facts_.form == AmdR600Rv770Form::Rv770 && !facts_.gddr5) {
    const uint64_t lock = uint64_t{dpm_default::kMpllLockTime} * ref_div_;
    if (!fits(r7::kMpllTime_MpllLockTime, lock)) [[unlikely]] return AmdR600DpmStatus::FieldOverflow;
    mmio_.write(r7::kMpllTime,
                r7::kMpllTime_MpllLockTime.place(static_cast<uint32_t>(lock)) | r7::kMpllTime_MpllResetTime.place(dpm_default::kMpllResetTime));
  }
  // Step 9 (the 200000 us value was computed by init()).
  mmio_.write(r7::kCgBsp, facts_.bsp.register_value());
  // Step 10.
  (void)mmio_.update(r7::kCgGit, r7::kCgGit_CgGicst.mask(), r7::kCgGit_CgGicst.place(dpm_default::kGicst));
  for (uint32_t i = 0; i < dpm_default::kTrendCoefficients; ++i) mmio_.write(r7::kCgFfct_0 + 4 * i, dpm_trend_coefficient(i));
  mmio_.clear_bits(r7::kSclkPwrmgtCntl, r7::kSclkPwrmgtCntl_FirForceTrendSel.mask());
  mmio_.write(r7::kCgTpc, dpm_default::kTpc);
  (void)mmio_.update(r7::kCgSsp, r7::kCgSsp_Sst.mask() | r7::kCgSsp_Sstu.mask(),
                     r7::kCgSsp_Sst.place(dpm_default::kSst) | r7::kCgSsp_Sstu.place(dpm_default::kSstu));
  mmio_.set_bits(r7::kSpllCntlMode, r7::kSpllCntlMode_SpllDivSync.mask());
  // Step 11.
  (void)mmio_.update(r7::kCgDisplayGapCntl, r7::kCgDisplayGapCntl_Disp1GapMchg.mask() | r7::kCgDisplayGapCntl_Disp2GapMchg.mask(),
                     r7::kCgDisplayGapCntl_Disp1GapMchg.place(kGapIgnore) | r7::kCgDisplayGapCntl_Disp2GapMchg.place(kGapIgnore));
  // Step 12.
  mmio_.write(r7::kCgFtv, dpm_default::kRv770Vrc);
  // Step 13.
  if (config_.dynamic_pcie_gen2 && mmio_.chip().pcie()) {
    bif_dynamic_gen2(true);
    mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_EnableGen2pcie.mask());
  }
  // Step 14.
  last_smc_ = smc_.load(smc_image);
  if (last_smc_ != AmdR600SmcStatus::Ok) [[unlikely]] return AmdR600DpmStatus::SmcFailed;
  // Step 15.
  if (const AmdR600DpmStatus s = build_table(); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  // Step 16.
  last_smc_ = tables_.write_response_times(smc_response_times(config_.xclk_10khz, table_.voltage_response_us(), table_.backbias_response_us()));
  if (last_smc_ != AmdR600SmcStatus::Ok) [[unlikely]] return AmdR600DpmStatus::SmcFailed;
  // Steps 17 and 18.
  smc_.start();
  start_dpm();
  // Step 19.
  if (config_.gfx_clock_gating) gfx_clock_gating(true);
  if (config_.mg_clock_gating) mg_clock_gating(true);
  // Step 20.
  thermal_source();
  current_ = table_.boot_state();
  forced_ = AmdR600ForcedLevel::Auto;
  running_ = true;
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv770Dpm::enable_thermal_interrupt() {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  if (config_.sensor != AmdR600Rv770Sensor::Internal) return AmdR600DpmStatus::Ok;
  const uint32_t low = dpm_default::kTempRangeMin / 1000, high = dpm_default::kTempRangeMax / 1000;
  (void)mmio_.update(r7::kCgThermalInt, r7::kCgThermalInt_DigThermInth.mask() | r7::kCgThermalInt_DigThermIntl.mask(),
                     r7::kCgThermalInt_DigThermInth.place(high) | r7::kCgThermalInt_DigThermIntl.place(low));
  (void)mmio_.update(r7::kCgThermalCtrl, r7::kCgThermalCtrl_DigThermDpm.mask(), r7::kCgThermalCtrl_DigThermDpm.place(high));
  host_.thermal_interrupt(true);
  thermal_interrupt_ = true;
  return send(AmdR600SmcMessage::EnableThermalInterrupt);
}

AmdR600DpmStatus AmdR600Rv770Dpm::set_state(const AmdR600PowerState& next) {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  for (const AmdR600PowerLevel& l : next.levels) {
    if (l.sclk == 0 || l.mclk == 0) [[unlikely]] return AmdR600DpmStatus::BadState;
  }
  // Step 1.
  if (const AmdR600DpmStatus s = send(AmdR600SmcMessage::NoForcedLevel); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = send(AmdR600SmcMessage::TwoLevelsDisabled); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  forced_ = AmdR600ForcedLevel::Auto;
  const bool lowers_high = next.levels[2].sclk < current_.levels[2].sclk;
  const bool uvd_change = next.vclk != current_.vclk || next.dclk != current_.dclk;
  // Step 2.
  if (lowers_high && uvd_change && !host_.set_uvd_clocks(next.vclk, next.dclk)) [[unlikely]] return AmdR600DpmStatus::UvdClocks;
  // Step 3.
  if (const AmdR600DpmStatus s = send(AmdR600SmcMessage::Halt); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  last_smc_ = smc_.wait_inactive(config_.timeout_us);
  AmdR600DpmStatus result = last_smc_ == AmdR600SmcStatus::Ok ? AmdR600DpmStatus::Ok : AmdR600DpmStatus::SmcFailed;
  // Step 4.
  AmdR600SmcSwState state;
  if (result == AmdR600DpmStatus::Ok) result = rv770_fill_state(bios_, facts_, saved_, voltages_, next, &state);
  if (result == AmdR600DpmStatus::Ok) {
    last_smc_ = tables_.upload_state(AmdR600SmcSlot::Driver, state);
    if (last_smc_ == AmdR600SmcStatus::Ok) {
      smc_table_.states[static_cast<uint8_t>(AmdR600SmcSlot::Driver)] = state;
    } else {
      result = AmdR600DpmStatus::SmcFailed;
    }
  }
  // Step 5.
  if (result == AmdR600DpmStatus::Ok) result = memory_timing(next);
  if (result != AmdR600DpmStatus::Ok) [[unlikely]] {
    // The firmware must not stay halted: resume it on the state it had (the driver state in SMC RAM is the old one unless the upload
    // went through), and report the first failure.
    (void)smc_.send(AmdR600SmcMessage::Resume, config_.timeout_us);
    return result;
  }
  // Step 6.
  const uint32_t old_mclk = current_.levels[2].mclk, new_mclk = next.levels[2].mclk;
  if (odt_threshold_ != 0 && new_mclk <= odt_threshold_ && old_mclk > odt_threshold_) odt_values(true);
  // Step 7.
  if (const AmdR600DpmStatus s = send(AmdR600SmcMessage::Resume); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (send(AmdR600SmcMessage::SwitchToSwState) != AmdR600DpmStatus::Ok) ++logged_failures_;
  // Step 8.
  if (odt_threshold_ != 0 && new_mclk > odt_threshold_ && old_mclk <= odt_threshold_) odt_values(false);
  const bool uvd_after = !lowers_high && uvd_change;
  current_ = next;
  // Step 9.
  if (uvd_after && !host_.set_uvd_clocks(next.vclk, next.dclk)) [[unlikely]] return AmdR600DpmStatus::UvdClocks;
  return AmdR600DpmStatus::Ok;
}

AmdR600DpmStatus AmdR600Rv770Dpm::force_level(AmdR600ForcedLevel level) {
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  AmdR600SmcMessage first = AmdR600SmcMessage::NoForcedLevel, second = AmdR600SmcMessage::ZeroLevelsDisabled;
  switch (level) {
    case AmdR600ForcedLevel::High:
      first = AmdR600SmcMessage::ZeroLevelsDisabled;
      second = AmdR600SmcMessage::ForceHigh;
      break;
    case AmdR600ForcedLevel::Low:
      first = AmdR600SmcMessage::NoForcedLevel;
      second = AmdR600SmcMessage::TwoLevelsDisabled;
      break;
    case AmdR600ForcedLevel::Auto:
      break;
  }
  if (const AmdR600DpmStatus s = send(first); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  if (const AmdR600DpmStatus s = send(second); s != AmdR600DpmStatus::Ok) [[unlikely]] return s;
  forced_ = level;
  return AmdR600DpmStatus::Ok;
}

void AmdR600Rv770Dpm::display_configuration(uint32_t active_crtcs) {
  const bool first = (active_crtcs & 1) != 0, second = (active_crtcs & 2) != 0;
  const uint32_t gap1 = first ? kGapVblank : kGapIgnore;
  const uint32_t gap2 = !first && second ? kGapVblank : kGapIgnore;
  (void)mmio_.update(r7::kCgDisplayGapCntl, r7::kCgDisplayGapCntl_Disp1GapMchg.mask() | r7::kCgDisplayGapCntl_Disp2GapMchg.mask(),
                     r7::kCgDisplayGapCntl_Disp1GapMchg.place(gap1) | r7::kCgDisplayGapCntl_Disp2GapMchg.place(gap2));
}

AmdR600DpmStatus AmdR600Rv770Dpm::disable() {
  // Step 1.
  if (!running_) [[unlikely]] return AmdR600DpmStatus::NotRunning;
  mmio_.write(r7::kCgFtv, 0);
  mmio_.set_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_ThermalProtectionDis.mask());
  spread_spectrum(false);
  // Step 2.
  if (config_.dynamic_pcie_gen2 && mmio_.chip().pcie()) {
    bif_dynamic_gen2(false);
    mmio_.clear_bits(r7::kGeneralPwrmgt, r7::kGeneralPwrmgt_EnableGen2pcie.mask());
  }
  // Step 3.
  if (thermal_interrupt_) {
    host_.thermal_interrupt(false);
    thermal_interrupt_ = false;
  }
  if (config_.gfx_clock_gating) gfx_clock_gating(false);
  if (config_.mg_clock_gating) mg_clock_gating(false);
  // Step 4.
  if (send(AmdR600SmcMessage::TwoLevelsDisabled) != AmdR600DpmStatus::Ok) ++logged_failures_;
  stop_dpm();
  // Step 5.
  smc_.stop();
  // Step 6.
  restore_sw_smio();
  running_ = false;
  forced_ = AmdR600ForcedLevel::Auto;
  current_ = table_.boot_state();
  return AmdR600DpmStatus::Ok;
}

bool AmdR600Rv770Dpm::current_clocks(uint32_t* sclk, uint32_t* mclk) {
  *sclk = *mclk = 0;
  if (!running_) [[unlikely]] return false;
  const uint32_t index = r7::kTargetAndCurrentProfileIndex_CurrentProfileIndexMask.take(mmio_.read(r7::kTargetAndCurrentProfileIndex));
  if (index >= kDpmLevels) [[unlikely]] return false;
  *sclk = current_.levels[index].sclk;
  *mclk = current_.levels[index].mclk;
  return true;
}

}  // namespace hardware::amd_r600
