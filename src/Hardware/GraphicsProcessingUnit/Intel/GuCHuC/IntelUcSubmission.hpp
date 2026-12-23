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

// GuC command submission (docs/Hardware/Intel/GuCHuC.md 10): the host registers each context under a small id, tells the GuC when it has
// work, and follows the GuC's events.
//   - UcGucIdAllocator (10.1): ids 0..65534 (or a VF's range), N consecutive ids for a parallel context of width N.
//   - UcWorkQueue (10.4): the parallel work queue in the parent's scratch area: the xe layout (2 KiB), the i915 layout (4 KiB, offsets past
//     192 doubled) and the v69 process descriptor in front of it.
//   - UcContextGroup (10.8): the context group page of a multi-queue group.
//   - UcSubmission: registration (10.2, multi-LRC, multi-queue, v69 descriptors in a pool, 10.9), the per-context state machine and the
//     mode-change and deregistration completions (10.3) with the 5 s limit, per-context policies (10.5, or the v69 single actions), parallel
//     submission (10.4) and the events of 10.7 that concern contexts and engines.
//
// The family unit (MemoryAndSubmission) owns the contexts: it embeds a UcGucContext in each exec queue, fills the description fields and
// hands it to UcSubmission, which keeps a guc_id -> context table for the events. A context must stay alive until on_deregistered().
//
// Threads. Any thread may call UcSubmission. The context states and the table are under one mutex, never held while sending (a sender may
// have to drain the G2H ring, which calls back into handle_event()). handle_event() and the listener calls run on the CT receive path with
// the CT's receive lock held: the listener records what happened and schedules work, and must not call UcSubmission or the CT channel from
// there except send-only fast requests (UcCtWait::No).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

// --- 10.1 context ids
inline constexpr uint32_t kUcGucIdCount = 65535;          // 0..65534
inline constexpr uint32_t kUcGucIdUnknown = 0xFFFFFFFF;   // "no context" in notifications
inline constexpr uint32_t kUcGucIdInvalid = 0xFFFFFFFF;

class UcGucIdAllocator {
 public:
  // The ids [first, first + count) (a VF gets a part of the space; the PF all of it). False when the range leaves 0..65534 or is empty.
  [[nodiscard]] bool init(uint32_t first = 0, uint32_t count = kUcGucIdCount);
  // `count` consecutive free ids (first fit); false when there is no such run.
  [[nodiscard]] bool reserve(uint32_t count, uint32_t* first_id);
  // Gives back [first_id, first_id + count). False (nothing changed) when any of them is outside the range or not reserved.
  [[nodiscard]] bool release(uint32_t first_id, uint32_t count);
  uint32_t used() const;
  uint32_t capacity() const { return count_; }

 private:
  static constexpr uint32_t kWords = (kUcGucIdCount + 63) / 64;
  bool is_set(uint32_t bit) const { return (bits_[bit / 64] >> (bit % 64)) & 1; }
  void set_range(uint32_t from, uint32_t count, bool value);
  uint32_t find_run(uint32_t count) const;   // index inside the range, or count_ when none

  mutable kernel::Mutex mutex_;
  uint32_t first_ = 0, count_ = 0, used_ = 0;
  uint64_t bits_[kWords] = {};
};

// --- 10.4 parallel work queue
enum class UcWqLayout : uint8_t { Xe, I915, V69 };
struct UcWqGeometry {
  uint32_t scratch_bytes;     // the scratch area the layout needs
  uint32_t head, tail, status, error_offset;   // byte offsets of the descriptor fields
  uint32_t go_semaphore, join_semaphores;
  uint32_t ring, ring_bytes;
};
constexpr UcWqGeometry uc_wq_geometry(UcWqLayout layout) {
  if (layout == UcWqLayout::Xe) return UcWqGeometry{2048, 0, 4, 12, 8, 128, 192, 1024, 1024};
  if (layout == UcWqLayout::I915) return UcWqGeometry{4096, 0, 4, 12, 8, 128, 192, 2048, 2048};
  // v69: process descriptor (packed): stage_id 0, db_base_addr 4, head 12, tail 16, error_offset 20, wq_base_addr 24, wq_size 32,
  // wq_status 36, engine_presence 40, priority 44; the work queue is placed as in the i915 layout.
  return UcWqGeometry{4096, 12, 16, 36, 20, 128, 192, 2048, 2048};
}
inline constexpr uint32_t kUcWqStatusActive = 1, kUcWqStatusSuspended = 2, kUcWqStatusCmdError = 3, kUcWqStatusEngineIdNotUsed = 4,
                          kUcWqStatusSuspendedFromReset = 5;
inline constexpr uint32_t kUcWqTypeNoop = 4, kUcWqTypeMultiLrc = 5;
inline constexpr uint32_t kUcMaxParallelWidth = 10;        // a parent and up to 9 children (one join semaphore each)
inline constexpr uint64_t kUcWqSpaceTimeoutUs = 2'000'000;
inline constexpr uint64_t kUcV69ProcessDescBytes = 192;

enum class UcWqStatus : uint8_t { Ok, BadArgument, Timeout, NotActive };

class UcWorkQueue {
 public:
  // `scratch` is the parent's scratch area (CPU view), `scratch_ggtt` its GGTT address. False when it is too small or misaligned.
  [[nodiscard]] bool attach(ByteView scratch, uint64_t scratch_ggtt, UcWqLayout layout);
  // Zeroes the area in front of the ring and marks the queue active (v69: also stage id, work queue address and size, priority, engine
  // presence). Run before registering the parent.
  void reset(uint32_t guc_id, uint32_t priority, uint32_t engine_presence);
  // Appends a multi-LRC item: parent descriptor low, guc_id, ring tails in qwords (parent first). Waits up to 2 s for space (Timeout: the
  // caller resets the GT); NotActive when the GuC marked the queue anything but active.
  [[nodiscard]] UcWqStatus append(driver::ITimeSource& time, uint32_t parent_descriptor_low, uint32_t guc_id, ArrayView<const uint32_t> tails_qw);

  const UcWqGeometry& geometry() const { return geometry_; }
  uint64_t descriptor_ggtt() const { return scratch_ggtt_; }
  uint64_t ring_ggtt() const { return scratch_ggtt_ + geometry_.ring; }
  uint32_t tail() const { return tail_; }
  uint32_t head() const { return words_.valid() ? words_.load(geometry_.head / 4) : 0; }
  uint32_t status() const { return words_.valid() ? words_.load(geometry_.status / 4) : 0; }

 private:
  uint32_t space() const;
  UcSharedDwords words_;
  uint64_t scratch_ggtt_ = 0;
  UcWqGeometry geometry_ = uc_wq_geometry(UcWqLayout::Xe);
  uint32_t tail_ = 0;   // bytes
};

// --- 10.8 context group page
inline constexpr uint32_t kUcCgpBytes = 4096, kUcCgpPositions = 64;
inline constexpr uint64_t kUcCgpSyncTimeoutUs = 1'000'000;

class UcContextGroup {
 public:
  [[nodiscard]] bool attach(ByteView cgp, uint64_t cgp_ggtt);
  // Zeroes the page and writes the version (major 1).
  void reset();
  // Writes position `p`'s entry and sets only its bit in the changed bitmap. False for a position past 63.
  [[nodiscard]] bool write_entry(uint32_t position, uint32_t descriptor_low, uint32_t primary_guc_id);
  uint64_t ggtt() const { return ggtt_; }
  ConstByteView bytes() const { return words_.bytes(); }

 private:
  UcSharedDwords words_;
  uint64_t ggtt_ = 0;
};

// --- 10.5 policies
enum class UcPriority : uint8_t { Low, Normal, High, Kernel };
// xe's mapping: low 3, normal 2, high 1, kernel 0 (0 is the most urgent).
constexpr uint32_t uc_guc_priority(UcPriority p) {
  constexpr uint32_t kMap[4] = {3, 2, 1, 0};
  return kMap[static_cast<uint8_t>(p) & 3];
}
inline constexpr uint16_t kUcPolicyKeyQuantum = 0x2001, kUcPolicyKeyPreemptTimeout = 0x2002, kUcPolicyKeyPriority = 0x2003,
                          kUcPolicyKeyPreemptToIdle = 0x2004, kUcPolicyKeySlpcFreq = 0x2005;
inline constexpr uint32_t kUcSlpcComputeContext = 1u << 28;

struct UcContextPolicies {
  uint32_t quantum_us = 0;          // 0: no time slicing
  uint32_t preempt_timeout_us = 0;  // 0: no timeout
  UcPriority priority = UcPriority::Normal;
  bool preempt_to_idle = false;
  uint32_t slpc_flags = 0;          // bit 28: compute (low latency) context
};
// Which policies an update sends.
inline constexpr uint8_t kUcPolicyQuantum = 1, kUcPolicyPreemptTimeout = 2, kUcPolicyPriority = 4, kUcPolicyPreemptToIdle = 8, kUcPolicySlpc = 16;
// What registration sends (10.5: priority, quantum, preemption timeout, SLPC word).
inline constexpr uint8_t kUcPoliciesAtRegistration = kUcPolicyQuantum | kUcPolicyPreemptTimeout | kUcPolicyPriority | kUcPolicySlpc;

// --- Contexts
inline constexpr uint16_t kUcCtxRegistered = 1u << 0, kUcCtxEnabled = 1u << 1, kUcCtxPendingEnable = 1u << 2, kUcCtxPendingDisable = 1u << 3,
                          kUcCtxDestroyed = 1u << 4, kUcCtxSuspended = 1u << 5, kUcCtxReset = 1u << 6, kUcCtxKilled = 1u << 7,
                          kUcCtxBanned = 1u << 8, kUcCtxGroupSyncPending = 1u << 9;
inline constexpr uint64_t kUcModeChangeTimeoutUs = 5'000'000;
inline constexpr uint32_t kUcModeSetCredit = 4, kUcDeregisterCredit = 3, kUcCgpSyncCredit = 3;

enum class UcContextKind : uint8_t { Single, Parallel, MultiQueuePrimary };

struct UcGucContext {
  // Description, filled by the owner before register_context().
  UcContextKind kind = UcContextKind::Single;
  uint8_t guc_class = 0;
  uint8_t type = 0;                    // 0 normal, 1 compression save, 2 compression restore
  uint32_t submit_mask = 0;            // logical instances
  uint64_t descriptor = 0;             // the LRC descriptor (parent's for a parallel context)
  uint8_t width = 1;                   // parallel: contexts in the group (ids guc_id .. guc_id + width - 1)
  uint64_t child_descriptors[kUcMaxParallelWidth - 1] = {};
  UcContextPolicies policies;
  UcWorkQueue* work_queue = nullptr;   // parallel: the parent's work queue (attached)
  UcContextGroup* group = nullptr;     // multi-queue primary: its context group page (attached)
  void* owner = nullptr;               // the owner's object, for the listener

  uint32_t guc_id() const { return __atomic_load_n(&guc_id_, __ATOMIC_ACQUIRE); }
  uint16_t state() const { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE); }

 private:
  friend class UcSubmission;
  uint32_t guc_id_ = kUcGucIdInvalid;
  uint16_t state_ = 0;
  uint64_t deadline_us_ = 0;           // pending mode change or group sync must complete by then
};

enum class UcSubmitStatus : uint8_t {
  Ok,
  BadArgument,     // description out of range, or the operation does not fit the context's kind
  NoIds,           // no free guc_id run
  OutOfMemory,
  WrongState,      // e.g. enabling while a mode change is pending, deregistering an enabled context
  Banned,          // the context was banned; only deregistration is allowed
  Transport,       // the CT channel refused the message (broken, not enabled)
  NotSupported,    // the v69 interface has no such action
  QueueTimeout,    // the work queue or the group page stayed busy past its limit: reset the GT
  QueueError,      // the GuC marked the work queue as not active
};
const char* uc_submit_status_name(UcSubmitStatus status);

enum class UcBanReason : uint8_t { ContextReset, CatError, UncorrectableError, MultiQueueError, ModeChangeTimeout, GroupSyncTimeout };
enum class UcGtResetReason : uint8_t { EngineFailure, ModeChangeTimeout, GroupSyncTimeout, WorkQueueTimeout, ProtocolError, RequestRefused, GucCrashed };

class IUcSubmissionListener {
 public:
  // A mode change completed (enabled or disabled).
  virtual void on_mode_done(UcGucContext& context, bool enabled) = 0;
  // DEREGISTER_CONTEXT_DONE: the ids are free again and the context's memory may be reused.
  virtual void on_deregistered(UcGucContext& context) = 0;
  // The context is banned: complete its jobs with an error, capture state (ContextReset), and deregister it.
  virtual void on_banned(UcGucContext& context, UcBanReason reason) = 0;
  // A memory CAT error the GuC could not tie to a context (guc_id 0xFFFFFFFF).
  virtual void on_unattributed_cat_error(uint32_t error_type) = 0;
  // Reset the whole GT. `a`, `b`, `c`: engine class, instance and reason for EngineFailure; the guc_id or action otherwise.
  virtual void on_gt_reset(UcGtResetReason reason, uint32_t a, uint32_t b, uint32_t c) = 0;
  // A multi-queue group's page was synchronised (registration or a queue change).
  virtual void on_group_synced(UcGucContext& primary) = 0;

 protected:
  ~IUcSubmissionListener() = default;
};

struct UcSubmissionCounters {
  uint64_t registered = 0, deregistered = 0, mode_changes = 0, scheduled = 0, banned = 0, protocol_errors = 0, wq_items = 0;
};

class UcSubmission {
 public:
  // `submission` selects the interface (below 1.0.0: v69); `i915_layout` the work-queue layout of v70 (i915 on the platforms it drives).
  UcSubmission(allocators::IAllocator& allocator, UcCtChannel& ct, driver::ITimeSource& time, const UcVersion& submission, bool i915_layout);
  UcSubmission(const UcSubmission&) = delete;
  UcSubmission& operator=(const UcSubmission&) = delete;

  void set_listener(IUcSubmissionListener* listener) { listener_ = listener; }
  // The id range ([first, first + count)); the v69 interface also allocates its descriptor pool (65535 x 128 bytes) here.
  [[nodiscard]] UcSubmitStatus init(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, uint32_t first_id = 0, uint32_t count = kUcGucIdCount);
  void release();

  bool v69() const { return v69_; }
  UcWqLayout work_queue_layout() const { return v69_ ? UcWqLayout::V69 : (i915_layout_ ? UcWqLayout::I915 : UcWqLayout::Xe); }

  // 10.2: takes ids, sends the registration and then the policies (v70). The context is Registered, not yet enabled.
  [[nodiscard]] UcSubmitStatus register_context(UcGucContext& context);
  // 10.3: the first submission (or after a disable): SCHED_CONTEXT_MODE_SET(enable); for a parallel context SCHED_CONTEXT follows.
  [[nodiscard]] UcSubmitStatus enable(UcGucContext& context);
  // Later submissions: SCHED_CONTEXT (the ring tail is already in the context image).
  [[nodiscard]] UcSubmitStatus schedule(UcGucContext& context);
  // 10.4: appends a work item for a parallel context and sends SCHED_CONTEXT (enables it first when it is not enabled).
  [[nodiscard]] UcSubmitStatus submit_parallel(UcGucContext& context, ArrayView<const uint32_t> tails_qw);
  // SCHED_CONTEXT_MODE_SET(disable). `preempt_now`: first a 1 us preemption timeout (10.3).
  [[nodiscard]] UcSubmitStatus disable(UcGucContext& context, bool preempt_now);
  // DEREGISTER_CONTEXT, only when scheduling is disabled and nothing is pending. The ids are freed at DEREGISTER_CONTEXT_DONE.
  [[nodiscard]] UcSubmitStatus deregister(UcGucContext& context);
  // 10.5: sends the policies named in `which` from context.policies (v69: one action each; preempt-to-idle and SLPC: NotSupported).
  [[nodiscard]] UcSubmitStatus update_policies(UcGucContext& context, uint8_t which);
  // 10.8: writes queue position `p` of a registered primary's group and sends MULTI_QUEUE_CONTEXT_CGP_SYNC, after waiting (up to 1 s) for
  // the previous sync. QueueTimeout bans the group and asks for a GT reset.
  [[nodiscard]] UcSubmitStatus group_update(UcGucContext& primary, uint32_t position, uint32_t descriptor_low);

  // 10.7: the events this class handles; false for any other action (the caller routes it elsewhere).
  bool handle_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload);
  // A fast request of this class was refused by the GuC (IUcCtListener::on_fast_request_failed): the GT must be reset.
  void fast_request_failed(uint16_t action, uint16_t error);
  // Bans every context whose mode change or group sync is overdue and asks for one GT reset. Returns the number banned.
  uint32_t check_timeouts();
  // After a GT reset: every context loses its GuC state (ids stay reserved: the owner re-registers or deregisters them).
  void reset_all_contexts();
  // Drops a context that is not registered with the GuC (after a GT reset, or banned and reset) without a message: frees its ids.
  [[nodiscard]] UcSubmitStatus forget(UcGucContext& context);

  UcGucContext* find(uint32_t guc_id);
  uint32_t contexts() const;
  UcSubmissionCounters counters() const;
  uint64_t v69_pool_ggtt() const { return pool_.ggtt(); }

 private:
  [[nodiscard]] UcSubmitStatus send(ArrayView<const uint32_t> message, uint32_t credit);
  [[nodiscard]] UcSubmitStatus send_policies(const UcGucContext& context, uint8_t which);
  [[nodiscard]] UcSubmitStatus send_registration(UcGucContext& context);
  void write_v69_descriptor(const UcGucContext& context, uint32_t guc_id, uint64_t descriptor, bool parent);
  [[nodiscard]] UcSubmitStatus mode_set(UcGucContext& context, bool enable);
  UcGucContext* lookup_locked(uint32_t guc_id);
  void ban_locked(UcGucContext& context);
  void protocol_error(uint16_t action, uint32_t value);

  UcCtChannel& ct_;
  driver::ITimeSource& time_;
  const bool v69_, i915_layout_;
  IUcSubmissionListener* listener_ = nullptr;
  UcGucIdAllocator ids_;
  UcGgttAllocation pool_;   // v69 descriptor pool
  mutable kernel::Mutex mutex_;
  Dictionary<uint32_t, UcGucContext*> table_;
  UcSubmissionCounters counters_;
};

inline constexpr uint32_t kUcV69DescriptorBytes = 128;

}  // namespace hardware::intel_uc
