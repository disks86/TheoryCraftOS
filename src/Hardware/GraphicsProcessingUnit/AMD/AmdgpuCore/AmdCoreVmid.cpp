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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

namespace hardware::amd_core {

using namespace uapi_err;
namespace d = uapi::drm;

AmdCoreVmidManager::AmdCoreVmidManager(allocators::IAllocator& allocator, uint16_t mask, bool concurrent_flush)
    : mask_(static_cast<uint16_t>(mask & ~1u)), concurrent_flush_(concurrent_flush), active_(allocator) {
  for (uint32_t vmid = 1; vmid < kVmidSlots; ++vmid) {
    if ((mask_ >> vmid & 1u) == 0) continue;
    lru_[lru_count_++] = static_cast<uint8_t>(vmid);
  }
}

AmdCoreVmidManager::~AmdCoreVmidManager() = default;

AmdFenceRef AmdCoreVmidManager::peek_locked(uint32_t vmid, const uint32_t* ring) {
  // Finished users go first, so the list only holds the running ones.
  uint64_t kept = 0;
  const ArrayView<Active> all = active_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    if (all[i].finished->signaled()) continue;
    if (kept != i) all[kept] = static_cast<Active&&>(all[i]);
    ++kept;
  }
  for (uint64_t i = kept; i < all.size(); ++i) all[i] = Active{};
  (void)active_.resize(kept);   // shrinking never allocates
  for (const Active& a : active_.view()) {
    if (a.vmid != vmid) continue;
    if (ring != nullptr && a.ring == *ring) {
      if (a.scheduled && a.scheduled->signaled()) continue;   // the ring runs in order: emitted is enough
      return a.scheduled ? a.scheduled : a.finished;
    }
    return a.finished;
  }
  return AmdFenceRef();
}

bool AmdCoreVmidManager::add_active_locked(uint32_t vmid, const AmdFenceRef& finished, const AmdFenceRef& scheduled, uint32_t ring) {
  Active a;
  a.finished = finished;
  a.scheduled = scheduled;
  a.ring = ring;
  a.vmid = vmid;
  return active_.push_back(static_cast<Active&&>(a));
}

bool AmdCoreVmidManager::flush_due_locked(const Id& id, const VmidRequest& request) const {
  const bool never = !id.last_flush;
  const bool foreign = !never && id.last_flush_ring != request.ring && !id.last_flush->signaled();
  return never | foreign | (id.flushed_updates < request.tlb_seq);
}

void AmdCoreVmidManager::touch_locked(uint32_t vmid) {
  uint32_t at = lru_count_;
  for (uint32_t i = 0; i < lru_count_; ++i) at = lru_[i] == vmid ? i : at;
  if (at == lru_count_) return;
  for (uint32_t i = at; i + 1 < lru_count_; ++i) lru_[i] = lru_[i + 1];
  lru_[lru_count_ - 1] = static_cast<uint8_t>(vmid);
}

int AmdCoreVmidManager::grab(const VmidRequest& request, VmidRingWait& ring_wait, const AmdFenceRef& finished,
                             const AmdFenceRef& scheduled, VmidGrant* out, AmdFenceRef* wait) {
  if (request.owner == 0 || !finished || out == nullptr || wait == nullptr) [[unlikely]] return kEinval;
  *wait = AmdFenceRef();
  kernel::ScopedMutex hold(lock_);
  if (lru_count_ == 0 && reserved_vmid_ == 0) [[unlikely]] return kEinval;

  // Fairness: a ring whose earlier job is waiting for a VMID keeps everybody after it waiting too.
  if (ring_wait.fence && !ring_wait.fence->signaled()) {
    *wait = ring_wait.fence;
    return 0;
  }
  // An idle VMID, most recently used first; the least recently used one's user to wait for when none is.
  const uint32_t* same_ring = concurrent_flush_ ? nullptr : &request.ring;
  uint32_t idle = 0;
  AmdFenceRef busy;
  for (uint32_t i = lru_count_; i-- > 0;) {
    busy = peek_locked(lru_[i], same_ring);
    if (!busy) {
      idle = lru_[i];
      break;
    }
  }
  if (idle == 0) {
    if (busy) {
      ring_wait.fence = busy;
      *wait = busy;
      return 0;
    }
    // Only the reserved VMID is left: fall through to it below.
  }

  uint32_t vmid = 0;
  bool needs_flush = request.cpu_updates;
  bool reserved = false;
  if (reserved_vmid_ != 0 && reserved_owner_ == request.owner) {
    Id& r = ids_[reserved_vmid_];
    const bool compatible = r.pd_address == request.pd_address && r.resources == request.resources;
    needs_flush |= r.owner != request.owner || !compatible || flush_due_locked(r, request);
    if (r.owner != request.owner || (!concurrent_flush_ && needs_flush)) {
      r.pd_address = 0;   // so that one context cannot starve another of it
      const AmdFenceRef user = peek_locked(reserved_vmid_, concurrent_flush_ ? nullptr : &request.ring);
      if (user) {
        *wait = user;
        return 0;
      }
    }
    if (!add_active_locked(reserved_vmid_, finished, scheduled, request.ring)) [[unlikely]] return kEnomem;
    vmid = reserved_vmid_;
    reserved = true;
  } else {
    if (idle == 0) [[unlikely]] return kEinval;   // (no VMID can be grabbed: the only one is reserved by another VM and idle)
    // A VMID this VM used before, most recently used first.
    for (uint32_t i = lru_count_; i-- > 0;) {
      Id& candidate = ids_[lru_[i]];
      if (candidate.owner != request.owner || candidate.pd_address != request.pd_address || candidate.resources != request.resources)
        continue;
      const bool flush = request.cpu_updates || flush_due_locked(candidate, request);
      if (flush && !concurrent_flush_) continue;
      if (!add_active_locked(lru_[i], finished, scheduled, request.ring)) [[unlikely]] return kEnomem;
      vmid = lru_[i];
      needs_flush = flush;
      break;
    }
    if (vmid == 0) {
      if (!add_active_locked(idle, finished, scheduled, request.ring)) [[unlikely]] return kEnomem;
      vmid = idle;
      needs_flush = true;
    }
    touch_locked(vmid);
  }

  Id& chosen = ids_[vmid];
  out->vmid = vmid;
  out->needs_flush = needs_flush;
  out->gds_switch = chosen.resources != request.resources;
  out->reserved = reserved;
  if (needs_flush) {
    chosen.flushed_updates = request.tlb_seq;
    chosen.last_flush = AmdFenceRef();
  }
  chosen.resources = request.resources;
  chosen.pd_address = request.pd_address;
  chosen.owner = request.owner;
  return 0;
}

VmidFlushPlan AmdCoreVmidManager::prepare_flush(const VmidGrant& grant, uint32_t pasid, uint32_t gpu_reset_counter,
                                                const RingAbilities& ring) const {
  VmidFlushPlan plan;
  if (grant.vmid == 0 || grant.vmid >= kVmidSlots) [[unlikely]] return plan;
  kernel::ScopedMutex hold(lock_);
  const Id& id = ids_[grant.vmid];
  const bool had_reset = id.reset_count != gpu_reset_counter;
  const bool pasid_stale = id.pasid != pasid || !id.pasid_mapping || !id.pasid_mapping->signaled();
  plan.vm_flush = (grant.needs_flush | had_reset) & ring.vm_flush;
  plan.pasid_mapping = (had_reset | pasid_stale) & ring.pasid_mapping;
  plan.gds_switch = (grant.gds_switch | had_reset) & ring.gds_switch;
  plan.spm_update = (grant.reserved | had_reset) & ring.spm_update;
  plan.pipeline_sync = grant.needs_flush | ring.compute_vm_bug | plan.gds_switch | had_reset;
  return plan;
}

void AmdCoreVmidManager::flush_emitted(uint32_t vmid, const VmidFlushPlan& plan, const AmdFenceRef& fence, uint32_t ring, uint32_t pasid,
                                       uint32_t gpu_reset_counter) {
  if (vmid == 0 || vmid >= kVmidSlots) [[unlikely]] return;
  kernel::ScopedMutex hold(lock_);
  Id& id = ids_[vmid];
  if (plan.vm_flush) {
    id.last_flush = fence;
    id.last_flush_ring = ring;
    id.reset_count = gpu_reset_counter;
  }
  if (plan.pasid_mapping) {
    id.pasid = pasid;
    id.pasid_mapping = fence;
  }
}

int AmdCoreVmidManager::reserve(uint64_t owner) {
  if (owner == 0) [[unlikely]] return kEinval;
  kernel::ScopedMutex hold(lock_);
  if (reserved_vmid_ != 0 && reserved_owner_ == owner) return 0;
  if (reserved_vmid_ != 0 || lru_count_ == 0) [[unlikely]] return kEnoent;
  // The least recently used VMID leaves the round robin.
  reserved_vmid_ = lru_[0];
  for (uint32_t i = 0; i + 1 < lru_count_; ++i) lru_[i] = lru_[i + 1];
  --lru_count_;
  reserved_owner_ = owner;
  return 0;
}

void AmdCoreVmidManager::unreserve(uint64_t owner) {
  kernel::ScopedMutex hold(lock_);
  if (reserved_vmid_ == 0 || reserved_owner_ != owner) return;
  // Back at the least recently used end.
  for (uint32_t i = lru_count_; i > 0; --i) lru_[i] = lru_[i - 1];
  lru_[0] = static_cast<uint8_t>(reserved_vmid_);
  ++lru_count_;
  reserved_vmid_ = 0;
  reserved_owner_ = 0;
}

bool AmdCoreVmidManager::uses_reserved(uint64_t owner) const {
  kernel::ScopedMutex hold(lock_);
  return reserved_vmid_ != 0 && reserved_owner_ == owner;
}

void AmdCoreVmidManager::release_owner(uint64_t owner) {
  unreserve(owner);
  kernel::ScopedMutex hold(lock_);
  for (uint32_t vmid = 1; vmid < kVmidSlots; ++vmid) {
    if (ids_[vmid].owner != owner) continue;
    ids_[vmid].owner = 0;
    ids_[vmid].pd_address = 0;
  }
}

void AmdCoreVmidManager::reset_locked(Id& id) {
  id.owner = 0;
  id.resources = VmidResources{};
}

void AmdCoreVmidManager::reset_all() {
  kernel::ScopedMutex hold(lock_);
  for (uint32_t vmid = 1; vmid < kVmidSlots; ++vmid) {
    if ((mask_ >> vmid & 1u) != 0) reset_locked(ids_[vmid]);
  }
}

uint32_t AmdCoreVmidManager::lru(ArrayView<uint8_t> out) const {
  kernel::ScopedMutex hold(lock_);
  const uint32_t n = lru_count_ < out.size() ? lru_count_ : static_cast<uint32_t>(out.size());
  for (uint32_t i = 0; i < n; ++i) out[i] = lru_[i];
  return lru_count_;
}

uint64_t AmdCoreVmidManager::owner_of(uint32_t vmid) const {
  if (vmid >= kVmidSlots) [[unlikely]] return 0;
  kernel::ScopedMutex hold(lock_);
  return ids_[vmid].owner;
}

int amdgpu_ioctl_vm(ByteView args, AmdCoreVmidManager& gfxhub0, uint64_t owner) {
  namespace f = d::drm_amdgpu_vm;
  if (args.size() < f::kSize) [[unlikely]] return kEinval;
  const uint64_t op = uapi_get(args, f::in_op).value_or(0);
  const uint64_t flags = uapi_get(args, f::in_flags).value_or(0);
  if (flags != 0) [[unlikely]] return kEinval;   // no flag is defined yet
  if (op == d::kAmdgpuVmOpReserveVmid) return gfxhub0.reserve(owner);
  if (op == d::kAmdgpuVmOpUnreserveVmid) {
    gfxhub0.unreserve(owner);
    return 0;
  }
  return kEinval;
}

}  // namespace hardware::amd_core
