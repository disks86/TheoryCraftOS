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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xCs.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xState.hpp"

namespace hardware::amd_navi3x {

namespace {
namespace d = amd_core::uapi::drm;

// The IP type index of a kernel ring kind in the table (GFX 0, COMPUTE 1, DMA 2: the AMDGPU_HW_IP numbers).
constexpr uint32_t ip_of(KernelRingKind kind) {
  return kind == KernelRingKind::kGfx ? d::kAmdgpuHwIpGfx : kind == KernelRingKind::kCompute ? d::kAmdgpuHwIpCompute : d::kAmdgpuHwIpDma;
}

amd_core::RingType ring_type_of(KernelRingKind kind) {
  return kind == KernelRingKind::kGfx ? amd_core::RingType::kGfx
                                      : kind == KernelRingKind::kCompute ? amd_core::RingType::kCompute : amd_core::RingType::kSdma;
}
}  // namespace

AmdNavi3xCs::AmdNavi3xCs(allocators::IAllocator& allocator, AmdNavi3xKernelRings& rings, AmdNavi3xGc& gc, AmdNavi3xHub* gfxhub,
                         driver::ITimeSource& time, ICsHost& host, const CsDeviceConfig& config)
    : allocator_(allocator), kernel_rings_(rings), gc_(gc), gfxhub_(gfxhub), time_(time), host_(host), config_(config), jobs_(allocator) {}

AmdNavi3xCs::~AmdNavi3xCs() { clear(); }

void AmdNavi3xCs::clear() {
  // The schedulers first: each finishes what it still holds (their rings are still here), then the rings.
  for (uint32_t i = 0; i < count_; ++i) entries_[i]->scheduler = UniquePointer<amd_core::AmdCoreScheduler>();
  for (uint32_t i = 0; i < count_; ++i) entries_[i] = UniquePointer<Entry>();
  count_ = 0;
  for (auto& by_ip : table_count_) {
    for (uint32_t& n : by_ip) n = 0;
  }
  vmids_ = UniquePointer<amd_core::AmdCoreVmidManager>();
}

bool AmdNavi3xCs::init() {
  if (count_ != 0) return true;
  const uint32_t n = kernel_rings_.count();
  // 9.5: each ring has its own invalidation engine; engine 17 is the kernel's.
  if (n == 0 || n > kDriverEngine) [[unlikely]] return false;
  const amd_core::VmidPartition partition = amd_core::vmid_partition(config_.gc, amd_core::VmidPolicy{});
  if (partition.graphics_mask == 0) [[unlikely]] return false;
  vmids_ = UniquePointer<amd_core::AmdCoreVmidManager>::make(allocator_, allocator_, partition.graphics_mask, true);
  if (!vmids_) [[unlikely]] return false;

  // The high-priority rings of 10.3.
  uint32_t gfx_rings = 0, compute_rings = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const KernelRingInfo* info = kernel_rings_.info(i);
    gfx_rings += info != nullptr && info->kind == KernelRingKind::kGfx;
    compute_rings += info != nullptr && info->kind == KernelRingKind::kCompute;
  }
  const Optional<uint32_t> first_compute = kernel_rings_.find(KernelRingKind::kCompute, 0);

  JobRingConfig ring_config;
  ring_config.f32_firmware = config_.f32_firmware;
  ring_config.gds_max_wave_id = state::gds_compute_max_wave_id(config_.total_cus);
  for (uint32_t i = 0; i < n; ++i) {
    const KernelRingInfo* info = kernel_rings_.info(i);
    if (info == nullptr) [[unlikely]] {
      clear();
      return false;
    }
    UniquePointer<Entry> made = UniquePointer<Entry>::make(allocator_);
    if (!made) [[unlikely]] {
      clear();
      return false;
    }
    ring_config.ring_id = i;
    ring_config.kernel_ring = i;
    ring_config.vm_engine = i;
    made->ring = UniquePointer<AmdNavi3xJobRing>::make(allocator_, allocator_, kernel_rings_, gc_, gfxhub_, jobs_, *vmids_,
                                                       static_cast<IJobRingDevice&>(*this), ring_config);
    if (!made->ring) [[unlikely]] {
      clear();
      return false;
    }
    amd_core::AmdCoreScheduler::Config sched = amd_core::AmdCoreScheduler::config_for(ring_type_of(info->kind), config_.timeouts);
    // The job time-out is the kernel rings' (hung()), which sees these jobs too: the scheduler keeps none of its own.
    sched.timeout_us = 0;
    sched.hw_submissions = info->hw_submissions;
    made->scheduler = UniquePointer<amd_core::AmdCoreScheduler>::make(allocator_, allocator_, *made->ring, nullptr, time_, sched);
    if (!made->scheduler) [[unlikely]] {
      clear();
      return false;
    }
    made->scheduler->set_wake(this);
    const bool high = (info->kind == KernelRingKind::kGfx && gfx_rings == 2 && info->pipe == 1 && info->queue == 0) ||
                      (info->kind == KernelRingKind::kCompute && compute_rings > 1 && first_compute && *first_compute == i);
    const uint32_t ip = ip_of(info->kind);
    const uint32_t level = high ? 1u : 0u;
    amd_core::AmdCsRing& entry_ring = table_[ip][level][table_count_[ip][level]++];
    entry_ring.scheduler = made->scheduler.get();
    entry_ring.id = i;
    entry_ring.hub = 0;
    entry_ring.no_user_fence = false;
    entry_ring.no_user_submission = false;
    entries_[count_++] = static_cast<UniquePointer<Entry>&&>(made);
  }
  return true;
}

ArrayView<const amd_core::AmdCsRing> AmdNavi3xCs::rings(uint32_t hw_ip, uint32_t hw_priority) {
  if (hw_ip >= kIpTypes || hw_priority >= kLevels) return ArrayView<const amd_core::AmdCsRing>();
  return ArrayView<const amd_core::AmdCsRing>(table_[hw_ip][hw_priority], table_count_[hw_ip][hw_priority]);
}

void AmdNavi3xCs::run() {
  __atomic_store_n(&wake_, 0u, __ATOMIC_RELEASE);
  for (uint32_t i = 0; i < count_; ++i) entries_[i]->scheduler->run();
}

AmdNavi3xCs::Entry* AmdNavi3xCs::entry(uint32_t ring) {
  // (entries are built in kernel ring order: index i is kernel ring i)
  return ring < count_ ? entries_[ring].get() : nullptr;
}

// --- recovery ----------------------------------------------------------------------------------------------------------------------------

void AmdNavi3xCs::freeze_all() {
  for (uint32_t i = 0; i < count_; ++i) entries_[i]->ring->freeze();
}

Optional<uint32_t> AmdNavi3xCs::vmid_of(uint32_t ring, uint64_t sequence) {
  Entry* e = entry(ring);
  if (e == nullptr) [[unlikely]] return {};
  return e->ring->vmid_of(sequence);
}

void AmdNavi3xCs::set_guilty(uint32_t ring, uint64_t sequence, int error) {
  Entry* e = entry(ring);
  if (e == nullptr) [[unlikely]] return;
  // The jobs that finished before it leave first, so that the scheduler's oldest job in flight is the one named.
  e->scheduler->run();
  const Optional<AmdNavi3xJobRing::InFlight> oldest = e->ring->oldest();
  if (!oldest || oldest->sequence != sequence) return;
  e->scheduler->set_guilty_error(error);
}

void AmdNavi3xCs::blame(uint32_t ring, uint64_t sequence) {
  Entry* e = entry(ring);
  if (e == nullptr) [[unlikely]] return;
  e->scheduler->run();
  const Optional<AmdNavi3xJobRing::InFlight> oldest = e->ring->oldest();
  if (!oldest || oldest->sequence != sequence) return;
  // The full reset decides by the context's guilt, not by an error of the job's own (AmdgpuCore.md 15.4).
  e->scheduler->set_guilty_error(0);
  (void)e->scheduler->mark_guilty();
}

void AmdNavi3xCs::restart(uint32_t ring, bool reprogrammed, bool resubmit) {
  Entry* e = entry(ring);
  if (e == nullptr) [[unlikely]] return;
  if (reprogrammed) {
    // force_completion() thaws the ring; the jobs in flight are emitted again behind the kernel's own.
    e->scheduler->restart(resubmit);
    return;
  }
  e->ring->thaw();
  e->scheduler->run();
}

void AmdNavi3xCs::reset_vmids() {
  if (vmids_) vmids_->reset_all();
}

void AmdNavi3xCs::kill(int error) {
  __atomic_store_n(&dead_, true, __ATOMIC_RELEASE);
  for (uint32_t i = 0; i < count_; ++i) entries_[i]->scheduler->kill(error);
}

}  // namespace hardware::amd_navi3x
