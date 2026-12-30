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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSubmit.hpp"
#include "Utility/Move.hpp"

namespace hardware::amd_navi4x {

Optional<uint64_t> gfx12_dcc_alignment(uint32_t t) {
  if (t == 0 || t > 1024) [[unlikely]] return {};
  const bool power_of_two = (t & (t - 1)) == 0;
  // t / 4 for a power of two (1 and 2 give 0: no DCC alignment beyond the page), else the next power of two.
  const uint64_t factor = power_of_two ? t / 4 : uint64_t{1} << (32 - __builtin_clz(t));
  return factor * t * 1024;
}

AmdNavi4xCsDevice::AmdNavi4xCsDevice(allocators::IAllocator& allocator, AmdNavi4xMmio& mmio, AmdNavi4xTlb& tlb, driver::ITimeSource& time,
                                     IAmdNavi4xCsHost& host)
    : allocator_(allocator),
      mmio_(mmio),
      tlb_(tlb),
      time_(time),
      host_(host),
      vmids_(allocator, kGraphicsVmidMask, true),
      jobs_(allocator) {}

AmdNavi4xCsDevice::~AmdNavi4xCsDevice() { stop(); }

bool AmdNavi4xCsDevice::add(AmdNavi4xCpRing& ring, uint32_t id, const JobRingConfig& config, const amd_core::AmdCoreScheduler::Config& sched) {
  UniquePointer<AmdNavi4xJobRing> job_ring = UniquePointer<AmdNavi4xJobRing>::make(allocator_, allocator_, ring, mmio_, tlb_, jobs_, vmids_,
                                                                                  static_cast<IAmdNavi4xJobDevice&>(*this), config);
  if (!job_ring) [[unlikely]] return false;
  UniquePointer<amd_core::AmdCoreScheduler> scheduler =
      UniquePointer<amd_core::AmdCoreScheduler>::make(allocator_, allocator_, *job_ring, config_.timeout, time_, sched);
  if (!scheduler) [[unlikely]] return false;
  amd_core::AmdCsRing entry;
  entry.scheduler = scheduler.get();
  entry.id = id;
  entry.hub = 0;
  if (id == kCsRingIdGfx) {
    gfx_list_[gfx_count_++] = entry;
  } else {
    compute_list_[compute_count_++] = entry;
  }
  job_rings_[count_] = util::move(job_ring);
  schedulers_[count_] = util::move(scheduler);
  ++count_;
  return true;
}

CsDeviceStatus AmdNavi4xCsDevice::start(AmdNavi4xCpRing* gfx, ArrayView<AmdNavi4xCpRing* const> compute, const CsDeviceConfig& config) {
  if (started_) [[unlikely]] return CsDeviceStatus::kNotReady;
  if (compute.size() > kMaxCsComputeRings) [[unlikely]] return CsDeviceStatus::kBadConfig;
  if (gfx && (gfx->kind() != CpRingKind::kGfx || !gfx->initialized())) [[unlikely]] return CsDeviceStatus::kBadConfig;
  for (AmdNavi4xCpRing* ring : compute) {
    if (!ring || ring->kind() != CpRingKind::kCompute || !ring->initialized()) [[unlikely]] return CsDeviceStatus::kBadConfig;
  }
  config_ = config;
  JobRingConfig ring_config;
  ring_config.cleaner_shader = config.cleaner_shader;
  ring_config.enforce_isolation = config.enforce_isolation;
  if (gfx) {
    ring_config.ring_id = kCsRingIdGfx;
    ring_config.flush_engine = job::kFlushEngineGfx;
    ring_config.cond_exec = true;
    if (!add(*gfx, kCsRingIdGfx, ring_config, amd_core::AmdCoreScheduler::config_for(amd_core::RingType::kGfx, config.timeouts))) [[unlikely]] {
      stop();
      return CsDeviceStatus::kNoMemory;
    }
  }
  for (uint32_t i = 0; i < compute.size(); ++i) {
    ring_config.ring_id = kCsRingIdComputeFirst + i;
    ring_config.flush_engine = job::kFlushEngineComputeFirst + i;   // one invalidation engine per kernel ring (9.4)
    ring_config.cond_exec = false;                                    // compute kernel rings are not preempted through COND_EXEC
    const amd_core::AmdCoreScheduler::Config sched = amd_core::AmdCoreScheduler::config_for(amd_core::RingType::kCompute, config.timeouts);
    if (!add(*compute[i], kCsRingIdComputeFirst + i, ring_config, sched)) [[unlikely]] {
      stop();
      return CsDeviceStatus::kNoMemory;
    }
  }
  started_ = true;
  return CsDeviceStatus::kOk;
}

void AmdNavi4xCsDevice::stop() {
  // Every scheduler is killed before any goes: a job of one may wait on a fence of another.
  for (uint32_t i = 0; i < count_; ++i) {
    if (schedulers_[i]) schedulers_[i]->kill(amd_core::sched_err::kEnodev);
  }
  for (uint32_t i = 0; i < count_; ++i) schedulers_[i] = UniquePointer<amd_core::AmdCoreScheduler>();
  for (uint32_t i = 0; i < count_; ++i) job_rings_[i] = UniquePointer<AmdNavi4xJobRing>();
  count_ = gfx_count_ = compute_count_ = 0;
  started_ = suspended_ = false;
}

void AmdNavi4xCsDevice::suspend(uint64_t wait_us) {
  if (!started_ || suspended_) return;
  const uint64_t start = time_.now_us();
  for (;;) {
    run();
    uint32_t busy = 0;
    for (uint32_t i = 0; i < count_; ++i) busy += schedulers_[i]->in_flight();
    if (busy == 0 || time_.now_us() - start >= wait_us) break;
    time_.delay_us(100);
  }
  for (uint32_t i = 0; i < count_; ++i) schedulers_[i]->stop();
  suspended_ = true;
}

void AmdNavi4xCsDevice::resume() {
  if (!started_ || !suspended_) return;
  for (uint32_t i = 0; i < count_; ++i) schedulers_[i]->restart(false);
  suspended_ = false;
}

void AmdNavi4xCsDevice::run() {
  for (uint32_t i = 0; i < count_; ++i) {
    schedulers_[i]->run();
    (void)schedulers_[i]->check_timeout();
  }
}

amd_core::AmdCoreScheduler* AmdNavi4xCsDevice::scheduler(uint32_t index) const { return index < count_ ? schedulers_[index].get() : nullptr; }

AmdNavi4xJobRing* AmdNavi4xCsDevice::job_ring(uint32_t index) const { return index < count_ ? job_rings_[index].get() : nullptr; }

ArrayView<const amd_core::AmdCsRing> AmdNavi4xCsDevice::rings(uint32_t hw_ip, uint32_t hw_priority) {
  // GC 12 kernel rings have one priority level; higher levels fall back to it as amdgpu's ring mux does without high-priority rings.
  (void)hw_priority;
  if (!started_) return {};
  if (hw_ip == amd_core::uapi::drm::kAmdgpuHwIpGfx) return ArrayView<const amd_core::AmdCsRing>(gfx_list_, gfx_count_);
  if (hw_ip == amd_core::uapi::drm::kAmdgpuHwIpCompute) return ArrayView<const amd_core::AmdCsRing>(compute_list_, compute_count_);
  return {};
}

}  // namespace hardware::amd_navi4x
