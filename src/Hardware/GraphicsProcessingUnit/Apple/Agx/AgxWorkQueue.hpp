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

// Firmware work queues (Agx.md 10.10, 10.12; Agx.Firmware.md 1, 4 and 13.1).
//
// A user queue owns three work queues (vertex, fragment, compute) that share one AgxQueueContext: the GpuContextData, the NotifierList, the
// Notifier and its Threshold. Each work queue has a ring of 0x500 command addresses, a RingState, a 0x2c18-byte firmware buffer and a
// QueueInfo that names them, its priority record and the shared objects.
//
// Submitting is two steps, because every command embeds the event value it completes with: reserve(n) takes an event slot when the queue has
// none (its previous one if free, otherwise the least recently released) and gives the values the n commands will complete with; the
// caller builds the commands, then submit() writes their addresses into the ring, publishes cpu_wptr (release), sends RunWorkQueue on the
// pipe channel of the queue's type and priority and rings that pipe's doorbell. cancel() gives an unused reservation back.
//
// Completion (10.12): the event router (AgxEventRouter) maps the slots a Flag message names to their work queues; each completes, in order,
// every pending command whose value the slot's stamp has reached, reports it to the sink, records the ring index it freed in RingState
// cpu_freeptr, and gives the slot back once nothing is pending. Errors (14.2) complete the pending commands up to a value with an error.
//
// Thread-safe: lock order router, then work queue. The sink is called with both held and must only record (signal a fence, queue work).
#pragma once
#include <stdint.h>
#include "AgxChannel.hpp"
#include "AgxCacheFlush.hpp"
#include "AgxEvent.hpp"
#include "AgxFirmwareSpace.hpp"
#include "AgxFirmwareStruct.hpp"
#include "AgxMessages.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::agx {

namespace wq {
inline constexpr uint32_t kRingEntries = 0x500;
inline constexpr uint64_t kGpuBufferBytes = 0x2c18;
inline constexpr uint32_t kMaxOutstandingValues = 127;   // fewer than this many values pending on a slot (10.10)
inline constexpr uint32_t kThresholdBytes = 8;
inline constexpr uint32_t kPipeVertex = 0, kPipeFragment = 1, kPipeCompute = 2;
inline constexpr uint32_t kPriorityRecordBytes = 0x1c;
}  // namespace wq

// The priority record written into QueueInfo (10.10): six fields, the third 64-bit.
struct AgxPriorityRecord {
  uint32_t a = 0, b = 0;
  uint64_t c = 0;
  uint32_t d = 0, e = 0, f = 0;
  void encode(ByteView out) const;   // wq::kPriorityRecordBytes
};
// Firmware priority 0..3; compute work queues get 0 in the first field and 1 in the last.
AgxPriorityRecord agx_priority_record(uint32_t firmware_priority, bool compute);
// The user's priority (17.4: 0 low, 1 medium) to the firmware's (3 - priority). Invalid for 2 (high), 3 (real-time) and above.
[[nodiscard]] Status agx_firmware_priority(uint32_t user_priority, uint32_t* out);

// The objects a user queue's work queues share.
class AgxQueueContext {
 public:
  AgxQueueContext(AgxFirmwareSpace& space, FirmwareLayout layout) : space_(space), combination_(combination_of(layout)) {}
  ~AgxQueueContext() { release(); }
  AgxQueueContext(const AgxQueueContext&) = delete;
  AgxQueueContext& operator=(const AgxQueueContext&) = delete;

  // Allocates and fills them for queue `queue_id` (the Notifier's generation). OutOfMemory leaves nothing allocated.
  [[nodiscard]] Status create(uint32_t queue_id);
  // Frees them. The GpuContextData only after the firmware destroyed the context (DestroyContext, 10.10): see AgxContextReaper.
  void release();
  // Frees everything but the GpuContextData, whose ownership the caller takes (for the lazy DestroyContext).
  AgxAllocation release_keeping_context();
  bool created() const { return context_.valid(); }

  uint64_t context_gpu() const { return context_.gpu; }
  uint64_t notifier_list_gpu() const { return notifier_list_.gpu; }
  uint64_t notifier_gpu() const { return notifier_.gpu; }
  uint64_t threshold_gpu() const { return threshold_.gpu; }
  // The Notifier's state.unk_buf (from 13.0b4; 0 before): the Start operations' notifier_buf (Agx.Firmware.md 13.3 to 13.5).
  uint64_t notifier_buf_gpu() const { return notifier_buf_gpu_; }
  // The per-queue command counter (10.10, from 13.0b4): a compute command takes 1, a render 2 (the fragment command gets the value, the
  // vertex command the value + 1). Returns the value before.
  uint64_t take_counter(uint32_t amount) { return __atomic_fetch_add(&counter_, amount, __ATOMIC_RELAXED); }
  // Bytes 0, 1, 4 and 0x23 of the GpuContextData as they are now (the firmware may have changed them).
  AgxContextBytes context_bytes() const;
  // 10.10: the Threshold grows by 2 x render + compute commands as a submit starts.
  void add_threshold(uint64_t amount);
  uint64_t threshold() const;

 private:
  AgxFirmwareSpace& space_;
  fw::Combination combination_;
  AgxAllocation context_, notifier_list_, notifier_, threshold_;
  uint64_t notifier_buf_gpu_ = 0;
  uint64_t counter_ = 0;
};

// What the completion of a command is reported to.
class IAgxCompletionSink {
 public:
  // `error` Ok for a command that completed; otherwise the reason it was failed (14.2, 14.4).
  virtual void completed(uint64_t cookie, Status error) = 0;

 protected:
  constexpr IAgxCompletionSink() = default;
  ~IAgxCompletionSink() = default;
};

class AgxEventRouter;

struct AgxQueuedCommand {
  static constexpr uint32_t kMaxPrefix = 4;
  uint64_t gpu = 0;       // the command's firmware address (its tag u32 at offset 0)
  uint32_t value = 0;     // the event value it completes with (from the reservation)
  uint64_t cookie = 0;    // given back to the sink
  // Ring entries written before the command that complete with it (10.10, 10.13, 10.14): the Barrier commands and the InitBuffer that share
  // its event value. They are not reported to the sink; the command's completion frees their ring entries too.
  uint64_t prefix[kMaxPrefix] = {};
  uint32_t prefix_count = 0;
  uint32_t ring_entries() const { return prefix_count + 1; }
};

struct AgxReservation {
  uint32_t slot = event::kNoSlot;
  uint32_t base = 0;            // the queue's value before these commands; command i completes with base + 0x100 x (i + 1)
  uint32_t count = 0;
  uint32_t ring_entries = 0;    // ring entries reserved: the commands and their prefixes
  uint64_t stamp_gpu = 0;       // the slot's driver-visible stamp
  uint64_t fw_stamp_gpu = 0;    // the slot's firmware stamp
  uint64_t event_seq = 0;       // the work queue's sequence number of the first command (commands submitted on it before)
  uint32_t value(uint32_t i) const { return base + event::kValueStep * (i + 1); }
};

class AgxWorkQueue {
 public:
  AgxWorkQueue(AgxFirmwareSpace& space, allocators::IAllocator& allocator, FirmwareLayout layout)
      : space_(space), pending_(allocator), layout_(layout), combination_(combination_of(layout)) {}
  ~AgxWorkQueue() { (void)release(); }   // (Busy: the firmware may still use them; the address space frees them at shutdown)
  AgxWorkQueue(const AgxWorkQueue&) = delete;
  AgxWorkQueue& operator=(const AgxWorkQueue&) = delete;

  // Builds the ring, RingState, firmware buffer and QueueInfo for a `pipe_type` work queue of firmware priority `priority` (0..3).
  [[nodiscard]] Status create(const AgxQueueContext& context, uint32_t pipe_type, uint32_t priority, uint32_t queue_id);
  // Frees them. Only once nothing is pending and the firmware no longer uses the queue (its context was destroyed, 10.10). Busy otherwise.
  [[nodiscard]] Status release();
  bool created() const { return info_.valid(); }

  uint64_t queue_info_gpu() const { return info_.gpu; }
  uint32_t pipe_type() const { return pipe_type_; }
  uint32_t priority() const { return priority_; }

  // Step 1 of 10.10. Busy when the ring has no room for `ring_entries` entries (0: one per command), the slot already has 126 values
  // outstanding, or all 128 slots are taken: the caller waits for completions and tries again. Invalid for 0 commands, fewer ring entries
  // than commands, more than a command can carry, or a reservation still open.
  [[nodiscard]] Status reserve(AgxEventRouter& router, uint32_t commands, AgxReservation* out, uint32_t ring_entries = 0);
  // Steps 2 to 4: `commands` must be exactly the reservation's, with its values, and their ring entries the reserved number. The doorbell
  // goes through `firmware`.
  [[nodiscard]] Status submit(const AgxReservation& reservation, ArrayView<const AgxQueuedCommand> commands, AgxTxChannel& pipe,
                              IAgxFirmwareSender& firmware);
  // Gives an unused reservation back (its slot too, when nothing else is pending).
  void cancel(AgxEventRouter& router, const AgxReservation& reservation);

  uint32_t pending() const;
  uint32_t slot() const;
  uint32_t last_value() const;
  uint64_t event_seq() const;   // commands submitted on this work queue so far

 private:
  friend class AgxEventRouter;
  struct Pending {
    uint64_t cookie = 0;
    uint32_t value = 0;
    uint32_t ring_index = 0;
    uint32_t entries = 0;   // ring entries it holds (its prefixes and itself)
  };
  // (router and queue locks held)
  void complete_locked(uint32_t stamp, IAgxCompletionSink& sink);
  void fail_locked(uint32_t up_to, bool everything, Status error, IAgxCompletionSink& sink);
  void pop_locked(Status error, IAgxCompletionSink& sink);
  AgxFwView ring_state();

  AgxFirmwareSpace& space_;
  List<Pending> pending_;   // a ring of kRingEntries, head_ the oldest
  FirmwareLayout layout_;
  fw::Combination combination_;
  mutable kernel::Mutex lock_;
  AgxAllocation ring_, state_, buffer_, info_;
  uint32_t pipe_type_ = 0, priority_ = 0;
  uint32_t head_ = 0, count_ = 0;   // pending commands
  uint32_t ring_used_ = 0;          // ring entries the pending commands hold
  uint32_t wptr_ = 0;               // the next ring index
  uint32_t slot_ = event::kNoSlot, previous_slot_ = event::kNoSlot;
  uint32_t last_value_ = 0;         // the value the last reserved command completes with
  uint32_t reserved_ = 0;           // commands reserved, not yet submitted
  uint32_t reserved_entries_ = 0;   // their ring entries
  uint64_t event_seq_ = 0;          // commands submitted so far (10.12 event_seq)
  bool submitted_once_ = false;
};

// Event slot -> work queue, and the completion of everything a Flag message names (10.12) or an error fails (14.2).
class AgxEventRouter {
 public:
  explicit AgxEventRouter(AgxEventSlots& slots) : slots_(slots) {}

  // A Flag message: every set bit's slot is completed up to its stamp.
  void flagged(const uint32_t (&masks)[4], IAgxCompletionSink& sink);
  // One slot (a Flag bit, or a poll after a lost message).
  void complete_slot(uint32_t slot, IAgxCompletionSink& sink);
  // Fails the commands of `slot` whose value is at or below `value` (14.2 steps 3 and 5).
  void fail_slot(uint32_t slot, uint32_t value, Status error, IAgxCompletionSink& sink);
  // Every pending command of every queue (14.3: the coprocessor crashed).
  void fail_all(Status error, IAgxCompletionSink& sink);
  AgxWorkQueue* queue_of(uint32_t slot);
  // The QueueInfo address of the work queue owning `slot`, read under the routing lock (0 when none): a value the caller may keep after
  // the queue lets the slot go, unlike the pointer queue_of() gives.
  uint64_t queue_info_of(uint32_t slot);
  AgxEventSlots& slots() { return slots_; }

 private:
  friend class AgxWorkQueue;
  void release_if_drained_locked(AgxWorkQueue& queue);

  AgxEventSlots& slots_;
  kernel::Mutex lock_;
  AgxWorkQueue* queues_[event::kSlots] = {};
};

}  // namespace hardware::agx
