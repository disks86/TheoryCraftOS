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

// The bring-up of an MDSS with a DPU as one sequence over the blocks (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.1 and 7.2), and its
// shut-down, suspend and resume:
//   7.1  MdssPower (GDSC, wrapper clocks, interconnect votes), MDSS_HW_VERSION, UBWC (9.3);
//   7.2  1 the DPU clocks of its device-tree node, `core` at the maximum while probing (operating point first);
//        2 TOP revision (informational) and the catalog by the compatible's SoC (version_matches() compares MDSS_HW_VERSION);
//        3 the splash stop, then the IOMMU attach (a callback of the platform glue);
//        4 the blocks from the catalog (no register writes);
//        5 VBIF memory types of every VBIF;
//        6 SC8180X: MDP_DP_PHY_INTF_SEL;
//        7 the interrupt block reset;
//        8 the performance limits (catalog perf table and the `core` clock's maximum).
// Suspend gives the clocks and the wrapper back; resume powers them again, which rewrites UBWC (lost with the GDSC) and re-initialises
// the interrupt block and the VBIF memory types (both lost with it too).
//
// Concurrency: thread context only; the display path calls these with its device lock held (they sleep: 16 ms splash wait).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdssPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayVbif.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_display {

// The `mdp`, `vbif` (and optional second, non-real-time `vbif_nrt`) regions; the wrapper's `mdss` region.
struct DpuSpaces {
  driver::IRegisterSpace& mdss;
  driver::IRegisterSpace& mdp;
  driver::IRegisterSpace& vbif;
  driver::IRegisterSpace* vbif_nrt = nullptr;
};

// The platform's part of the bring-up.
struct DpuPlatform {
  StringView soc;                     // the SoC part of the DPU's compatible ("sm8250" of "qcom,sm8250-dpu")
  UbwcConfig ubwc{};                  // the SoC's UBWC parameters (ubwc_config_for_soc, or the device tree's)
  uint32_t cpu_cfg_peak_kbytes = 0;   // 4.4 `cpu-cfg` peak (0: no vote)
  uint64_t max_core_clk_hz = 0;       // the highest `core` rate of its OPP table; 0: the rate the clock runs at is taken as the maximum
  uint32_t max_core_microvolts = 0;   // that operating point's voltage (0: no operating-point request)
  // 7.2 step 3; null when the platform has no SMMU to attach (or attaches it itself before the display starts).
  bool (*attach_iommu)(void* context) = nullptr;
  void (*detach_iommu)(void* context) = nullptr;
  void* iommu_context = nullptr;
  // 7.2 step 6 (SC8180X only): the DP PHY of DP controller 0 and 1 (Linux: {1, 2}).
  uint8_t dp_phy_of_intf[2] = {1, 2};
};

enum class DpuStep : uint8_t {
  None,
  BadArgument,    // no SoC name
  NoCatalog,      // the SoC has no catalog entry
  MdssPower,      // 7.1 step 1 (see mdss_result())
  DeviceGone,     // MDSS_HW_VERSION or the TOP revision read all ones
  Ubwc,           // 7.1 step 3 (a highest bank bit the field cannot hold)
  Clock,          // 7.2 step 1: a DPU clock or the `core` rate failed
  Iommu,          // 7.2 step 3: the attach failed
  Routing,        // 7.2 step 6
};

struct DpuLimits {
  uint64_t max_core_clk_hz = 0;
  uint64_t min_dram_ib_kbps = 0, max_bw_low_kbps = 0, max_bw_high_kbps = 0;
  uint32_t bw_inefficiency_factor = 0, clk_inefficiency_factor = 0;
};

class DpuCore {
 public:
  static constexpr uint32_t kMaxClocks = 8;
  static constexpr StringView kCoreClock = "core";

  // `mdss_device`: the wrapper's node (GDSC, wrapper clocks, interconnects); `dpu_device`: the DPU's (its clocks).
  DpuCore(const DpuSpaces& spaces, driver::IResourceControl& resources, const driver::PlatformDevice& mdss_device,
          const driver::PlatformDevice& dpu_device, driver::ITimeSource& time)
      : spaces_(spaces), resources_(resources), mdss_device_(mdss_device), dpu_device_(dpu_device), time_(time), mdss_(spaces.mdss) {}
  ~DpuCore() { shut_down(); }
  DpuCore(const DpuCore&) = delete;
  DpuCore& operator=(const DpuCore&) = delete;

  // 7.1 and 7.2 in order. On failure everything this call turned on is off again and the step says where it stopped.
  [[nodiscard]] DpuStep bring_up(const DpuPlatform& platform);
  // Interrupts off, the IOMMU detached, the DPU clocks and the wrapper off.
  void shut_down();
  // Runtime suspend: interrupt block quiet, DPU clocks off, the wrapper off (the GDSC drops UBWC, interrupt and VBIF state).
  void suspend();
  // The reverse: wrapper (UBWC rewritten by MdssPower), DPU clocks, `core` rate, VBIF memory types, interrupt block reset.
  [[nodiscard]] DpuStep resume();

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  const Catalog* catalog() const { return catalog_; }
  // Valid while running (built at bring-up from the catalog).
  Top* top() { return top_.has_value() ? &*top_ : nullptr; }
  DpuInterrupts* interrupts() { return interrupts_.has_value() ? &*interrupts_ : nullptr; }
  Vbif* vbif() { return vbif_.has_value() ? &*vbif_ : nullptr; }
  Vbif* vbif_nrt() { return vbif_nrt_.has_value() ? &*vbif_nrt_ : nullptr; }
  Mdss& mdss() { return mdss_; }
  uint32_t mdss_hw_version() const { return mdss_version_; }
  uint32_t top_revision() const { return top_revision_; }
  uint32_t splash_intfs_stopped() const { return splash_stopped_; }
  // MDSS_HW_VERSION major.minor equals the catalog entry's (informational: the compatible selects the entry).
  bool version_matches() const { return version_matches_; }
  const DpuLimits& limits() const { return limits_; }
  const MdssPowerResult& mdss_result() const { return mdss_result_; }
  driver::ResourceStatus clock_status() const { return clock_status_; }
  // Bit n: the n-th clock of the DPU node answered Unsupported (left as the firmware set it); bit 31: the `core` rate.
  uint32_t unsupported_clocks() const { return unsupported_; }
  uint32_t unsupported_mdss() const { return mdss_power_.has_value() ? mdss_power_->unsupported() : 0; }

 private:
  [[nodiscard]] DpuStep clocks_on();
  void clocks_off();
  [[nodiscard]] DpuStep core_rate();
  void init_vbifs();
  DpuStep fail(DpuStep step);

  DpuSpaces spaces_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& mdss_device_;
  const driver::PlatformDevice& dpu_device_;
  driver::ITimeSource& time_;
  Mdss mdss_;
  DpuPlatform platform_{};
  const Catalog* catalog_ = nullptr;
  Optional<MdssPower> mdss_power_;
  Optional<Top> top_;
  Optional<DpuInterrupts> interrupts_;
  Optional<Vbif> vbif_, vbif_nrt_;
  MdssPowerResult mdss_result_{};
  driver::ResourceStatus clock_status_ = driver::ResourceStatus::Ok;
  DpuLimits limits_{};
  uint32_t mdss_version_ = 0, top_revision_ = 0, splash_stopped_ = 0, unsupported_ = 0;
  uint8_t clocks_switched_[kMaxClocks] = {};
  bool running_ = false, suspended_ = false, iommu_attached_ = false, version_matches_ = false;
};

}  // namespace hardware::qcom_display
