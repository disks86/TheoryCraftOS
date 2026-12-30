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

// The kernel's frame around a user job on a GFX12 graphics or compute ring (docs/Hardware/AMD/Navi4x.md 10.2, 9.4, 10.8, 17), and
// the ring as amd_core's job scheduler drives it.
//
// Frame order (10.2): COND_EXEC (when the ring can be preempted); the pipeline sync (WAIT_REG_MEM on the ring's previous fence, memory
// space, poll interval 4) when the page table changes or a dependency ran on this ring; RUN_CLEANER_SHADER for the first job of a new
// process when isolation is enforced and the firmware is new enough (8.1: ME 2480, PFP 2530, MEC 2680, MES 100); the ring TLB flush of
// 9.4 (two writes of the page-directory base, REQ written and ACK awaited on the ring's own invalidation engine, PFP_SYNC_ME on a
// graphics ring) and the VMID's PASID into the IH lookup table; CONTEXT_CONTROL (graphics); ACQUIRE_MEM with the kernel's GCR flush
// when an IB asked for EMIT_MEM_SYNC; the INDIRECT_BUFFERs, on a graphics ring inside FRAME_CONTROL start and end that carry TMZ for
// secure IBs; the end of the COND_EXEC skip; the user fence (64-bit RELEASE_MEM, write-back
// only); the ring fence (RELEASE_MEM with the interrupt), which AmdNavi4xCpRing::submit_fenced adds; padding to 256 dwords.
//
// An IB must start on 32 bytes and be a multiple of 32 bytes long (10.8); another one refuses the frame (the job fails with EINVAL).
//
// AmdNavi4xJobRing is the ISchedulerRing of one kernel graphics or compute ring for CS jobs (amd_core::AmdCoreCsJobs): emit() asks the
// job store for a VMID and the frame's pieces, writes the frame and records it as emitted; signalled() reads the ring's fence slot and
// signals the VM fences of the jobs that completed; finished() hands the job back to the store. A job the store or the ring refuses for
// good (an unknown job, a refused packet) still takes a ring fence so that the scheduler retires it, and finishes with EINVAL: it is never
// reported as having run.
//
// Locking: the scheduler calls every ISchedulerRing method with its own lock held; the ring's submission takes AmdNavi4xCpRing's lock.
// The pending VM fences are under this object's mutex (the scheduler may run on any thread).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVmHub.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_navi4x {

namespace job {
inline constexpr uint8_t kOpRunCleanerShader = 0xD2;   // 10.2, Navi4x.Commands.md: PFP and MEC, one reserved body dword
inline constexpr uint8_t kOpAcquireMem = 0x58;
inline constexpr uint32_t kPipelineSyncInterval = 4;   // 10.2: poll interval 4
inline constexpr uint32_t kRegisterPollInterval = 0x20;
inline constexpr uint32_t kIbAlignBytes = 32;          // 10.8: start and size of an IB
inline constexpr uint32_t kCondExecMaxSkip = 0x3FFF;   // COND_EXEC exec_count [13:0]
// The GCR control of the kernel's ACQUIRE_MEM (10.2, Structures section 7): GL2 invalidate and write-back, GLM invalidate and
// write-back, GL1, GLV, GLK invalidate, GLI invalidate "all" (1 in the two-bit field).
inline constexpr uint32_t kAcquireGcr = (1u << 14) | (1u << 15) | (1u << 5) | (1u << 4) | (1u << 9) | (1u << 8) | (1u << 7) | 1u;
// Words of each piece (header included).
inline constexpr uint32_t kCondExecWords = 5, kWaitWords = 7, kWriteRegWords = 5, kCleanerWords = 2, kContextControlWords = 3,
                          kAcquireMemWords = 8, kIbWords = 4, kReleaseMemWords = 8, kRingFenceWords = 8,
                          kFrameControlWords = 2;
// The invalidation engine each kernel ring uses for its ring flushes (9.4: one per ring; 17 is the CPU's).
inline constexpr uint32_t kFlushEngineGfx = 0, kFlushEngineComputeFirst = 1;
}  // namespace job

struct Gfx12Job {
  bool compute = false;                  // a compute ring (MEC: IB layout, no CONTEXT_CONTROL, no PFP_SYNC_ME)
  bool cond_exec = false;
  uint64_t cond_exec_address = 0;        // the ring's COND_EXEC slot (8-byte aligned, non-zero: execute)
  bool pipeline_sync = false;
  uint64_t sync_address = 0;             // the ring's fence slot
  uint32_t sync_value = 0;               // the previous job's sequence number
  bool cleaner_shader = false;
  bool vm_flush = false;
  amd_core::RingVmFlush vm;              // registers as dword indices; pfp_sync is the emitter's (graphics rings)
  bool pasid_mapping = false;            // the PASID LUT write (vm.pasid_lut_reg, vm.pasid), also without a flush
  bool context_control = false, context_switch = false;
  bool memory_sync = false;              // ACQUIRE_MEM with the kernel's GCR flush before the IBs
  ArrayView<const amd_core::JobIb> ibs;
  // Graphics rings: FRAME_CONTROL start before the IBs and end after them, with TMZ as the IB's SECURE flag asks, and an end and a
  // new start where it changes between IBs. `secure` is empty (no IB secure) or holds one flag per IB.
  bool frame_control = false;
  ArrayView<const bool> secure;
  bool user_fence = false;
  uint64_t user_fence_address = 0, user_fence_value = 0;
};

// The words emit_gfx12_job() writes (the ring fence and the padding not included).
uint32_t gfx12_job_words(const Gfx12Job& job);
// Whether the job can be emitted as given: IBs on 32 bytes with 32-byte sizes, a VMID of 15 or less, a COND_EXEC whose skip fits.
bool gfx12_job_valid(const Gfx12Job& job);
// Writes the frame (an invalid job refuses the writer and writes nothing).
void emit_gfx12_job(amd_core::AmdCorePm4Writer& writer, const Gfx12Job& job);

// 9.4: the ring TLB flush of `vmid` on GFXHUB with invalidation engine `engine`: the page-directory base registers of the VMID, REQ and
// ACK of the engine, the request (legacy flush type), the PDE. False for a VMID above 15 or an engine above 16.
[[nodiscard]] bool gfx12_ring_flush(const AmdNavi4xMmio& mmio, uint32_t engine, uint32_t vmid, uint64_t pde, amd_core::RingVmFlush* out);

// What the ring needs of the device.
class IAmdNavi4xJobDevice {
 public:
  virtual uint32_t gpu_reset_counter() = 0;
  virtual uint32_t vram_lost_counter() = 0;

 protected:
  constexpr IAmdNavi4xJobDevice() = default;
  ~IAmdNavi4xJobDevice() = default;
};

struct JobRingConfig {
  uint32_t ring_id = 0;                  // AmdCsRing::id of this ring
  uint32_t flush_engine = job::kFlushEngineGfx;
  bool cond_exec = true;                 // graphics: the ring can be preempted through MES (10.2)
  bool cleaner_shader = false;           // 8.1 gate passed (FeatureGates::cleaner_shader)
  bool enforce_isolation = false;        // isolation mode 1: the cleaner shader before the first job of a new process
};

class AmdNavi4xJobRing final : public amd_core::ISchedulerRing {
 public:
  AmdNavi4xJobRing(allocators::IAllocator& allocator, AmdNavi4xCpRing& ring, AmdNavi4xMmio& mmio, AmdNavi4xTlb& tlb,
                   amd_core::AmdCoreCsJobs& jobs, amd_core::AmdCoreVmidManager& vmids, IAmdNavi4xJobDevice& device,
                   const JobRingConfig& config);
  ~AmdNavi4xJobRing();
  AmdNavi4xJobRing(const AmdNavi4xJobRing&) = delete;
  AmdNavi4xJobRing& operator=(const AmdNavi4xJobRing&) = delete;

  // ISchedulerRing.
  [[nodiscard]] Optional<uint64_t> emit(uint64_t job, bool cancelled) override;
  uint64_t signalled() override;
  void force_completion() override;
  uint32_t vram_lost_counter() override { return device_.vram_lost_counter(); }
  void finished(uint64_t job, int error) override;

  const JobRingConfig& config() const { return config_; }
  bool compute() const { return ring_.kind() == CpRingKind::kCompute; }
  // The kernel ring the jobs go to (the time-out recovery resets it).
  AmdNavi4xCpRing& cp_ring() const { return ring_; }
  // For tests and diagnostics.
  uint64_t cleaner_runs() const { return __atomic_load_n(&cleaner_runs_, __ATOMIC_RELAXED); }
  uint64_t refused() const { return __atomic_load_n(&refused_, __ATOMIC_RELAXED); }
  uint32_t pending_vm_fences() const;

 private:
  struct VmFence {
    uint64_t sequence = 0;
    amd_core::AmdFenceRef fence;
  };
  struct Failed {
    uint64_t cookie = 0;
    int error = 0;
  };
  [[nodiscard]] Optional<uint64_t> emit_fence_only(uint64_t cookie, int error);
  void signal_vm_fences(uint64_t up_to, int error);

  allocators::IAllocator& allocator_;
  AmdNavi4xCpRing& ring_;
  AmdNavi4xMmio& mmio_;
  AmdNavi4xTlb& tlb_;
  amd_core::AmdCoreCsJobs& jobs_;
  amd_core::AmdCoreVmidManager& vmids_;
  IAmdNavi4xJobDevice& device_;
  JobRingConfig config_;
  amd_core::VmidRingWait ring_wait_;
  mutable kernel::Mutex lock_;
  List<VmFence> vm_fences_;   // oldest first
  List<Failed> failed_;       // jobs that finish with an error of the ring's own
  uint64_t last_vm_ = 0;      // the page directory of the last job (a change switches the context)
  uint32_t last_pasid_ = 0;   // the process of the last job (the cleaner shader's "new process")
  uint64_t last_kernel_jobs_ = 0;   // the ring's kernel-job count at the last job (a change switches the context)
  bool first_ = true;
  uint64_t cleaner_runs_ = 0, refused_ = 0;
};

}  // namespace hardware::amd_navi4x
