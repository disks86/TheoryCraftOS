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

// The kernel-queue VMIDs of one VM hub (docs/Hardware/AMD/AmdgpuCore.md 9.8; 17.1 VM): the graphics VMIDs 1 to first_kfd_vmid - 1
// (vmid_partition().graphics_mask) are handed to submissions as they reach the ring. A job keeps the VMID its VM used before while
// the page directory, the GDS/GWS/OA partition and the flushed page-table state still match; otherwise it takes an idle VMID and
// flushes it (9.7).
//
// grab(), for one job about to be emitted:
//  - Fairness: while an earlier job of the same ring still waits for a VMID, every later one waits for the same fence.
//  - An idle VMID is one whose users have all finished (jobs of the same ring only need to have been emitted: the ring runs in
//    order). The most recently used idle one is preferred; with none idle the job waits for the least recently used one's oldest
//    user, and the ring remembers that fence for fairness.
//  - A VM with a reserved VMID uses that one; when another VM used it last, or a flush is due and flushes cannot run on several
//    engines at once (`concurrent_flush` false), the job first waits for its users.
//  - Otherwise a VMID last owned by the same VM, with the same page directory and partition, is reused (most recent first); it
//    needs a flush when it was never flushed, its last flush came from another ring and has not finished, or the VM's page tables
//    changed since (`tlb_seq`). Without concurrent flushes such a VMID is passed over and an idle one taken.
//  - Failing that the idle VMID is taken and always flushed. The VMID becomes the most recently used and remembers the VM.
// A VM whose tables the CPU writes flushes on every job.
//
// prepare_flush() then decides what the frame's VM part (10.4 step 2) emits: the VM flush, the PASID mapping (when the VMID last
// mapped another PASID, or that mapping has not finished), the GDS switch, the SPM VMID, and the pipeline sync; a GPU reset since
// the VMID was last flushed forces all of them. flush_emitted() records the fence written after them.
//
// VM RESERVE_VMID / UNRESERVE_VMID (union drm_amdgpu_vm): flags must be 0 (EINVAL); RESERVE takes the least recently used VMID out
// of the round robin for the calling VM on GFXHUB 0 (0 when the VM has it already, ENOENT when another VM holds the hub's one
// reserved VMID); UNRESERVE gives it back (nothing to do is not an error); any other op is EINVAL. The VMID returns when the VM ends.
//
// Locking: one kernel::Mutex per manager. Called from the ring's emission (under the scheduler's lock) and from ioctls.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

inline constexpr uint32_t kVmidSlots = 16;

// The GDS, GWS and OA partition a job runs with (the BO list's resources: base and size in units of each pool).
struct VmidResources {
  uint32_t gds_base = 0, gds_size = 0;
  uint32_t gws_base = 0, gws_size = 0;
  uint32_t oa_base = 0, oa_size = 0;
  bool operator==(const VmidResources& other) const {
    return ((gds_base ^ other.gds_base) | (gds_size ^ other.gds_size) | (gws_base ^ other.gws_base) | (gws_size ^ other.gws_size) |
            (oa_base ^ other.oa_base) | (oa_size ^ other.oa_size)) == 0;
  }
  bool operator!=(const VmidResources& other) const { return !(*this == other); }
};

struct VmidRequest {
  uint64_t owner = 0;          // the VM (a non-zero value naming it)
  uint64_t pd_address = 0;     // its root page directory entry
  uint64_t tlb_seq = 0;        // goes up whenever its page tables change
  uint32_t pasid = 0;
  uint32_t ring = 0;           // the ring the job runs on (any value naming it on the device)
  bool cpu_updates = false;    // the CPU writes the VM's tables: every job flushes
  VmidResources resources;
};

struct VmidGrant {
  uint32_t vmid = 0;
  bool needs_flush = false;
  bool gds_switch = false;
  bool reserved = false;
};

// What the frame's VM part emits (10.4 step 2).
struct VmidFlushPlan {
  bool vm_flush = false;
  bool pasid_mapping = false;
  bool gds_switch = false;
  bool spm_update = false;
  bool pipeline_sync = false;
  // A fence is written after the VM part (and flush_emitted() called) when any of the first two is set.
  bool emits_fence() const { return vm_flush | pasid_mapping; }
};

// What a ring keeps for the fairness rule: the fence the ring's last job without a VMID waits for.
struct VmidRingWait {
  AmdFenceRef fence;
};

class AmdCoreVmidManager {
 public:
  // `mask`: the VMIDs this manager hands out (bit n: VMID n; bit 0 is never used). `concurrent_flush`: VM flushes may run on several
  // engines at once (from Vega10 on, except Navi10 and Navi14).
  AmdCoreVmidManager(allocators::IAllocator& allocator, uint16_t mask, bool concurrent_flush);
  ~AmdCoreVmidManager();
  AmdCoreVmidManager(const AmdCoreVmidManager&) = delete;
  AmdCoreVmidManager& operator=(const AmdCoreVmidManager&) = delete;

  // A VMID for a job (`finished`: the job's completion, `scheduled`: signalled once it was emitted). 0 with `out` set, 0 with
  // `wait` set (no VMID now: emit the job once that fence has signalled), or kEnomem / kEinval (no owner or fence; no VMIDs).
  [[nodiscard]] int grab(const VmidRequest& request, VmidRingWait& ring_wait, const AmdFenceRef& finished, const AmdFenceRef& scheduled,
                         VmidGrant* out, AmdFenceRef* wait);
  // The VM part for a job that grabbed `grant` (`ring_has_*`: the ring can emit that piece; `gpu_reset_counter`: the device's now).
  struct RingAbilities {
    bool vm_flush = true, pasid_mapping = true, gds_switch = true, spm_update = true;
    bool compute_vm_bug = false;   // the ring needs a pipeline sync before every job with a VMID
  };
  VmidFlushPlan prepare_flush(const VmidGrant& grant, uint32_t pasid, uint32_t gpu_reset_counter, const RingAbilities& ring) const;
  // The VM part of `plan` was emitted on `ring` and `fence` follows it.
  void flush_emitted(uint32_t vmid, const VmidFlushPlan& plan, const AmdFenceRef& fence, uint32_t ring, uint32_t pasid,
                     uint32_t gpu_reset_counter);

  // RESERVE_VMID for `owner`: 0 (also when it holds one already) or kEnoent (another VM holds the reserved VMID; none left).
  [[nodiscard]] int reserve(uint64_t owner);
  void unreserve(uint64_t owner);
  bool uses_reserved(uint64_t owner) const;
  // The VM ends: its reserved VMID goes back and no VMID remembers it.
  void release_owner(uint64_t owner);
  // After a GPU reset: every VMID forgets its owner and partition, so the next use flushes and switches.
  void reset_all();

  uint16_t mask() const { return mask_; }
  // For tests and diagnostics: the VMIDs from least to most recently used (the reserved one is not among them).
  uint32_t lru(ArrayView<uint8_t> out) const;
  uint64_t owner_of(uint32_t vmid) const;

 private:
  // A job that uses a VMID: running until `finished`; on its own ring the VMID is free again once it was emitted (`scheduled`).
  struct Active {
    AmdFenceRef finished, scheduled;
    uint32_t ring = 0;
    uint32_t vmid = 0;
  };
  struct Id {
    uint64_t owner = 0;
    uint64_t pd_address = 0;
    uint64_t flushed_updates = 0;
    VmidResources resources;
    AmdFenceRef last_flush;
    uint32_t last_flush_ring = 0;
    uint32_t reset_count = 0;
    uint32_t pasid = 0;
    AmdFenceRef pasid_mapping;
  };
  // The first user of `vmid` still running (same ring: still to be emitted); null when idle. `ring` null: any user counts. Drops
  // the users that have finished.
  AmdFenceRef peek_locked(uint32_t vmid, const uint32_t* ring);
  [[nodiscard]] bool add_active_locked(uint32_t vmid, const AmdFenceRef& finished, const AmdFenceRef& scheduled, uint32_t ring);
  bool flush_due_locked(const Id& id, const VmidRequest& request) const;
  void touch_locked(uint32_t vmid);
  void reset_locked(Id& id);

  mutable kernel::Mutex lock_;
  uint16_t mask_;
  bool concurrent_flush_;
  uint8_t lru_[kVmidSlots] = {};   // least recently used first
  uint32_t lru_count_ = 0;
  uint64_t reserved_owner_ = 0;
  uint32_t reserved_vmid_ = 0;     // 0: none reserved
  Id ids_[kVmidSlots];             // indexed by VMID; only those in the mask are used
  List<Active> active_;
};

// VM (union drm_amdgpu_vm) on the kernel's copy of the argument, for the VM `owner` on GFXHUB 0's manager. 0 or a negative errno.
[[nodiscard]] int amdgpu_ioctl_vm(ByteView args, AmdCoreVmidManager& gfxhub0, uint64_t owner);

}  // namespace hardware::amd_core
