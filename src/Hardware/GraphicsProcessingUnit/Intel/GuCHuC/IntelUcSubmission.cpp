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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareTable.hpp"

namespace hardware::intel_uc {

namespace {

constexpr uint8_t kMaxGucClass = 6;   // paging (8.4)
constexpr uint32_t kMaxTailQw = 0x7FF;   // 11 bits (10.4 dword 2 bits 28:18)

constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t fast(uint16_t action) { return hxg_request(HxgType::FastRequest, action); }

// The first index in [from, limit) whose bit equals `value`, or limit.
uint32_t scan(const uint64_t* words, uint32_t from, uint32_t limit, bool value) {
  uint32_t bit = from;
  while (bit < limit) {
    const uint64_t word = value ? words[bit / 64] : ~words[bit / 64];
    const uint64_t masked = word & (~uint64_t{0} << (bit % 64));
    if (masked) {
      const uint32_t found = (bit & ~63u) + static_cast<uint32_t>(__builtin_ctzll(masked));
      return found < limit ? found : limit;
    }
    bit = (bit & ~63u) + 64;
  }
  return limit;
}

}  // namespace

const char* uc_submit_status_name(UcSubmitStatus status) {
  switch (status) {
    case UcSubmitStatus::Ok: return "ok";
    case UcSubmitStatus::BadArgument: return "bad argument";
    case UcSubmitStatus::NoIds: return "no free context ids";
    case UcSubmitStatus::OutOfMemory: return "out of memory";
    case UcSubmitStatus::WrongState: return "wrong context state";
    case UcSubmitStatus::Banned: return "context banned";
    case UcSubmitStatus::Transport: return "CT channel refused the message";
    case UcSubmitStatus::NotSupported: return "not supported by this interface";
    case UcSubmitStatus::QueueTimeout: return "queue timeout";
    case UcSubmitStatus::QueueError: return "work queue error";
  }
  return "?";
}

// --- UcGucIdAllocator

bool UcGucIdAllocator::init(uint32_t first, uint32_t count) {
  kernel::ScopedMutex guard(mutex_);
  if (count == 0 || first >= kUcGucIdCount || count > kUcGucIdCount - first) [[unlikely]] return false;
  for (uint64_t& word : bits_) word = 0;
  first_ = first;
  count_ = count;
  used_ = 0;
  return true;
}

void UcGucIdAllocator::set_range(uint32_t from, uint32_t count, bool value) {
  for (uint32_t bit = from; bit < from + count; ++bit) {
    const uint64_t mask = uint64_t{1} << (bit % 64);
    bits_[bit / 64] = value ? (bits_[bit / 64] | mask) : (bits_[bit / 64] & ~mask);
  }
}

uint32_t UcGucIdAllocator::find_run(uint32_t count) const {
  const uint32_t limit = first_ + count_;
  uint32_t at = first_;
  while (at < limit) {
    const uint32_t start = scan(bits_, at, limit, false);
    if (start == limit || limit - start < count) return count_;
    const uint32_t end = scan(bits_, start, start + count, true);
    if (end - start >= count) return start - first_;
    at = end;
  }
  return count_;
}

bool UcGucIdAllocator::reserve(uint32_t count, uint32_t* first_id) {
  kernel::ScopedMutex guard(mutex_);
  if (count == 0 || count > count_) [[unlikely]] return false;
  const uint32_t index = find_run(count);
  if (index == count_) return false;
  set_range(first_ + index, count, true);
  used_ += count;
  *first_id = first_ + index;
  return true;
}

bool UcGucIdAllocator::release(uint32_t first_id, uint32_t count) {
  kernel::ScopedMutex guard(mutex_);
  if (count == 0 || first_id < first_ || first_id - first_ > count_ || count > count_ - (first_id - first_)) [[unlikely]] return false;
  for (uint32_t bit = first_id; bit < first_id + count; ++bit)
    if (!is_set(bit)) [[unlikely]] return false;
  set_range(first_id, count, false);
  used_ -= count;
  return true;
}

uint32_t UcGucIdAllocator::used() const {
  kernel::ScopedMutex guard(mutex_);
  return used_;
}

// --- UcWorkQueue

bool UcWorkQueue::attach(ByteView scratch, uint64_t scratch_ggtt, UcWqLayout layout) {
  geometry_ = uc_wq_geometry(layout);
  if (scratch.size() < geometry_.scratch_bytes || (scratch_ggtt & 63) != 0 || scratch_ggtt > 0xFFFFFFFFull - geometry_.scratch_bytes) [[unlikely]]
    return false;
  words_ = UcSharedDwords(scratch.first(geometry_.scratch_bytes));
  scratch_ggtt_ = scratch_ggtt;
  tail_ = 0;
  return words_.valid();
}

void UcWorkQueue::reset(uint32_t guc_id, uint32_t priority, uint32_t engine_presence) {
  if (!words_.valid()) [[unlikely]] return;
  words_.fill(0, geometry_.ring / 4, 0);
  tail_ = 0;
  if (geometry_.head == 12) {   // v69 process descriptor
    words_.store(0, guc_id);                                  // stage_id
    words_.store(24 / 4, lo(ring_ggtt()));                    // wq_base_addr
    words_.store(28 / 4, hi(ring_ggtt()));
    words_.store(32 / 4, geometry_.ring_bytes);               // wq_size_bytes
    words_.store(40 / 4, engine_presence);
    words_.store(44 / 4, priority);
  }
  words_.store(geometry_.status / 4, kUcWqStatusActive);
  UcSharedDwords::publish_fence();
}

uint32_t UcWorkQueue::space() const {
  const uint32_t head = words_.load(geometry_.head / 4);
  return (head - tail_ - 1) & (geometry_.ring_bytes - 1);
}

UcWqStatus UcWorkQueue::append(driver::ITimeSource& time, uint32_t parent_descriptor_low, uint32_t guc_id, ArrayView<const uint32_t> tails_qw) {
  if (!words_.valid() || tails_qw.empty() || tails_qw.size() > kUcMaxParallelWidth || guc_id > 0xFFFF) [[unlikely]] return UcWqStatus::BadArgument;
  for (const uint32_t tail : tails_qw)
    if (tail > kMaxTailQw) [[unlikely]] return UcWqStatus::BadArgument;
  const uint32_t width = static_cast<uint32_t>(tails_qw.size());
  const uint32_t item_bytes = (width + 3) * 4;
  const uint32_t ring = geometry_.ring / 4;

  // Waits until `bytes` are free, re-reading the GuC's head; backs off from 10 us to 10 ms, up to 2 s.
  auto wait_for = [&](uint32_t bytes) -> UcWqStatus {
    const uint64_t start = time.now_us();
    uint64_t step = 10;
    for (;;) {
      UcSharedDwords::consume_fence();
      const uint32_t status = words_.load(geometry_.status / 4);
      const uint32_t head = words_.load(geometry_.head / 4);
      if (status != kUcWqStatusActive || head >= geometry_.ring_bytes || (head & 3) != 0) [[unlikely]] return UcWqStatus::NotActive;
      if (space() >= bytes) return UcWqStatus::Ok;
      if (time.now_us() - start >= kUcWqSpaceTimeoutUs) [[unlikely]] return UcWqStatus::Timeout;
      time.delay_us(step);
      step = step < 10'000 ? step * 2 : step;
    }
  };

  const uint32_t until_wrap = geometry_.ring_bytes - tail_;
  if (item_bytes > until_wrap) {
    // 1. A no-op item fills the rest of the ring (its length counts the dwords after its header).
    const UcWqStatus status = wait_for(until_wrap);
    if (status != UcWqStatus::Ok) [[unlikely]] return status;
    words_.store(ring + tail_ / 4, kUcWqTypeNoop | ((until_wrap / 4 - 1) << 16));
    tail_ = 0;
  }
  // 2. Space for the item.
  const UcWqStatus status = wait_for(item_bytes);
  if (status != UcWqStatus::Ok) [[unlikely]] return status;
  // 3. The item: header, parent descriptor, guc_id and the parent's tail, fence id 0, the children's tails.
  uint32_t at = ring + tail_ / 4;
  words_.store(at++, kUcWqTypeMultiLrc | ((width + 2) << 16));
  words_.store(at++, parent_descriptor_low);
  words_.store(at++, (guc_id & 0xFFFF) | (tails_qw[0] << 18));
  words_.store(at++, 0);
  for (uint32_t i = 1; i < width; ++i) words_.store(at++, tails_qw[i]);
  tail_ = (tail_ + item_bytes) & (geometry_.ring_bytes - 1);
  UcSharedDwords::publish_fence();
  words_.store(geometry_.tail / 4, tail_);
  UcSharedDwords::publish_fence();
  return UcWqStatus::Ok;
}

// --- UcContextGroup

bool UcContextGroup::attach(ByteView cgp, uint64_t cgp_ggtt) {
  if (cgp.size() < kUcCgpBytes || (cgp_ggtt & (kUcCgpBytes - 1)) != 0) [[unlikely]] return false;
  words_ = UcSharedDwords(cgp.first(kUcCgpBytes));
  ggtt_ = cgp_ggtt;
  return words_.valid();
}

void UcContextGroup::reset() {
  if (!words_.valid()) [[unlikely]] return;
  words_.fill(0, kUcCgpBytes / 4, 0);
  words_.store(0, 1u << 8);   // version: major 1 in bits 15:8
}

bool UcContextGroup::write_entry(uint32_t position, uint32_t descriptor_low, uint32_t primary_guc_id) {
  if (!words_.valid() || position >= kUcCgpPositions) [[unlikely]] return false;
  words_.store(32 + 2 * position, descriptor_low);
  words_.store(33 + 2 * position, primary_guc_id);
  const uint64_t bitmap = uint64_t{1} << position;
  words_.store(16, lo(bitmap));
  words_.store(17, hi(bitmap));
  UcSharedDwords::publish_fence();
  return true;
}

// --- UcSubmission

UcSubmission::UcSubmission(allocators::IAllocator& allocator, UcCtChannel& ct, driver::ITimeSource& time, const UcVersion& submission,
                           bool i915_layout)
    : ct_(ct),
      time_(time),
      v69_(uc_submission_is_v69(submission)),
      i915_layout_(i915_layout),
      table_(allocator) {}

UcSubmitStatus UcSubmission::init(IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top, uint32_t first_id, uint32_t count) {
  if (!ids_.init(first_id, count)) [[unlikely]] return UcSubmitStatus::BadArgument;
  if (v69_) {
    const uint64_t bytes = (uint64_t{kUcGucIdCount} * kUcV69DescriptorBytes + 4095) & ~uint64_t{4095};
    if (!pool_.allocate(ggtt, bytes, UcMemoryPlace::System, ggtt_floor, ggtt_top)) [[unlikely]] return UcSubmitStatus::OutOfMemory;
  }
  return UcSubmitStatus::Ok;
}

void UcSubmission::release() { pool_.release(); }

UcGucContext* UcSubmission::lookup_locked(uint32_t guc_id) {
  UcGucContext** found = table_.find(guc_id);
  return found ? *found : nullptr;
}

UcGucContext* UcSubmission::find(uint32_t guc_id) {
  kernel::ScopedMutex guard(mutex_);
  return lookup_locked(guc_id);
}

uint32_t UcSubmission::contexts() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(table_.count());
}

UcSubmissionCounters UcSubmission::counters() const {
  kernel::ScopedMutex guard(mutex_);
  return counters_;
}

UcSubmitStatus UcSubmission::send(ArrayView<const uint32_t> message, uint32_t credit) {
  const UcCtStatus status = ct_.send_fast(message, credit, UcCtWait::Yes);
  if (status == UcCtStatus::Ok) return UcSubmitStatus::Ok;
  return status == UcCtStatus::BadRequest ? UcSubmitStatus::BadArgument : UcSubmitStatus::Transport;
}

void UcSubmission::write_v69_descriptor(const UcGucContext& context, uint32_t guc_id, uint64_t descriptor, bool parent) {
  const ByteView bytes = pool_.cpu().subview(uint64_t{guc_id} * kUcV69DescriptorBytes, kUcV69DescriptorBytes);
  const UcSharedDwords d(bytes);
  d.fill(0, kUcV69DescriptorBytes / 4, 0);
  d.store(0x00 / 4, lo(descriptor));   // hw_context_desc
  d.store(0x0C / 4, context.submit_mask);
  d.store(0x10 / 4, context.guc_class);
  d.store(0x14 / 4, uc_guc_priority(context.policies.priority));
  if (parent && context.work_queue) {
    d.store(0x18 / 4, lo(context.work_queue->descriptor_ggtt()));   // process_desc
    d.store(0x1C / 4, lo(context.work_queue->ring_ggtt()));         // wq_addr
    d.store(0x20 / 4, context.work_queue->geometry().ring_bytes);
  }
  d.store(0x24 / 4, 1);   // context_flags: kernel-mode driver context
  d.store(0x28 / 4, context.policies.quantum_us);
  d.store(0x2C / 4, context.policies.preempt_timeout_us);
  d.store(0x30 / 4, context.policies.preempt_to_idle ? 1u : 0u);
  UcSharedDwords::publish_fence();
  pool_.cpu_wrote(bytes);
}

UcSubmitStatus UcSubmission::send_registration(UcGucContext& context) {
  const uint32_t id = context.guc_id_;
  uint32_t message[3 + 2 * kUcMaxParallelWidth + 9] = {};
  uint32_t n = 0;
  if (v69_) {
    write_v69_descriptor(context, id, context.descriptor, true);
    for (uint32_t i = 1; i < context.width; ++i) write_v69_descriptor(context, id + i, context.child_descriptors[i - 1], false);
    const uint64_t pool = pool_.ggtt();
    if (context.kind == UcContextKind::Single) {
      message[n++] = fast(abi::kActionRegisterContext);
      message[n++] = id;
      message[n++] = lo(pool + uint64_t{id} * kUcV69DescriptorBytes);
    } else {
      message[n++] = fast(abi::kActionRegisterContextMultiLrc);
      message[n++] = id;
      message[n++] = context.width;
      for (uint32_t i = 0; i < context.width; ++i) message[n++] = lo(pool + uint64_t{id + i} * kUcV69DescriptorBytes);
    }
    return send(ArrayView<const uint32_t>(message, n), 0);
  }
  const uint32_t flags = 1u | (uint32_t{context.type} << 1);
  if (context.kind == UcContextKind::MultiQueuePrimary) {
    message[n++] = fast(abi::kActionRegisterContextMultiQueue);
    message[n++] = flags;
    message[n++] = id;
    message[n++] = context.guc_class;
    message[n++] = context.submit_mask;
    message[n++] = 0;
    message[n++] = lo(context.group->ggtt());
    message[n++] = hi(context.group->ggtt());
    return send(ArrayView<const uint32_t>(message, n), kUcCgpSyncCredit);
  }
  const bool parallel = context.kind == UcContextKind::Parallel;
  message[n++] = fast(parallel ? abi::kActionRegisterContextMultiLrc : abi::kActionRegisterContext);
  message[n++] = flags;
  message[n++] = id;
  message[n++] = context.guc_class;
  message[n++] = context.submit_mask;
  const uint64_t wq_desc = parallel ? context.work_queue->descriptor_ggtt() : 0;
  const uint64_t wq_base = parallel ? context.work_queue->ring_ggtt() : 0;
  message[n++] = lo(wq_desc);
  message[n++] = hi(wq_desc);
  message[n++] = lo(wq_base);
  message[n++] = hi(wq_base);
  message[n++] = parallel ? context.work_queue->geometry().ring_bytes : 0;
  if (parallel) {
    message[n++] = context.width;
    message[n++] = lo(context.descriptor);
    message[n++] = hi(context.descriptor);
    for (uint32_t i = 1; i < context.width; ++i) {
      message[n++] = lo(context.child_descriptors[i - 1]);
      message[n++] = hi(context.child_descriptors[i - 1]);
    }
  } else {
    message[n++] = lo(context.descriptor);
    message[n++] = hi(context.descriptor);
  }
  return send(ArrayView<const uint32_t>(message, n), 0);
}

UcSubmitStatus UcSubmission::send_policies(const UcGucContext& context, uint8_t which) {
  const uint32_t id = context.guc_id_;
  const UcContextPolicies& p = context.policies;
  if (v69_) {
    if (which & (kUcPolicyPreemptToIdle | kUcPolicySlpc)) [[unlikely]] return UcSubmitStatus::NotSupported;
    struct Single {
      uint8_t bit;
      uint16_t action;
      uint32_t value;
    };
    const Single singles[3] = {{kUcPolicyPriority, abi::kActionV69SetContextPriority, uc_guc_priority(p.priority)},
                               {kUcPolicyQuantum, abi::kActionV69SetContextExecutionQuantum, p.quantum_us},
                               {kUcPolicyPreemptTimeout, abi::kActionV69SetContextPreemptionTimeout, p.preempt_timeout_us}};
    for (const Single& s : singles) {
      if (!(which & s.bit)) continue;
      const uint32_t message[3] = {fast(s.action), id, s.value};
      const UcSubmitStatus status = send(ArrayView<const uint32_t>(message, 3), 0);
      if (status != UcSubmitStatus::Ok) [[unlikely]] return status;
    }
    return UcSubmitStatus::Ok;
  }
  uint32_t message[2 + 2 * 5];
  uint32_t n = 0;
  message[n++] = fast(abi::kActionHost2gucUpdateContextPolicies);
  message[n++] = id;
  auto klv = [&](uint8_t bit, uint16_t key, uint32_t value) {
    if (!(which & bit)) return;
    message[n++] = klv_header(key, 1);
    message[n++] = value;
  };
  klv(kUcPolicyPriority, kUcPolicyKeyPriority, uc_guc_priority(p.priority));
  klv(kUcPolicyQuantum, kUcPolicyKeyQuantum, p.quantum_us);
  klv(kUcPolicyPreemptTimeout, kUcPolicyKeyPreemptTimeout, p.preempt_timeout_us);
  klv(kUcPolicyPreemptToIdle, kUcPolicyKeyPreemptToIdle, p.preempt_to_idle ? 1u : 0u);
  klv(kUcPolicySlpc, kUcPolicyKeySlpcFreq, p.slpc_flags);
  if (n == 2) return UcSubmitStatus::Ok;
  return send(ArrayView<const uint32_t>(message, n), 0);
}

UcSubmitStatus UcSubmission::register_context(UcGucContext& context) {
  // Validate the description.
  const bool parallel = context.kind == UcContextKind::Parallel, group = context.kind == UcContextKind::MultiQueuePrimary;
  if (context.guc_class > kMaxGucClass || context.submit_mask == 0 || context.type > 2) [[unlikely]] return UcSubmitStatus::BadArgument;
  if (parallel && (context.width < 2 || context.width > kUcMaxParallelWidth || !context.work_queue)) [[unlikely]] return UcSubmitStatus::BadArgument;
  if (!parallel && context.width != 1) [[unlikely]] return UcSubmitStatus::BadArgument;
  if (group && (!context.group || v69_)) [[unlikely]] return group && v69_ ? UcSubmitStatus::NotSupported : UcSubmitStatus::BadArgument;
  if (parallel && context.work_queue->geometry().head != uc_wq_geometry(work_queue_layout()).head) [[unlikely]] return UcSubmitStatus::BadArgument;

  // Ids: new ones, or the same ones again after a GT reset.
  bool fresh = false;
  {
    kernel::ScopedMutex guard(mutex_);
    const uint16_t state = context.state_;
    if (state & kUcCtxRegistered) [[unlikely]] return UcSubmitStatus::WrongState;
    if (context.guc_id_ != kUcGucIdInvalid && !(state & kUcCtxReset)) [[unlikely]] return UcSubmitStatus::WrongState;
    if (state & kUcCtxBanned) [[unlikely]] return UcSubmitStatus::Banned;
    if (context.guc_id_ == kUcGucIdInvalid) {
      uint32_t first = 0;
      if (!ids_.reserve(context.width, &first)) [[unlikely]] return UcSubmitStatus::NoIds;
      if (!table_.put(first, &context)) [[unlikely]] {
        (void)ids_.release(first, context.width);
        return UcSubmitStatus::OutOfMemory;
      }
      __atomic_store_n(&context.guc_id_, first, __ATOMIC_RELEASE);
      fresh = true;
    }
    uint16_t next = kUcCtxRegistered;
    if (group) {
      next |= kUcCtxGroupSyncPending;
      context.deadline_us_ = time_.now_us() + kUcCgpSyncTimeoutUs;
    }
    __atomic_store_n(&context.state_, next, __ATOMIC_RELEASE);
  }
  const uint32_t id = context.guc_id_;
  if (parallel) context.work_queue->reset(id, uc_guc_priority(context.policies.priority), 0);
  if (group) {
    context.group->reset();
    (void)context.group->write_entry(0, lo(context.descriptor), id);
  }

  UcSubmitStatus status = send_registration(context);
  if (status == UcSubmitStatus::Ok && !v69_) status = send_policies(context, kUcPoliciesAtRegistration);
  kernel::ScopedMutex guard(mutex_);
  if (status != UcSubmitStatus::Ok) [[unlikely]] {
    if (fresh) {
      (void)table_.remove(id);
      (void)ids_.release(id, context.width);
      __atomic_store_n(&context.guc_id_, kUcGucIdInvalid, __ATOMIC_RELEASE);
      __atomic_store_n(&context.state_, uint16_t{0}, __ATOMIC_RELEASE);
    } else {
      __atomic_store_n(&context.state_, kUcCtxReset, __ATOMIC_RELEASE);
    }
    return status;
  }
  ++counters_.registered;
  return UcSubmitStatus::Ok;
}

UcSubmitStatus UcSubmission::mode_set(UcGucContext& context, bool enable) {
  {
    kernel::ScopedMutex guard(mutex_);
    const uint16_t state = context.state_;
    // A banned context may still be disabled (before its deregistration), never enabled.
    if ((state & kUcCtxBanned) && enable) [[unlikely]] return UcSubmitStatus::Banned;
    if (!(state & kUcCtxRegistered) || (state & (kUcCtxDestroyed | kUcCtxPendingEnable | kUcCtxPendingDisable))) [[unlikely]]
      return UcSubmitStatus::WrongState;
    if (enable == ((state & kUcCtxEnabled) != 0)) [[unlikely]] return UcSubmitStatus::WrongState;
    context.deadline_us_ = time_.now_us() + kUcModeChangeTimeoutUs;
    __atomic_store_n(&context.state_, static_cast<uint16_t>(state | (enable ? kUcCtxPendingEnable : kUcCtxPendingDisable)), __ATOMIC_RELEASE);
  }
  const uint32_t message[3] = {fast(abi::kActionSchedContextModeSet), context.guc_id_, enable ? 1u : 0u};
  const UcSubmitStatus status = send(ArrayView<const uint32_t>(message, 3), kUcModeSetCredit);
  kernel::ScopedMutex guard(mutex_);
  if (status != UcSubmitStatus::Ok) [[unlikely]] {
    __atomic_store_n(&context.state_, static_cast<uint16_t>(context.state_ & ~(kUcCtxPendingEnable | kUcCtxPendingDisable)), __ATOMIC_RELEASE);
    return status;
  }
  ++counters_.mode_changes;
  return UcSubmitStatus::Ok;
}

UcSubmitStatus UcSubmission::enable(UcGucContext& context) {
  const UcSubmitStatus status = mode_set(context, true);
  if (status != UcSubmitStatus::Ok || context.kind != UcContextKind::Parallel) return status;
  const uint32_t message[2] = {fast(abi::kActionSchedContext), context.guc_id_};
  return send(ArrayView<const uint32_t>(message, 2), 0);
}

UcSubmitStatus UcSubmission::schedule(UcGucContext& context) {
  bool needs_enable = false;
  {
    kernel::ScopedMutex guard(mutex_);
    const uint16_t state = context.state_;
    if (state & kUcCtxBanned) [[unlikely]] return UcSubmitStatus::Banned;
    if (!(state & kUcCtxRegistered) || (state & (kUcCtxDestroyed | kUcCtxPendingDisable))) [[unlikely]] return UcSubmitStatus::WrongState;
    needs_enable = !(state & (kUcCtxEnabled | kUcCtxPendingEnable));
    if (!needs_enable) ++counters_.scheduled;
  }
  // Not enabled yet: the first submission enables it (10.3).
  if (needs_enable) return enable(context);
  const uint32_t message[2] = {fast(abi::kActionSchedContext), context.guc_id_};
  return send(ArrayView<const uint32_t>(message, 2), 0);
}

UcSubmitStatus UcSubmission::submit_parallel(UcGucContext& context, ArrayView<const uint32_t> tails_qw) {
  if (context.kind != UcContextKind::Parallel || !context.work_queue || tails_qw.size() != context.width) [[unlikely]]
    return UcSubmitStatus::BadArgument;
  {
    kernel::ScopedMutex guard(mutex_);
    const uint16_t state = context.state_;
    if (state & kUcCtxBanned) [[unlikely]] return UcSubmitStatus::Banned;
    if (!(state & kUcCtxRegistered) || (state & (kUcCtxDestroyed | kUcCtxPendingDisable))) [[unlikely]] return UcSubmitStatus::WrongState;
  }
  const UcWqStatus wq = context.work_queue->append(time_, lo(context.descriptor), context.guc_id_, tails_qw);
  if (wq == UcWqStatus::BadArgument) [[unlikely]] return UcSubmitStatus::BadArgument;
  if (wq == UcWqStatus::NotActive) [[unlikely]] return UcSubmitStatus::QueueError;
  if (wq == UcWqStatus::Timeout) [[unlikely]] {
    if (listener_) listener_->on_gt_reset(UcGtResetReason::WorkQueueTimeout, context.guc_id_, 0, 0);
    return UcSubmitStatus::QueueTimeout;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    ++counters_.wq_items;
  }
  return schedule(context);
}

UcSubmitStatus UcSubmission::disable(UcGucContext& context, bool preempt_now) {
  if (preempt_now) {
    // A 1 us preemption timeout first, so that the disable preempts at once (10.3).
    const uint32_t saved = context.policies.preempt_timeout_us;
    context.policies.preempt_timeout_us = 1;
    const UcSubmitStatus status = send_policies(context, kUcPolicyPreemptTimeout);
    context.policies.preempt_timeout_us = saved;
    if (status != UcSubmitStatus::Ok) [[unlikely]] return status;
  }
  return mode_set(context, false);
}

UcSubmitStatus UcSubmission::deregister(UcGucContext& context) {
  {
    kernel::ScopedMutex guard(mutex_);
    const uint16_t state = context.state_;
    if (!(state & kUcCtxRegistered) || (state & (kUcCtxEnabled | kUcCtxPendingEnable | kUcCtxPendingDisable | kUcCtxDestroyed))) [[unlikely]]
      return UcSubmitStatus::WrongState;
    __atomic_store_n(&context.state_, static_cast<uint16_t>(state | kUcCtxDestroyed), __ATOMIC_RELEASE);
  }
  const uint32_t message[2] = {fast(abi::kActionDeregisterContext), context.guc_id_};
  const UcSubmitStatus status = send(ArrayView<const uint32_t>(message, 2), kUcDeregisterCredit);
  if (status != UcSubmitStatus::Ok) [[unlikely]] {
    kernel::ScopedMutex guard(mutex_);
    __atomic_store_n(&context.state_, static_cast<uint16_t>(context.state_ & ~kUcCtxDestroyed), __ATOMIC_RELEASE);
  }
  return status;
}

UcSubmitStatus UcSubmission::update_policies(UcGucContext& context, uint8_t which) {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!(context.state_ & kUcCtxRegistered) || (context.state_ & kUcCtxDestroyed)) [[unlikely]] return UcSubmitStatus::WrongState;
  }
  return send_policies(context, which);
}

UcSubmitStatus UcSubmission::group_update(UcGucContext& primary, uint32_t position, uint32_t descriptor_low) {
  if (primary.kind != UcContextKind::MultiQueuePrimary || !primary.group || position == 0 || position >= kUcCgpPositions) [[unlikely]]
    return UcSubmitStatus::BadArgument;
  // Wait for the previous sync (1 s), draining the G2H ring meanwhile.
  const uint64_t start = time_.now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      const uint16_t state = primary.state_;
      if (state & kUcCtxBanned) [[unlikely]] return UcSubmitStatus::Banned;
      if (!(state & kUcCtxRegistered) || (state & kUcCtxDestroyed)) [[unlikely]] return UcSubmitStatus::WrongState;
      if (!(state & kUcCtxGroupSyncPending)) {
        primary.deadline_us_ = time_.now_us() + kUcCgpSyncTimeoutUs;
        __atomic_store_n(&primary.state_, static_cast<uint16_t>(state | kUcCtxGroupSyncPending), __ATOMIC_RELEASE);
        break;
      }
      if (time_.now_us() - start >= kUcCgpSyncTimeoutUs) [[unlikely]] {
        ban_locked(primary);
      }
    }
    if (primary.state() & kUcCtxBanned) [[unlikely]] {
      if (listener_) {
        listener_->on_banned(primary, UcBanReason::GroupSyncTimeout);
        listener_->on_gt_reset(UcGtResetReason::GroupSyncTimeout, primary.guc_id_, 0, 0);
      }
      return UcSubmitStatus::QueueTimeout;
    }
    (void)ct_.try_receive();
    time_.delay_us(kCtWaitPollUs);
  }
  if (!primary.group->write_entry(position, descriptor_low, primary.guc_id_)) [[unlikely]] return UcSubmitStatus::BadArgument;
  const uint32_t message[2] = {fast(abi::kActionMultiQueueContextCgpSync), primary.guc_id_};
  const UcSubmitStatus status = send(ArrayView<const uint32_t>(message, 2), kUcCgpSyncCredit);
  if (status != UcSubmitStatus::Ok) [[unlikely]] {
    kernel::ScopedMutex guard(mutex_);
    __atomic_store_n(&primary.state_, static_cast<uint16_t>(primary.state_ & ~kUcCtxGroupSyncPending), __ATOMIC_RELEASE);
  }
  return status;
}

void UcSubmission::ban_locked(UcGucContext& context) {
  if (context.state_ & kUcCtxBanned) return;
  // A banned context waits for nothing more from the GuC except its deregistration.
  const uint16_t cleared = static_cast<uint16_t>(context.state_ & ~(kUcCtxPendingEnable | kUcCtxPendingDisable | kUcCtxGroupSyncPending));
  __atomic_store_n(&context.state_, static_cast<uint16_t>(cleared | kUcCtxBanned), __ATOMIC_RELEASE);
  ++counters_.banned;
}

void UcSubmission::protocol_error(uint16_t action, uint32_t value) {
  {
    kernel::ScopedMutex guard(mutex_);
    ++counters_.protocol_errors;
  }
  if (listener_) listener_->on_gt_reset(UcGtResetReason::ProtocolError, action, value, 0);
}

void UcSubmission::fast_request_failed(uint16_t action, uint16_t error) {
  if (listener_) listener_->on_gt_reset(UcGtResetReason::RequestRefused, action, error, 0);
}

bool UcSubmission::handle_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  (void)data0;
  // Minimum payload of each event this class handles.
  uint32_t need = 0;
  switch (action) {
    case abi::kActionSchedContextModeDone: need = 2; break;
    case abi::kActionDeregisterContextDone:
    case abi::kActionContextResetNotification:
    case abi::kActionNotifyMemoryCatError:
    case abi::kActionNotifyUncorrectableLocalError:
    case abi::kActionNotifyMultiQueueContextCgpSyncDone: need = 1; break;
    case abi::kActionEngineFailureNotification: need = 3; break;
    case abi::kActionNotifyMultiQueueCgpContextError: need = 3; break;
    case abi::kActionSchedEngineModeDone: return true;   // ignored (10.7)
    default: return false;
  }
  if (payload.size() < need) [[unlikely]] {
    protocol_error(action, static_cast<uint32_t>(payload.size()));
    return true;
  }
  if (action == abi::kActionEngineFailureNotification) {
    if (listener_) listener_->on_gt_reset(UcGtResetReason::EngineFailure, payload[0], payload[1], payload[2]);
    return true;
  }
  const uint32_t id = action == abi::kActionNotifyMultiQueueCgpContextError ? payload[2] : payload[0];
  if (action == abi::kActionNotifyMemoryCatError && id == kUcGucIdUnknown) {
    if (listener_) listener_->on_unattributed_cat_error(payload.size() > 1 ? payload[1] : 0);
    return true;
  }

  enum class Then : uint8_t { Nothing, ModeDone, Deregistered, Banned, Synced, Protocol };
  Then then = Then::Protocol;
  bool enabled = false;
  UcBanReason reason = UcBanReason::ContextReset;
  UcGucContext* context = nullptr;
  {
    kernel::ScopedMutex guard(mutex_);
    context = lookup_locked(id);
    if (context) {
      const uint16_t state = context->state_;
      switch (action) {
        case abi::kActionSchedContextModeDone: {
          const uint32_t runnable = payload[1];
          if ((state & kUcCtxPendingEnable) && runnable == 1) {
            __atomic_store_n(&context->state_, static_cast<uint16_t>((state & ~kUcCtxPendingEnable) | kUcCtxEnabled), __ATOMIC_RELEASE);
            then = Then::ModeDone, enabled = true;
          } else if ((state & kUcCtxPendingDisable) && runnable == 0) {
            __atomic_store_n(&context->state_, static_cast<uint16_t>(state & ~(kUcCtxPendingDisable | kUcCtxEnabled)), __ATOMIC_RELEASE);
            then = Then::ModeDone, enabled = false;
          } else if (state & kUcCtxBanned) {
            then = Then::Nothing;   // a late answer for a context banned on timeout
          }
          break;
        }
        case abi::kActionDeregisterContextDone:
          if (state & kUcCtxDestroyed) {
            (void)table_.remove(id);
            (void)ids_.release(id, context->width);
            __atomic_store_n(&context->guc_id_, kUcGucIdInvalid, __ATOMIC_RELEASE);
            __atomic_store_n(&context->state_, uint16_t{0}, __ATOMIC_RELEASE);
            ++counters_.deregistered;
            then = Then::Deregistered;
          }
          break;
        case abi::kActionNotifyMultiQueueContextCgpSyncDone:
          if (state & kUcCtxGroupSyncPending) {
            __atomic_store_n(&context->state_, static_cast<uint16_t>(state & ~kUcCtxGroupSyncPending), __ATOMIC_RELEASE);
            then = Then::Synced;
          } else if (state & kUcCtxBanned) {
            then = Then::Nothing;
          }
          break;
        default:
          reason = action == abi::kActionContextResetNotification ? UcBanReason::ContextReset
                   : action == abi::kActionNotifyMemoryCatError    ? UcBanReason::CatError
                   : action == abi::kActionNotifyUncorrectableLocalError ? UcBanReason::UncorrectableError
                                                                          : UcBanReason::MultiQueueError;
          if (action == abi::kActionContextResetNotification)
            __atomic_store_n(&context->state_, static_cast<uint16_t>(context->state_ | kUcCtxReset), __ATOMIC_RELEASE);
          if (state & kUcCtxBanned) {
            then = Then::Nothing;
          } else {
            ban_locked(*context);
            then = Then::Banned;
          }
          break;
      }
    }
  }
  switch (then) {
    case Then::Nothing: break;
    case Then::ModeDone:
      if (listener_) listener_->on_mode_done(*context, enabled);
      break;
    case Then::Deregistered:
      if (listener_) listener_->on_deregistered(*context);
      break;
    case Then::Banned:
      if (listener_) listener_->on_banned(*context, reason);
      break;
    case Then::Synced:
      if (listener_) listener_->on_group_synced(*context);
      break;
    case Then::Protocol: protocol_error(action, id); break;
  }
  return true;
}

uint32_t UcSubmission::check_timeouts() {
  constexpr uint32_t kBatch = 32;
  UcGucContext* banned[kBatch];
  bool group_sync[kBatch];
  uint32_t n = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    const uint64_t now = time_.now_us();
    ObjectCursor cursor;
    for (bool more = table_.first(&cursor); more && n < kBatch; more = table_.next(&cursor)) {
      UcGucContext* context = table_.element(cursor)->value;
      const uint16_t state = context->state_;
      const bool pending = state & (kUcCtxPendingEnable | kUcCtxPendingDisable | kUcCtxGroupSyncPending);
      if (!pending || now < context->deadline_us_) continue;
      group_sync[n] = (state & kUcCtxGroupSyncPending) && !(state & (kUcCtxPendingEnable | kUcCtxPendingDisable));
      ban_locked(*context);
      banned[n++] = context;
    }
  }
  if (n && listener_) {
    for (uint32_t i = 0; i < n; ++i) listener_->on_banned(*banned[i], group_sync[i] ? UcBanReason::GroupSyncTimeout : UcBanReason::ModeChangeTimeout);
    listener_->on_gt_reset(group_sync[0] ? UcGtResetReason::GroupSyncTimeout : UcGtResetReason::ModeChangeTimeout, banned[0]->guc_id_, n, 0);
  }
  return n;
}

void UcSubmission::reset_all_contexts() {
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = table_.first(&cursor); more; more = table_.next(&cursor)) {
    UcGucContext* context = table_.element(cursor)->value;
    __atomic_store_n(&context->state_, static_cast<uint16_t>((context->state_ & kUcCtxBanned) | kUcCtxReset), __ATOMIC_RELEASE);
    context->deadline_us_ = 0;
  }
}

UcSubmitStatus UcSubmission::forget(UcGucContext& context) {
  kernel::ScopedMutex guard(mutex_);
  if (context.guc_id_ == kUcGucIdInvalid || (context.state_ & kUcCtxRegistered)) [[unlikely]] return UcSubmitStatus::WrongState;
  (void)table_.remove(context.guc_id_);
  (void)ids_.release(context.guc_id_, context.width);
  __atomic_store_n(&context.guc_id_, kUcGucIdInvalid, __ATOMIC_RELEASE);
  __atomic_store_n(&context.state_, uint16_t{0}, __ATOMIC_RELEASE);
  return UcSubmitStatus::Ok;
}

}  // namespace hardware::intel_uc
