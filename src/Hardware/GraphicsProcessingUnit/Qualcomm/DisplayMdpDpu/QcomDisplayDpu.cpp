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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpu.hpp"

namespace hardware::qcom_display {

using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;

namespace {

constexpr uint32_t kCoreRateUnsupported = 1u << 31;

bool is_sc8180x(const Catalog& catalog) { return StringView(catalog.soc).equals_ignore_case("SC8180X"); }

}  // namespace

DpuStep DpuCore::fail(DpuStep step) {
  // Reverse order of bring_up(); every helper undoes only what it did.
  interrupts_.reset();
  if (iommu_attached_ && platform_.detach_iommu != nullptr) platform_.detach_iommu(platform_.iommu_context);
  iommu_attached_ = false;
  clocks_off();
  if (mdss_power_.has_value() && mdss_power_->powered()) (void)mdss_power_->power_down();
  vbif_.reset();
  vbif_nrt_.reset();
  top_.reset();
  running_ = suspended_ = false;
  return step;
}

DpuStep DpuCore::clocks_on() {
  clock_status_ = ResourceStatus::Ok;
  uint32_t n = 0;
  for (const PlatformReference& r : dpu_device_.reference_view()) {
    if (r.kind != PlatformReferenceKind::Clock) continue;
    if (n >= kMaxClocks) [[unlikely]] {
      clock_status_ = ResourceStatus::NotFound;
      return DpuStep::Clock;
    }
    const ResourceStatus status = resources_.clock_enable(dpu_device_, r.name.view());
    if (status == ResourceStatus::Unsupported) {
      unsupported_ |= 1u << n;   // left as the firmware set it
    } else if (status != ResourceStatus::Ok) [[unlikely]] {
      clock_status_ = status;
      return DpuStep::Clock;
    } else {
      clocks_switched_[n] = 1;
    }
    ++n;
  }
  return DpuStep::None;
}

void DpuCore::clocks_off() {
  // Reverse order; only the clocks this object turned on.
  uint32_t count = 0;
  for (const PlatformReference& r : dpu_device_.reference_view()) count += r.kind == PlatformReferenceKind::Clock;
  if (count > kMaxClocks) count = kMaxClocks;
  for (uint32_t i = count; i-- > 0;) {
    if (clocks_switched_[i] == 0) continue;
    uint32_t n = 0;
    for (const PlatformReference& r : dpu_device_.reference_view()) {
      if (r.kind != PlatformReferenceKind::Clock) continue;
      if (n++ != i) continue;
      (void)resources_.clock_disable(dpu_device_, r.name.view());   // nothing left to undo if the provider refuses
      break;
    }
    clocks_switched_[i] = 0;
  }
}

// 7.2 step 1, second half: `core` at the maximum while probing (the operating point first, so the voltage is there before the rate).
DpuStep DpuCore::core_rate() {
  if (dpu_device_.reference(PlatformReferenceKind::Clock, kCoreClock) == nullptr) {
    unsupported_ |= kCoreRateUnsupported;   // a node without `core` (the clock belongs to the wrapper or the firmware)
    limits_.max_core_clk_hz = platform_.max_core_clk_hz;
    return DpuStep::None;
  }
  uint64_t rate = platform_.max_core_clk_hz;
  if (rate != 0) {
    if (platform_.max_core_microvolts != 0) {
      const ResourceStatus opp = resources_.set_operating_point(dpu_device_, rate, platform_.max_core_microvolts);
      if (opp != ResourceStatus::Ok && opp != ResourceStatus::Unsupported) [[unlikely]] {
        clock_status_ = opp;
        return DpuStep::Clock;
      }
    }
    const ResourceStatus set = resources_.clock_set_rate(dpu_device_, kCoreClock, rate);
    if (set == ResourceStatus::Unsupported) {
      unsupported_ |= kCoreRateUnsupported;
      const uint64_t running = resources_.clock_rate(dpu_device_, kCoreClock);
      rate = running != 0 && running < rate ? running : rate;
    } else if (set != ResourceStatus::Ok) [[unlikely]] {
      clock_status_ = set;
      return DpuStep::Clock;
    }
  } else {
    rate = resources_.clock_rate(dpu_device_, kCoreClock);   // the firmware's rate is all that is known
    unsupported_ |= kCoreRateUnsupported;
  }
  limits_.max_core_clk_hz = rate;
  return DpuStep::None;
}

void DpuCore::init_vbifs() {
  if (vbif_.has_value()) vbif_->init_memory_types();
  if (vbif_nrt_.has_value()) vbif_nrt_->init_memory_types();
}

DpuStep DpuCore::bring_up(const DpuPlatform& platform) {
  if (running_) return DpuStep::None;
  if (platform.soc.empty()) [[unlikely]] return DpuStep::BadArgument;
  const Catalog* catalog = find_catalog_by_soc(platform.soc);
  if (catalog == nullptr || catalog->vbif == nullptr || catalog->perf == nullptr) [[unlikely]] return DpuStep::NoCatalog;
  platform_ = platform;
  catalog_ = catalog;
  unsupported_ = 0;
  splash_stopped_ = 0;

  // --- 7.1 the wrapper: power, version, UBWC (MdssPower runs steps 1 to 3 and keeps UBWC across its own power cycles).
  mdss_power_.emplace(resources_, mdss_device_, mdss_, platform.ubwc, platform.cpu_cfg_peak_kbytes);
  mdss_result_ = mdss_power_->power_up();
  if (!mdss_result_.ok()) [[unlikely]] {
    const bool gone = mdss_result_.failed_step == MdssPowerStep::Ubwc && mdss_result_.ubwc == UbwcStatus::DeviceGone;
    const bool ubwc = mdss_result_.failed_step == MdssPowerStep::Ubwc && !gone;
    return fail(gone ? DpuStep::DeviceGone : ubwc ? DpuStep::Ubwc : DpuStep::MdssPower);
  }
  mdss_version_ = mdss_.read_hw_version();
  if (mdss_version_ == kDeadRead) [[unlikely]] return fail(DpuStep::DeviceGone);
  const HwVersion v = decode_hw_version(mdss_version_);
  version_matches_ = v.major == catalog->major && v.minor == catalog->minor;

  // --- 7.2 step 1: the DPU clocks, `core` at the maximum.
  if (const DpuStep s = clocks_on(); s != DpuStep::None) [[unlikely]] return fail(s);
  if (const DpuStep s = core_rate(); s != DpuStep::None) [[unlikely]] return fail(s);

  // --- step 2: the revision (informational) and the blocks of the catalog.
  top_.emplace(spaces_.mdp, *catalog);
  top_revision_ = top_->hw_revision();
  if (top_revision_ == kDeadRead) [[unlikely]] return fail(DpuStep::DeviceGone);

  // --- step 3: no fetch may hit an unmapped address once the SMMU context is attached.
  splash_stopped_ = top_->stop_splash(time_);
  if (platform.attach_iommu != nullptr) {
    if (!platform.attach_iommu(platform.iommu_context)) [[unlikely]] return fail(DpuStep::Iommu);
    iommu_attached_ = true;
  }

  // --- step 4 writes nothing; step 5: the VBIF memory types.
  vbif_.emplace(spaces_.vbif, *catalog->vbif, time_);
  if (spaces_.vbif_nrt != nullptr) vbif_nrt_.emplace(*spaces_.vbif_nrt, *catalog->vbif, time_);
  init_vbifs();

  // --- step 6: SC8180X routes its DP controllers to PHYs.
  if (is_sc8180x(*catalog) && top_->set_dp_phy_routing(platform.dp_phy_of_intf) != BlockError::None) [[unlikely]] return fail(DpuStep::Routing);

  // --- step 7: the interrupt block.
  interrupts_.emplace(spaces_.mdp, *catalog);
  interrupts_->reset();

  // --- step 8: the performance limits.
  limits_.min_dram_ib_kbps = catalog->perf->min_dram_ib;
  limits_.max_bw_low_kbps = catalog->perf->max_bw_low;
  limits_.max_bw_high_kbps = catalog->perf->max_bw_high;
  limits_.bw_inefficiency_factor = catalog->perf->bw_inefficiency_factor;
  limits_.clk_inefficiency_factor = catalog->perf->clk_inefficiency_factor;

  running_ = true;
  suspended_ = false;
  return DpuStep::None;
}

void DpuCore::shut_down() {
  if (!running_) return;
  if (!suspended_ && interrupts_.has_value()) interrupts_->reset();   // nothing may fire into a stopped driver
  (void)fail(DpuStep::None);
}

void DpuCore::suspend() {
  if (!running_ || suspended_) return;
  if (interrupts_.has_value()) interrupts_->reset();
  clocks_off();
  if (mdss_power_.has_value()) (void)mdss_power_->power_down();
  suspended_ = true;
}

DpuStep DpuCore::resume() {
  if (!running_) [[unlikely]] return DpuStep::BadArgument;
  if (!suspended_) return DpuStep::None;
  mdss_result_ = mdss_power_->power_up();   // UBWC is written again inside
  if (!mdss_result_.ok()) [[unlikely]] {
    // The wrapper stays off: suspended, so a later resume can try again.
    return mdss_result_.failed_step == MdssPowerStep::Ubwc ? DpuStep::Ubwc : DpuStep::MdssPower;
  }
  DpuStep step = clocks_on();
  if (step == DpuStep::None) step = core_rate();
  if (step != DpuStep::None) [[unlikely]] {
    clocks_off();
    (void)mdss_power_->power_down();
    return step;
  }
  init_vbifs();
  interrupts_->reset();
  suspended_ = false;
  return DpuStep::None;
}

}  // namespace hardware::qcom_display
