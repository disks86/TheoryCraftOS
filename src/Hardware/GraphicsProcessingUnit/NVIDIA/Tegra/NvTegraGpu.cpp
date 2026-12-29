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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
namespace T = gpu_tables;
using driver::ResourceStatus;

constexpr StringView kVdd = "vdd";
constexpr StringView kGpuClock = "gpu";
constexpr StringView kRefClock = "ref";
constexpr StringView kPwrClock = "pwr";
constexpr StringView kGpuReset = "gpu";

constexpr uint32_t kCfgEnable = T::GPCPLL_CFG_ENABLE_MASK, kCfgIddq = T::GPCPLL_CFG_IDDQ_MASK, kCfgSyncMode = T::GPCPLL_CFG_SYNC_MODE_MASK;
constexpr uint32_t kCfgLockDetOff = T::GPCPLL_CFG_LOCK_DET_OFF_MASK, kCfgLock = T::GPCPLL_CFG_LOCK_MASK;
constexpr uint32_t kSlowdownUsingPll = T::GPCPLL_NDIV_SLOWDOWN_SLOWDOWN_USING_PLL_MASK, kEnDynramp = T::GPCPLL_NDIV_SLOWDOWN_EN_DYNRAMP_MASK;
constexpr uint32_t kSelVco = T::SEL_VCO_GPC2CLK_OUT_MASK;
constexpr uint32_t kVcodiv2 = 2, kVcodiv1 = 0;   // GPC2CLK_OUT VCODIV: 2 divides by 2, 0 by 1 (5.9)
// DVFS1 bits 25 and 16 (DFS_CTRL bits 9 and 0) that the ext_cal step sets once (15.3).
constexpr uint32_t kDvfs1ExtCalArmed = 1u << 25, kDvfs1ExtCalSet = 1u << 16;
// GM20B init (15.3): two clock-gating words and a field of 0x020160.
constexpr uint32_t kGm20bReg021944 = 0x021944, kGm20bReg021948 = 0x021948, kGm20bReg020160 = 0x020160, kGm20bReg020160Clear = 0x3fu << 16;
// PMU idle counter values (5.9, 15.5).
constexpr uint32_t kIdleTotal = 0, kIdleBusy = 4;
constexpr uint32_t kIdleMaskGr = 0x1, kIdleMaskCe2 = 0x200000;
constexpr uint32_t kIdleCtrlBusy = 2, kIdleCtrlAlways = 3;
constexpr uint32_t kIdleCountReset = 1u << 31, kIdleCountValue = 0x7fffffff;
constexpr uint32_t kIdleThreshold = 0x7fffffff;
// The highest register used here: BAR0 must reach the idle counters and the GPCPLL block.
constexpr uint64_t kBar0Needed = T::BYPASSCTRL_SYS + 4;

uint32_t lowest_bit(uint32_t v) { return v & (0u - v); }

}  // namespace

bool NvTegraGpu::initialize(const Config& config) {
  if (initialized_ || !config.device || !config.bar0 || !config.resources || !config.time) [[unlikely]] return false;
  const NvTegraGpuChipInfo* chip = gpu_chip_by_compatible(*config.device);
  if (!chip || !chip->section_7_7 || config.bar0->length() < kBar0Needed) [[unlikely]] return false;
  config_ = config;
  chip_ = chip;
  initialized_ = true;
  set_status("off");
  return true;
}

void NvTegraGpu::set_status(const char* text) {
  status_.clear();
  (void)status_.append("gpu: ");
  (void)status_.append(text);
}

int NvTegraGpu::fail(const char* what, const char* detail, int error) {
  status_.clear();
  (void)status_.append("gpu: ");
  (void)status_.append(what);
  if (detail && detail[0]) {
    (void)status_.append(": ");
    (void)status_.append(detail);
  }
  return error;
}

int NvTegraGpu::resource_error(const char* what, StringView name, ResourceStatus status) {
  status_.clear();
  (void)status_.append("gpu: ");
  (void)status_.append(what);
  (void)status_.append(" ");
  (void)status_.append(name);
  (void)status_.append(": ");
  (void)status_.append(driver::resource_status_name(status));
  return status == ResourceStatus::Timeout ? E::kEtimedout : E::kEio;
}

// --- power (7.7)

// Undoes a partial power-up in reverse. A reset that was asserted stays asserted: the GPU is left held, as an unpowered partition should be.
void NvTegraGpu::unwind() {
  driver::IResourceControl& r = *config_.resources;
  const driver::PlatformDevice& d = *config_.device;
  reset_held_ = false;
  if (domain_on_) (void)r.power_off(d, domain_name_.view());
  if (pwr_clock_on_) (void)r.clock_disable(d, kPwrClock);
  if (ref_clock_on_) (void)r.clock_disable(d, kRefClock);
  if (gpu_clock_on_) (void)r.clock_disable(d, kGpuClock);
  if (vdd_on_) (void)r.supply_disable(d, kVdd);
  domain_on_ = pwr_clock_on_ = ref_clock_on_ = gpu_clock_on_ = vdd_on_ = false;
}

int NvTegraGpu::power_up() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return E::kEnodev;
  if (powered_) [[unlikely]] return E::kEbusy;
  driver::IResourceControl& r = *config_.resources;
  const driver::PlatformDevice& d = *config_.device;
  // Ok marks a resource as taken; Unsupported (firmware-owned) counts as done; anything else undoes the sequence.
  const auto take = [&](ResourceStatus s, const char* what, StringView name, bool* on) -> int {
    if (s == ResourceStatus::Ok) {
      if (on) *on = true;
      return 0;
    }
    if (s == ResourceStatus::Unsupported) return 0;
    const int error = resource_error(what, name, s);
    unwind();
    return error;
  };
  int error = 0;
  // Step 1: "vdd", the "gpu" clock, "ref" (GM20B), "pwr" at 204 MHz; 10 µs.
  if (chip_->has_vdd && (error = take(r.supply_enable(d, kVdd), "supply", kVdd, &vdd_on_)) != 0) [[unlikely]] return error;
  if ((error = take(r.clock_enable(d, kGpuClock), "clock", kGpuClock, &gpu_clock_on_)) != 0) [[unlikely]] return error;
  if (chip_->has_ref_clock && (error = take(r.clock_enable(d, kRefClock), "clock", kRefClock, &ref_clock_on_)) != 0) [[unlikely]] return error;
  if ((error = take(r.clock_enable(d, kPwrClock), "clock", kPwrClock, &pwr_clock_on_)) != 0) [[unlikely]] return error;
  if ((error = take(r.clock_set_rate(d, kPwrClock, kGpuPwrClockHz), "clock rate", kPwrClock, nullptr)) != 0) [[unlikely]] return error;
  delay(10);
  // Step 2: the power domain does the reset and the clamp; without one, reset, 10 µs, unclamp POWERGATE_3D, 10 µs, release, 10 µs.
  const driver::PlatformReference* domain = d.reference(driver::PlatformReferenceKind::PowerDomain, StringView());
  if (!domain && d.reference_count_of(driver::PlatformReferenceKind::PowerDomain) != 0) {
    for (uint32_t i = 0; !domain && i < d.reference_count; ++i) {
      if (d.references[i].kind == driver::PlatformReferenceKind::PowerDomain) domain = &d.references[i];
    }
  }
  if (domain) {
    (void)domain_name_.assign(domain->name.view());
    if ((error = take(r.power_on(d, domain->name.view()), "power domain", domain->name.view(), &domain_on_)) != 0) [[unlikely]] return error;
  } else {
    if (!config_.pmc) [[unlikely]] {
      unwind();
      return fail("no power domain and no PMC to remove the 3D clamp", "integration request R15", E::kEnodev);
    }
    if ((error = take(r.reset_assert(d, kGpuReset), "reset", kGpuReset, &reset_held_)) != 0) [[unlikely]] return error;
    delay(10);
    const ResourceStatus clamp = config_.pmc->remove_clamping(NvTegraPmcPartition::Gpu3d);
    if (clamp != ResourceStatus::Ok) [[unlikely]] {
      const int e = resource_error("PMC clamp", "3d", clamp);
      unwind();
      return e;
    }
    delay(10);
    if ((error = take(r.reset_release(d, kGpuReset), "reset", kGpuReset, nullptr)) != 0) [[unlikely]] return error;
    reset_held_ = false;
    delay(10);
  }
  // Step 3: a "gpu" clock that runs at 0 is set to its maximum (the platform rounds the request down to what the clock can do).
  if (r.clock_rate(d, kGpuClock) == 0 && (error = take(r.clock_set_rate(d, kGpuClock, UINT64_MAX), "clock rate", kGpuClock, nullptr)) != 0) [[unlikely]] {
    return error;
  }
  // Step 4: the DMA mask is chip().dma_bits. No IOMMU domain is attached (integration request R5), so the GPU sees bus addresses below that mask.
  // Step 5: speedo and speedo id. The GPU is not CPU-cache-coherent.
  int32_t speedo = 0, speedo_id = 0;
  speedo_known_ = config_.fuses && config_.fuses->gpu_speedo(&speedo, &speedo_id);
  speedo_ = speedo_known_ ? speedo : 0;
  speedo_id_ = speedo_known_ ? speedo_id : 0;
  // Identification: PMC_BOOT_0 must name the chip of the compatible.
  boot0_ = read(kGpuPmcBoot0);
  if (boot0_ == 0xffffffffu) [[unlikely]] {
    unwind();
    return fail("PMC_BOOT_0 reads all ones", "the GPU does not answer", E::kEio);
  }
  if (gpu_boot0_chip_id(boot0_) != chip_->chip_id) [[unlikely]] {
    const NvTegraGpuChipInfo* found = gpu_chip_by_id(gpu_boot0_chip_id(boot0_));
    unwind();
    status_.clear();
    (void)status_.append("gpu: PMC_BOOT_0 names ");
    (void)status_.append(found ? found->name : "an unknown chip");
    (void)status_.append(", the node ");
    (void)status_.append(chip_->name);
    return E::kEnodev;
  }
  powered_ = true;
  set_status(speedo_known_ ? "powered" : "powered (no speedo: integration request R14)");
  return 0;
}

void NvTegraGpu::power_down() {
  kernel::ScopedMutex guard(mutex_);
  if (!powered_) return;
  if (clocks_ready_ && chip_->gpcpll && pll_.enabled) {
    (void)slide(gpu_pll_n_lo(chip_->chip, parent_khz_, pll_.c.m), pll_.sdm_din);
    pll_disable();
    cfg_mask(0, kCfgIddq);
  }
  clocks_ready_ = scaling_ready_ = false;
  driver::IResourceControl& r = *config_.resources;
  const driver::PlatformDevice& d = *config_.device;
  if (pwr_clock_on_) (void)r.clock_disable(d, kPwrClock);
  if (ref_clock_on_) (void)r.clock_disable(d, kRefClock);
  if (gpu_clock_on_) (void)r.clock_disable(d, kGpuClock);
  pwr_clock_on_ = ref_clock_on_ = gpu_clock_on_ = false;
  delay(10);
  if (domain_on_) (void)r.power_off(d, domain_name_.view());
  if (vdd_on_) (void)r.supply_disable(d, kVdd);
  domain_on_ = vdd_on_ = false;
  powered_ = false;
  microvolts_ = 0;
  rate_khz_ = 0;
  set_status("off");
}

// --- GPCPLL (15.2, 15.3)

// GPCPLL_CFG read-modify-write without writing back LOCK, which is read-only.
void NvTegraGpu::cfg_mask(uint32_t clear, uint32_t set) { write(T::GPCPLL_CFG, (read(T::GPCPLL_CFG) & ~(clear | kCfgLock)) | set); }

void NvTegraGpu::read_pll() {
  const uint32_t coeff = read(T::GPCPLL_COEFF);
  pll_.c.m = (coeff & T::GPCPLL_COEFF_M_MASK) >> T::GPCPLL_COEFF_M_SHIFT;
  pll_.c.n = (coeff & T::GPCPLL_COEFF_N_MASK) >> T::GPCPLL_COEFF_N_SHIFT;
  pll_.c.pl = (coeff & T::GPCPLL_COEFF_PL_MASK) >> T::GPCPLL_COEFF_PL_SHIFT;
  pll_.sdm_din = read(T::GPCPLL_CFG2) & T::GPCPLL_CFG2_SDM_DIN_MASK;
  pll_.enabled = (read(T::GPCPLL_CFG) & kCfgEnable) != 0 && (read(T::SEL_VCO) & kSelVco) != 0;
}

void NvTegraGpu::write_coeff(const NvTegraPllCoefficients& c) {
  write(T::GPCPLL_COEFF, (c.m << T::GPCPLL_COEFF_M_SHIFT & T::GPCPLL_COEFF_M_MASK) | (c.n << T::GPCPLL_COEFF_N_SHIFT & T::GPCPLL_COEFF_N_MASK) |
                             (c.pl << T::GPCPLL_COEFF_PL_SHIFT & T::GPCPLL_COEFF_PL_MASK));
}

// VCODIV written twice and read back (15.2 step 1 and 3).
void NvTegraGpu::set_vcodiv(uint32_t value) {
  const uint32_t v = (read(T::GPC2CLK_OUT) & ~T::GPC2CLK_OUT_VCODIV_MASK) | (value << T::GPC2CLK_OUT_VCODIV_SHIFT & T::GPC2CLK_OUT_VCODIV_MASK);
  write(T::GPC2CLK_OUT, v);
  write(T::GPC2CLK_OUT, v);
  (void)read(T::GPC2CLK_OUT);
}

int NvTegraGpu::pll_enable() {
  cfg_mask(0, kCfgEnable);
  const uint32_t cfg = read(T::GPCPLL_CFG);
  if (gm20b()) {
    // GM20B: 40 µs, SYNC_MODE, then the VCO (no lock poll).
    delay(40);
    cfg_mask(0, kCfgSyncMode);
    (void)read(T::GPCPLL_CFG);
  } else {
    if (cfg & kCfgLockDetOff) cfg_mask(kCfgLockDetOff, 0);
    if (!config_.bar0->poll32(T::GPCPLL_CFG, kCfgLock, kCfgLock, *config_.time, 300, 1)) [[unlikely]] {
      pll_disable();
      return fail("GPCPLL did not lock", "300 us", E::kEtimedout);
    }
  }
  mask(T::SEL_VCO, 0, kSelVco);
  pll_.enabled = true;
  return 0;
}

void NvTegraGpu::pll_disable() {
  mask(T::SEL_VCO, kSelVco, 0);
  if (gm20b()) cfg_mask(kCfgSyncMode, 0);
  cfg_mask(kCfgEnable, 0);
  (void)read(T::GPCPLL_CFG);
  pll_.enabled = false;
}

// The dynamic ramp to a new N with the same M and PL (15.2). In NA mode the SDM moves with it: SDM_DIN_NEW before, SDM_DIN once the ramp is done.
int NvTegraGpu::slide(uint32_t n, uint32_t sdm_din) {
  const bool na = gm20b() && pstates_.noise_aware;
  if (n == pll_.c.n && (!na || sdm_din == pll_.sdm_din)) return 0;
  mask(T::GPCPLL_NDIV_SLOWDOWN, 0, kSlowdownUsingPll);
  delay(1);
  if (na) mask(T::GPCPLL_CFG2, T::GPCPLL_CFG2_SDM_DIN_NEW_MASK, sdm_din << T::GPCPLL_CFG2_SDM_DIN_NEW_SHIFT);
  NvTegraPllCoefficients c = pll_.c;
  c.n = n;
  write_coeff(c);
  delay(1);
  mask(T::GPCPLL_NDIV_SLOWDOWN, 0, kEnDynramp);
  const bool done = config_.bar0->poll32(T::GPC_BCAST_NDIV_SLOWDOWN_DEBUG, T::GPC_BCAST_NDIV_SLOWDOWN_DEBUG_DYNRAMP_DONE_SYNCED,
                                         T::GPC_BCAST_NDIV_SLOWDOWN_DEBUG_DYNRAMP_DONE_SYNCED, *config_.time, 500, 1);
  if (na) mask(T::GPCPLL_CFG2, T::GPCPLL_CFG2_SDM_DIN_MASK, sdm_din & T::GPCPLL_CFG2_SDM_DIN_MASK);
  mask(T::GPCPLL_NDIV_SLOWDOWN, kSlowdownUsingPll | kEnDynramp, 0);
  (void)read(T::GPCPLL_NDIV_SLOWDOWN);
  pll_.c.n = n;
  if (na) pll_.sdm_din = sdm_din;
  if (!done) [[unlikely]] return fail("GPCPLL dynamic ramp did not finish", "500 us", E::kEtimedout);
  return 0;
}

// Direct programming: VCODIV /2, disable, coefficients, enable, VCODIV /1 (15.2 GK20A, 15.3 GM20B).
int NvTegraGpu::program_direct(const NvTegraPllCoefficients& c, uint32_t sdm_din) {
  const bool na = gm20b() && pstates_.noise_aware;
  set_vcodiv(kVcodiv2);
  delay(2);
  pll_disable();
  write_coeff(c);
  if (na) mask(T::GPCPLL_CFG2, T::GPCPLL_CFG2_SDM_DIN_MASK, sdm_din & T::GPCPLL_CFG2_SDM_DIN_MASK);
  pll_.c = c;
  if (na) pll_.sdm_din = sdm_din;
  const int error = pll_enable();
  delay(2);
  set_vcodiv(kVcodiv1);
  return error;
}

// GM20B glitchless divider change: a PL that shares no bit with the old one goes through min(old | lowest(new), new | lowest(old)) first.
void NvTegraGpu::change_pl_glitchless(uint32_t pl) {
  const uint32_t old = pll_.c.pl;
  NvTegraPllCoefficients c = pll_.c;
  if ((old & pl) == 0) {
    const uint32_t a = old | lowest_bit(pl), b = pl | lowest_bit(old);
    c.pl = a < b ? a : b;
    write_coeff(c);
  }
  c.pl = pl;
  write_coeff(c);
  pll_.c.pl = pl;
}

// With sliding (15.2): the same M and PL slide; otherwise slide down to N_lo, change M/PL there, slide up. A failed slide falls back to direct.
int NvTegraGpu::program(const NvTegraPllCoefficients& c, uint32_t sdm_din) {
  if (pll_.enabled && pll_.c.m == c.m && pll_.c.pl == c.pl) {
    if (slide(c.n, sdm_din) == 0) return 0;
    return program_direct(c, sdm_din);
  }
  const bool na = gm20b() && pstates_.noise_aware;
  if (gm20b() && pll_.enabled && pll_.c.m == c.m && pll_.c.n == c.n && (!na || pll_.sdm_din == sdm_din)) {
    change_pl_glitchless(c.pl);
    return 0;
  }
  if (pll_.enabled && slide(gpu_pll_n_lo(chip_->chip, parent_khz_, pll_.c.m), pll_.sdm_din) != 0) [[unlikely]] return program_direct(c, sdm_din);
  const NvTegraPllCoefficients low = {c.m, gpu_pll_n_lo(chip_->chip, parent_khz_, c.m), c.pl};
  int error = 0;
  if (gm20b() && pll_.enabled && pll_.c.m == c.m && pll_.c.n == low.n) {
    change_pl_glitchless(c.pl);
  } else {
    error = program_direct(low, pll_.sdm_din);
  }
  if (error != 0) [[unlikely]] return error;
  if (slide(c.n, sdm_din) != 0) [[unlikely]] return program_direct(c, sdm_din);
  return 0;
}

Optional<NvTegraPllChoice> NvTegraGpu::search(uint32_t khz) {
  if (gm20b() && pstates_.noise_aware) {
    // NA mode pins M; with no M/N/PL at that M, the plain search is used.
    const uint32_t m = gpu_na_fixed_m(parent_khz_);
    if (m != 0) {
      Optional<NvTegraPllChoice> fixed = gpu_pll_search(chip_->chip, parent_khz_, khz, m);
      if (fixed) return fixed;
    }
  }
  return gpu_pll_search(chip_->chip, parent_khz_, khz);
}

// --- GM20B noise-aware DVFS (15.3)

void NvTegraGpu::set_dfs_coeff(uint32_t coeff) {
  mask(T::GPC_BCAST_GPCPLL_DVFS2, 0, T::GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE);
  mask(T::GPCPLL_DVFS0, T::GPCPLL_DVFS0_DFS_COEFF_MASK, coeff << T::GPCPLL_DVFS0_DFS_COEFF_SHIFT & T::GPCPLL_DVFS0_DFS_COEFF_MASK);
  delay(1);
  mask(T::GPC_BCAST_GPCPLL_DVFS2, T::GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE, 0);
}

void NvTegraGpu::set_ext_cal(uint32_t cal) {
  mask(T::GPC_BCAST_GPCPLL_DVFS2, T::GPC_BCAST_GPCPLL_DVFS2_EXT_CAL_MASK, cal & T::GPC_BCAST_GPCPLL_DVFS2_EXT_CAL_MASK);
  delay(1);
  const uint32_t dvfs1 = read(T::GPCPLL_DVFS1);
  if (!(dvfs1 & kDvfs1ExtCalArmed)) write(T::GPCPLL_DVFS1, dvfs1 | kDvfs1ExtCalArmed | kDvfs1ExtCalSet);
}

void NvTegraGpu::set_dfs_detection(uint32_t coeff, uint32_t cal) {
  mask(T::GPC_BCAST_GPCPLL_DVFS2, 0, T::GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE);
  // DET_MAX is 0 (fixed).
  mask(T::GPCPLL_DVFS0, T::GPCPLL_DVFS0_DFS_COEFF_MASK | T::GPCPLL_DVFS0_DFS_DET_MAX_MASK,
       coeff << T::GPCPLL_DVFS0_DFS_COEFF_SHIFT & T::GPCPLL_DVFS0_DFS_COEFF_MASK);
  delay(1);
  mask(T::GPC_BCAST_GPCPLL_DVFS2, T::GPC_BCAST_GPCPLL_DVFS2_EXT_STROBE, 0);
  set_ext_cal(cal);
}

int NvTegraGpu::dvfs_init(uint32_t microvolts) {
  mask(T::GPCPLL_DVFS1, 0, T::GPCPLL_DVFS1_EN_DFS_MASK);
  mask(T::GPCPLL_CFG3, T::GPCPLL_CFG3_VCO_CTRL_MASK, T::kVcoCtrl & T::GPCPLL_CFG3_VCO_CTRL_MASK);
  uint32_t calib0 = 0;
  Optional<NvTegraNaCalibration> fused;
  if (config_.fuses && config_.fuses->read(kFuseReservedCalib0, &calib0)) fused = gpu_na_fuse_calibration(calib0);
  mask(T::GPCPLL_DVFS1, 0, T::GPCPLL_DVFS1_EN_DFS_CAL_MASK);
  if (fused) {
    na_cal_ = *fused;
  } else {
    if (!config_.bar0->poll32(T::GPCPLL_DVFS1, T::GPCPLL_DVFS1_DFS_CAL_DONE_MASK, T::GPCPLL_DVFS1_DFS_CAL_DONE_MASK, *config_.time, 10, 1)) [[unlikely]] {
      return fail("GPCPLL DFS calibration did not finish", "10 us", E::kEtimedout);
    }
    const uint32_t testout = (read(T::GPCPLL_CFG3) & T::GPCPLL_CFG3_DFS_TESTOUT_MASK) >> T::GPCPLL_CFG3_DFS_TESTOUT_SHIFT;
    na_cal_ = gpu_na_measured_calibration(microvolts, testout);
  }
  set_dfs_detection(gpu_na_det_coeff(microvolts), gpu_na_ext_cal(microvolts, na_cal_));
  return 0;
}

// Before a voltage change from above safe_fmax_vmin: 90 % of the current rate at the same M, PL raised until N is at least the minimum N.
int NvTegraGpu::safe_slide() {
  const T::PllLimits& l = *gpu_pll_limits(chip_->chip);
  const uint64_t rate = gpu_pll_rate_khz(chip_->chip, parent_khz_, pll_.c);
  const uint64_t gpc2clk = rate * 9 / 10 * 2;
  if (parent_khz_ == 0 || pll_.c.m == 0) [[unlikely]] return E::kEinval;
  // "The minimum N" is taken as the lowest N that keeps the VCO in range (N_lo), not only the N limit: a lower one would run the VCO below its minimum.
  const uint32_t n_lo = gpu_pll_n_lo(chip_->chip, parent_khz_, pll_.c.m);
  const uint64_t min_n = n_lo > l.min_n ? n_lo : l.min_n;
  uint32_t pl = pll_.c.pl;
  uint64_t nsafe = pll_.c.m * gpc2clk * gpu_pl_to_div(chip_->chip, pl) / parent_khz_;
  while (nsafe < min_n && pl < l.max_pl) {
    ++pl;
    nsafe = pll_.c.m * gpc2clk * gpu_pl_to_div(chip_->chip, pl) / parent_khz_;
  }
  if (nsafe > l.max_n) nsafe = l.max_n;
  if (pl != pll_.c.pl) change_pl_glitchless(pl);
  const NvTegraNaDivider div = gpu_na_divider(static_cast<uint32_t>(nsafe), microvolts_, na_cal_);
  const int error = slide(div.n_int, div.sdm_din);
  if (error == 0) rate_khz_ = gpu_pll_rate_khz(chip_->chip, parent_khz_, pll_.c);
  return error;
}

int NvTegraGpu::program_rate(uint32_t khz, uint32_t microvolts) {
  const Optional<NvTegraPllChoice> choice = search(khz);
  if (!choice) [[unlikely]] return fail("no GPCPLL coefficients for the rate", nullptr, E::kEinval);
  int error = 0;
  if (gm20b() && pstates_.noise_aware) {
    const NvTegraNaDivider div = gpu_na_divider(choice->coefficients.n, microvolts, na_cal_);
    set_dfs_coeff(0);
    set_ext_cal(div.ext_cal);
    set_dfs_detection(div.coeff, div.ext_cal);
    error = program({choice->coefficients.m, div.n_int, choice->coefficients.pl}, div.sdm_din);
  } else {
    error = program(choice->coefficients, 0);
  }
  if (error != 0) [[unlikely]] return error;
  rate_khz_ = choice->actual_khz;
  return 0;
}

int NvTegraGpu::set_voltage(uint32_t microvolts) {
  const ResourceStatus s = config_.resources->supply_set_voltage(*config_.device, kVdd, microvolts, T::kMaxMicrovolts);
  if (s != ResourceStatus::Ok) [[unlikely]] return resource_error("supply voltage", kVdd, s);
  microvolts_ = microvolts;
  return 0;
}

// 15.4: the voltage is raised before the frequency and lowered after it.
int NvTegraGpu::apply_pstate(uint32_t index) {
  const NvTegraGpuPstate st = pstates_.states[index];
  if (!chip_->gpcpll) {
    const ResourceStatus s = config_.resources->clock_set_rate(*config_.device, kGpuClock, uint64_t{st.khz} * 1000);
    if (s != ResourceStatus::Ok) [[unlikely]] return resource_error("clock rate", kGpuClock, s);
    pstate_ = index;
    rate_khz_ = st.khz;
    return 0;
  }
  const bool na = gm20b() && pstates_.noise_aware;
  if (na && microvolts_ != 0 && st.microvolts != microvolts_ && rate_khz_ > pstates_.safe_fmax_vmin_khz) (void)safe_slide();
  const bool raise = st.microvolts > microvolts_;
  int error = 0;
  if (raise && (error = set_voltage(st.microvolts)) != 0) [[unlikely]] return error;
  // A failed frequency change keeps the (higher or unchanged) voltage: the PLL may still run at the old rate.
  if ((error = program_rate(st.khz, st.microvolts)) != 0) [[unlikely]] return error;
  if (!raise && st.microvolts != microvolts_ && (error = set_voltage(st.microvolts)) != 0) [[unlikely]] return error;
  pstate_ = index;
  set_status("running");
  return 0;
}

int NvTegraGpu::clocks_init() {
  kernel::ScopedMutex guard(mutex_);
  if (!powered_) [[unlikely]] return E::kEperm;
  if (clocks_ready_) [[unlikely]] return E::kEbusy;
  if (!chip_->gpcpll) {
    // GP10B: the Tegra "gpu" clock at the last performance state.
    const Optional<NvTegraGpuPstates> states = gpu_pstates(chip_->chip, speedo_, speedo_id_);
    if (!states) [[unlikely]] return fail("no performance states", nullptr, E::kEinval);
    pstates_ = *states;
    const int error = apply_pstate(pstates_.count - 1);
    if (error != 0) [[unlikely]] return error;
    clocks_ready_ = true;
    set_status("running");
    return 0;
  }
  if (!speedo_known_) [[unlikely]] return fail("no speedo for the voltage table", "integration request R14", E::kEnodev);
  const Optional<NvTegraGpuPstates> states = gpu_pstates(chip_->chip, speedo_, speedo_id_);
  if (!states) [[unlikely]] return fail("no voltage table for this speedo id", nullptr, E::kEinval);
  parent_khz_ = static_cast<uint32_t>(config_.resources->clock_rate(*config_.device, kGpuClock) / 1000);
  const T::RampSteps* steps = gpu_ramp_steps(parent_khz_);
  if (!steps) [[unlikely]] return fail("no ramp step constants for the GPCPLL reference rate", nullptr, E::kEinval);
  pstates_ = *states;
  microvolts_ = 0;
  // Init (15.2, 15.3): IDDQ off, 5 µs, GPC2CLK_OUT, (GM20B bypass control), step constants, (GM20B gating words), DVFS, the first state.
  cfg_mask(kCfgIddq, 0);
  (void)read(T::GPCPLL_CFG);
  delay(5);
  write(T::GPC2CLK_OUT, T::kGpc2clkOutInit);
  if (gm20b()) mask(T::BYPASSCTRL_SYS, T::BYPASSCTRL_SYS_BYPASS_SELECT_MASK, 0);
  mask(T::GPCPLL_CFG2, T::GPCPLL_CFG2_PLL_STEPA_MASK, uint32_t{steps->step_a} << T::GPCPLL_CFG2_PLL_STEPA_SHIFT);
  mask(T::GPCPLL_CFG3, T::GPCPLL_CFG3_PLL_STEPB_MASK, uint32_t{steps->step_b} << T::GPCPLL_CFG3_PLL_STEPB_SHIFT);
  if (gm20b()) {
    const uint32_t v = read(kGm20bReg021944);
    if ((v & 3) == 0) {
      write(kGm20bReg021944, v | 2);
      mask(kGm20bReg021948, 0, 1);
    }
    mask(kGm20bReg020160, kGm20bReg020160Clear, 0);
  }
  read_pll();
  int error = 0;
  if (gm20b() && pstates_.noise_aware) {
    // The regulator's present voltage cannot be read back: the first state's voltage is set and taken as the current one.
    if ((error = set_voltage(pstates_.states[0].microvolts)) != 0) [[unlikely]] return error;
    if ((error = dvfs_init(microvolts_)) != 0) [[unlikely]] return error;
  }
  if ((error = apply_pstate(0)) != 0) [[unlikely]] return error;
  clocks_ready_ = true;
  set_status("running");
  return 0;
}

void NvTegraGpu::clocks_fini() {
  kernel::ScopedMutex guard(mutex_);
  if (!clocks_ready_) return;
  if (chip_->gpcpll) {
    if (pll_.enabled) (void)slide(gpu_pll_n_lo(chip_->chip, parent_khz_, pll_.c.m), pll_.sdm_din);
    pll_disable();
    cfg_mask(0, kCfgIddq);
  }
  clocks_ready_ = false;
  set_status("powered");
}

int NvTegraGpu::set_pstate(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  if (!clocks_ready_) [[unlikely]] return E::kEperm;
  if (index >= pstates_.count) [[unlikely]] return E::kEinval;
  if (index == pstate_) return 0;
  return apply_pstate(index);
}

// --- frequency scaling (15.5)

int NvTegraGpu::scaling_init() {
  kernel::ScopedMutex guard(mutex_);
  if (!powered_) [[unlikely]] return E::kEperm;
  write(T::PWR_PMU_IDLE_MASK(kIdleBusy), kIdleMaskGr | kIdleMaskCe2);
  write(T::PWR_PMU_IDLE_CTRL(kIdleBusy), kIdleCtrlBusy);       // FILTER (bit 2) disabled
  write(T::PWR_PMU_IDLE_CTRL(kIdleTotal), kIdleCtrlAlways);
  write(T::PWR_PMU_IDLE_THRESHOLD(kIdleTotal), kIdleThreshold);
  write(T::PWR_PMU_IDLE_INTR, 0);
  write(T::PWR_PMU_IDLE_COUNT(kIdleTotal), kIdleCountReset);
  write(T::PWR_PMU_IDLE_COUNT(kIdleBusy), kIdleCountReset);
  if (read(T::PWR_PMU_IDLE_INTR_STATUS) & 1) write(T::PWR_PMU_IDLE_INTR_STATUS, 1);
  scaling_ready_ = true;
  return 0;
}

Optional<uint32_t> NvTegraGpu::sample_load() {
  kernel::ScopedMutex guard(mutex_);
  if (!scaling_ready_ || !powered_) [[unlikely]] return {};
  const uint32_t total = read(T::PWR_PMU_IDLE_COUNT(kIdleTotal)) & kIdleCountValue;
  const uint32_t busy = read(T::PWR_PMU_IDLE_COUNT(kIdleBusy)) & kIdleCountValue;
  write(T::PWR_PMU_IDLE_COUNT(kIdleTotal), kIdleCountReset);
  write(T::PWR_PMU_IDLE_COUNT(kIdleBusy), kIdleCountReset);
  if (read(T::PWR_PMU_IDLE_INTR_STATUS) & 1) write(T::PWR_PMU_IDLE_INTR_STATUS, 1);
  return gpu_idle_load(busy, total);
}

int NvTegraGpu::scaling_step() {
  const Optional<uint32_t> load = sample_load();
  if (!load) [[unlikely]] return E::kEperm;
  kernel::ScopedMutex guard(mutex_);
  if (!clocks_ready_) [[unlikely]] return E::kEperm;
  const uint32_t current = pstates_.states[pstate_].khz;
  const uint32_t wanted = gpu_ondemand_khz(*load, current, pstates_.states[pstates_.count - 1].khz);
  const uint32_t index = gpu_pstate_at_or_above(pstates_, wanted);
  if (index == pstate_) return 0;
  return apply_pstate(index);
}

}  // namespace hardware::nv_tegra
