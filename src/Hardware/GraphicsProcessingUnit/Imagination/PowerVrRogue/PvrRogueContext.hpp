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

// Contexts and queues of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 10, "Contexts" and "Per-queue timeline"; section 17
// CREATE_CONTEXT / DESTROY_CONTEXT; section 15 hard-reset steps 4 and 8):
//
//   PvrRogueQueue     one queue: its client CCB, its 32-bit timeline word (a firmware object), its context-switch save area, the firmware common
//                     context inside the context object, and a driver::FenceTimeline whose numbers are the queue's sequence numbers (the firmware sees
//                     their low 32 bits). A job is complete when (s32)(timeline - seqno) >= 0.
//   PvrRogueContext   the context object (render: geometry + fragment; compute; transfer) with the static context-switch state from user space (the
//                     STATIC_RENDER_CONTEXT / STATIC_COMPUTE_CONTEXT stream), the priority (-512, 0, 512 to 0, 1, 2; high needs privilege) and the
//                     VM context it runs in (held by reference).
//
// Every firmware object is written by write_objects(), at creation and again after a hard reset (the device zeroes every firmware object and runs each
// initialiser again: the CCB offsets return to 0, the processed static state is written from the copy kept here). restart_after_reset() is step 8: the
// timeline word takes the last issued sequence number, and a context with jobs still pending is marked faulty (its later submissions fail).
//
// Destroying sends CLEANUP (FWCOMMONCONTEXT) for each common context, waited for 1 s; CLEANUP_BUSY means the firmware still uses it and the caller
// tries again later (cleanup() remembers the queues already cleaned).
//
// Locking: a queue's submissions are serialized by its mutex (lock()); the completion path (update_completed) reads the timeline word and signals
// the fence timeline without it. Creation, cleanup and release are the owner's, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCccb.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVmContext.hpp"

namespace hardware::pvr_rogue {

enum class ContextType : uint32_t { Render = 0, Compute = 1, TransferFrag = 2 };
enum class QueueKind : uint8_t { Geometry, Fragment, Compute, Transfer };
// Data masters (section 10).
inline constexpr uint32_t kDmGeom = 2, kDmFrag = 3, kDmCdm = 4;
inline constexpr uint32_t kMaxDeadlineMs = 30000;
inline constexpr int32_t kPriorityLow = -512, kPriorityNormal = 0, kPriorityHigh = 512;

// The size of a queue's context-switch save area on this core (section 10); 0 when a feature value it needs is missing.
uint32_t context_state_bytes(QueueKind kind, const PvrRogueDeviceInfo& info);
// The firmware priority of a uAPI priority (0 low, 1 medium, 2 high), or -1 for any other value.
int32_t firmware_priority(int32_t priority);

class PvrRogueQueue {
 public:
  PvrRogueQueue() = default;
  PvrRogueQueue(const PvrRogueQueue&) = delete;
  PvrRogueQueue& operator=(const PvrRogueQueue&) = delete;

  QueueKind kind() const { return kind_; }
  uint32_t dm() const;
  // The firmware address of the queue's common context (the context object + the queue's offset in it): KICK's context_fw_addr, CLEANUP's object.
  uint32_t common_context_fw_address() const { return common_fw_; }
  uint32_t timeline_fw_address() const { return timeline_.fw_address(); }
  uint32_t timeline_value() const;
  PvrRogueCccb& cccb() { return cccb_; }
  const PvrRogueFwObject& context_state() const { return save_area_; }
  driver::FenceTimeline& fences() { return fences_; }
  const driver::FenceTimeline& fences() const { return fences_; }

  // The submission lock of the queue (held while a job's sequence number is taken, its commands written and its KICK sent).
  kernel::Mutex& lock() { return mutex_; }
  // A new sequence number (the caller holds lock() and has made sure the job's commands fit).
  uint64_t next_sequence() { return fences_.create(); }
  uint64_t last_sequence() const { return fences_.last_created(); }
  // Completion: the newest sequence number whose job the timeline word shows complete; every fence up to it is signalled. Returns that number.
  uint64_t update_completed();
  bool idle() const { return fences_.last_signalled() >= fences_.last_created(); }
  // Every fence not yet signalled is signalled as failed, one by one (signal(n, true) alone would let the earlier ones answer Done).
  void fail_pending();

 private:
  friend class PvrRogueContext;

  QueueKind kind_ = QueueKind::Geometry;
  uint32_t common_offset_ = 0;   // inside the context object
  uint32_t common_fw_ = 0;
  uint32_t state_bytes_ = 0;
  bool cleaned_ = false;
  PvrRogueCccb cccb_;
  PvrRogueFwObject timeline_;
  PvrRogueFwObject save_area_;
  driver::FenceTimeline fences_;
  kernel::Mutex mutex_;
};

struct ContextArgs {
  ContextType type = ContextType::Render;
  uint32_t flags = 0;                      // must be 0
  int32_t priority = kPriorityNormal;
  bool privileged = false;                 // may ask for high priority (CAP_SYS_NICE or DRM master in Linux)
  ConstByteView static_context_state;      // the stream; required for render and compute, absent for transfer
  uint64_t callstack_addr = 0;             // geometry save area: geom_core[0].vdm_call_stack_pointer_init
  uint32_t pid = 0;
  uint32_t id = 0;                         // server_common_context_id (unique per device)
  SharedPointer<PvrRogueVmContext> vm;
};

class PvrRogueContext {
 public:
  static constexpr uint32_t kMaxQueues = 2;

  PvrRogueContext() = default;
  ~PvrRogueContext() { release(); }
  PvrRogueContext(const PvrRogueContext&) = delete;
  PvrRogueContext& operator=(const PvrRogueContext&) = delete;

  // CREATE_CONTEXT: checks the arguments, processes the static state, allocates and writes every firmware object.
  [[nodiscard]] GpuStatus create(PvrRogueFirmwareHeap& heap, const PvrRogueDeviceInfo& info, const ContextArgs& args);
  // DESTROY_CONTEXT, firmware part: CLEANUP for each queue not yet cleaned. Ok when all are; Busy (try later), TimedOut or Lost otherwise.
  [[nodiscard]] GpuStatus cleanup(PvrRogueFwRuntime& runtime);
  // Frees every object (after cleanup() succeeded, or when the device is lost).
  void release();
  bool ready() const { return object_.valid(); }

  ContextType type() const { return type_; }
  uint32_t id() const { return id_; }
  uint32_t queue_count() const { return queue_count_; }
  PvrRogueQueue* queue(uint32_t index) { return index < queue_count_ ? &queues_[index] : nullptr; }
  // The queue of a job type (render: geometry or fragment), or null.
  PvrRogueQueue* queue_for(QueueKind kind);
  const PvrRogueFwObject& object() const { return object_; }
  PvrRogueVmContext& vm() { return *vm_; }
  const SharedPointer<PvrRogueVmContext>& vm_reference() const { return vm_; }

  // Section 15, hard reset: step 4 (every object zeroed and written again) and step 8 (timelines, faulty contexts).
  void write_objects();
  void restart_after_reset();
  bool faulty() const { return __atomic_load_n(&faulty_, __ATOMIC_ACQUIRE); }
  void mark_faulty() { __atomic_store_n(&faulty_, true, __ATOMIC_RELEASE); }
  // The device is lost: faulted, and every pending fence of every queue failed.
  void abandon();

 private:
  void write_common(PvrRogueQueue& queue);

  ContextType type_ = ContextType::Render;
  uint32_t priority_ = 1;
  uint32_t pid_ = 0;
  uint32_t id_ = 0;
  uint64_t callstack_ = 0;
  uint32_t static_offset_ = 0;           // of the static state inside the context object
  uint32_t static_bytes_ = 0;
  uint8_t static_state_[184] = {};       // the processed static state (rogue_fwif_geom_registers_caswitch or rogue_fwif_cdm_registers_cswitch)
  bool faulty_ = false;
  SharedPointer<PvrRogueVmContext> vm_;
  PvrRogueFwObject object_;
  PvrRogueQueue queues_[kMaxQueues];
  uint32_t queue_count_ = 0;
};

}  // namespace hardware::pvr_rogue
