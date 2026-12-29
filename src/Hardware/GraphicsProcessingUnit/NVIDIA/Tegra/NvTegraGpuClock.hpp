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

// The integrated GPUs' identification and the arithmetic of their clocks and voltages (docs/Hardware/Nvidia/Tegra.md 1.2, 3.5, 4.4, 15.2-15.5,
// Tegra.IntegratedGpus.md 2): the BOOT_0 chip ids, the GPCPLL dividers, the coefficient search, the ramp step constants, the GM20B noise-aware (NA)
// detection arithmetic and fuse calibration, the voltage model, and the load and on-demand target of the frequency scaling. No registers are touched
// here; NvTegraGpu programs what these compute.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuTables.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

enum class NvTegraGpuChip : uint8_t { Gk20a, Gm20b, Gp10b, Gv11b, Ga10b, Gb10b };

// One integrated GPU (1.2, 3.5, 4.4; Tegra.IntegratedGpus.md 2).
struct NvTegraGpuChipInfo {
  NvTegraGpuChip chip;
  uint16_t chip_id;          // PMC_BOOT_0 bits 28:20 (architecture << 4 | implementation)
  const char* name;
  const char* compatible;    // the devicetree compatible; null for GB10B (a PCI function)
  uint8_t dma_bits;          // the DMA mask (`iommu_bit` on GK20A, GM20B and GP10B)
  bool has_vdd;              // the "vdd" supply (GK20A, GM20B)
  bool has_ref_clock;        // the "ref" clock (GM20B)
  bool gpcpll;               // the GPCPLL is programmed by the driver (GK20A, GM20B); GP10B's clock is a Tegra clock
  bool section_7_7;          // powered by the sequence of 7.7 (GK20A, GM20B, GP10B); GV11B, GA10B and GB10B are powered as Tegra.IntegratedGpus.md says
};

inline constexpr uint64_t kGpuPwrClockHz = 204'000'000;   // "pwr" (PMU clock), 4.4 and 7.7 step 1

// PMC_BOOT_0 bits 28:20: the chip id the tables use.
constexpr uint32_t gpu_boot0_chip_id(uint32_t boot0) { return (boot0 >> 20) & 0x1ff; }
const NvTegraGpuChipInfo* gpu_chip_by_id(uint32_t chip_id);
const NvTegraGpuChipInfo* gpu_chip_by_compatible(const driver::PlatformDevice& device);
const NvTegraGpuChipInfo& gpu_chip(NvTegraGpuChip chip);

// --- GPCPLL (15.2, 15.3)

struct NvTegraPllCoefficients {
  uint32_t m = 0, n = 0, pl = 0;
};

// The PLL limits of a chip that has a GPCPLL (GK20A, GM20B); null for the others.
const gpu_tables::PllLimits* gpu_pll_limits(NvTegraGpuChip chip);
// GK20A: PL 0..14 through the table, 15 and above divide by 1. GM20B: the divider is PL.
uint32_t gpu_pl_to_div(NvTegraGpuChip chip, uint32_t pl);
// GK20A: the first PL (0..13) whose divider is at least `div`, otherwise 14. GM20B: `div` itself.
uint32_t gpu_div_to_pl(NvTegraGpuChip chip, uint32_t div);
// The GPC clock in kHz: parent x N / (M x div(PL)) / 2. 0 for M = 0 or a divider of 0.
uint32_t gpu_pll_rate_khz(NvTegraGpuChip chip, uint32_t parent_khz, const NvTegraPllCoefficients& c);

// The coefficient search of 15.2 for a GPC clock of `rate_khz`. `fixed_m` (GM20B NA mode) pins M (min M = max M). Empty when no M/N/PL inside the
// limits reaches the VCO range. `actual_khz` gets the GPC clock the result gives.
struct NvTegraPllChoice {
  NvTegraPllCoefficients coefficients;
  uint32_t actual_khz = 0;
};
[[nodiscard]] Optional<NvTegraPllChoice> gpu_pll_search(NvTegraGpuChip chip, uint32_t parent_khz, uint32_t rate_khz, uint32_t fixed_m = 0);
// N_lo = ceil(M x min VCO / parent): the lowest N that keeps the VCO in range.
uint32_t gpu_pll_n_lo(NvTegraGpuChip chip, uint32_t parent_khz, uint32_t m);
// The ramp step constants for a parent rate; null when the rate is not one of 12, 12.8, 13, 19.2 or 38.4 MHz.
const gpu_tables::RampSteps* gpu_ramp_steps(uint32_t parent_khz);
// GM20B NA mode: M = ceil(max U / parent) (15.3), the value that min M and max M are both set to. 0 for a parent of 0.
uint32_t gpu_na_fixed_m(uint32_t parent_khz);

// --- GM20B noise-aware mode (15.3)

// Detection coefficient for a voltage: round((round(mV x slope / 1000) + offset) / 1000), at most 0x7f (and at least 0).
uint32_t gpu_na_det_coeff(uint32_t microvolts);
// The detection slope and offset (µV): from FUSE_RESERVED_CALIB0 when FUSE_REV != 0, or from the PLL's own calibration.
struct NvTegraNaCalibration {
  int32_t slope_uv = 0;
  int32_t offset_uv = 0;
};
// FUSE_RESERVED_CALIB0 (5.9): empty when FUSE_REV is 0 (not fused).
[[nodiscard]] Optional<NvTegraNaCalibration> gpu_na_fuse_calibration(uint32_t calib0);
// The calibration without a fuse: slope 10000 µV, offset = current µV - DFS_TESTOUT x 10000.
NvTegraNaCalibration gpu_na_measured_calibration(uint32_t current_microvolts, uint32_t dfs_testout);
// ext_cal = round((µV - offset) / slope), within the 7 bits of DVFS2. 0 for a slope of 0.
uint32_t gpu_na_ext_cal(uint32_t microvolts, const NvTegraNaCalibration& cal);
// The NA N for a voltage: det_delta = min(round((µV - offset) / slope) - ext_cal, det_max = 0) x coeff; n = (n_eff << 6) - det_delta clamped to
// [1 << 6, max N << 6]; n_int = n >> 6; sdm_din = ((((n & 0x3f) << 7) - 4096) >> 8) & 0xff.
struct NvTegraNaDivider {
  uint32_t n_int = 0;
  uint32_t sdm_din = 0;
  uint32_t coeff = 0;
  uint32_t ext_cal = 0;
};
NvTegraNaDivider gpu_na_divider(uint32_t n_eff, uint32_t microvolts, const NvTegraNaCalibration& cal);

// --- voltage (15.4)

// Round to nearest (halves away from zero), as the model's helpers do. `d` must not be 0.
constexpr int64_t gpu_round_div(int64_t x, int64_t d) { return ((x > 0) == (d > 0)) ? (x + d / 2) / d : (x - d / 2) / d; }
// The model: speedo scaled by 100, the temperature (-10) by 10, the result rounded up to a whole millivolt and at least `vmin`.
uint32_t gpu_cvb_microvolts(const gpu_tables::CvbCoefficients& c, int32_t speedo, uint32_t vmin_microvolts);

// The performance states of a chip with its speedo id: frequency in kHz and voltage in µV (0 for GP10B, whose voltage is its power domain's).
inline constexpr uint32_t kGpuMaxPstates = 15;
struct NvTegraGpuPstate {
  uint32_t khz = 0;
  uint32_t microvolts = 0;
};
struct NvTegraGpuPstates {
  NvTegraGpuPstate states[kGpuMaxPstates];
  uint32_t count = 0;
  bool noise_aware = false;      // GM20B with speedo id != 0
  uint32_t vmin_microvolts = 0;
  uint32_t safe_fmax_vmin_khz = 0;   // 0.9 x the highest frequency at the lowest voltage (GM20B)
};
// Empty for a chip this model does not cover (GV11B and later), a GM20B speedo id outside 0..4, or a voltage above 1.2 V in every state. States
// whose voltage would exceed 1.2 V are dropped from the top.
[[nodiscard]] Optional<NvTegraGpuPstates> gpu_pstates(NvTegraGpuChip chip, int32_t speedo, int32_t speedo_id);

// --- frequency scaling (15.5)

// Load in 1/1000 from the busy and the total counter: 1000 when total is 0 or busy exceeds it.
uint32_t gpu_idle_load(uint32_t busy, uint32_t total);
// The on-demand governor (up threshold 45 %, down differential 5 %): the frequency it asks for.
inline constexpr uint32_t kGpuOndemandUpThreshold = 450, kGpuOndemandDownDifferential = 50;   // in 1/1000
uint32_t gpu_ondemand_khz(uint32_t load, uint32_t current_khz, uint32_t max_khz);
// The first performance state at or above `khz` (the last when none is).
uint32_t gpu_pstate_at_or_above(const NvTegraGpuPstates& states, uint32_t khz);

}  // namespace hardware::nv_tegra
