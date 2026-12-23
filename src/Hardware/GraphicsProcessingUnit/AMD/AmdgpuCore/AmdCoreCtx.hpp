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

// Submission contexts of one render-node file (docs/Hardware/AMD/AmdgpuCore.md 17.1 CTX, SCHED and PROC_OPTIONS; 15.4 for the
// reset and VRAM-lost counters; AmdgpuCore.Uapi.md `drm_amdgpu_ctx`, `drm_amdgpu_sched`, `drm_amdgpu_proc_options`).
//
// CTX: a priority that is not one of the five (UNSET included) is taken as NORMAL, for old callers that left garbage there. Every op
// but SET_STABLE_PSTATE refuses non-zero flags (EINVAL). ALLOC_CTX: a priority above NORMAL needs CAP_SYS_NICE or the DRM master
// (EACCES); the new context records the device's reset counter and the file's VM generation (the VRAM-lost counter in the upper 32
// bits) and gets the lowest free ID from 1; out.alloc.ctx_id is written whatever happened (the caller's ctx_id on failure).
// FREE_CTX: EINVAL for an unknown ID; the context's scheduler entities are torn down first, and a stable power state it set is put
// back. QUERY_STATE: hangs and flags 0, reset_status NO_RESET or UNKNOWN_RESET by whether the device reset since the last query.
// QUERY_STATE2: flags RESET (the device reset since the context was made), VRAMLOST (the VM generation changed), GUILTY (a job of the
// context hung), RESET_IN_PROGRESS, and with RAS the CE and UE flags when the counts changed since the last query. GET_STABLE_PSTATE
// returns the device's level for any valid context. SET_STABLE_PSTATE takes the level from flags (bits above 0xF or a level above
// PEAK: EINVAL), wakes the device, and is EBUSY while another context holds the device's power state; the first context to change it
// becomes its holder and keeps the level it found, to put back when it ends.
//
// SCHED (DRM master only: EACCES otherwise): the op first (EINVAL), then the priority (one of the five, UNSET not allowed: EINVAL),
// then the target file by descriptor (EINVAL when it is not a render-node file of this driver) and for a context override the
// context (EINVAL). The override replaces the creation priority of every context of the file, or of the one context, and the context's
// entities move to the run queue of the new priority.
//
// PROC_OPTIONS: op KFD_SIGBUS_DELAY sets the calling process's delay before a compute memory fault raises SIGBUS (0 at once,
// 0xFFFFFFFF never); any other op is EINVAL.
//
// Locking: each file's contexts have one kernel::Mutex, the device's power-state holder another (taken inside the first, never the
// other way round). The interfaces are called with them held and must not call back into these objects.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// One of AMDGPU_CTX_PRIORITY_VERY_LOW, LOW, NORMAL, HIGH, VERY_HIGH (UNSET is not).
bool ctx_priority_is_valid(int32_t priority);

// The device as the contexts see it.
class IAmdCtxDevice {
 public:
  virtual uint32_t gpu_reset_counter() = 0;
  virtual bool in_reset() = 0;
  // With RAS on: the cached corrected and uncorrected error counts (refreshed later by the device); false without RAS.
  [[nodiscard]] virtual bool ras_counts(int32_t* ce, int32_t* ue) = 0;
  // The DPM's forced performance level as AMDGPU_CTX_STABLE_PSTATE_* (NONE for every other level).
  virtual uint32_t stable_pstate() = 0;
  // Forces the level (NONE: back to automatic). 0 or a negative errno.
  [[nodiscard]] virtual int force_stable_pstate(uint32_t pstate) = 0;
  // Runtime power management around SET_STABLE_PSTATE: 0 or a negative errno; runtime_put() only after a success.
  [[nodiscard]] virtual int runtime_resume() = 0;
  virtual void runtime_put() = 0;

 protected:
  constexpr IAmdCtxDevice() = default;
  ~IAmdCtxDevice() = default;
};

// The device's stable power-state holder (one per device, shared by every file).
class AmdCoreStablePstate {
 public:
  explicit AmdCoreStablePstate(IAmdCtxDevice& device) : device_(device) {}
  AmdCoreStablePstate(const AmdCoreStablePstate&) = delete;
  AmdCoreStablePstate& operator=(const AmdCoreStablePstate&) = delete;

  IAmdCtxDevice& device() { return device_; }
  // A value naming one context on the device (never 0).
  uint64_t new_key();
  // SET_STABLE_PSTATE for the context `key`: EINVAL for a level above PEAK, EBUSY when another context holds the device, 0 when the
  // level is already set; otherwise forces it, and the first time the context takes the device stores the level it found in `saved`.
  [[nodiscard]] int set(uint64_t key, uint32_t pstate, uint32_t* saved);
  // The end of the context: if it holds the device, its saved level is put back and the device released.
  void release(uint64_t key, uint32_t saved);
  [[nodiscard]] Optional<uint64_t> holder() const;

 private:
  [[nodiscard]] int set_locked(uint64_t key, uint32_t pstate, uint32_t* saved);
  IAmdCtxDevice& device_;
  mutable kernel::Mutex lock_;
  uint64_t holder_ = 0;
  uint64_t next_key_ = 1;
};

// The file's VM and the scheduler entities of its contexts.
class IAmdCtxFile {
 public:
  // amdgpu_vm_generation: the VRAM-lost counter << 32 plus the VM's page-table generation (one more when the VM's page-table updates
  // failed and are redone on the next submission).
  virtual uint64_t vm_generation() = 0;
  // The context's effective priority changed (SCHED): its entities move to that run queue.
  virtual void priority_changed(uint32_t ctx_id, SchedPriority priority) = 0;
  // The context is being freed: destroy every entity that uses `context` before returning.
  virtual void context_freed(uint32_t ctx_id, SchedContext& context) = 0;

 protected:
  constexpr IAmdCtxFile() = default;
  ~IAmdCtxFile() = default;
};

struct AmdCtxInfo {
  uint32_t id = 0;
  int32_t init_priority = 0;
  int32_t override_priority = 0;   // AMDGPU_CTX_PRIORITY_UNSET when there is none
  int32_t effective_priority = 0;
  uint32_t reset_counter = 0, reset_counter_query = 0;
  uint64_t generation = 0;
  uint32_t saved_pstate = 0;
};

class AmdCoreCtxManager {
 public:
  AmdCoreCtxManager(allocators::IAllocator& allocator, AmdCoreStablePstate& pstate, IAmdCtxFile& file);
  ~AmdCoreCtxManager();   // the file closes: every context is freed
  AmdCoreCtxManager(const AmdCoreCtxManager&) = delete;
  AmdCoreCtxManager& operator=(const AmdCoreCtxManager&) = delete;

  // CTX on the kernel's copy of union drm_amdgpu_ctx. `privileged`: CAP_SYS_NICE or the DRM master. 0 or a negative errno.
  [[nodiscard]] int ioctl_ctx(ByteView args, bool privileged);
  // SCHED's overrides on this file (its priority already checked).
  void override_all(int32_t priority);
  [[nodiscard]] int override_one(uint32_t ctx_id, int32_t priority);

  // The scheduler state of a context (for CS: valid until FREE_CTX of that ID); nullptr for an unknown ID.
  SchedContext* sched_context(uint32_t ctx_id);
  [[nodiscard]] Optional<AmdCtxInfo> info(uint32_t ctx_id) const;
  uint32_t count() const;

 private:
  struct Ctx {
    Ctx(uint32_t vram_lost) : sched(vram_lost, false) {}
    SchedContext sched;
    uint64_t key = 0;
    uint64_t generation = 0;
    uint32_t id = 0;
    int32_t init_priority = 0;
    int32_t override_priority = 0;
    uint32_t reset_counter = 0;
    uint32_t reset_counter_query = 0;
    int32_t ras_ce = 0, ras_ue = 0;
    uint32_t saved_pstate = 0;
  };
  Ctx* find(uint32_t id);
  const Ctx* find(uint32_t id) const;
  [[nodiscard]] Optional<uint32_t> free_id() const;
  void destroy(Ctx* ctx);
  void set_override(Ctx& ctx, int32_t priority);
  [[nodiscard]] int alloc(int32_t priority, bool privileged, uint32_t* id);

  AmdCoreStablePstate& pstate_;
  IAmdCtxFile& file_;
  mutable kernel::Mutex lock_;
  Hive<Ctx> contexts_;
  uint32_t free_hint_ = 1;   // no ID below it is free
};

// SCHED's lookup of the target file.
class IAmdCtxFiles {
 public:
  // The contexts of the render-node file behind `fd` of the caller; nullptr when it is not open or not this driver's.
  virtual AmdCoreCtxManager* file(uint32_t fd) = 0;

 protected:
  constexpr IAmdCtxFiles() = default;
  ~IAmdCtxFiles() = default;
};
// SCHED (union drm_amdgpu_sched). `master`: the caller is the DRM master.
[[nodiscard]] int amdgpu_ioctl_sched(ConstByteView args, IAmdCtxFiles& files, bool master);

class IAmdProcOptions {
 public:
  // Stores the delay on the caller's KFD process (no KFD process: nothing to do, 0); EINVAL when the caller has no address space.
  [[nodiscard]] virtual int set_kfd_sigbus_delay(uint32_t value) = 0;

 protected:
  constexpr IAmdProcOptions() = default;
  ~IAmdProcOptions() = default;
};
// PROC_OPTIONS (struct drm_amdgpu_proc_options).
[[nodiscard]] int amdgpu_ioctl_proc_options(ConstByteView args, IAmdProcOptions& options);

}  // namespace hardware::amd_core
