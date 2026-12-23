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

#include "AgxWorkQueue.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {
namespace W = fw::workqueue;
namespace E = fw::event;

// The priority records of 10.10, for firmware priorities 0..3.
constexpr AgxPriorityRecord kPriorityRecords[4] = {
    {0, 0, 0xffffffffffff0000ull, 1, 0, 1},
    {1, 1, 0xffffffff00000000ull, 0, 0, 0},
    {2, 2, 0xffff000000000000ull, 0, 0, 2},
    {3, 3, 0, 0, 0, 3},
};

void free_allocation(AgxFirmwareSpace& space, AgxKernelHeap heap, AgxAllocation& allocation) {
  if (allocation.valid()) (void)space.free(heap, allocation.gpu);
  allocation = AgxAllocation();
}

// A u64 the firmware reads, at `offset` of `memory`: the one place this file turns shared bytes into an atomic (8-byte aligned: the heaps
// hand out 0x80-aligned objects and every offset used is a multiple of 8).
uint64_t* word64(ByteView memory, uint64_t offset) { return reinterpret_cast<uint64_t*>(memory.subview(offset, 8).data()); }
}  // namespace

void AgxPriorityRecord::encode(ByteView out) const {
  ByteWriter w(out);
  w.le32(a);
  w.le32(b);
  w.le64(c);
  w.le32(d);
  w.le32(e);
  w.le32(f);
}

AgxPriorityRecord agx_priority_record(uint32_t firmware_priority, bool compute) {
  AgxPriorityRecord record = kPriorityRecords[firmware_priority & 3];
  if (compute) {
    record.a = 0;
    record.f = 1;
  }
  return record;
}

Status agx_firmware_priority(uint32_t user_priority, uint32_t* out) {
  if (user_priority > 1) [[unlikely]] return Status::Invalid;   // high and real-time are refused (17.4)
  *out = 3 - user_priority;
  return Status::Ok;
}

// --- AgxQueueContext

Status AgxQueueContext::create(uint32_t queue_id) {
  if (created()) [[unlikely]] return Status::Invalid;
  const fw::Combination c = combination_;
  Status status = space_.allocate(AgxKernelHeap::Shared, W::GpuContextData::kLayout.bytes(c), AgxHeap::kGranule, &context_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, E::NotifierList::kLayout.bytes(c), AgxHeap::kGranule, &notifier_list_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Private, E::Notifier::kLayout.bytes(c), AgxHeap::kGranule, &notifier_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, wq::kThresholdBytes, AgxHeap::kGranule, &threshold_);
  if (status != Status::Ok) [[unlikely]] {
    release();
    return status;
  }
  // GpuContextData (10.10): bytes 0, 1 and 0x1e 0xff, 5 = 1, 0x23 = 2, the rest zero.
  AgxFwView context(context_.cpu, W::GpuContextData::kLayout, c);
  context.set(W::GpuContextData::unk_0, 0xff);
  context.set(W::GpuContextData::unk_1, 0xff);
  context.set(W::GpuContextData::unk_4, 0);
  context.set(W::GpuContextData::unk_5, 1);
  context.set(W::GpuContextData::unk_1e, 0xff);
  context.set(W::GpuContextData::unk_23, 2);
  // NotifierList: a list head whose next points to itself.
  AgxFwView list(notifier_list_.cpu, E::NotifierList::kLayout, c);
  AgxFwView head = list.sub<E::LinkedListHead>(E::NotifierList::list_head);
  head.set(E::LinkedListHead::next, notifier_list_.gpu + list.offset_of(E::NotifierList::list_head));
  list.absorb(head);
  // Notifier (13.1): threshold, generation = queue id, cur_count 0, unk_10 0x50; the state's unk_buf 0xff from 13.0b4.
  AgxFwView notifier(notifier_.cpu, E::Notifier::kLayout, c);
  notifier.set(E::Notifier::threshold, threshold_.gpu);
  notifier.set(E::Notifier::generation, queue_id);
  notifier.set(E::Notifier::cur_count, 0);
  notifier.set(E::Notifier::unk_10, 0x50);
  AgxFwView state = notifier.sub<E::NotifierState>(E::Notifier::state);
  if (state.has(E::NotifierState::unk_buf)) {
    state.field_bytes(E::NotifierState::unk_buf).fill(0xff);
    notifier_buf_gpu_ = notifier_.gpu + notifier.offset_of(E::Notifier::state) + state.offset_of(E::NotifierState::unk_buf);
  }
  notifier.absorb(state);
  if (!context.ok() || !list.ok() || !notifier.ok()) [[unlikely]] {
    release();
    return Status::Invalid;
  }
  return Status::Ok;
}

void AgxQueueContext::release() {
  free_allocation(space_, AgxKernelHeap::Shared, context_);
  AgxAllocation kept = release_keeping_context();
  (void)kept;
}

AgxAllocation AgxQueueContext::release_keeping_context() {
  free_allocation(space_, AgxKernelHeap::Shared, notifier_list_);
  free_allocation(space_, AgxKernelHeap::Private, notifier_);
  free_allocation(space_, AgxKernelHeap::Shared, threshold_);
  const AgxAllocation context = context_;
  context_ = AgxAllocation();
  notifier_buf_gpu_ = 0;
  return context;
}

AgxContextBytes AgxQueueContext::context_bytes() const {
  AgxContextBytes bytes;
  if (!context_.valid()) [[unlikely]] return bytes;
  const ByteView c = context_.cpu;
  bytes.byte0 = __atomic_load_n(&c[0], __ATOMIC_ACQUIRE);
  bytes.byte1 = __atomic_load_n(&c[1], __ATOMIC_ACQUIRE);
  bytes.byte4 = __atomic_load_n(&c[4], __ATOMIC_ACQUIRE);
  bytes.byte23 = __atomic_load_n(&c[0x23], __ATOMIC_ACQUIRE);
  return bytes;
}

void AgxQueueContext::add_threshold(uint64_t amount) {
  if (threshold_.valid()) __atomic_fetch_add(word64(threshold_.cpu, 0), amount, __ATOMIC_ACQ_REL);
}

uint64_t AgxQueueContext::threshold() const { return threshold_.valid() ? __atomic_load_n(word64(threshold_.cpu, 0), __ATOMIC_ACQUIRE) : 0; }

// --- AgxWorkQueue

Status AgxWorkQueue::create(const AgxQueueContext& context, uint32_t pipe_type, uint32_t priority, uint32_t queue_id) {
  if (created() || !context.created() || pipe_type > wq::kPipeCompute || priority > 3) [[unlikely]] return Status::Invalid;
  const fw::Combination c = combination_;
  if (!pending_.resize(wq::kRingEntries)) [[unlikely]] return Status::OutOfMemory;
  Status status = space_.allocate(AgxKernelHeap::Shared, uint64_t{wq::kRingEntries} * 8, AgxHeap::kGranule, &ring_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, W::RingState::kLayout.bytes(c), AgxHeap::kGranule, &state_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Private, wq::kGpuBufferBytes, AgxHeap::kGranule, &buffer_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Private, W::QueueInfo::kLayout.bytes(c), AgxHeap::kGranule, &info_);
  if (status != Status::Ok) [[unlikely]] {
    (void)release();
    return status;
  }
  pipe_type_ = pipe_type;
  priority_ = priority;
  AgxFwView state(state_.cpu, W::RingState::kLayout, c);
  state.set(W::RingState::rb_size, wq::kRingEntries);
  AgxFwView info(info_.cpu, W::QueueInfo::kLayout, c);
  info.set(W::QueueInfo::state, state_.gpu);
  info.set(W::QueueInfo::ring, ring_.gpu);
  info.set(W::QueueInfo::notifier_list, context.notifier_list_gpu());
  info.set(W::QueueInfo::gpu_buf, buffer_.gpu);
  info.set_signed(W::QueueInfo::event_id, -1);
  uint8_t record[wq::kPriorityRecordBytes];
  agx_priority_record(priority, pipe_type == wq::kPipeCompute).encode(ByteView(record, sizeof(record)));
  info.set_bytes(W::QueueInfo::priority, ConstByteView(record, sizeof(record)));
  info.set_signed(W::QueueInfo::unk_4c, -1);
  info.set(W::QueueInfo::uuid, queue_id);
  info.set_signed(W::QueueInfo::unk_54, -1);
  info.set(W::QueueInfo::gpu_context, context.context_gpu());
  if (!state.ok() || !info.ok()) [[unlikely]] {
    (void)release();
    return Status::Invalid;
  }
  head_ = count_ = wptr_ = reserved_ = reserved_entries_ = ring_used_ = 0;
  slot_ = previous_slot_ = event::kNoSlot;
  last_value_ = 0;
  event_seq_ = 0;
  submitted_once_ = false;
  return Status::Ok;
}

Status AgxWorkQueue::release() {
  {
    kernel::ScopedMutex guard(lock_);
    if (count_ != 0 || reserved_ != 0 || slot_ != event::kNoSlot) [[unlikely]] return Status::Busy;
  }
  free_allocation(space_, AgxKernelHeap::Private, info_);
  free_allocation(space_, AgxKernelHeap::Private, buffer_);
  free_allocation(space_, AgxKernelHeap::Shared, state_);
  free_allocation(space_, AgxKernelHeap::Shared, ring_);
  return Status::Ok;
}

AgxFwView AgxWorkQueue::ring_state() { return AgxFwView(state_.cpu, W::RingState::kLayout, combination_); }

uint32_t AgxWorkQueue::pending() const {
  kernel::ScopedMutex guard(lock_);
  return count_;
}
uint32_t AgxWorkQueue::slot() const {
  kernel::ScopedMutex guard(lock_);
  return slot_;
}
uint32_t AgxWorkQueue::last_value() const {
  kernel::ScopedMutex guard(lock_);
  return last_value_;
}
uint64_t AgxWorkQueue::event_seq() const {
  kernel::ScopedMutex guard(lock_);
  return event_seq_;
}

Status AgxWorkQueue::reserve(AgxEventRouter& router, uint32_t commands, AgxReservation* out, uint32_t ring_entries) {
  *out = AgxReservation();
  const uint32_t entries = ring_entries == 0 ? commands : ring_entries;
  // More than the ring or a slot can ever hold would wait for ever.
  if (!created() || commands == 0 || commands >= wq::kMaxOutstandingValues || entries >= wq::kRingEntries - 1 || entries < commands ||
      entries - commands > commands * AgxQueuedCommand::kMaxPrefix) [[unlikely]]
    return Status::Invalid;
  kernel::ScopedMutex routing(router.lock_);
  kernel::ScopedMutex guard(lock_);
  if (reserved_ != 0) [[unlikely]] return Status::Invalid;
  if (wq::kRingEntries - ring_used_ - 1 <= entries) return Status::Busy;   // the ring is full: wait for the oldest command
  AgxEventSlots& slots = router.slots_;
  if (slot_ == event::kNoSlot) {
    uint32_t slot = event::kNoSlot;
    const Status acquired = slots.acquire(info_.gpu, previous_slot_, &slot);
    if (acquired != Status::Ok) return acquired;   // Busy: all 128 slots in use
    slot_ = slot;
    router.queues_[slot] = this;
    last_value_ = slots.stamp(slot);   // the values continue from what the firmware last wrote
  }
  const int32_t outstanding = event::distance(last_value_, slots.stamp(slot_));
  if (outstanding < 0 || static_cast<uint32_t>(outstanding) + commands >= wq::kMaxOutstandingValues) return Status::Busy;
  out->slot = slot_;
  out->base = last_value_;
  out->count = commands;
  out->ring_entries = entries;
  out->stamp_gpu = slots.stamp_address(slot_);
  out->fw_stamp_gpu = slots.firmware_stamp_address(slot_);
  out->event_seq = event_seq_;
  last_value_ += event::kValueStep * commands;
  reserved_ = commands;
  reserved_entries_ = entries;
  return Status::Ok;
}

void AgxWorkQueue::cancel(AgxEventRouter& router, const AgxReservation& reservation) {
  kernel::ScopedMutex routing(router.lock_);
  kernel::ScopedMutex guard(lock_);
  if (reserved_ == 0 || reservation.count != reserved_ || reservation.slot != slot_) [[unlikely]] return;
  last_value_ = reservation.base;
  reserved_ = reserved_entries_ = 0;
  router.release_if_drained_locked(*this);
}

Status AgxWorkQueue::submit(const AgxReservation& reservation, ArrayView<const AgxQueuedCommand> commands, AgxTxChannel& pipe, IAgxFirmwareSender& firmware) {
  kernel::ScopedMutex guard(lock_);
  if (reserved_ == 0 || reservation.count != reserved_ || reservation.ring_entries != reserved_entries_ || reservation.slot != slot_ ||
      commands.size() != reservation.count) [[unlikely]]
    return Status::Invalid;
  uint32_t entries = 0;
  for (uint32_t i = 0; i < reservation.count; ++i) {
    const AgxQueuedCommand& command = commands[i];
    if (command.gpu == 0 || (command.gpu & 3) != 0 || command.value != reservation.value(i) || command.prefix_count > AgxQueuedCommand::kMaxPrefix) [[unlikely]]
      return Status::Invalid;
    for (uint32_t p = 0; p < command.prefix_count; ++p)
      if (command.prefix[p] == 0 || (command.prefix[p] & 3) != 0) [[unlikely]] return Status::Invalid;
    entries += command.ring_entries();
  }
  if (entries != reserved_entries_) [[unlikely]] return Status::Invalid;
  // Step 2: the command addresses into the ring, each after the entries that complete with it.
  for (const AgxQueuedCommand& command : commands) {
    for (uint32_t p = 0; p < command.prefix_count; ++p) {
      __atomic_store_n(word64(ring_.cpu, uint64_t{wptr_} * 8), command.prefix[p], __ATOMIC_RELAXED);
      wptr_ = (wptr_ + 1) % wq::kRingEntries;
    }
    __atomic_store_n(word64(ring_.cpu, uint64_t{wptr_} * 8), command.gpu, __ATOMIC_RELAXED);
    Pending& entry = pending_[(head_ + count_) % wq::kRingEntries];
    entry.cookie = command.cookie;
    entry.value = command.value;
    entry.ring_index = wptr_;
    entry.entries = command.ring_entries();
    ++count_;
    wptr_ = (wptr_ + 1) % wq::kRingEntries;
  }
  ring_used_ += entries;
  reserved_ = reserved_entries_ = 0;
  event_seq_ += reservation.count;
  // Step 3: cpu_wptr with release ordering (the store32 of the view).
  AgxFwView state = ring_state();
  state.store32(W::RingState::cpu_wptr, wptr_);
  // Step 4: RunWorkQueue and the pipe's doorbell. On failure the commands stay queued: a later RunWorkQueue names them as well, and an error
  // or a crash fails them.
  uint8_t bytes[0x40] = {};
  const uint32_t message_bytes = run_work_queue_message_bytes(layout_);
  ByteWriter w(ByteView(bytes, message_bytes));
  w.le32(pipe_type_);
  w.le64(info_.gpu);
  w.le32(wptr_);
  w.le32(slot_);
  w.u8(submitted_once_ ? 0 : 1);
  w.zeros(w.space());
  if (!w.ok() || !state.ok()) [[unlikely]] return Status::Invalid;
  uint32_t index = 0;
  Status status = pipe.send(ConstByteView(bytes, message_bytes), &index);
  if (status == Status::Ok) status = firmware.send(fwmsg::kEndpointDoorbell, fwmsg::doorbell(fwmsg::pipe_doorbell(pipe_type_, priority_)));
  if (status != Status::Ok) [[unlikely]] return status;
  submitted_once_ = true;
  return Status::Ok;
}

void AgxWorkQueue::pop_locked(Status error, IAgxCompletionSink& sink) {
  const Pending entry = pending_[head_];
  head_ = (head_ + 1) % wq::kRingEntries;
  --count_;
  ring_used_ -= entry.entries;
  AgxFwView state = ring_state();
  state.store32(W::RingState::cpu_freeptr, (entry.ring_index + 1) % wq::kRingEntries);
  sink.completed(entry.cookie, error);
}

void AgxWorkQueue::complete_locked(uint32_t stamp, IAgxCompletionSink& sink) {
  while (count_ != 0 && event::reached(stamp, pending_[head_].value)) pop_locked(Status::Ok, sink);
}

void AgxWorkQueue::fail_locked(uint32_t up_to, bool everything, Status error, IAgxCompletionSink& sink) {
  while (count_ != 0 && (everything || event::reached(up_to, pending_[head_].value))) pop_locked(error, sink);
}

// --- AgxEventRouter

void AgxEventRouter::release_if_drained_locked(AgxWorkQueue& queue) {
  if (queue.count_ != 0 || queue.reserved_ != 0 || queue.slot_ == event::kNoSlot) return;
  const uint32_t slot = queue.slot_;
  (void)slots_.release(slot, queue.info_.gpu);
  queues_[slot] = nullptr;
  queue.previous_slot_ = slot;
  queue.slot_ = event::kNoSlot;
}

void AgxEventRouter::complete_slot(uint32_t slot, IAgxCompletionSink& sink) {
  if (slot >= event::kSlots) [[unlikely]] return;
  kernel::ScopedMutex routing(lock_);
  AgxWorkQueue* queue = queues_[slot];
  if (queue == nullptr) return;   // a slot nobody holds (a late flag): nothing pending on it
  kernel::ScopedMutex guard(queue->lock_);
  queue->complete_locked(slots_.stamp(slot), sink);
  release_if_drained_locked(*queue);
}

void AgxEventRouter::flagged(const uint32_t (&masks)[4], IAgxCompletionSink& sink) {
  agx_for_each_flagged_slot(masks, [&](uint32_t slot) { complete_slot(slot, sink); });
}

void AgxEventRouter::fail_slot(uint32_t slot, uint32_t value, Status error, IAgxCompletionSink& sink) {
  if (slot >= event::kSlots) [[unlikely]] return;
  kernel::ScopedMutex routing(lock_);
  AgxWorkQueue* queue = queues_[slot];
  if (queue == nullptr) return;
  kernel::ScopedMutex guard(queue->lock_);
  queue->complete_locked(slots_.stamp(slot), sink);   // what did finish completes normally first
  queue->fail_locked(value, false, error, sink);
  release_if_drained_locked(*queue);
}

void AgxEventRouter::fail_all(Status error, IAgxCompletionSink& sink) {
  kernel::ScopedMutex routing(lock_);
  for (AgxWorkQueue* queue : queues_) {
    if (queue == nullptr) continue;
    kernel::ScopedMutex guard(queue->lock_);
    queue->fail_locked(0, true, error, sink);
    release_if_drained_locked(*queue);
  }
}

AgxWorkQueue* AgxEventRouter::queue_of(uint32_t slot) {
  if (slot >= event::kSlots) [[unlikely]] return nullptr;
  kernel::ScopedMutex routing(lock_);
  return queues_[slot];
}

uint64_t AgxEventRouter::queue_info_of(uint32_t slot) {
  if (slot >= event::kSlots) [[unlikely]] return 0;
  kernel::ScopedMutex routing(lock_);
  const AgxWorkQueue* queue = queues_[slot];
  return queue != nullptr ? queue->queue_info_gpu() : 0;
}

}  // namespace hardware::agx
