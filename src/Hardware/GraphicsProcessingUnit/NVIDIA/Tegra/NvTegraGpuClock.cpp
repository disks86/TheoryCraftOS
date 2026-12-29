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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"

namespace hardware::nv_tegra {

namespace {

namespace T = gpu_tables;

// 1.2, 3.5, 4.4 and Tegra.IntegratedGpus.md 2.
constexpr NvTegraGpuChipInfo kChips[] = {
    {NvTegraGpuChip::Gk20a, 0x0ea, "GK20A", "nvidia,gk20a", 34, true, false, true, true},
    {NvTegraGpuChip::Gm20b, 0x12b, "GM20B", "nvidia,gm20b", 34, true, true, true, true},
    {NvTegraGpuChip::Gp10b, 0x13b, "GP10B", "nvidia,gp10b", 36, false, false, false, true},
    {NvTegraGpuChip::Gv11b, 0x15b, "GV11B", "nvidia,gv11b", 38, false, false, false, false},
    {NvTegraGpuChip::Ga10b, 0x17b, "GA10B", "nvidia,ga10b", 39, false, false, false, false},
    {NvTegraGpuChip::Gb10b, 0x1ab, "GB10B", nullptr, 40, false, false, false, false},
};

constexpr uint32_t kGk20aPlCount = sizeof(T::kGk20aPlToDiv) / sizeof(T::kGk20aPlToDiv[0]);

uint32_t abs_diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

}  // namespace

const NvTegraGpuChipInfo* gpu_chip_by_id(uint32_t chip_id) {
  for (const NvTegraGpuChipInfo& c : kChips) {
    if (c.chip_id == chip_id) return &c;
  }
  return nullptr;
}

const NvTegraGpuChipInfo* gpu_chip_by_compatible(const driver::PlatformDevice& device) {
  for (const NvTegraGpuChipInfo& c : kChips) {
    if (c.compatible && device.is_compatible(c.compatible)) return &c;
  }
  return nullptr;
}

const NvTegraGpuChipInfo& gpu_chip(NvTegraGpuChip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return kChips[index < sizeof(kChips) / sizeof(kChips[0]) ? index : 0];
}

const T::PllLimits* gpu_pll_limits(NvTegraGpuChip chip) {
  if (chip == NvTegraGpuChip::Gk20a) return &T::kGk20aPll;
  if (chip == NvTegraGpuChip::Gm20b) return &T::kGm20bPll;
  return nullptr;
}

uint32_t gpu_pl_to_div(NvTegraGpuChip chip, uint32_t pl) {
  if (chip == NvTegraGpuChip::Gm20b) return pl;
  return pl < kGk20aPlCount ? T::kGk20aPlToDiv[pl] : 1;
}

uint32_t gpu_div_to_pl(NvTegraGpuChip chip, uint32_t div) {
  if (chip == NvTegraGpuChip::Gm20b) return div;
  for (uint32_t pl = 0; pl < kGk20aPlCount - 1; ++pl) {
    if (T::kGk20aPlToDiv[pl] >= div) return pl;
  }
  return kGk20aPlCount - 1;
}

uint32_t gpu_pll_rate_khz(NvTegraGpuChip chip, uint32_t parent_khz, const NvTegraPllCoefficients& c) {
  const uint64_t divider = uint64_t{c.m} * gpu_pl_to_div(chip, c.pl);
  if (divider == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(uint64_t{parent_khz} * c.n / divider / 2);
}

// 15.2 coefficient search. Every value is in kHz; the products fit in 64 bits (parent and VCO below 2^32, M and N below 2^8, dividers below 2^6).
Optional<NvTegraPllChoice> gpu_pll_search(NvTegraGpuChip chip, uint32_t parent_khz, uint32_t rate_khz, uint32_t fixed_m) {
  const T::PllLimits* l = gpu_pll_limits(chip);
  if (!l || parent_khz == 0 || rate_khz == 0 || rate_khz > 0x7fffffffu / 2) [[unlikely]] return {};
  const uint32_t min_m = fixed_m ? fixed_m : l->min_m;
  const uint32_t max_m = fixed_m ? fixed_m : l->max_m;
  if (min_m == 0 || max_m > l->max_m) [[unlikely]] return {};
  const uint64_t target = uint64_t{rate_khz} * 2;   // GPC2CLK
  uint64_t target_vco = target + target / 50;
  const uint64_t max_vco = target_vco > l->max_vco_khz ? target_vco : l->max_vco_khz;
  const uint64_t min_vco = l->min_vco_khz;
  uint64_t high_div = (max_vco + target_vco - 1) / target_vco;
  uint64_t low_div = min_vco / target_vco;
  high_div = high_div < l->min_pl ? l->min_pl : (high_div > l->max_pl ? l->max_pl : high_div);
  low_div = low_div < l->min_pl ? l->min_pl : (low_div > l->max_pl ? l->max_pl : low_div);
  const uint32_t high_pl = gpu_div_to_pl(chip, static_cast<uint32_t>(high_div));
  const uint32_t low_pl = gpu_div_to_pl(chip, static_cast<uint32_t>(low_div));

  NvTegraPllChoice best;
  best.coefficients = {max_m, l->min_n, gpu_div_to_pl(chip, l->min_pl)};
  uint32_t best_delta = UINT32_MAX;
  for (uint32_t pl = low_pl; pl <= high_pl && best_delta != 0; ++pl) {
    const uint32_t div = gpu_pl_to_div(chip, pl);
    if (div == 0) [[unlikely]] continue;
    target_vco = target * div;
    for (uint32_t m = min_m; m <= max_m && best_delta != 0; ++m) {
      const uint32_t u = parent_khz / m;
      if (u < l->min_u_khz) break;
      if (u > l->max_u_khz) continue;
      const uint64_t n_floor = target_vco * m / parent_khz;
      const uint64_t n_ceil = (target_vco * m + parent_khz - 1) / parent_khz;
      for (uint64_t n = n_floor; n <= n_ceil && best_delta != 0; ++n) {
        if (n < l->min_n || n > l->max_n) continue;
        const uint64_t vco = uint64_t{parent_khz} * n / m;
        if (vco < min_vco || vco > max_vco) continue;
        const uint64_t result = (vco + div / 2) / div;
        const uint32_t delta = abs_diff(static_cast<uint32_t>(result), static_cast<uint32_t>(target));
        if (delta < best_delta) {
          best_delta = delta;
          best.coefficients = {m, static_cast<uint32_t>(n), pl};
        }
      }
    }
  }
  if (best_delta == UINT32_MAX) [[unlikely]] return {};
  best.actual_khz = gpu_pll_rate_khz(chip, parent_khz, best.coefficients);
  return best;
}

uint32_t gpu_pll_n_lo(NvTegraGpuChip chip, uint32_t parent_khz, uint32_t m) {
  const T::PllLimits* l = gpu_pll_limits(chip);
  if (!l || parent_khz == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{m} * l->min_vco_khz + parent_khz - 1) / parent_khz);
}

const T::RampSteps* gpu_ramp_steps(uint32_t parent_khz) {
  for (const T::RampSteps& s : T::kRampSteps) {
    if (s.parent_khz == parent_khz) return &s;
  }
  return nullptr;
}

uint32_t gpu_na_fixed_m(uint32_t parent_khz) {
  if (parent_khz == 0) [[unlikely]] return 0;
  return (T::kGm20bPll.max_u_khz + parent_khz - 1) / parent_khz;
}

uint32_t gpu_na_det_coeff(uint32_t microvolts) {
  const int64_t mv = microvolts / 1000;
  const int64_t coeff = gpu_round_div(gpu_round_div(mv * T::kDetCoeffSlope, 1000) + T::kDetCoeffOffset, 1000);
  return static_cast<uint32_t>(coeff < 0 ? 0 : (coeff > 0x7f ? 0x7f : coeff));
}

Optional<NvTegraNaCalibration> gpu_na_fuse_calibration(uint32_t calib0) {
  if ((calib0 >> 30) == 0) return {};   // FUSE_REV 0: not fused
  const int32_t intercept_frac = static_cast<int32_t>(calib0 & 0xf);
  const int32_t intercept_int = static_cast<int32_t>((calib0 >> 4) & 0x3ff);
  const int32_t slope_frac = static_cast<int32_t>((calib0 >> 14) & 0x3ff);
  const int32_t slope_int = static_cast<int32_t>((calib0 >> 24) & 0x3f);
  return NvTegraNaCalibration{slope_int * 1000 + slope_frac, intercept_int * 1000 + intercept_frac * 100};
}

NvTegraNaCalibration gpu_na_measured_calibration(uint32_t current_microvolts, uint32_t dfs_testout) {
  return {10000, static_cast<int32_t>(int64_t{current_microvolts} - int64_t{dfs_testout} * 10000)};
}

uint32_t gpu_na_ext_cal(uint32_t microvolts, const NvTegraNaCalibration& cal) {
  if (cal.slope_uv == 0) [[unlikely]] return 0;
  const int64_t v = gpu_round_div(int64_t{microvolts} - cal.offset_uv, cal.slope_uv);
  return static_cast<uint32_t>(v) & T::GPC_BCAST_GPCPLL_DVFS2_EXT_CAL_MASK;
}

NvTegraNaDivider gpu_na_divider(uint32_t n_eff, uint32_t microvolts, const NvTegraNaCalibration& cal) {
  NvTegraNaDivider d;
  d.coeff = gpu_na_det_coeff(microvolts);
  d.ext_cal = gpu_na_ext_cal(microvolts, cal);
  int64_t det = cal.slope_uv ? gpu_round_div(int64_t{microvolts} - cal.offset_uv, cal.slope_uv) - int64_t{d.ext_cal} : 0;
  det = det < 0 ? det : 0;   // min(det, det_max), det_max = 0
  const int64_t det_delta = det * d.coeff;
  int64_t n = (int64_t{n_eff} << 6) - det_delta;
  const int64_t low = int64_t{1} << 6, high = int64_t{T::kGm20bPll.max_n} << 6;
  n = n < low ? low : (n > high ? high : n);
  d.n_int = static_cast<uint32_t>(n >> 6);
  const int32_t rem = static_cast<int32_t>((n & 0x3f) << 7) - 4096;
  d.sdm_din = static_cast<uint32_t>(rem >> 8) & 0xff;   // (arithmetic shift of a negative remainder, as the hardware's two's-complement field wants)
  return d;
}

uint32_t gpu_cvb_microvolts(const T::CvbCoefficients& c, int32_t speedo, uint32_t vmin_microvolts) {
  const int64_t s = speedo, temp = T::kModelTemperature;
  const int64_t cvb = gpu_round_div((gpu_round_div(c.c2 * s, 100) + c.c1) * s, 100) + c.c0;
  const int64_t t = gpu_round_div(c.c3 * s, 100) + c.c4 + gpu_round_div(c.c5 * temp, 10);
  const int64_t value = gpu_round_div(t * temp, 10) + cvb;
  const int64_t rounded = value <= 0 ? 0 : (value + 999) / 1000 * 1000;
  const int64_t limited = rounded > 0xffffffffll ? 0xffffffffll : rounded;
  return static_cast<uint32_t>(limited) < vmin_microvolts ? vmin_microvolts : static_cast<uint32_t>(limited);
}

Optional<NvTegraGpuPstates> gpu_pstates(NvTegraGpuChip chip, int32_t speedo, int32_t speedo_id) {
  NvTegraGpuPstates out;
  const uint32_t* khz = nullptr;
  const T::CvbCoefficients* cvb = nullptr;
  uint32_t count = 0;
  switch (chip) {
    case NvTegraGpuChip::Gk20a:
      khz = T::kGk20aPstates;
      cvb = T::kGk20aCvb;
      count = sizeof(T::kGk20aPstates) / sizeof(T::kGk20aPstates[0]);
      break;
    case NvTegraGpuChip::Gm20b:
      if (speedo_id < 0 || static_cast<uint32_t>(speedo_id) >= sizeof(T::kGm20bVminBySpeedoId) / sizeof(T::kGm20bVminBySpeedoId[0])) [[unlikely]] return {};
      khz = T::kGm20bPstates;
      out.vmin_microvolts = T::kGm20bVminBySpeedoId[speedo_id];
      out.noise_aware = speedo_id != 0;
      cvb = out.noise_aware ? T::kGm20bCvbNoiseAware : T::kGm20bCvbSpeedo0;
      count = out.noise_aware ? sizeof(T::kGm20bCvbNoiseAware) / sizeof(T::kGm20bCvbNoiseAware[0])
                              : sizeof(T::kGm20bCvbSpeedo0) / sizeof(T::kGm20bCvbSpeedo0[0]);   // speedo 0 drops the last state
      break;
    case NvTegraGpuChip::Gp10b:
      for (uint32_t k : T::kGp10bPstates) out.states[out.count++] = {k, 0};
      return out;
    default: return {};
  }
  static_assert(sizeof(T::kGk20aPstates) / sizeof(T::kGk20aPstates[0]) <= kGpuMaxPstates);
  for (uint32_t i = 0; i < count && i < kGpuMaxPstates; ++i) {
    const uint32_t uv = gpu_cvb_microvolts(cvb[i], speedo, out.vmin_microvolts);
    if (uv > T::kMaxMicrovolts) break;   // above the regulator's limit: this state and every faster one are dropped
    out.states[out.count++] = {khz[i], uv};
  }
  if (out.count == 0) [[unlikely]] return {};
  // safe_fmax_vmin: 0.9 x the highest frequency that runs at the lowest voltage.
  uint32_t lowest = UINT32_MAX, fastest = 0;
  for (uint32_t i = 0; i < out.count; ++i) lowest = out.states[i].microvolts < lowest ? out.states[i].microvolts : lowest;
  for (uint32_t i = 0; i < out.count; ++i) {
    if (out.states[i].microvolts == lowest && out.states[i].khz > fastest) fastest = out.states[i].khz;
  }
  out.safe_fmax_vmin_khz = static_cast<uint32_t>(uint64_t{fastest} * 9 / 10);
  return out;
}

uint32_t gpu_idle_load(uint32_t busy, uint32_t total) {
  if (total == 0 || busy > total) return 1000;
  return static_cast<uint32_t>(uint64_t{busy} * 1000 / total);
}

// The on-demand rule: above the up threshold the maximum; within the down differential below it, the current frequency; otherwise the frequency that
// would put the load half way into the differential.
uint32_t gpu_ondemand_khz(uint32_t load, uint32_t current_khz, uint32_t max_khz) {
  if (load > kGpuOndemandUpThreshold) return max_khz;
  if (load > kGpuOndemandUpThreshold - kGpuOndemandDownDifferential) return current_khz;
  return static_cast<uint32_t>(uint64_t{current_khz} * load / (kGpuOndemandUpThreshold - kGpuOndemandDownDifferential / 2));
}

uint32_t gpu_pstate_at_or_above(const NvTegraGpuPstates& states, uint32_t khz) {
  for (uint32_t i = 0; i < states.count; ++i) {
    if (states.states[i].khz >= khz) return i;
  }
  return states.count ? states.count - 1 : 0;
}

}  // namespace hardware::nv_tegra
