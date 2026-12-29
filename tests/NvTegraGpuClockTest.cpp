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

// Host test of the integrated GPUs' identification and clock and voltage arithmetic (docs/Hardware/Nvidia/Tegra.md 1.2, 3.5, 4.4, 5.9, 15.2-15.5,
// Tegra.IntegratedGpus.md 2): the generated tables against literal values of the document, the BOOT_0 ids, the PL dividers, the coefficient search
// (checked against an exhaustive search over every M, N and PL inside the limits), N_lo, the ramp steps, the NA arithmetic and the fuse decode (every
// bit flip of a fused word), the voltage model, the performance-state tables, the load and the on-demand rule.
//
// Run: tests/run_host_tests.sh NvTegraGpuClockTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakePlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Chip = NvTegraGpuChip;
namespace T = gpu_tables;

void test_tables() {
  // 5.9 offsets and fields, literal.
  CHECK(T::GPCPLL_CFG == 0x137000 && T::GPCPLL_COEFF == 0x137004 && T::GPCPLL_CFG2 == 0x13700c && T::GPCPLL_DVFS0 == 0x137010 &&
        T::GPCPLL_DVFS1 == 0x137014 && T::GPCPLL_CFG3 == 0x137018 && T::GPCPLL_NDIV_SLOWDOWN == 0x13701c && T::SEL_VCO == 0x137100 &&
        T::GPC2CLK_OUT == 0x137250 && T::BYPASSCTRL_SYS == 0x137340);
  CHECK(T::GPCPLL_CFG_LOCK_MASK == 1u << 17 && T::GPCPLL_CFG_LOCK_DET_OFF_MASK == 1u << 4 && T::GPCPLL_CFG_SYNC_MODE_MASK == 4);
  CHECK(T::GPCPLL_COEFF_PL_MASK == 0x3f0000 && T::GPCPLL_COEFF_N_MASK == 0xff00 && T::GPCPLL_CFG2_PLL_STEPA_MASK == 0xff000000u);
  CHECK(T::GPCPLL_CFG3_PLL_STEPB_MASK == 0xff0000 && T::GPCPLL_CFG3_DFS_TESTOUT_MASK == 0x7f000000 && T::GPCPLL_CFG3_VCO_CTRL_MASK == 0x1ff);
  CHECK(T::GPCPLL_DVFS1_DFS_CAL_DONE_MASK == 1u << 31 && T::GPCPLL_DVFS1_EN_DFS_CAL_MASK == 1u << 30 && T::GPCPLL_DVFS1_EN_DFS_MASK == 1u << 29);
  CHECK(T::GPCPLL_NDIV_SLOWDOWN_EN_DYNRAMP_MASK == 1u << 31 && T::GPCPLL_NDIV_SLOWDOWN_SLOWDOWN_USING_PLL_MASK == 1u << 22);
  CHECK(T::GPC2CLK_OUT_VCODIV_MASK == 0x3f00 && T::kGpc2clkOutInit == 0x8000003c);
  CHECK(T::GPC_BCAST_NDIV_SLOWDOWN_DEBUG == 0x1328a0 && T::GPC_BCAST_GPCPLL_DVFS2 == 0x132820 && T::GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE == 1u << 16);
  CHECK(T::PWR_PMU_IDLE_MASK(4) == 0x10a544 && T::PWR_PMU_IDLE_COUNT(0) == 0x10a508 && T::PWR_PMU_IDLE_CTRL(4) == 0x10a54c &&
        T::PWR_PMU_IDLE_THRESHOLD(0) == 0x10a8a0 && T::PWR_PMU_IDLE_INTR == 0x10a9e8 && T::PWR_PMU_IDLE_INTR_STATUS == 0x10a9ec);
  // 15.2-15.4 values.
  CHECK(T::kGk20aPstates[0] == 72000 && T::kGk20aPstates[14] == 852000 && T::kGm20bPstates[12] == 998400 && T::kGp10bPstates[12] == 1300500);
  CHECK(T::kGk20aCvb[0].c0 == 1209886 && T::kGk20aCvb[14].c5 == -48 && T::kGk20aCvb[9].c2 == -274);
  CHECK(T::kGm20bCvbSpeedo0[11].c0 == 2647676 && T::kGm20bCvbSpeedo0[11].c1 == -106455 && T::kGm20bCvbSpeedo0[0].c2 == 1632);
  CHECK(T::kGm20bCvbNoiseAware[12].c0 == 1316991 && T::kGm20bCvbNoiseAware[3].c4 == -21583);
  CHECK(T::kGm20bVminBySpeedoId[2] == 818750 && T::kMaxMicrovolts == 1200000 && T::kModelTemperature == -10);
  CHECK(T::kGm20bPll.max_u_khz == 38400 && T::kGk20aPll.max_vco_khz == 2064000 && T::kGm20bPll.max_pl == 31);
  CHECK(T::kDetCoeffSlope == -165230 && T::kDetCoeffOffset == 214007 && T::kVcoCtrl == 0x38);
}

void test_identification() {
  CHECK(gpu_boot0_chip_id(0x0ea000a1) == 0xea && gpu_boot0_chip_id(0x12b000a1) == 0x12b && gpu_boot0_chip_id(0x13b000a1) == 0x13b);
  CHECK(gpu_chip_by_id(0xea)->chip == Chip::Gk20a && gpu_chip_by_id(0x12b)->chip == Chip::Gm20b && gpu_chip_by_id(0x13b)->chip == Chip::Gp10b);
  CHECK(gpu_chip_by_id(0x15b)->chip == Chip::Gv11b && gpu_chip_by_id(0x17b)->chip == Chip::Ga10b && gpu_chip_by_id(0x1ab)->chip == Chip::Gb10b);
  CHECK(gpu_chip_by_id(0xe4) == nullptr && gpu_chip_by_id(0) == nullptr);
  CHECK(gpu_chip(Chip::Gk20a).dma_bits == 34 && gpu_chip(Chip::Gm20b).dma_bits == 34 && gpu_chip(Chip::Gp10b).dma_bits == 36 &&
        gpu_chip(Chip::Gv11b).dma_bits == 38 && gpu_chip(Chip::Ga10b).dma_bits == 39 && gpu_chip(Chip::Gb10b).dma_bits == 40);
  CHECK(gpu_chip(Chip::Gk20a).has_vdd && gpu_chip(Chip::Gm20b).has_vdd && !gpu_chip(Chip::Gp10b).has_vdd);
  CHECK(!gpu_chip(Chip::Gk20a).has_ref_clock && gpu_chip(Chip::Gm20b).has_ref_clock && !gpu_chip(Chip::Gp10b).gpcpll);
  CHECK(gpu_chip(Chip::Gb10b).compatible == nullptr && !gpu_chip(Chip::Gv11b).section_7_7);
  driver::PlatformDevice node = FakePlatformBus::make("gpu@57000000", "nvidia,gm20b");
  CHECK(gpu_chip_by_compatible(node)->chip == Chip::Gm20b);
  node = FakePlatformBus::make("gpu@57000000", "nvidia,tegra124-dc");
  CHECK(gpu_chip_by_compatible(node) == nullptr);
}

void test_dividers() {
  const uint32_t want[] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 12, 16, 20, 24, 32};
  for (uint32_t pl = 0; pl < 15; ++pl) CHECK(gpu_pl_to_div(Chip::Gk20a, pl) == want[pl]);
  CHECK(gpu_pl_to_div(Chip::Gk20a, 15) == 1 && gpu_pl_to_div(Chip::Gk20a, 63) == 1);
  CHECK(gpu_div_to_pl(Chip::Gk20a, 1) == 0 && gpu_div_to_pl(Chip::Gk20a, 7) == 6 && gpu_div_to_pl(Chip::Gk20a, 12) == 8 && gpu_div_to_pl(Chip::Gk20a, 16) == 9);
  CHECK(gpu_div_to_pl(Chip::Gk20a, 17) == 12 && gpu_div_to_pl(Chip::Gk20a, 24) == 13 && gpu_div_to_pl(Chip::Gk20a, 25) == 14 && gpu_div_to_pl(Chip::Gk20a, 99) == 14);
  // The search never returns PL 10 or 11 (repeats of 12 and 16).
  for (uint32_t d = 1; d <= 40; ++d) CHECK(gpu_div_to_pl(Chip::Gk20a, d) != 10 && gpu_div_to_pl(Chip::Gk20a, d) != 11);
  CHECK(gpu_pl_to_div(Chip::Gm20b, 7) == 7 && gpu_div_to_pl(Chip::Gm20b, 7) == 7);
  CHECK(gpu_pll_rate_khz(Chip::Gk20a, 38400, {2, 60, 6}) == 72000 && gpu_pll_rate_khz(Chip::Gk20a, 38400, {0, 60, 6}) == 0);
  CHECK(gpu_pll_rate_khz(Chip::Gm20b, 38400, {1, 52, 1}) == 998400 && gpu_pll_rate_khz(Chip::Gm20b, 38400, {1, 52, 0}) == 0);
  CHECK(gpu_pll_limits(Chip::Gp10b) == nullptr && gpu_pll_limits(Chip::Gk20a) == &T::kGk20aPll);
}

// An exhaustive best over every PL, M and N inside the limits (no pruning), to compare the search with.
uint32_t best_delta(Chip chip, uint32_t parent, uint32_t rate) {
  const T::PllLimits& l = *gpu_pll_limits(chip);
  const uint64_t target = uint64_t{rate} * 2;
  const uint64_t target_vco = target + target / 50;
  const uint64_t max_vco = target_vco > l.max_vco_khz ? target_vco : l.max_vco_khz;
  uint32_t best = UINT32_MAX;
  for (uint32_t pl = 0; pl <= 31; ++pl) {
    const uint32_t div = gpu_pl_to_div(chip, pl);
    if (div < l.min_pl || div > l.max_pl) continue;
    for (uint32_t m = l.min_m; m <= l.max_m; ++m) {
      const uint32_t u = parent / m;
      if (u < l.min_u_khz || u > l.max_u_khz) continue;
      for (uint32_t n = l.min_n; n <= l.max_n; ++n) {
        const uint64_t vco = uint64_t{parent} * n / m;
        if (vco < l.min_vco_khz || vco > max_vco) continue;
        const uint64_t result = (vco + div / 2) / div;
        const uint32_t d = static_cast<uint32_t>(result > target ? result - target : target - result);
        best = d < best ? d : best;
      }
    }
  }
  return best;
}

void test_search() {
  // Values computed from the document's algorithm by hand (a separate reading).
  Optional<NvTegraPllChoice> c = gpu_pll_search(Chip::Gk20a, 38400, 72000);
  CHECK(c && c->coefficients.m == 2 && c->coefficients.n == 60 && c->coefficients.pl == 6 && c->actual_khz == 72000);
  c = gpu_pll_search(Chip::Gk20a, 38400, 852000);
  CHECK(c && c->coefficients.m == 3 && c->coefficients.n == 133 && c->coefficients.pl == 0 && c->actual_khz == 851200);
  c = gpu_pll_search(Chip::Gk20a, 38400, 396000);
  CHECK(c && c->coefficients.m == 3 && c->coefficients.n == 124 && c->coefficients.pl == 1 && c->actual_khz == 396800);
  c = gpu_pll_search(Chip::Gk20a, 12000, 852000);
  CHECK(c && c->coefficients.m == 1 && c->coefficients.n == 142 && c->coefficients.pl == 0 && c->actual_khz == 852000);
  c = gpu_pll_search(Chip::Gm20b, 38400, 998400);
  CHECK(c && c->coefficients.m == 1 && c->coefficients.n == 52 && c->coefficients.pl == 1);
  c = gpu_pll_search(Chip::Gm20b, 38400, 76800, 1);
  CHECK(c && c->coefficients.m == 1 && c->coefficients.n == 36 && c->coefficients.pl == 9);
  // Every performance state of both chips at both common parents: inside the limits, and as close as the exhaustive search can get.
  for (Chip chip : {Chip::Gk20a, Chip::Gm20b}) {
    const T::PllLimits& l = *gpu_pll_limits(chip);
    const uint32_t* states = chip == Chip::Gk20a ? T::kGk20aPstates : T::kGm20bPstates;
    const uint32_t count = chip == Chip::Gk20a ? 15 : 13;
    for (uint32_t parent : {12000u, 38400u}) {
      for (uint32_t i = 0; i < count; ++i) {
        c = gpu_pll_search(chip, parent, states[i]);
        CHECK(c.has_value());
        if (!c) continue;
        const NvTegraPllCoefficients& k = c->coefficients;
        const uint64_t vco = uint64_t{parent} * k.n / k.m;
        CHECK(k.m >= l.min_m && k.m <= l.max_m && k.n >= l.min_n && k.n <= l.max_n && vco >= l.min_vco_khz && vco <= l.max_vco_khz);
        const uint32_t div = gpu_pl_to_div(chip, k.pl);
        const uint64_t result = (vco + div / 2) / div, target = uint64_t{states[i]} * 2;
        const uint32_t delta = static_cast<uint32_t>(result > target ? result - target : target - result);
        CHECK(delta == best_delta(chip, parent, states[i]));
      }
    }
  }
  // Refusals: no limits (GP10B), a zero parent or rate, a parent no M can divide into the U range, a fixed M outside it.
  CHECK(!gpu_pll_search(Chip::Gp10b, 38400, 72000));
  CHECK(!gpu_pll_search(Chip::Gk20a, 0, 72000) && !gpu_pll_search(Chip::Gk20a, 38400, 0));
  CHECK(!gpu_pll_search(Chip::Gk20a, 11000, 72000));
  CHECK(!gpu_pll_search(Chip::Gm20b, 38400, 76800, 4));   // U = 9.6 MHz
  CHECK(!gpu_pll_search(Chip::Gm20b, 38400, 76800, 256));
  CHECK(!gpu_pll_search(Chip::Gk20a, 38400, 0xffffffffu));
  // N_lo and the step constants.
  CHECK(gpu_pll_n_lo(Chip::Gk20a, 38400, 1) == 27 && gpu_pll_n_lo(Chip::Gk20a, 38400, 3) == 79 && gpu_pll_n_lo(Chip::Gm20b, 38400, 1) == 34);
  CHECK(gpu_pll_n_lo(Chip::Gk20a, 0, 1) == 0 && gpu_pll_n_lo(Chip::Gp10b, 38400, 1) == 0);
  CHECK(gpu_ramp_steps(12000)->step_a == 0x2b && gpu_ramp_steps(12800)->step_b == 0x0b && gpu_ramp_steps(13000)->step_a == 0x2b);
  CHECK(gpu_ramp_steps(19200)->step_a == 0x12 && gpu_ramp_steps(19200)->step_b == 0x08);
  CHECK(gpu_ramp_steps(38400)->step_a == 0x04 && gpu_ramp_steps(38400)->step_b == 0x05 && gpu_ramp_steps(26000) == nullptr);
  CHECK(gpu_na_fixed_m(38400) == 1 && gpu_na_fixed_m(12000) == 4 && gpu_na_fixed_m(0) == 0);
}

void test_noise_aware() {
  CHECK(gpu_na_det_coeff(1000000) == 49 && gpu_na_det_coeff(800000) == 82 && gpu_na_det_coeff(1200000) == 16);
  CHECK(gpu_na_det_coeff(0) == 0x7f && gpu_na_det_coeff(2000000) == 0);   // clamped both ways
  // Fuse: INTERCEPT_FRAC 3:0, INTERCEPT_INT 13:4, SLOPE_FRAC 23:14, SLOPE_INT 29:24, FUSE_REV 31:30.
  const uint32_t fused = 1u << 30 | 12u << 24 | 345u << 14 | 700u << 4 | 5u;
  Optional<NvTegraNaCalibration> cal = gpu_na_fuse_calibration(fused);
  CHECK(cal && cal->slope_uv == 12345 && cal->offset_uv == 700500);
  CHECK(!gpu_na_fuse_calibration(fused & 0x3fffffffu));
  // Every bit flip changes exactly the field it lands in, or makes the word unfused.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const Optional<NvTegraNaCalibration> f = gpu_na_fuse_calibration(fused ^ (1u << bit));
    if (bit == 30) {
      CHECK(!f);
      continue;
    }
    CHECK(f.has_value());
    if (!f) continue;
    const bool slope_bit = bit >= 14 && bit <= 29, offset_bit = bit <= 13;
    CHECK((f->slope_uv != cal->slope_uv) == slope_bit && (f->offset_uv != cal->offset_uv) == offset_bit);
  }
  const NvTegraNaCalibration measured = gpu_na_measured_calibration(1000000, 20);
  CHECK(measured.slope_uv == 10000 && measured.offset_uv == 800000);
  CHECK(gpu_na_ext_cal(1000000, measured) == 20 && gpu_na_ext_cal(1005000, measured) == 21 && gpu_na_ext_cal(1000000, {}) == 0);
  // n with det_delta 0 (ext_cal taken at the same voltage): n_int = n_eff, rem = -4096, sdm_din = 0xf0.
  NvTegraNaDivider d = gpu_na_divider(52, 1000000, measured);
  CHECK(d.n_int == 52 && d.sdm_din == 0xf0 && d.coeff == 49 && d.ext_cal == 20);
  // Clamped at 1 << 6 and at max N << 6.
  d = gpu_na_divider(0, 1000000, measured);
  CHECK(d.n_int == 1 && d.sdm_din == 0xf0);
  d = gpu_na_divider(300, 1000000, measured);
  CHECK(d.n_int == 255);
  d = gpu_na_divider(40, 1000000, {});
  CHECK(d.n_int == 40 && d.ext_cal == 0);
}

void test_voltage() {
  CHECK(gpu_round_div(5, 2) == 3 && gpu_round_div(-5, 2) == -3 && gpu_round_div(4, 3) == 1 && gpu_round_div(-4, 3) == -1 && gpu_round_div(5, -2) == -3);
  // Values computed from the document's formula by hand.
  CHECK(gpu_cvb_microvolts(T::kGk20aCvb[0], 1500, 0) == 786000 && gpu_cvb_microvolts(T::kGk20aCvb[14], 1500, 0) == 1223000);
  CHECK(gpu_cvb_microvolts(T::kGk20aCvb[9], 1500, 0) == 1062000 && gpu_cvb_microvolts(T::kGk20aCvb[0], 2000, 0) == 692000);
  CHECK(gpu_cvb_microvolts(T::kGk20aCvb[14], 0, 0) == 1608000 && gpu_cvb_microvolts(T::kGk20aCvb[9], 2000, 0) == 932000);
  CHECK(gpu_cvb_microvolts(T::kGm20bCvbNoiseAware[0], 1500, 840000) == 840000 && gpu_cvb_microvolts(T::kGm20bCvbNoiseAware[12], 2000, 840000) == 1110000);
  CHECK(gpu_cvb_microvolts(T::kGm20bCvbSpeedo0[0], 1500, 950000) == 950000 && gpu_cvb_microvolts(T::kGm20bCvbSpeedo0[11], 1500, 950000) == 1419000);
  // Performance-state tables.
  Optional<NvTegraGpuPstates> p = gpu_pstates(Chip::Gk20a, 2000, 0);
  CHECK(p && p->count == 15 && !p->noise_aware && p->states[0].khz == 72000 && p->states[0].microvolts == 692000 && p->states[14].microvolts == 1068000);
  p = gpu_pstates(Chip::Gk20a, 1500, 0);
  CHECK(p && p->count == 14 && p->states[13].khz == 804000);   // 852 MHz needs 1.223 V: dropped
  p = gpu_pstates(Chip::Gm20b, 2000, 1);
  CHECK(p && p->noise_aware && p->count == 13 && p->vmin_microvolts == 840000 && p->states[12].microvolts == 1110000);
  // safe_fmax_vmin: the states at 840 mV, 0.9 x the fastest of them.
  uint32_t fastest = 0;
  for (uint32_t i = 0; i < p->count; ++i) fastest = p->states[i].microvolts == 840000 ? p->states[i].khz : fastest;
  CHECK(fastest != 0 && p->safe_fmax_vmin_khz == fastest * 9 / 10);
  p = gpu_pstates(Chip::Gm20b, 1500, 0);
  CHECK(p && !p->noise_aware && p->vmin_microvolts == 950000 && p->count < 12 && p->count > 0);
  p = gpu_pstates(Chip::Gm20b, 1500, 4);
  CHECK(p && p->vmin_microvolts == 810000);
  CHECK(!gpu_pstates(Chip::Gm20b, 1500, 5) && !gpu_pstates(Chip::Gm20b, 1500, -1));
  CHECK(!gpu_pstates(Chip::Gk20a, -100000, 0));   // every state far above 1.2 V
  p = gpu_pstates(Chip::Gp10b, 0, 0);
  CHECK(p && p->count == 13 && p->states[12].khz == 1300500 && p->states[0].microvolts == 0);
  CHECK(!gpu_pstates(Chip::Gv11b, 0, 0));
}

void test_scaling() {
  CHECK(gpu_idle_load(0, 0) == 1000 && gpu_idle_load(5, 4) == 1000 && gpu_idle_load(1, 4) == 250 && gpu_idle_load(0, 10) == 0);
  CHECK(gpu_idle_load(0x7fffffff, 0x7fffffff) == 1000);
  CHECK(gpu_ondemand_khz(451, 300000, 852000) == 852000);
  CHECK(gpu_ondemand_khz(450, 300000, 852000) == 300000 && gpu_ondemand_khz(401, 300000, 852000) == 300000);
  CHECK(gpu_ondemand_khz(400, 300000, 852000) == 300000 * 400 / 425 && gpu_ondemand_khz(0, 300000, 852000) == 0);
  NvTegraGpuPstates p = *gpu_pstates(Chip::Gk20a, 2000, 0);
  CHECK(gpu_pstate_at_or_above(p, 0) == 0 && gpu_pstate_at_or_above(p, 72000) == 0 && gpu_pstate_at_or_above(p, 72001) == 1);
  CHECK(gpu_pstate_at_or_above(p, 852000) == 14 && gpu_pstate_at_or_above(p, 900000) == 14);
  NvTegraGpuPstates empty;
  CHECK(gpu_pstate_at_or_above(empty, 1) == 0);
}

}  // namespace

int main() {
  test_tables();
  test_identification();
  test_dividers();
  test_search();
  test_noise_aware();
  test_voltage();
  test_scaling();
  if (g_failed == 0) printf("NvTegraGpuClockTest: all checks passed\n");
  return g_failed == 0 ? 0 : 1;
}
