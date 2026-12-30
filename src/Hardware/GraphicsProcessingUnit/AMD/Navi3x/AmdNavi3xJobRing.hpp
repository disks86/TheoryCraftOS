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

// A GC 11 kernel ring as amd_core's job scheduler drives it for command submission through the kernel (M3; Navi3x.md 17.3, 10.5, 9.5,
// 10.7, 11.4; AmdgpuCore.md 10.4 and 17.1 CS).
//
// emit() asks the job store (amd_core::AmdCoreCsJobs) for a VMID and the frame's pieces and writes the frame into the kernel ring through
// AmdNavi3xKernelRings::submit_frame, sharing the ring's fence timeline with the kernel's own jobs:
//
//   - gfx and compute rings (10.5): the VM switch of 9.5 on GFXHUB through the ring's own invalidation engine when the VMID manager asks
//     for a flush; the GDS switch of 11.4 (GDS_VMIDn_BASE / SIZE, GDS_GWS_VMIDn, GDS_OA_VMIDn) when it asks for one (gfx and compute);
//     the pipeline sync on the ring's previous fence; CONTEXT_CONTROL with the context switch on the ring's first job and whenever the
//     page directory changes (gfx); FRAME_CONTROL with each IB's TMZ state (gfx); ACQUIRE_MEM of every cache when an IB asked for
//     EMIT_MEM_SYNC; on F32 firmware with a CSA the DE-meta write before each gfx IB; GDS_COMPUTE_MAX_WAVE_ID before a compute IB that
//     asked for RESET_GDS_MAX_WAVE_ID; the IBs at the job's VMID (PRE_ENB on preemptible gfx IBs, VALID on compute); the CS user fence
//     (64-bit RELEASE_MEM without an interrupt); the ring fence;
//   - SDMA rings (10.7): the VM switch through SRBM_WRITE and the invalidation packet, the pipeline sync (POLL_REGMEM on the fence), the
//     INDIRECT packets at the job's VMID, the user fence as two 32-bit FENCEs, the ring fence and TRAP.
//
// The PASID lookup-table write of 9.5 step 5 and the SPM VMID are not part of the frame (the ring tells the VMID manager it cannot emit
// them): the document gives IH_VMID_0_LUT no register index and names no SPM register (status file, open gaps).
//
// A job the store or the frame refuses for good (an unknown cookie, an IB the packets cannot carry, a secure IB on a compute ring) still
// takes a fence-only frame so that the scheduler retires it, and finishes with EINVAL: it never counts as having run. A job that waits for
// a VMID, or a ring that is full, stopped for a recovery or out of fence slots, is tried again at the scheduler's next run().
//
// Recovery (AmdNavi3xRecovery through AmdNavi3xCs): freeze() makes signalled() keep answering the value read last while a reset may
// complete this ring's old sequences without the jobs having run; force_completion() (AmdCoreScheduler::restart) forgets every emitted
// job (the scheduler emits them again with new sequences or fails them), fails the pending VM fences and thaws the ring.
//
// Locking: the scheduler calls every ISchedulerRing method with its own lock held; the frame is written under the kernel ring's lock. The
// lists below are under this object's mutex, taken last (recovery reads them without the scheduler's lock).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xKernelRings.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

namespace job_ring {
inline constexpr int kEinval = -22, kEcanceled = -125;
// The words of the GDS switch (four WRITE_DATA of 5 words) and of an SDMA frame's fixed parts: the VM switch (two SRBM_WRITE of 3 words
// and the 5-word invalidation), the pipeline sync (6), the user fence (two FENCEs of 4), the ring fence (4) and TRAP (2), with room.
inline constexpr uint32_t kGdsSwitchWords = 20;
inline constexpr uint32_t kSdmaFixedWords = 48;
// Per SDMA IB: up to 7 NOPs of alignment and the 6-word INDIRECT.
inline constexpr uint32_t kSdmaPerIbWords = 13;
inline constexpr uint32_t kFenceOnlyWords = 16;
}  // namespace job_ring

// What the ring needs of the device (the CS device, AmdNavi3xCs).
class IJobRingDevice {
 public:
  virtual uint32_t gpu_reset_counter() = 0;
  virtual uint32_t vram_lost_counter() = 0;

 protected:
  constexpr IJobRingDevice() = default;
  ~IJobRingDevice() = default;
};

struct JobRingConfig {
  uint32_t ring_id = 0;            // AmdCsRing::id of this ring (the kernel ring's index)
  uint32_t kernel_ring = 0;        // the index in AmdNavi3xKernelRings
  uint32_t vm_engine = 0;          // the ring's own GFXHUB invalidation engine (9.5)
  bool f32_firmware = false;       // F32 CP firmware: the DE-meta write before a gfx IB at a non-zero VMID (10.5 step 5)
  uint32_t gds_max_wave_id = 0;    // 11.4: total CUs x 32 - 1
};

class AmdNavi3xJobRing final : public amd_core::ISchedulerRing, private IRingFrame {
 public:
  // `gfxhub` may be null only for a ring whose jobs never need a VM flush (tests): a flush is then refused (the job fails).
  AmdNavi3xJobRing(allocators::IAllocator& allocator, AmdNavi3xKernelRings& rings, AmdNavi3xGc& gc, AmdNavi3xHub* gfxhub,
                   amd_core::AmdCoreCsJobs& jobs, amd_core::AmdCoreVmidManager& vmids, IJobRingDevice& device, const JobRingConfig& config);
  ~AmdNavi3xJobRing();
  AmdNavi3xJobRing(const AmdNavi3xJobRing&) = delete;
  AmdNavi3xJobRing& operator=(const AmdNavi3xJobRing&) = delete;

  // ISchedulerRing.
  [[nodiscard]] Optional<uint64_t> emit(uint64_t job, bool cancelled) override;
  uint64_t signalled() override;
  void force_completion() override;
  uint32_t vram_lost_counter() override { return device_.vram_lost_counter(); }
  void finished(uint64_t job, int error) override;

  // --- recovery.
  void freeze();
  // The queue was not programmed again: signalled() reads the ring again.
  void thaw();
  bool frozen() const;
  // The oldest emitted job that has not left the scheduler: its ring sequence and VMID.
  struct InFlight {
    uint64_t sequence = 0;
    uint32_t vmid = 0;
  };
  [[nodiscard]] Optional<InFlight> oldest() const;
  // The VMID of emitted job `sequence`, absent when it is not one of this ring's jobs in flight.
  [[nodiscard]] Optional<uint32_t> vmid_of(uint64_t sequence) const;

  const JobRingConfig& config() const { return config_; }
  KernelRingKind kind() const { return kind_; }
  // For tests and diagnostics.
  uint64_t refused() const { return __atomic_load_n(&refused_, __ATOMIC_RELAXED); }
  uint64_t vmid_waits() const { return __atomic_load_n(&vmid_waits_, __ATOMIC_RELAXED); }
  uint32_t pending_vm_fences() const;
  uint32_t in_flight() const;

 private:
  struct Emitted {
    uint64_t cookie = 0;
    uint64_t sequence = 0;
    uint32_t vmid = 0;
  };
  struct VmFence {
    uint64_t sequence = 0;
    amd_core::AmdFenceRef fence;
  };
  struct Failed {
    uint64_t cookie = 0;
    int error = 0;
  };
  enum class Frame : uint8_t { kJob, kFenceOnly };

  // IRingFrame: the frame of the job being emitted (frame_, job_, emission_).
  [[nodiscard]] bool write_pm4(const RingFrameContext& context, amd_core::AmdCorePm4Writer& writer) override;
  [[nodiscard]] bool write_sdma(const RingFrameContext& context, amd_core::AmdCoreSdmaWriter& writer) override;

  // The frame of the prepared emission: GfxJob (CP rings) and the reservation; false when the job cannot be carried at all.
  [[nodiscard]] bool build(uint32_t* words);
  [[nodiscard]] Optional<uint64_t> emit_fence_only(uint64_t cookie, int error);
  [[nodiscard]] bool record(uint64_t cookie, uint64_t sequence, uint32_t vmid);
  void signal_vm_fences(uint64_t up_to, int error);

  allocators::IAllocator& allocator_;
  AmdNavi3xKernelRings& rings_;
  AmdNavi3xGc& gc_;
  AmdNavi3xHub* gfxhub_;
  amd_core::AmdCoreCsJobs& jobs_;
  amd_core::AmdCoreVmidManager& vmids_;
  IJobRingDevice& device_;
  JobRingConfig config_;
  KernelRingKind kind_ = KernelRingKind::kGfx;
  amd_core::AmdCoreVmidManager::RingAbilities abilities_;
  amd_core::VmidRingWait ring_wait_;

  // The frame being written (only within emit(), under the scheduler's lock).
  Frame frame_ = Frame::kJob;
  amd_core::AmdCsEmission emission_;
  List<JobIb> ibs_;
  GfxJob job_;
  uint32_t gds_words_[job_ring::kGdsSwitchWords] = {};
  uint32_t gds_count_ = 0;

  mutable kernel::Mutex lock_;
  List<Emitted> emitted_;    // ring order
  List<VmFence> vm_fences_;  // oldest first
  List<Failed> failed_;      // jobs that finish with an error of the ring's own
  uint64_t last_pd_ = 0;     // the page directory of the last job (a change switches the context)
  bool have_last_pd_ = false;
  bool frozen_ = false;
  uint64_t frozen_value_ = 0;
  uint64_t last_signalled_ = 0;
  uint64_t refused_ = 0, vmid_waits_ = 0;
};

}  // namespace hardware::amd_navi3x
