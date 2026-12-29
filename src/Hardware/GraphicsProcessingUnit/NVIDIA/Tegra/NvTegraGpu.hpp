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

// The Tegra K1/X1/X2 integrated GPU's platform side (`nvidia,gk20a`, `nvidia,gm20b`, `nvidia,gp10b`; docs/Hardware/Nvidia/Tegra.md 1.2, 3.5, 4.4, 5.9,
// 7.7, 15.2-15.5): its power sequence with the PMC clamp, the identification through PMC_BOOT_0, the GPCPLL (GK20A, GM20B with the noise-aware mode)
// or the Tegra "gpu" clock (GP10B), the voltage of each performance state, and the frequency scaling from the PMU idle counters. The GPU's units
// behind that (instance memory and MMU, privring, GR and ACR, the graphics device) are checklist items G4-G7 (status file).
//
//   NvTegraGpu gpu;
//   if (!gpu.initialize(config)) ...
//   gpu.power_up();        // 7.7 steps 1-5, then PMC_BOOT_0 must name the chip of the compatible
//   gpu.clocks_init();     // 15.2 / 15.3 init and the first performance state (GP10B: the last)
//   gpu.set_pstate(i);     // voltage raised before and lowered after the frequency (15.4)
//   gpu.scaling_init();    // 15.5 counters 0 (always) and 4 (GR | CE2 busy)
//   gpu.scaling_step();    // every kGpuScalingIntervalMs: sample the load, ask the on-demand rule, move to its state
//   gpu.power_down();
//
// Thread safety: one mutex serialises every call. Calls sleep (delays, the regulator): never from an interrupt handler.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuClock.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

// The PMC power partitions whose clamp a driver removes itself (7.7 step 2).
enum class NvTegraPmcPartition : uint8_t { Gpu3d };   // POWERGATE_3D, the GPU's partition on Tegra124/132/210

// The SoC's power-management controller (integration request R15).
class INvTegraPmc {
 public:
  [[nodiscard]] virtual driver::ResourceStatus remove_clamping(NvTegraPmcPartition partition) = 0;

 protected:
  constexpr INvTegraPmc() = default;
  ~INvTegraPmc() = default;
};

// The SoC fuses (integration request R14): the GPU speedo value and speedo id (`tegra_sku_info`, 1.2) and the fuse words by byte offset.
class INvTegraSocFuses {
 public:
  [[nodiscard]] virtual bool gpu_speedo(int32_t* speedo, int32_t* speedo_id) = 0;
  [[nodiscard]] virtual bool read(uint32_t offset, uint32_t* value) = 0;

 protected:
  constexpr INvTegraSocFuses() = default;
  ~INvTegraSocFuses() = default;
};

inline constexpr uint32_t kFuseReservedCalib0 = 0x204;   // GM20B NA calibration (5.9)
inline constexpr uint32_t kGpuScalingIntervalMs = 50;    // 15.5 devfreq sampling period
inline constexpr uint32_t kGpuPmcBoot0 = 0x000000;

class NvTegraGpu {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    driver::IRegisterSpace* bar0 = nullptr;           // MEM resource 0 (4.4)
    driver::IResourceControl* resources = nullptr;    // required: nothing else powers the GPU
    driver::ITimeSource* time = nullptr;
    INvTegraSocFuses* fuses = nullptr;                // null: no speedo, so no voltage table (GK20A, GM20B)
    INvTegraPmc* pmc = nullptr;                       // null: a node without a power domain cannot be unclamped
  };

  // False for a node that is not `nvidia,gk20a`, `nvidia,gm20b` or `nvidia,gp10b` (GV11B and GA10B are powered differently: checklist G8), a BAR0
  // shorter than the registers used here, or missing services.
  [[nodiscard]] bool initialize(const Config& config);

  // 7.7 steps 1-5 and the identification. -EIO / -ETIMEDOUT: a resource refused (everything done is undone); -ENODEV: PMC_BOOT_0 names another chip,
  // or the node has no power domain and there is no PMC; -EBUSY: already powered.
  [[nodiscard]] int power_up();
  // 7.7 power-down (the clocks, 10 µs, "vdd"); runs clocks_fini first.
  void power_down();

  // 15.2-15.4: the PLL's init and the first performance state (GP10B: the "gpu" clock at the last state). -ENODEV: no speedo (GK20A, GM20B); -EINVAL:
  // a parent rate without ramp step constants, a GM20B speedo id outside 0..4, or no state below 1.2 V; -ETIMEDOUT: the PLL did not lock or calibrate;
  // -EIO: the regulator or the clock refused.
  [[nodiscard]] int clocks_init();
  // GK20A, GM20B: slide to N_lo, disable, IDDQ (15.2). GP10B: nothing to undo.
  void clocks_fini();
  // Move to performance state `index`: -EINVAL for an index past the table, -EPERM before clocks_init.
  [[nodiscard]] int set_pstate(uint32_t index);

  // 15.5: the host's two counters. -EPERM when not powered.
  [[nodiscard]] int scaling_init();
  // Reads and resets both counters (and the interrupt status); the load in 1/1000. Empty before scaling_init.
  [[nodiscard]] Optional<uint32_t> sample_load();
  // One period of the on-demand governor: sample, ask for a frequency, move to the first state at or above it.
  [[nodiscard]] int scaling_step();

  const NvTegraGpuChipInfo& chip() const { return *chip_; }
  uint32_t boot0() const { return boot0_; }
  uint8_t dma_bits() const { return chip_->dma_bits; }
  bool powered() const { return powered_; }
  bool speedo_known() const { return speedo_known_; }
  int32_t speedo() const { return speedo_; }
  int32_t speedo_id() const { return speedo_id_; }
  const NvTegraGpuPstates& pstates() const { return pstates_; }
  uint32_t pstate() const { return pstate_; }
  uint32_t microvolts() const { return microvolts_; }
  const NvTegraPllCoefficients& pll() const { return pll_.c; }
  uint32_t sdm_din() const { return pll_.sdm_din; }
  const NvTegraNaCalibration& na_calibration() const { return na_cal_; }
  const char* status() const { return status_.c_str(); }

 private:
  struct PllState {
    NvTegraPllCoefficients c;
    uint32_t sdm_din = 0;
    bool enabled = false;
  };

  uint32_t read(uint32_t offset) { return config_.bar0->read32(offset); }
  void write(uint32_t offset, uint32_t value) { config_.bar0->write32(offset, value); }
  void mask(uint32_t offset, uint32_t clear, uint32_t set) { write(offset, (read(offset) & ~clear) | set); }
  void delay(uint64_t us) { config_.time->delay_us(us); }
  void set_status(const char* text);
  [[nodiscard]] int fail(const char* what, const char* detail, int error);
  [[nodiscard]] int resource_error(const char* what, StringView name, driver::ResourceStatus status);
  [[gnu::cold]] void unwind();

  // The GPCPLL (15.2, 15.3).
  bool gm20b() const { return chip_->chip == NvTegraGpuChip::Gm20b; }
  void cfg_mask(uint32_t clear, uint32_t set);
  void read_pll();
  void write_coeff(const NvTegraPllCoefficients& c);
  void set_vcodiv(uint32_t value);
  [[nodiscard]] int pll_enable();
  void pll_disable();
  [[nodiscard]] int slide(uint32_t n, uint32_t sdm_din);
  [[nodiscard]] int program_direct(const NvTegraPllCoefficients& c, uint32_t sdm_din);
  [[nodiscard]] int program(const NvTegraPllCoefficients& c, uint32_t sdm_din);
  void change_pl_glitchless(uint32_t pl);
  [[nodiscard]] int program_rate(uint32_t khz, uint32_t microvolts);
  [[nodiscard]] Optional<NvTegraPllChoice> search(uint32_t khz);
  // GM20B NA DVFS (15.3).
  void set_dfs_coeff(uint32_t coeff);
  void set_ext_cal(uint32_t cal);
  void set_dfs_detection(uint32_t coeff, uint32_t cal);
  [[nodiscard]] int dvfs_init(uint32_t microvolts);
  [[nodiscard]] int safe_slide();
  [[nodiscard]] int set_voltage(uint32_t microvolts);
  [[nodiscard]] int apply_pstate(uint32_t index);

  Config config_;
  const NvTegraGpuChipInfo* chip_ = nullptr;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  // Power (7.7), in the order they are taken.
  bool vdd_on_ = false, gpu_clock_on_ = false, ref_clock_on_ = false, pwr_clock_on_ = false, domain_on_ = false, reset_held_ = false;
  FixedString<32> domain_name_;
  bool powered_ = false;
  uint32_t boot0_ = 0;
  bool speedo_known_ = false;
  int32_t speedo_ = 0, speedo_id_ = 0;
  // Clocks (15.2-15.4).
  bool clocks_ready_ = false;
  uint32_t parent_khz_ = 0;
  NvTegraGpuPstates pstates_;
  uint32_t pstate_ = 0;
  uint32_t microvolts_ = 0;
  uint32_t rate_khz_ = 0;
  PllState pll_;
  NvTegraNaCalibration na_cal_;
  // Scaling (15.5).
  bool scaling_ready_ = false;
  FixedString<96> status_;
};

}  // namespace hardware::nv_tegra
