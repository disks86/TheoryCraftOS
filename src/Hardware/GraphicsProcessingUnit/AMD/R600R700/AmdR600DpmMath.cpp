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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmMath.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {

namespace {

// CG_LT bits 31:16 (medium to low) have no field name in the register companion; section 4 gives the position.
inline constexpr Field kCgLtMediumToLow{16, 16};

constexpr bool fits(const Field& f, uint64_t value) { return value <= (f.mask() >> f.shift); }

uint32_t bit_length(uint64_t v) { return v == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(v)); }

int32_t clamp_percent(int64_t v) { return static_cast<int32_t>(v < 0 ? 0 : v > 100 ? 100 : v); }

// Section 5.7 step 1 for one pair of clocks.
void pair_thresholds(uint32_t f_low, uint32_t f_high, int64_t d_l, int64_t d_r, int32_t* left, int32_t* right) {
  const int64_t h = dpm_default::kHysteresis;
  const int64_t a_n = int64_t{f_high} * d_l + int64_t{f_low} * (h - d_r);
  const int64_t a_d = int64_t{f_low} * (100 - d_r) + int64_t{f_high} * d_l;
  if (a_d == 0) return;
  *left = clamp_percent(d_l - d_l * a_n / a_d);
  *right = clamp_percent(d_r + (100 - d_r) * a_n / a_d);
}

}  // namespace

uint32_t AmdR600DpmPeriod::register_value() const { return r6::kCgBsp_Bsp.place(bsp) | r6::kCgBsp_Bsu.place(bsu); }

bool dpm_period(uint32_t interval_us, uint32_t reference_10khz, AmdR600DpmPeriod* out) {
  *out = AmdR600DpmPeriod();
  if (reference_10khz == 0) [[unlikely]] return false;
  const uint64_t cycles = uint64_t{interval_us} * reference_10khz / 100;
  const uint32_t unit = (bit_length(cycles >> 16) + 1) / 2;
  if (!fits(r6::kCgBsp_Bsu, unit)) [[unlikely]] return false;
  const uint64_t period = cycles >> (2 * unit);
  if (!fits(r6::kCgBsp_Bsp, period)) [[unlikely]] return false;   // cannot happen by the unit's choice; kept as a guard
  out->bsp = static_cast<uint32_t>(period);
  out->bsu = unit;
  return true;
}

uint32_t dpm_threshold_units(uint32_t percent, uint32_t bsp) { return static_cast<uint32_t>(uint64_t{percent} * bsp / 200); }

uint64_t dpm_delay_count(uint32_t t_us, uint32_t reference_10khz, uint32_t unit) {
  const uint64_t cycles = uint64_t{t_us} * reference_10khz / 100;
  return unit >= 32 ? 0 : cycles >> (2 * unit);
}

bool dpm_vid_rt(uint32_t voltage_response_us, uint32_t backbias_response_us, uint32_t reference_10khz, uint32_t* out) {
  *out = 0;
  const uint32_t unit = dpm_default::kVoltageResponseUnit;
  const uint64_t crt = dpm_delay_count(voltage_response_us, reference_10khz, unit);
  const uint64_t brt = (dpm_delay_count(backbias_response_us, reference_10khz, unit) + 0x1F) >> 5;
  if (!fits(rv6xx_pm::kVidRt_VidCrt, crt) || !fits(rv6xx_pm::kVidRt_Brt, brt)) [[unlikely]] return false;
  *out = rv6xx_pm::kVidRt_VidCrt.place(static_cast<uint32_t>(crt)) | rv6xx_pm::kVidRt_VidCrtu.place(unit) |
         rv6xx_pm::kVidRt_Brt.place(static_cast<uint32_t>(brt));
  return true;
}

uint32_t dpm_trend_coefficient(uint32_t index) {
  const uint32_t c = index == 0 ? dpm_default::kTrendCoefficient0 : dpm_default::kTrendCoefficient;
  return r6::kCgFfct_0_Utc_0.place(c) | r6::kCgFfct_0_Dtc_0.place(c);
}

AmdR600ActivityThresholds rv6xx_activity_thresholds(uint32_t sclk_low, uint32_t sclk_medium, uint32_t sclk_high) {
  AmdR600ActivityThresholds t;
  pair_thresholds(sclk_low, sclk_medium, dpm_default::kR600Lmp, dpm_default::kR600Rlp, &t.lp[1], &t.rp[0]);
  pair_thresholds(sclk_medium, sclk_high, dpm_default::kR600Lhp, dpm_default::kR600Rmp, &t.lp[2], &t.rp[1]);
  t.lp[0] = 0;
  t.rp[2] = 100;
  return t;
}

AmdR600ActivityThresholds rv770_activity_thresholds(uint32_t sclk_low, uint32_t sclk_medium, uint32_t sclk_high) {
  AmdR600ActivityThresholds t;
  pair_thresholds(sclk_low, sclk_medium, dpm_default::kRv770Lmp, dpm_default::kRv770Rlp, &t.lp[1], &t.rp[0]);
  pair_thresholds(sclk_medium, sclk_high, dpm_default::kRv770Lhp, dpm_default::kRv770Rmp, &t.lp[2], &t.rp[1]);
  t.lp[0] = 0;
  t.rp[2] = 100;
  return t;
}

uint32_t AmdR600ActivityThresholds::cg_rt(uint32_t bsp) const {
  return r6::kCgRt_Fls.place(dpm_threshold_units(static_cast<uint32_t>(rp[0]), bsp)) |
         r6::kCgRt_Fms.place(dpm_threshold_units(static_cast<uint32_t>(rp[1]), bsp));
}
uint32_t AmdR600ActivityThresholds::cg_lt(uint32_t bsp) const {
  return r6::kCgLt_Fhs.place(dpm_threshold_units(static_cast<uint32_t>(lp[2]), bsp)) |
         kCgLtMediumToLow.place(dpm_threshold_units(static_cast<uint32_t>(lp[1]), bsp));
}

AmdR600SclkPair sclk_pair(uint32_t clock, const AmdR600EngineDividers& dividers) {
  AmdR600SclkPair p;
  p.post_div = dividers.post_div_enabled ? 2 + dividers.post_div_low + dividers.post_div_high : 1;
  const uint64_t vco = uint64_t{clock} * p.post_div;
  p.vco = vco > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(vco);
  return p;
}

uint32_t sclk_step_time(uint32_t ref_div) {
  const uint64_t units = uint64_t{1} << (2 * dpm_default::kSpllStepUnit);
  return static_cast<uint32_t>((uint64_t{dpm_default::kSpllStepTime} * ref_div + units - 1) / units);
}

bool encode_sclk_step(const AmdR600SclkPair& pair, const AmdR600StepContext& context, AmdR600StepEntry* out) {
  *out = AmdR600StepEntry();
  namespace r = r6;
  if (context.reference_10khz == 0 || context.ref_div == 0 || pair.post_div == 0 || context.fb_scale > 31) [[unlikely]] return false;
  const uint64_t fb = (uint64_t{pair.vco} * context.ref_div / context.reference_10khz) >> context.fb_scale;
  const uint32_t ref_field = context.ref_div - 1;
  const uint32_t step_time = sclk_step_time(context.ref_div);
  if (!fits(r::kSclkFreqSettingStep_0Part1_Step_0SpllFbDiv, fb) || !fits(r::kSclkFreqSettingStep_0Part1_Step_0SpllRefDiv, ref_field) ||
      !fits(r::kSclkFreqSettingStep_0Part1_Step_0SpllStepTime, step_time)) [[unlikely]] {
    return false;
  }
  uint32_t post = 0, enable = 0;
  if (pair.post_div > 1) {
    const uint32_t lo = (pair.post_div - 2) / 2, hi = (pair.post_div - 2) - lo;
    if (hi > 0xF) [[unlikely]] return false;
    post = (hi << 4) | lo;
    enable = 1;
  }
  out->part1 = r::kSclkFreqSettingStep_0Part1_Step_0SpllPostDiv.place(post) |
               r::kSclkFreqSettingStep_0Part1_Step_0SpllFbDiv.place(static_cast<uint32_t>(fb)) |
               r::kSclkFreqSettingStep_0Part1_Step_0SpllRefDiv.place(ref_field) |
               r::kSclkFreqSettingStep_0Part1_Step_0SpllStepTime.place(step_time);
  // Pulse skipping (STEP_ENABLE) stays off.
  out->part2 = r::kSclkFreqSettingStep_0Part2_Step_0PostDivEn.place(enable) | r::kSclkFreqSettingStep_0Part2_Step_0SpllEntryValid.place(1);
  return true;
}

bool generate_sclk_steps(const AmdR600SclkPair& from, const AmdR600SclkPair& to, uint32_t start, AmdR600StepList* out) {
  *out = AmdR600StepList();
  out->start = start;
  if (start >= dpm_default::kEngineSteps) [[unlikely]] return false;
  const uint32_t room = dpm_default::kEngineSteps - start;
  uint32_t n = 0;
  const auto write = [&](const AmdR600SclkPair& p) {
    if (n >= room) return false;
    out->pairs[n++] = p;
    return true;
  };
  if (!write(from)) [[unlikely]] return false;
  AmdR600SclkPair cur = from;
  const bool rising = to.vco >= cur.vco;
  if (to.post_div > cur.post_div) cur.post_div = to.post_div;

  const auto below = [&](uint32_t vco) { return rising ? vco < to.vco : vco > to.vco; };
  for (;;) {
    AmdR600SclkPair next = cur;
    const auto can_lower = [&](const AmdR600SclkPair& p) {
      return p.post_div > to.post_div && uint64_t{p.vco} * to.post_div <= uint64_t{to.vco} * (p.post_div - 1);
    };
    if (can_lower(next)) {
      while (can_lower(next)) --next.post_div;
    } else {
      const uint64_t vco = rising ? uint64_t{next.vco} * (100 + dpm_default::kVcoStepPercent) / 100
                                  : (uint64_t{next.vco} * 100 + 99 + dpm_default::kVcoStepPercent) / (100 + dpm_default::kVcoStepPercent);
      next.vco = vco > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(vco);
    }
    if (!below(next.vco)) {
      // Finish (step 4).
      const uint64_t pct = 100 + dpm_default::kEndingVcoStepPercent;
      const uint64_t tiny_vco = rising ? (uint64_t{to.vco} * 100 + 99 + dpm_default::kEndingVcoStepPercent) / pct : uint64_t{to.vco} * pct / 100;
      AmdR600SclkPair tiny{tiny_vco > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(tiny_vco), next.post_div};
      const bool behind = rising ? tiny.vco < cur.vco : tiny.vco > cur.vco;
      if (!behind && !write(tiny)) [[unlikely]] return false;
      if (next.post_div != to.post_div && next.vco != to.vco && !write(AmdR600SclkPair{to.vco, next.post_div})) [[unlikely]] return false;
      if (!write(to)) [[unlikely]] return false;
      break;
    }
    if (!write(next)) [[unlikely]] return false;
    cur = next;
  }
  out->count = n;
  return true;
}

AmdR600StepRange sclk_steps_to_invalidate(uint32_t i, uint32_t j) {
  AmdR600StepRange r;
  if (j > i + 1) {
    r.first = i + 1;
    r.count = j - i - 1;
  }
  return r;
}

uint32_t rv6xx_refresh_value(uint32_t sclk, uint32_t ramcfg, uint32_t mc_seq_reserve_m) {
  const uint32_t rows_log2 = rv6xx_pm::kRamcfg_NoofrowsMask.take(ramcfg) + 10;
  const uint32_t rate_log2 = (mc_seq_reserve_m & 3) + 3;
  const uint64_t per_row = ((uint64_t{sclk} * 10) << rate_log2) >> rows_log2;
  // The document's formula leaves the field range open (the reference computes in u32 and lets an out-of-range value spill into
  // the next field or wrap): saturate to the 8-bit POWERMODE field instead (status file, open facts).
  if (per_row < 32) return 0;
  const uint64_t value = (per_row - 32) / 64;
  return value > 0xFF ? 0xFF : static_cast<uint32_t>(value);
}

bool rv6xx_memory_timing(const uint32_t (&sclk)[3], uint32_t ramcfg, uint32_t mc_seq_reserve_m, AmdR600MemoryTiming* out) {
  *out = AmdR600MemoryTiming();
  if (sclk[0] == 0 || sclk[1] == 0 || sclk[2] == 0) [[unlikely]] return false;
  const uint64_t limit = uint64_t{sclk[0]} * 0xFF / 0x40;
  const uint32_t high = sclk[2] < limit ? sclk[2] : static_cast<uint32_t>(limit);
  // Entries low, medium, high, high (the fourth is the CTXSW slot).
  const uint32_t clocks[4] = {sclk[0], sclk[1], sclk[2], sclk[2]};
  const Field sqm[4] = {rv6xx_pm::kSqmRatio_State0, rv6xx_pm::kSqmRatio_State1, rv6xx_pm::kSqmRatio_State2, rv6xx_pm::kSqmRatio_State3};
  const Field rfsh[4] = {rv6xx_pm::kArbRfshRate_Powermode0, rv6xx_pm::kArbRfshRate_Powermode1, rv6xx_pm::kArbRfshRate_Powermode2,
                         rv6xx_pm::kArbRfshRate_Powermode3};
  uint32_t ratio = 0, refresh = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t r = uint64_t{64} * high / clocks[i];
    if (!fits(sqm[i], r)) [[unlikely]] return false;
    ratio |= sqm[i].place(static_cast<uint32_t>(r));
    refresh |= rfsh[i].place(rv6xx_refresh_value(clocks[i], ramcfg, mc_seq_reserve_m));
  }
  out->high_clock = high;
  out->sqm_ratio = ratio;
  out->refresh_rate = refresh;
  return true;
}

bool round_voltage(uint16_t nominal, uint16_t min_mv, uint16_t max_mv, uint16_t step, uint16_t* out) {
  *out = 0;
  if (step == 0 || min_mv > max_mv) [[unlikely]] return false;
  if (nominal <= min_mv) {
    *out = min_mv;
  } else if (nominal >= max_mv) {
    *out = max_mv;
  } else {
    *out = static_cast<uint16_t>(min_mv + (nominal - min_mv) / step * step);
  }
  return true;
}

}  // namespace hardware::amd_r600
