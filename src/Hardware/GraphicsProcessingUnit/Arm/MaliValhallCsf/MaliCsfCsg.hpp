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

// The CSG and CS slots of a Mali CSF firmware interface (docs/Hardware/Arm/MaliValhallCsf.md 10.2..10.5, 10.7, 10.10 steps 4..5):
//
//   - bind(): a group onto a free CSG slot n: every queue's CS slot programmed (10.4, with its ring pointer page), the core masks, endpoint_req (or
//     endpoint_req2), config, the suspend buffers, ack_irq_mask, and the CSG doorbell_req toggles of the group's queues (10.5 steps 2..6);
//   - run(): a batch of CSG requests (10.5 steps 1..4): the req words, the GLB doorbell_req toggles and doorbell 0 once, then the acks within one
//     100 ms budget, and what an ack means: the priority read back (ENDPOINT_CONFIG), the slot's new state (STATE; active to suspended or
//     terminated stops every CS of the group, and a suspend reads each queue's wait state), the queues' status (STATUS_UPDATE);
//   - suspend() and terminate(): the suspend with TERMINATE for slots that time out and "terminated" for slots that answer neither, the one cache
//     flush after the successful suspends (GPU_CMD 0x1104, through a callback), and the terminate;
//   - handle_job_irq(): the firmware events of 10.7 on the JOB IRQ bits the interrupt routine read and cleared: global IDLE, CSG SYNC_UPDATE, IDLE
//     and PROGRESS_TIMER_EVENT, CS FATAL, FAULT, TILER_OOM and PROTM_PENDING, acknowledged as the document says and handed to an
//     IMaliCsfEventSink (the scheduler) for what follows (a tick, a reset, failed jobs, the OOM work);
//   - answer_tiler_oom(): the chunk (or none) for a TILER_OOM event, and its acknowledgement (10.10 steps 4, 5).
//
// Unit decisions:
//   - The acks of one batch share one 100 ms budget (6, 10.5 step 3), so a batch of 16 slots cannot wait 1.6 s.
//   - PROTM_PENDING is reported and never acknowledged (10.11: no protected-memory allocator; a stream that needs protected mode stays blocked
//     until its job timeout).
//   - A sync wait whose condition is none of LE, GT, GE (kbase) counts as satisfied: the queue is made runnable again and the firmware, which
//     evaluates the wait itself while the group is resident, keeps it blocked if it must.
//
// Locking: not synchronized. The scheduler serializes bind, run, suspend, terminate, handle_job_irq and answer_tiler_oom (its mutex; the JOB IRQ
// work runs under it). The interface window and the doorbell register space are shared with MaliCsfMcu, whose GLB requests are serialized with
// these by the same owner.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

// 10.3: CSG slots in use = min(group_num, 31, 16); user ASes = popcount(AS_PRESENT & ~1); doorbell of slot n's queues = n + 1.
inline constexpr uint32_t kMaxResidentSlots = 16;
constexpr uint32_t csg_slot_count(uint32_t group_num) {
  const uint32_t a = group_num < kMaxCsgSlots ? group_num : kMaxCsgSlots;
  return a < kMaxResidentSlots ? a : kMaxResidentSlots;
}
constexpr uint32_t user_as_count(uint32_t as_present) { return static_cast<uint32_t>(__builtin_popcount(as_present & ~1u)); }
constexpr uint32_t queue_doorbell(uint32_t slot) { return slot + 1; }

// CSG STATE (10.2) and the host's view of a slot.
inline constexpr uint32_t kCsgTerminate = 0, kCsgStart = 1, kCsgSuspend = 2, kCsgResume = 3;
inline constexpr uint32_t kCsStop = 0, kCsStart = 1;
enum class CsgState : uint8_t {
  Free,         // no group bound
  Bound,        // programmed (bind), not started yet
  Active,       // ack STATE START or RESUME
  Suspended,    // ack STATE SUSPEND
  Terminated,   // ack STATE TERMINATE, or a slot that answered neither SUSPEND nor TERMINATE (lost)
  Unknown,      // an ack STATE outside 0..3: a full reset is needed
};
const char* csg_state_name(CsgState state);

// status_blocked_reason [3:0] and the sync-wait conditions of status_wait [27:24] (10.2).
enum class CsBlockedReason : uint8_t { Unblocked = 0, ScoreboardWait = 1, ProgressWait = 2, SyncWait = 3, Deferred = 4, Resource = 5, Flush = 6 };
inline constexpr uint8_t kSyncLe = 0, kSyncGt = 1, kSyncGe = 5;

struct CsStatus {
  uint64_t cmd_ptr = 0;
  uint32_t wait = 0;                // status_wait
  uint32_t req_resource = 0;
  uint64_t wait_sync_ptr = 0;
  uint64_t wait_sync_value = 0;     // with _hi as the upper half when status_wait bit 30 (SYNC_64B) is set
  uint32_t scoreboards = 0;
  uint32_t blocked_reason = 0;
  bool sync64() const { return (wait >> 30) & 1; }
  uint8_t condition() const { return static_cast<uint8_t>((wait >> 24) & 0xF); }
};

// What a suspend or a status update found for one queue (10.5, 10.6).
struct CsWait {
  bool known = false;               // read since the last bind
  bool idle = false;                // unblocked, ring empty (insert == firmware extract), no scoreboard entry in use
  bool sync_wait = false;           // blocked on a sync object
  bool sync64 = false;
  uint8_t condition = 0;
  uint64_t sync_ptr = 0, reference = 0;
};
// Whether a saved sync wait is satisfied by `seqno` (10.6): GT seqno > ref, LE seqno <= ref, GE seqno >= ref; 32-bit waits compare the low halves.
// An unknown condition is satisfied (see the unit decisions above).
constexpr bool sync_wait_satisfied(uint8_t condition, bool wide, uint64_t seqno, uint64_t reference) {
  const uint64_t s = wide ? seqno : (seqno & 0xFFFFFFFFu), r = wide ? reference : (reference & 0xFFFFFFFFu);
  if (condition == kSyncGt) return s > r;
  if (condition == kSyncLe) return s <= r;
  if (condition == kSyncGe) return s >= r;
  return true;
}

// A fault or fatal word (10.2): [7:0] exception type, [31:8] data; and fault_info / fatal_info.
struct CsException {
  uint32_t word = 0;
  uint64_t info = 0;
  uint8_t type() const { return static_cast<uint8_t>(word & 0xFF); }
  uint32_t data() const { return word >> 8; }
  bool unrecoverable() const { return type() == 0x41; }   // CS_UNRECOVERABLE: a full reset (10.7)
};

// The scheduler's half of the JOB IRQ handling (10.7). Called with the events already acknowledged as 10.7 says (TILER_OOM and PROTM_PENDING are
// not). Runs in the JOB IRQ work, under the scheduler's lock: it must not call back into MaliCsfCsgSlots::handle_job_irq.
class IMaliCsfEventSink {
 public:
  virtual void global_idle() = 0;                                         // run a tick
  virtual void group_idle(uint32_t slot) = 0;                             // run a tick
  virtual void progress_timeout(uint32_t slot, uint32_t endpoint) = 0;    // mark timed out, tick at once; endpoint: progress_timer_state
  virtual void sync_update(uint32_t slot) = 0;                            // check the queues' jobs, re-evaluate sync waits
  virtual void queue_fatal(uint32_t slot, uint32_t cs, const CsException& fatal) = 0;   // mark fatal; unrecoverable(): full reset, else tick
  virtual void queue_fault(uint32_t slot, uint32_t cs, const CsException& fault) = 0;   // fail the jobs whose range holds the extract pointer
  virtual void tiler_oom(uint32_t slot, uint32_t cs) = 0;                 // queue the OOM work (answer_tiler_oom)
  virtual void protm_pending(uint32_t slot, uint32_t cs) = 0;             // left unacknowledged (10.11)

 protected:
  constexpr IMaliCsfEventSink() = default;
  ~IMaliCsfEventSink() = default;
};

// One queue of a group being bound: its CS slot, ring buffer and pointer page (10.4).
struct QueueBinding {
  uint32_t cs = 0;
  uint64_t ringbuf_base = 0;            // GPU VA in the group's VM
  uint32_t ringbuf_size = 0;            // bytes: a power of two, at least 64
  uint64_t pointers_va = 0;             // MCU VA of the 8 KiB pointer page (input half at +0, output half at +0x1000), 4 KiB aligned
  driver::IRegisterSpace* pointers = nullptr;   // the host's window on that page (MaliCsfInterfaceWindow over its memory)
  uint32_t priority = 0;                // 0..15
};

struct GroupBinding {
  uint64_t allow_compute = 0, allow_fragment = 0;
  uint32_t allow_other = 0;             // tiler mask
  uint32_t max_compute = 0, max_fragment = 0, max_tiler = 0;   // 0..255, 0..255, 0..15
  uint32_t priority = 0;                // CSG priority 0..15
  uint32_t as = 0;                      // 1..15 (AS0 is the MCU's)
  uint64_t suspend_buf = 0, protm_suspend_buf = 0;   // MCU VAs, 0 if none
};

// The requests of one batch (10.5 step 1), for slots below kMaxResidentSlots.
class CsgBatch {
 public:
  void request_state(uint32_t slot, uint32_t state) {
    if (slot >= kMaxResidentSlots) return;
    slots_ |= 1u << slot;
    state_ |= 1u << slot;
    value_[slot] = state & 7;
  }
  // Event bits (ENDPOINT_CONFIG, STATUS_UPDATE) toggled against ack.
  void request_events(uint32_t slot, uint32_t bits) {
    if (slot >= kMaxResidentSlots) return;
    slots_ |= 1u << slot;
    toggles_[slot] |= bits;
  }
  uint32_t slots() const { return slots_; }
  bool has_state(uint32_t slot) const { return (state_ >> slot) & 1; }
  uint32_t state(uint32_t slot) const { return value_[slot]; }
  uint32_t toggles(uint32_t slot) const { return toggles_[slot]; }

 private:
  uint32_t slots_ = 0, state_ = 0;
  uint32_t value_[kMaxResidentSlots] = {};
  uint32_t toggles_[kMaxResidentSlots] = {};
};

struct CsgBatchResult {
  uint32_t acked = 0;          // slots whose whole request was acknowledged
  uint32_t timed_out = 0;      // slots still not acknowledged after the budget
  uint32_t unknown_state = 0;  // slots whose ack STATE was outside 0..3 (a full reset is needed)
};

struct SuspendResult {
  uint32_t suspended = 0;      // slots now Suspended (their CsWait known)
  uint32_t terminated = 0;     // slots that timed out on SUSPEND and were terminated, or lost
  uint32_t timed_out = 0;      // slots that did not answer SUSPEND in time (their groups are marked timed out)
  uint32_t lost = 0;           // slots that answered neither SUSPEND nor TERMINATE (treated as terminated)
  bool flush_failed = false;   // the flush after the suspends failed: the suspended slots are treated as terminated (moved to `terminated`)
};

// The flush of 10.5 (GPU_CMD 0x1104: L2 and LSC clean) after a suspend.
struct FlushStep {
  Status (*routine)(void* context) = nullptr;
  void* context = nullptr;
};

class MaliCsfCsgSlots {
 public:
  // `window` and `layout` are the MCU's interface (MaliCsfMcu::window(), layout()); `gpu` the MMIO window with the doorbell pages, `doorbells`
  // their count.
  MaliCsfCsgSlots(driver::IRegisterSpace& window, const InterfaceLayout& layout, driver::IRegisterSpace& gpu, uint32_t doorbells,
                  driver::ITimeSource& time)
      : window_(window), layout_(layout), gpu_(gpu), doorbells_(doorbells), time_(time) {}
  MaliCsfCsgSlots(const MaliCsfCsgSlots&) = delete;
  MaliCsfCsgSlots& operator=(const MaliCsfCsgSlots&) = delete;

  void set_wait_hook(WaitHook hook) { hook_ = hook; }
  uint32_t slot_count() const { return csg_slot_count(layout_.group_num); }
  uint32_t stream_count() const { return layout_.groups[0].stream_num; }
  // Forgets every slot (after a reset: the firmware lost them).
  void reset_all();

  // 10.4 and 10.5 steps 2..6 on a Free slot. InvalidArgument: a bad slot, queue or field (a CS twice, a ring size that is not a power of two, a
  // priority above 15, AS 0 or above 15, a pointer page that is not 4 KiB aligned, a pointer page whose insert is below its extract); Busy: the slot
  // is not Free; nothing is written then. `*queues_with_work` gets the queues whose ring is not empty (their job timeouts restart, 10.4 step 6).
  [[nodiscard]] Status bind(uint32_t slot, const GroupBinding& group, ArrayView<const QueueBinding> queues, uint32_t* queues_with_work);
  // Back to Free (10.5: after a suspend or terminate). Busy while Active or Bound-and-started is pending (Active).
  [[nodiscard]] Status unbind(uint32_t slot);

  // 10.5 steps 1..4. InvalidArgument for a slot that is Free or outside slot_count(). Ok when every slot acknowledged; Timeout when some did not;
  // NotResponding when the interface reads all-ones.
  [[nodiscard]] Status run(const CsgBatch& batch, CsgBatchResult* result);
  // Suspend with the fallbacks of 10.5, then `flush` once if any slot suspended. Slots that are not Active are refused (InvalidArgument).
  [[nodiscard]] Status suspend(uint32_t slots, FlushStep flush, SuspendResult* result);
  // TERMINATE; slots that do not answer are treated as terminated too (`*lost`).
  [[nodiscard]] Status terminate(uint32_t slots, uint32_t* lost);
  // Tick phase 1 (10.6): rewrites endpoint_req [31:28]; the caller batches ENDPOINT_CONFIG for it.
  [[nodiscard]] Status set_priority(uint32_t slot, uint32_t priority);
  // Submit step 4 (10.8): rings doorbell slot + 1. InvalidArgument when the slot is not Active or the doorbell does not exist.
  [[nodiscard]] Status kick(uint32_t slot);

  // 10.7 for the JOB IRQ bits `status` (already cleared in JOB_IRQ_CLEAR by the routine). Events of slots that are Free or above slot_count() are
  // acknowledged and counted in spurious_events(), not reported.
  void handle_job_irq(uint32_t status, IMaliCsfEventSink& sink);
  uint32_t spurious_events() const { return spurious_; }
  // 10.10 steps 4, 5: heap_start = heap_end = `chunk` (the chunk-header encoding, 0 for none), TILER_OOM acknowledged, CS doorbell, GLB doorbell,
  // doorbell 0. InvalidArgument when the slot is not Active or the queue is not the group's; NotFound when no TILER_OOM is pending on it.
  [[nodiscard]] Status answer_tiler_oom(uint32_t slot, uint32_t cs, uint64_t chunk);

  // 10.10 OOM step 1: the heap counters and the heap context the firmware reports for queue `cs` of `slot`.
  struct HeapCounters {
    uint32_t vt_start = 0, vt_end = 0, frag_end = 0;
    uint64_t heap_address = 0;
  };
  HeapCounters read_heap_counters(uint32_t slot, uint32_t cs);

  CsgState state(uint32_t slot) const { return slot < kMaxResidentSlots ? slots_[slot].state : CsgState::Free; }
  uint32_t priority(uint32_t slot) const { return slot < kMaxResidentSlots ? slots_[slot].priority : 0; }
  uint32_t queue_mask(uint32_t slot) const { return slot < kMaxResidentSlots ? slots_[slot].queues : 0; }
  bool idle(uint32_t slot) const { return slot < kMaxResidentSlots && slots_[slot].idle; }
  const CsWait& wait(uint32_t slot, uint32_t cs) const { return slots_[slot < kMaxResidentSlots ? slot : 0].waits[cs < kMaxCsSlots ? cs : 0]; }
  // The CS output status words of queue `cs` of `slot` (10.2).
  CsStatus read_cs_status(uint32_t slot, uint32_t cs);
  // The firmware's extract pointer (ring pointer page 0x1000) of a bound queue, 0 when unbound.
  uint64_t firmware_extract(uint32_t slot, uint32_t cs);

  // Offsets in the window of slot / queue blocks.
  uint32_t csg_input(uint32_t slot, uint32_t field) const { return layout_.groups[slot].input + field; }
  uint32_t csg_output(uint32_t slot, uint32_t field) const { return layout_.groups[slot].output + field; }
  uint32_t cs_input(uint32_t slot, uint32_t cs, uint32_t field) const { return layout_.groups[slot].streams[cs].input + field; }
  uint32_t cs_output(uint32_t slot, uint32_t cs, uint32_t field) const { return layout_.groups[slot].streams[cs].output + field; }

 private:
  struct Slot {
    CsgState state = CsgState::Free;
    uint32_t queues = 0;
    uint32_t priority = 0;
    bool idle = false;
    driver::IRegisterSpace* pointers[kMaxCsSlots] = {};
    CsWait waits[kMaxCsSlots];
  };
  [[nodiscard]] Status ring(uint32_t doorbell);
  void ring_global_doorbell(uint32_t slots);
  void after_ack(uint32_t slot, uint32_t mask, CsgBatchResult* result);
  void stop_queues(uint32_t slot);
  void read_waits(uint32_t slot);
  [[nodiscard]] bool valid_binding(uint32_t slot, const GroupBinding& group, ArrayView<const QueueBinding> queues) const;
  void handle_group(uint32_t slot, IMaliCsfEventSink& sink);

  driver::IRegisterSpace& window_;
  const InterfaceLayout& layout_;
  driver::IRegisterSpace& gpu_;
  uint32_t doorbells_;
  driver::ITimeSource& time_;
  WaitHook hook_;
  uint32_t spurious_ = 0;
  Slot slots_[kMaxResidentSlots];
};

}  // namespace hardware::mali_csf
