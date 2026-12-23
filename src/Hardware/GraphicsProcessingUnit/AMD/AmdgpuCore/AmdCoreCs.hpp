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

// Command submission on the render node (docs/Hardware/AMD/AmdgpuCore.md 17.1 CS, WAIT_CS, WAIT_FENCES, FENCE_TO_HANDLE; 10.4 the
// frame the kernel builds around the IBs; 9.8 the VMIDs; AmdgpuCore.Uapi.md for the structures).
//
// A context's submissions go to scheduler entities, one per (IP type, ring slot) of the context (slots per IP type: GFX 1, COMPUTE
// 4, DMA 2, every other type 1; instance 0 only), made at first use on one of the device's rings of that type at the context's
// hardware priority (GFX/COMPUTE: the high-priority pipes for HIGH and VERY_HIGH; VCE/VCN_ENC: ring priority 1 for HIGH and 2 for
// VERY_HIGH; a level without rings falls back to the default), the least busy one (fewest jobs queued and in flight; the first of
// equals). Load balancing: when an IB chunk names an entity that is idle (nothing queued, nothing on the ring), it moves to the least
// busy ring of its level again, so a context's work spreads over the rings without reordering; the UVD, UVD_ENC, VCN_DEC and
// VCN_ENC entities never move (those engines keep state between dependent jobs). A COMPUTE entity's level follows the context's
// current priority (a SCHED override moves it to the high-priority pipes at its next idle submission); the other types keep the
// level of their creation and change only their run queue. Each entity remembers the fences of its last 32
// submissions: sequence numbers count from 1, ~0 names the newest, a number not handed out yet is EINVAL and one older than the
// window counts as signalled.
//
// CS (union drm_amdgpu_cs), in this order:
//  1. RAS fatal error EHWPOISON; acceleration down EBUSY; runtime PM; no chunks EINVAL; unknown context EINVAL.
//  2. Pass 1: flags EINVAL; the chunk pointer array, each chunk header and its data copied (EFAULT; a length above INT_MAX / 4 dwords
//     EINVAL); per chunk: IB (32 bytes or EINVAL; the entity, joined to an existing gang member or added up to a gang of 4, else
//     EINVAL; at most 192 IBs for GFX, 125 for COMPUTE, 16 for JPEG, 49 otherwise per job; the last IB's job leads), FENCE (8 bytes;
//     one only; an unknown handle, a buffer that is not one 4 KiB page, an offset past its last 8 bytes, user memory, or a buffer
//     that is neither preferably nor only GTT: EINVAL), BO_HANDLES (24 bytes; one only; the BO_LIST rules), CP_GFX_SHADOW (32
//     bytes), the dependency and sync-object chunks (later), anything else EINVAL. No IB, or a gang under SR-IOV, EINVAL; a context
//     made before the VM's generation changed (VRAM lost) ECANCELED.
//  3. Pass 2 in chunk order: IB (a ring closed to user submissions or a user fence on a ring without them EINVAL; the CE flag unless
//     the debug option allows it EINVAL; more than one preemptible IB per GFX submission EINVAL; above the ring type's IB packet size
//     (0xFFFFF dwords for GFX, COMPUTE, DMA and VPE, 0x7FFFF0 for the multimedia rings) EINVAL); DEPENDENCIES and
//     SCHEDULED_DEPENDENCIES (each a context of this file (EINVAL), its entity, its fence: finished, or for the scheduled form once it
//     was emitted); SYNCOBJ_IN and TIMELINE_WAIT (the sync object's fence at the point: its error); SYNCOBJ_OUT and TIMELINE_SIGNAL
//     (one of the two per submission, EINVAL for a second; every handle must exist: EINVAL); CP_GFX_SHADOW (flags other than
//     INIT_SHADOW EINVAL).
//  4. Buffers: the list of bo_list_handle (with a BO_HANDLES chunk too: EINVAL; unknown ENOENT) or of the chunk, or an empty one;
//     every buffer of the list validated into its domains (moves; user memory pinned), the user-fence page given its GART address.
//  5. Each IB must lie inside one mapping of a buffer in the VM (the address folded across the VA hole): EINVAL (17.1).
//  6. VM: a gang with a reserved VMID where flushes cannot run concurrently EINVAL; a VM that is not ready EINVAL; the VM's pending
//     mappings written and freed ranges cleared.
//  7. Synchronization: the leader's entity waits for the submission 32 before this one; every buffer's fences of other VMs and the
//     kernel (for EXPLICIT_SYNC buffers the kernel's only) become dependencies; a dependency of the leader's own ring asks for a
//     pipeline sync.
//  8. Submit: the gang members are pushed, then the leader after their emission; every buffer gets the leader's fence as a write and
//     the others' as reads; the leader's sequence number goes to out.handle and the user fence; the output sync objects get the
//     fence (a timeline point, or point 0 replacing the fence).
//
// WAIT_CS: the context (EINVAL), its entity, the fence of the handle; an absolute time-out in ns (INT64_MAX and above: none); a
// fence's error is returned; out.status 1 when it did not signal in time. WAIT_FENCES: fence_count 0 EINVAL; the array copied
// (EFAULT); wait_all: each in turn until one times out; wait any: an already signalled one wins at once, otherwise the first to
// signal; out.status and out.first_signaled; the first fence's error. FENCE_TO_HANDLE: the fence (or an already signalled one when
// it is out of the window) as a new sync object, a sync-object file descriptor or a sync file (through IAmdSyncObjects); any other
// `what` EINVAL.
//
// The jobs leave through AmdCoreCsJobs: the ring the scheduler drives (ISchedulerRing, the device bring-up's) calls prepare() to get
// a VMID and the pieces of the frame (or a fence to wait for), emitted() once it is on the ring, and finished() when the scheduler
// retires it.
//
// Locking: each file has a kernel::Mutex held for a whole CS (also across the wait for the 32nd older submission) and for WAIT_*
// lookups; context lookups happen before it is taken and are checked against the file's free count under it, so a context freed in
// between makes the call look again. The job store has its own lock. Order: file, then GEM file / BO lists / VMID managers / sync
// objects; never the other way round.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBoList.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreCtx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmid.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::amd_core {

namespace cs {
inline constexpr uint32_t kGangSize = 4;                 // AMDGPU_CS_GANG_SIZE
inline constexpr uint32_t kRememberedFences = 32;        // per entity (the sched_jobs module default)
inline constexpr uint32_t kGfxSdmaIbMaxDwords = 0xFFFFF;
inline constexpr uint32_t kMultimediaIbMaxDwords = 0x7FFFF0;
inline constexpr uint32_t kHwPriorities = 3;
inline constexpr int kEhwpoison = -133, kEcanceled = -125, kEbusy = -16;
// The preamble status of a job (10.4 step 3): a preamble IB is present, and it is the first one the context submitted.
inline constexpr uint32_t kPreamblePresent = 1, kPreamblePresentFirst = 2;
}  // namespace cs

// cs_entities_per_ip() and cs_max_ibs() are in AmdCoreUapi.hpp (INFO reports them too).
// The largest IB of an IP type in dwords.
uint32_t cs_ib_max_dwords(uint32_t hw_ip);
// The hardware priority level a context priority selects for an IP type (before falling back to 0 when the device has no rings there).
uint32_t cs_hw_priority(uint32_t hw_ip, int32_t ctx_priority);

// One ring of the device as CS sees it.
struct AmdCsRing {
  AmdCoreScheduler* scheduler = nullptr;
  uint32_t id = 0;                  // unique on the device
  uint32_t hub = 0;                 // the VM hub its VMIDs come from (an index of IAmdCsDevice::vmids())
  bool no_user_fence = false;       // multimedia rings
  bool no_user_submission = false;  // kernel queues closed to user submissions
};

class IAmdCsDevice {
 public:
  // The rings of an IP type at a hardware priority level (0 default).
  virtual ArrayView<const AmdCsRing> rings(uint32_t hw_ip, uint32_t hw_priority) = 0;
  virtual AmdCoreVmidManager* vmids(uint32_t hub) = 0;
  virtual bool accel_working() = 0;
  virtual bool ras_fatal() = 0;               // a RAS interrupt stopped the device
  virtual bool sriov_vf() = 0;
  virtual bool ce_submissions_allowed() = 0;  // the debug option that lets the constant engine through
  virtual bool concurrent_flush() = 0;
  [[nodiscard]] virtual int runtime_resume() = 0;
  virtual void runtime_put() = 0;
  virtual driver::ITimeSource& time() = 0;

 protected:
  constexpr IAmdCsDevice() = default;
  ~IAmdCsDevice() = default;
};

// The calling process and the file's VM as CS needs them.
class IAmdCsFilePlatform {
 public:
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  // The VM: a non-zero value naming it, its PASID, its generation (IAmdCtxFile::vm_generation), and whether the CPU writes its tables.
  virtual uint64_t vm_owner() = 0;
  virtual uint32_t pasid() = 0;
  virtual uint64_t vm_generation() = 0;
  virtual bool vm_cpu_updates() = 0;
  // The GPU address of a user-fence page through the GART (bound on demand). 0 or a negative errno.
  [[nodiscard]] virtual int gart_address(AmdCoreGemObject& object, uint64_t* address) = 0;
  // The system's sync objects of this file, or null (every handle unknown).
  virtual IAmdSyncObjects* sync_objects() = 0;
  // FENCE_TO_HANDLE: a new sync object holding `fence` as a handle of this file or as a file descriptor, or a sync file's
  // descriptor. 0 or a negative errno (no sync-object layer: kEnodev).
  [[nodiscard]] virtual int export_fence(uint32_t what, const AmdFenceRef& fence, uint32_t* handle) = 0;

 protected:
  constexpr IAmdCsFilePlatform() = default;
  ~IAmdCsFilePlatform() = default;
};

struct AmdCsIb {
  uint64_t va = 0;
  uint32_t dwords = 0;
  uint32_t flags = 0;   // AMDGPU_IB_FLAG_*
};

// One job of a submission (one per gang member).
struct AmdCsJob {
  explicit AmdCsJob(allocators::IAllocator& allocator) : ibs(allocator) {}
  AmdCsJob(const AmdCsJob&) = delete;
  AmdCsJob& operator=(const AmdCsJob&) = delete;
  List<AmdCsIb> ibs;
  uint32_t hw_ip = 0;
  uint32_t ring = 0;                 // AmdCsRing::id
  uint32_t hub = 0;
  AmdFenceRef finished, scheduled;
  SharedPointer<AmdCoreBoList> bo_list;   // keeps the buffers alive until the job leaves
  AmdGemRef user_fence_bo;
  uint64_t user_fence_address = 0;   // 0: none
  uint64_t user_fence_sequence = 0;
  uint32_t preamble_status = 0;
  bool shadow = false, init_shadow = false;
  uint64_t shadow_va = 0, csa_va = 0, gds_va = 0;
  bool pipeline_sync = false;        // a dependency ran on the same ring
  bool leader = true;
  VmidRequest vm;
  bool emitted = false;
  VmidGrant grant;
  bool has_grant = false;
};

// The frame's pieces for one job (10.4), ready for the ring's generation-specific emission.
struct AmdCsEmission {
  explicit AmdCsEmission(allocators::IAllocator& allocator) : ibs(allocator), secure(allocator) {}
  uint32_t vmid = 0;
  VmidFlushPlan vm;
  uint64_t pd_address = 0;
  uint32_t pasid = 0;
  VmidResources resources;
  bool pipeline_sync = false;
  bool memory_sync = false;           // an IB asked for EMIT_MEM_SYNC
  bool reset_gds_max_wave = false;    // compute: an IB asked for RESET_GDS_MAX_WAVE_ID
  bool fence_writeback_only = false;  // the first IB asked for TC_WB_NOT_INVALIDATE
  uint32_t preamble_status = 0;
  bool shadow = false, init_shadow = false;
  uint64_t shadow_va = 0, csa_va = 0, gds_va = 0;
  List<JobIb> ibs;
  List<bool> secure;                  // per IB: inside a TMZ frame
  bool user_fence = false;
  uint64_t user_fence_address = 0, user_fence_value = 0;
};

// The device's jobs between CS and the rings.
class AmdCoreCsJobs {
 public:
  explicit AmdCoreCsJobs(allocators::IAllocator& allocator) : allocator_(allocator), jobs_(allocator) {}
  ~AmdCoreCsJobs();
  AmdCoreCsJobs(const AmdCoreCsJobs&) = delete;
  AmdCoreCsJobs& operator=(const AmdCoreCsJobs&) = delete;

  // A new job with its two fences (null when memory ran out). Its cookie (the scheduler's job value) is cookie_of().
  AmdCsJob* create();
  static uint64_t cookie_of(const AmdCsJob* job);
  // A job that never reached a scheduler: its fences signal with `error` and it goes.
  void abandon(AmdCsJob* job, int error);

  // --- the ring (from ISchedulerRing::emit, before writing the frame): a VMID for the job and the frame's pieces. 0 with `out`
  // filled, 0 with `wait` set (no VMID yet: report no room and try again once it signalled), kEnomem, or kEinval for an unknown
  // cookie or a job without its VMID manager. `compute`: the ring is a compute ring (MEC IB layout); `gpu_reset_counter`: the
  // device's now.
  [[nodiscard]] int prepare(uint64_t cookie, AmdCoreVmidManager& vmids, VmidRingWait& ring_wait, bool compute, uint32_t gpu_reset_counter,
                            const AmdCoreVmidManager::RingAbilities& abilities, AmdCsEmission* out, AmdFenceRef* wait);
  // The frame is on the ring; `vm_fence` is the fence written after its VM part (null when prepare() said none was needed).
  void emitted(uint64_t cookie, AmdCoreVmidManager& vmids, const AmdFenceRef& vm_fence, uint32_t gpu_reset_counter);
  // ISchedulerRing::finished(): the job's fences signal with `error` and its buffers are let go.
  void finished(uint64_t cookie, int error);
  uint32_t count() const;

 private:
  AmdCsJob* find_locked(uint64_t cookie);
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  Hive<AmdCsJob> jobs_;
};

// One render-node file's submissions. Built with its contexts (which it serves as their IAmdCtxFile: the manager may be constructed
// after this object, with it as its file), BO lists and GEM file. The GEM file must outlive it: its destructor waits until every job
// of the file (which holds the file's buffers) has finished.
class AmdCoreCsFile final : public IAmdCtxFile {
 public:
  AmdCoreCsFile(allocators::IAllocator& allocator, IAmdCsDevice& device, IAmdCsFilePlatform& platform, AmdCoreCsJobs& jobs,
                AmdCoreCtxManager& contexts, AmdCoreBoListManager& lists, AmdCoreGemFile& gem);
  ~AmdCoreCsFile();   // every entity is destroyed (the contexts are freed first by their manager)
  AmdCoreCsFile(const AmdCoreCsFile&) = delete;
  AmdCoreCsFile& operator=(const AmdCoreCsFile&) = delete;

  // The ioctls on the kernel's copy of their argument. 0 or a negative errno.
  [[nodiscard]] int cs(ByteView args);
  [[nodiscard]] int wait_cs(ByteView args);
  [[nodiscard]] int wait_fences(ByteView args);
  [[nodiscard]] int fence_to_handle(ByteView args);

  // IAmdCtxFile.
  uint64_t vm_generation() override;
  void priority_changed(uint32_t ctx_id, SchedPriority priority) override;
  void context_freed(uint32_t ctx_id, SchedContext& context) override;

  // For tests: the entities made, and a context's next sequence number on an entity (0 when it has none).
  uint32_t entity_count() const;
  uint64_t next_sequence(uint32_t ctx_id, uint32_t hw_ip, uint32_t ring) const;

  // How long an entity's queued jobs may take to reach the ring when its context is freed.
  static constexpr uint64_t kEntityDrainUs = 1000000;

 private:
  struct Entity {
    uint32_t ctx_id = 0;
    uint32_t hw_ip = 0, slot = 0;
    const AmdCsRing* ring = nullptr;  // (points into the device's ring table, which outlives the file)
    uint32_t level = 0;               // the hardware priority level its rings come from
    AmdCoreScheduler::Entity* entity = nullptr;
    uint64_t sequence = 1;
    AmdFenceRef fences[cs::kRememberedFences];
    AmdFenceRef scheduled[cs::kRememberedFences];
    AmdFenceRef last;                 // the last job pushed to it
  };
  struct CtxState {
    uint32_t ctx_id = 0;
    bool preamble_presented = false;
  };
  struct Resolved;   // the contexts a call names, looked up before the lock
  struct Parser;

  // `submitting`: the IB chunk of a submission (an idle entity may move to a less busy ring); false for a dependency's lookup.
  [[nodiscard]] int get_entity_locked(uint32_t ctx_id, SchedContext* context, int32_t priority, uint32_t hw_ip, uint32_t instance,
                                      uint32_t slot, bool submitting, Entity** out);
  const AmdCsRing* least_busy(uint32_t hw_ip, uint32_t level) const;
  [[nodiscard]] int get_fence_locked(Entity& entity, uint64_t seq, bool scheduled, AmdFenceRef* out) const;
  Entity* find_entity_locked(uint32_t ctx_id, uint32_t hw_ip, uint32_t slot);
  const Entity* find_entity_locked(uint32_t ctx_id, uint32_t hw_ip, uint32_t slot) const;
  CtxState* ctx_state_locked(uint32_t ctx_id);
  [[nodiscard]] int lookup_fence(uint32_t ctx_id, uint32_t hw_ip, uint32_t instance, uint32_t ring, uint64_t seq, AmdFenceRef* out);
  [[nodiscard]] int cs_locked(ByteView args, Parser& p);
  [[nodiscard]] int pass1(Parser& p);
  [[nodiscard]] int pass2(Parser& p);
  [[nodiscard]] int buffers(Parser& p, uint32_t bo_list_handle);
  [[nodiscard]] int submit(Parser& p, ByteView args);

  allocators::IAllocator& allocator_;
  IAmdCsDevice& device_;
  IAmdCsFilePlatform& platform_;
  AmdCoreCsJobs& jobs_;
  AmdCoreCtxManager& contexts_;
  AmdCoreBoListManager& lists_;
  AmdCoreGemFile& gem_;
  mutable kernel::Mutex lock_;
  Hive<Entity> entities_;
  Hive<CtxState> ctx_states_;
  List<AmdFenceRef> outstanding_;   // the last jobs of freed contexts' entities that had not finished
  uint64_t frees_ = 0;   // context_freed() calls: a lookup made before the lock is stale when it changed
};

}  // namespace hardware::amd_core
