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

// User-mode queues end to end (docs/Hardware/AMD/AmdgpuCore.md 10.11, 9.10): DRM_AMDGPU_USERQ CREATE and FREE, the kernel fences of
// USERQ_SIGNAL (AmdCoreFences that carry their fence slot and value, so that USERQ_WAIT can hand them to another queue as
// (slot address, value) pairs), the slots a waiting queue holds, the end-of-pipe interrupt that signals the fences, and the hang
// watchdog. The ioctls' argument handling (sync objects, buffer reservations) is AmdCoreUserqSync's. The checks of the request are AmdCoreUserQueue's; this file joins them with the pieces the queue needs:
//
//   CREATE: request checks (EINVAL, EACCES) -> the IP must have user queues (an MQD size; EINVAL) -> a 64-bit fence slot from the seq64
//   area (ENOSPC) -> the ring, read- and write-pointer ranges inside the process VM (EINVAL) -> the doorbell buffer pinned and the
//   doorbell inside it (EINVAL) -> the per-IP MQD input copied (EFAULT) and checked (EINVAL), the per-IP areas inside the VM (EINVAL)
//   -> the MQD buffer in GTT, the process context (once per process) and the queue's gang context (ENOMEM) -> the MQD written by the
//   GFX family unit -> the write-pointer page bound into GART -> the doorbell registered for the interrupt -> the firmware's context
//   indices when the MES keeps the contexts itself -> ADD_QUEUE -> a queue ID from 1 to 512 (EBUSY). Each failure undoes every step
//   before it, in reverse.
//   FREE: the queue ID (ENOENT) -> wait for the last fence (bounded by the queue's job time-out) -> doorbell unregistered -> REMOVE_QUEUE
//   (a failure is returned and asks for a reset) -> the remaining kernel fences failed (ECANCELED) -> the slots it held for its waits,
//   MQD, gang context, write-pointer mapping, context index and doorbell pin released, and its own fence slot let go (the seq64 slot
//   returns to the area once its last fence and the last queue told to poll it are gone too).
//
// The memory, the user copies, the GEM lookups, the MQD layout (the GFX family units: Navi3x.md, Navi4x.md) and the MES itself come in
// through IUserqPlatform and IUserqMes; AmdCoreMesUserq is the IUserqMes of AmdCoreMes.
//
// Locking: a process's manager serializes its ioctls with its own mutex. The device-wide AmdCoreUserqDevice holds the doorbell table
// (lock-free lookups for the interrupt handler) and a registry, under its mutex, that the interrupt's thread half and the watchdog use
// to reach a queue; a queue leaves the registry before its memory is released. Lock order: manager, then device, then queue.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMes.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSeq64.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUserQueue.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace userq {
inline constexpr uint32_t kMaxQueues = 512;               // queue IDs 1 to 512 per process (AMDGPU_MAX_USERQ_COUNT)
inline constexpr uint64_t kContextBytes = 4096;           // process context, gang context (one page each)
inline constexpr int kEbusy = -16, kEnomem = -12, kEio = -5, kEtimedout = -110, kEopnotsupp = -95, kEnodev = -19, kEcanceled = -125;
}  // namespace userq

// A kernel buffer the queue owns (GTT, zeroed): the CPU's view, its GPU (GART) address and the platform's handle for freeing it.
struct UserqBuffer {
  ByteView cpu;
  uint64_t gpu_address = 0;
  uint64_t handle = 0;
};

// What the GFX family unit needs to write a user queue's MQD (amdgpu_mqd_prop for user queues).
struct UserqMqdProperties {
  uint32_t ip_type = 0;
  uint64_t queue_va = 0, queue_bytes = 0;   // the ring (hqd base)
  uint64_t rptr_va = 0, wptr_va = 0;
  uint64_t mqd_gpu_address = 0;
  uint32_t doorbell_index = 0;              // 32-bit doorbell slot on the BAR
  uint64_t fence_address = 0;               // the seq64 slot's GART address
  uint64_t eop_va = 0;                      // compute
  uint64_t shadow_va = 0, csa_va = 0;       // GFX (both), SDMA (csa_va)
  uint32_t priority = 0;                    // flags bits 1:0
  bool secure = false;                      // flags SECURE (TMZ)
};

// The process and device services a user queue needs.
class IUserqPlatform {
 public:
  // The process VM for the address checks.
  virtual IUserqAddressSpace& address_space() = 0;
  // The GFX shadow-info query (GFX shadow and CSA sizes).
  virtual UserqGfxShadowInfo gfx_shadow_info() = 0;
  // The hardware MQD size of `ip_type` (0: the IP has no user queues on this device, or the firmware does not support them).
  virtual uint32_t mqd_bytes(uint32_t ip_type) = 0;
  // Copies user memory at `address` into `out` (false: the copy faulted).
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  // USERQ_SIGNAL: the queue's write pointer, the little-endian 64-bit word at `wptr_va` (VA hole folded) read through the kernel
  // mapping of the buffer the process VM maps there. 0, kEinval when no buffer is mapped at that address, or the mapping's error.
  [[nodiscard]] virtual int read_wptr(uint64_t wptr_va, uint64_t* value) = 0;
  // Looks the GEM handle up and pins it; false (EINVAL) when there is no such handle or the buffer's preferred domain is not
  // DOORBELL. `bytes` its size, `first_slot` its first 32-bit doorbell slot on the BAR.
  [[nodiscard]] virtual bool pin_doorbell(uint32_t handle, uint64_t* bytes, uint32_t* first_slot) = 0;
  virtual void unpin_doorbell(uint32_t handle) = 0;
  // A zeroed GTT buffer of `bytes` for the kernel (false: no memory).
  [[nodiscard]] virtual bool allocate_gtt(uint64_t bytes, UserqBuffer* out) = 0;
  virtual void free_gtt(const UserqBuffer& buffer) = 0;
  // The write-pointer page: the buffer mapped at `wptr_va` (VA hole folded) must exist and be at most one page (EINVAL otherwise);
  // it is bound into GART. `mc_address` gets the GART address of `wptr_va` itself; `handle` names the binding for unmap_wptr().
  [[nodiscard]] virtual int map_wptr(uint64_t wptr_va, uint64_t* mc_address, uint64_t* handle) = 0;
  virtual void unmap_wptr(uint64_t handle) = 0;
  // Writes the MQD of a user queue (the GFX family unit). 0 or a negative errno.
  [[nodiscard]] virtual int build_mqd(const UserqMqdProperties& properties, ByteView mqd) = 0;
  // A queue could not be removed: the MES is unresponsive; the device reset (15) is scheduled.
  virtual void request_reset() = 0;

 protected:
  constexpr IUserqPlatform() = default;
  ~IUserqPlatform() = default;
};

// ADD_QUEUE / REMOVE_QUEUE (10.9).
class IUserqMes {
 public:
  // `queue` is complete except its gang priority, which comes from the user-queue flags (`userq_flags`, 10.11). 0 or a negative errno.
  [[nodiscard]] virtual int add_queue(MesUserQueue& queue, uint32_t userq_flags) = 0;
  [[nodiscard]] virtual int remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, MesQueueType type, bool context_indices,
                                         uint32_t gang_index) = 0;
  // Whether the firmware keeps the contexts itself (context array indices instead of addresses).
  virtual bool context_indices() const = 0;

 protected:
  constexpr IUserqMes() = default;
  ~IUserqMes() = default;
};

// The MES status as the errno the ioctl returns.
int userq_errno_of(MesStatus status);

// IUserqMes over AmdCoreMes.
class AmdCoreMesUserq final : public IUserqMes {
 public:
  AmdCoreMesUserq(AmdCoreMes& mes, bool context_indices) : mes_(mes), context_indices_(context_indices) {}
  [[nodiscard]] int add_queue(MesUserQueue& queue, uint32_t userq_flags) override;
  [[nodiscard]] int remove_queue(uint32_t doorbell_offset, uint64_t gang_context_address, MesQueueType type, bool context_indices,
                                 uint32_t gang_index) override;
  bool context_indices() const override { return context_indices_; }

 private:
  AmdCoreMes& mes_;
  bool context_indices_;
};

// The MES context indices (10.9) when the firmware keeps the contexts: 128 process and 512 gang indices for the device.
class AmdCoreMesContextIndices {
 public:
  [[nodiscard]] Optional<uint32_t> allocate_process();
  [[nodiscard]] Optional<uint32_t> allocate_gang();
  void free_process(uint32_t index);
  void free_gang(uint32_t index);
  uint32_t used_processes() const;
  uint32_t used_gangs() const;

 private:
  static Optional<uint32_t> take(uint64_t* words, uint32_t count);
  static void give(uint64_t* words, uint32_t count, uint32_t index);
  uint64_t processes_[kMesMaxProcessIndices / 64] = {};
  uint64_t gangs_[kMesMaxGangIndices / 64] = {};
};

class AmdCoreUserqManager;

// One user queue (owned by its process's manager).
class AmdCoreUserqQueue {
 public:
  AmdCoreUserqQueue(allocators::IAllocator& allocator, uint64_t timeout_us) : pending_(allocator), held_(allocator), watchdog_(timeout_us) {}
  AmdCoreUserqQueue(const AmdCoreUserqQueue&) = delete;
  AmdCoreUserqQueue& operator=(const AmdCoreUserqQueue&) = delete;

  uint32_t id() const { return id_; }
  uint32_t ip_type() const { return ip_type_; }
  uint32_t doorbell_index() const { return doorbell_index_; }
  uint32_t global_id() const { return global_id_; }
  const AmdCoreSeq64::Slot& fence_slot() const { return slot_; }
  const AmdUserqSlotRef& fence_slot_ref() const { return slot_ref_; }
  uint64_t mqd_gpu_address() const { return mqd_.gpu_address; }
  uint64_t gang_context_address() const { return gang_.gpu_address; }
  uint64_t wptr_mc_address() const { return wptr_mc_; }
  const AmdCoreUserqFences& watchdog() const { return watchdog_; }

 private:
  friend class AmdCoreUserqManager;
  friend class AmdCoreUserqDevice;
  struct Pending {
    AmdFenceRef fence;
    uint64_t target = 0;   // the write pointer it waits for
  };
  // A slot of another queue (or this one) that USERQ_WAIT told this queue to poll. Kept until a fence of this queue that was created
  // after the wait has signalled (the queue is then past its wait packets), or until the queue is freed.
  struct Held {
    AmdUserqSlotRef slot;
    uint64_t until = 0;     // the write pointer of that fence
    bool covered = false;   // a USERQ_SIGNAL came after the wait (`until` is set)
  };

  uint32_t id_ = 0, global_id_ = 0, ip_type_ = 0, flags_ = 0;
  uint32_t doorbell_handle_ = 0, doorbell_index_ = 0;
  uint64_t queue_va_ = 0, queue_bytes_ = 0, rptr_va_ = 0, wptr_va_ = 0;
  UserqMqdInput mqd_input_;
  AmdCoreSeq64::Slot slot_;
  AmdUserqSlotRef slot_ref_;   // the slot, shared with the queue's fences and its waiters
  UserqBuffer mqd_, gang_;
  uint64_t wptr_mc_ = 0, wptr_handle_ = 0;
  uint32_t gang_index_ = 0;
  // What create() reached (release_locked() undoes exactly these).
  bool pinned_ = false, has_mqd_ = false, has_gang_ = false, has_wptr_ = false, registered_ = false;
  bool has_gang_index_ = false, added_ = false;
  // The ADD_QUEUE request, kept to map the queue again after a suspension (an eviction of the process's memory).
  MesUserQueue add_;
  uint32_t add_flags_ = 0;
  bool suspended_ = false;   // taken off the MES by suspend() (or created while suspended), added again by resume()

  // The kernel fences (USERQ_SIGNAL), the held slots and the watchdog, under lock_.
  kernel::Mutex lock_;
  List<Pending> pending_;
  List<Held> held_;
  AmdFenceRef last_fence_;
  uint64_t pending_head_ = 0;   // entries before it are signalled
  uint64_t last_slot_ = 0;      // the slot value last read
  AmdCoreUserqFences watchdog_;
  AmdCoreUserqManager* owner_ = nullptr;
};

// Device-wide: the seq64 area, the doorbell table, the MES context indices and the registry the interrupt path uses.
class AmdCoreUserqDevice {
 public:
  // `seq64` must outlive every user-queue fence (they keep their slot, which goes back to the area when the last one is gone).
  AmdCoreUserqDevice(allocators::IAllocator& allocator, AmdCoreSeq64& seq64, driver::ITimeSource& time)
      : seq64_(seq64), time_(time), registry_(allocator) {}
  AmdCoreUserqDevice(const AmdCoreUserqDevice&) = delete;
  AmdCoreUserqDevice& operator=(const AmdCoreUserqDevice&) = delete;

  AmdCoreSeq64& seq64() { return seq64_; }
  AmdCoreUserqTable& doorbells() { return doorbells_; }
  AmdCoreMesContextIndices& context_indices() { return indices_; }
  driver::ITimeSource& time() { return time_; }

  // The end-of-pipe interrupt of a user queue, thread half (src_data0 = the doorbell offset, 10.11): the queue's fences up to its slot
  // are signalled and the watchdog restarted or stopped. Returns the fences signalled (0 for an unknown doorbell).
  uint32_t on_end_of_pipe(uint32_t doorbell);
  // The watchdog: the global IDs of queues whose fences made no progress within their time-out (up to out.size()); the caller starts
  // the reset of 15 (a hung user queue goes to the full reset).
  uint32_t expired(ArrayView<uint32_t> out);
  // A reset interrupt that names a queue's doorbell: arms its watchdog. False for an unknown doorbell.
  bool on_reset_interrupt(uint32_t doorbell);
  uint32_t registered() const;

 private:
  friend class AmdCoreUserqManager;
  // Registers the queue's doorbell: 0, kEbusy (the doorbell is another queue's), kEnospc or kEnomem.
  [[nodiscard]] int add(AmdCoreUserqQueue& queue);
  void remove(AmdCoreUserqQueue& queue);
  // A fence context for a new queue's fences.
  uint64_t new_context() { return __atomic_fetch_add(&next_context_, 1, __ATOMIC_RELAXED); }

  AmdCoreSeq64& seq64_;
  driver::ITimeSource& time_;
  AmdCoreUserqTable doorbells_;
  AmdCoreMesContextIndices indices_;
  mutable kernel::Mutex lock_;
  Dictionary<uint32_t, AmdCoreUserqQueue*> registry_;
  uint32_t next_global_ = 1;
  uint64_t next_context_ = 1;   // fence contexts (atomic)
};

// The per-queue values of a process (its VM) that ADD_QUEUE needs.
struct UserqProcess {
  uint32_t pasid = 0;
  uint64_t page_table_base = 0;   // the root PDE (amdgpu_gmc_pd_addr)
  uint64_t va_end_pages = 0;      // max_pfn - 1
};

// The user queues of one process (one render-node file).
class AmdCoreUserqManager {
 public:
  struct Config {
    bool tmz = false;               // the device supports TMZ (SECURE on SDMA)
    uint64_t timeouts_us[3] = {2'000'000, 2'000'000, 2'000'000};   // GFX, compute, SDMA job time-outs (10.6); 0: none
  };
  AmdCoreUserqManager(allocators::IAllocator& allocator, AmdCoreUserqDevice& device, IUserqPlatform& platform, IUserqMes& mes,
                      const UserqProcess& process, const Config& config);
  // Frees every queue still there (the file is closed).
  ~AmdCoreUserqManager();
  AmdCoreUserqManager(const AmdCoreUserqManager&) = delete;
  AmdCoreUserqManager& operator=(const AmdCoreUserqManager&) = delete;

  // DRM_AMDGPU_USERQ: `in` decoded from the caller's bytes; `privileged` CAP_SYS_NICE or the DRM master. CREATE fills `queue_id`.
  [[nodiscard]] int ioctl(const UserqIn& in, bool privileged, uint32_t* queue_id);
  [[nodiscard]] int create(const UserqIn& in, bool privileged, uint32_t* queue_id);
  [[nodiscard]] int free(uint32_t queue_id);

  // USERQ_SIGNAL's fence: the queue's current write pointer (read through the buffer mapped at its write-pointer address) becomes the
  // value of a new user-queue fence, which signals when the queue's fence slot reaches it (failed with ECANCELED when the queue is
  // freed first). The slots the queue held for earlier waits are let go once this fence has signalled. ENOENT for an unknown queue,
  // read_wptr()'s error, ENOMEM.
  [[nodiscard]] int signal(uint32_t queue_id, AmdFenceRef* fence, uint64_t* target);
  // Whether the queue exists.
  bool exists(uint32_t queue_id);
  // USERQ_WAIT: queue `queue_id` will poll `slots` (the slots of the user-queue fences it was given), which it keeps until a later
  // fence of its own has signalled or it is freed. EINVAL for an unknown queue (USERQ_WAIT's errno), ENOMEM.
  [[nodiscard]] int hold(uint32_t queue_id, ArrayView<const AmdUserqSlotRef> slots);
  // The slots a queue holds (0 for an unknown ID).
  uint32_t held(uint32_t queue_id);
  // The queue's newest fence (null for an unknown ID or before its first USERQ_SIGNAL).
  AmdFenceRef last_fence(uint32_t queue_id);
  const AmdCoreUserqQueue* queue(uint32_t queue_id);
  uint32_t count() const;
  // The queues are taken off the hardware while the process's memory moves (the reference's eviction fence): suspend() removes every
  // mapped queue from the MES (a queue created meanwhile is not added), resume() adds them again. Suspensions nest. suspend() fails
  // with the MES's error after putting back the queues it had removed (and the failing queue's removal asks for a reset); a queue
  // that cannot be added again asks for a reset and stays off.
  [[nodiscard]] int suspend();
  void resume();
  bool suspended() const;
  bool has_process_context() const { return process_ctx_.gpu_address != 0; }
  uint64_t process_context_address() const { return process_ctx_.gpu_address; }

 private:
  friend class AmdCoreUserqDevice;
  AmdCoreUserqQueue* find_locked(uint32_t queue_id);
  [[nodiscard]] Optional<uint32_t> allocate_id_locked();
  // The teardown of a created queue (or of the steps a failed create reached).
  void release_locked(AmdCoreUserqQueue& queue);
  int remove_locked(AmdCoreUserqQueue& queue);
  void wait_last_fence(AmdCoreUserqQueue& queue);
  // Signals the fences the slot has reached. The watchdog restarts on the end-of-pipe interrupt (`interrupt`) and, from the other
  // callers (signal, the watchdog's own check, FREE's wait), only when the slot has moved since it was last read.
  static uint32_t process_fences_locked(AmdCoreUserqQueue& queue, uint64_t slot_value, uint64_t now_us, bool interrupt);
  // Gives up the held slots whose covering fence has signalled (`slot_value` reached its `until`).
  static void release_held_locked(AmdCoreUserqQueue& queue, uint64_t slot_value);
  static void fail_fences_locked(AmdCoreUserqQueue& queue);
  uint64_t timeout_for(uint32_t ip_type) const;

  allocators::IAllocator& allocator_;
  AmdCoreUserqDevice& device_;
  IUserqPlatform& platform_;
  IUserqMes& mes_;
  UserqProcess process_;
  Config config_;
  mutable kernel::Mutex lock_;
  Hive<AmdCoreUserqQueue> queues_;
  uint32_t suspends_ = 0;   // under lock_
  UserqBuffer process_ctx_;
  uint32_t process_index_ = 0;
  bool has_process_index_ = false;
};

}  // namespace hardware::amd_core
