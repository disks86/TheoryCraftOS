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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;

IntelIclScheduler::IntelIclScheduler(IntelIclEngine& engine, IntelIclReset& reset, intel_mem::IntelMemUncore& uncore,
                                     const IclSchedulerConfig& config)
    : engine_(engine), reset_(reset), uncore_(uncore), config_(config),
      hang_(uncore, engine_info(engine.engine()).engine_class, engine_info(engine.engine()).instance) {}

uint32_t IntelIclScheduler::outstanding() const {
  kernel::ScopedMutex lock(mutex_);
  return count_;
}

MemStatus IntelIclScheduler::queue(IntelIclContext& context, uint32_t tail, uint32_t sequence, uint64_t* fence) {
  if (!context.created() || context.engine() != engine_.engine()) [[unlikely]] return MemStatus::BadArgument;
  if (tail >= context.ring_size() || (tail & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (count_ == kQueue) return MemStatus::NoSpace;   // ordinary: the caller waits for a request to finish
  if (context.last_sequence() + 1 != sequence) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t head = context.ring_end();
  if (head == tail) [[unlikely]] return MemStatus::BadArgument;   // an empty request
  if (ring_free_locked(context) < ((tail - head) & (context.ring_size() - 1))) [[unlikely]] return MemStatus::BadArgument;   // overran
  Request& r = at(count_);
  r = Request{&context, head, tail, sequence, timeline_.create(), 0, false};
  ++count_;
  context.queued(tail, sequence);
  *fence = r.fence;
  return feed_locked();
}

uint32_t IntelIclScheduler::ring_free_locked(const IntelIclContext& context) const {
  // The oldest outstanding request of the context holds the ring from its head on; 8 bytes stay free so that a full ring is not
  // mistaken for an empty one (TAIL == HEAD).
  uint32_t oldest = context.ring_end();
  for (uint32_t i = 0; i < count_; ++i) {
    const Request& r = queue_[(head_ + i) % kQueue];
    if (r.context == &context) {
      oldest = r.head;
      break;
    }
  }
  const uint32_t used = (context.ring_end() - oldest) & (context.ring_size() - 1);
  return context.ring_size() - used - 8;
}

uint32_t IntelIclScheduler::ring_free(const IntelIclContext& context) const {
  kernel::ScopedMutex lock(mutex_);
  return ring_free_locked(context);
}

void IntelIclScheduler::retire_locked() {
  while (count_ > 0) {
    Request& r = at(0);
    if (!r.submitted || !passed(r.context->completed_sequence(), r.sequence)) break;
    timeline_.signal(r.fence);
    r = Request{};
    head_ = (head_ + 1) % kQueue;
    --count_;
  }
}

uint32_t IntelIclScheduler::run_end(uint32_t from) const {
  const IntelIclContext* c = queue_[(head_ + from) % kQueue].context;
  uint32_t end = from;
  while (end + 1 < count_ && queue_[(head_ + end + 1) % kQueue].context == c) ++end;
  return end;
}

MemStatus IntelIclScheduler::feed_locked() {
  if (count_ == 0 || engine_.execlist().pending()) return MemStatus::Ok;
  uint32_t first = 0;
  while (first < count_ && at(first).submitted) ++first;
  if (first == count_) return MemStatus::Ok;   // everything is on the hardware
  intel_mem::ExeclistElement inflight[2];
  const uint32_t running = engine_.execlist().inflight(ArrayView<intel_mem::ExeclistElement>(inflight, 2));
  IntelIclContext* a = at(first).context;
  const uint32_t end_a = run_end(first);
  IclElement elements[2];
  uint32_t n = 0;
  uint32_t last = end_a;
  if (running == 0) {
    elements[n++] = IclElement{a, at(end_a).tail, a->software_id()};
    if (end_a + 1 < count_) {
      IntelIclContext* b = at(end_a + 1).context;
      const uint32_t end_b = run_end(end_a + 1);
      elements[n++] = IclElement{b, at(end_b).tail, b->software_id()};
      last = end_b;
    }
  } else if (running == 1 && intel_mem::descriptor_context(inflight[0].descriptor) == static_cast<uint32_t>(a->image_ggtt())) {
    elements[n++] = IclElement{a, at(end_a).tail, a->software_id()};   // a lite restore: the running context's new tail
  } else {
    return MemStatus::Ok;   // the hardware switches to the next context when the running ones finish
  }
  const MemStatus st = engine_.submit(ArrayView<const IclElement>(elements, n));
  if (st == MemStatus::Busy) return MemStatus::Ok;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const uint64_t deadline = uncore_.time().now_us() + config_.request_timeout_us;
  for (uint32_t i = first; i <= last; ++i) {
    at(i).submitted = true;
    at(i).deadline_us = deadline;
  }
  return MemStatus::Ok;
}

MemStatus IntelIclScheduler::service_locked() {
  intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  uint32_t n = 0;
  const MemStatus st = engine_.process_csb(ArrayView<intel_mem::ExeclistEvent>(events, intel_mem::IntelMemExeclistEngine::kMaxEvents), &n);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  retire_locked();
  return feed_locked();
}

MemStatus IntelIclScheduler::service() {
  kernel::ScopedMutex lock(mutex_);
  return service_locked();
}

MemStatus IntelIclScheduler::recover_locked(ConstByteView golden, IclHangResult* result) {
  ++recoveries_;
  MemStatus st = reset_.reset_engine(engine_.engine());
  if (st != MemStatus::Ok) [[unlikely]] {
    *result = IclHangResult::NeedsGtReset;
    return MemStatus::Ok;
  }
  st = engine_.start(true);   // 7.4 steps 2 to 8 and the CSB pointers (15.5 step 6)
  if (st != MemStatus::Ok) [[unlikely]] {
    *result = IclHangResult::NeedsGtReset;
    return MemStatus::Ok;
  }
  // The guilty request: the oldest one that has not finished.
  retire_locked();
  if (count_ > 0) {
    Request guilty = at(0);
    timeline_.signal(guilty.fence, true);
    at(0) = Request{};
    head_ = (head_ + 1) % kQueue;
    --count_;
    st = guilty.context->repair(guilty.tail, golden);
    if (st != MemStatus::Ok) [[unlikely]] {
      *result = IclHangResult::NeedsGtReset;
      return MemStatus::Ok;
    }
  }
  // Every other request goes to the hardware again; its context reloads.
  for (uint32_t i = 0; i < count_; ++i) {
    at(i).submitted = false;
    at(i).context->submission_failed();
  }
  *result = IclHangResult::Recovered;
  return feed_locked();
}

MemStatus IntelIclScheduler::check_hang(ConstByteView golden, IclHangResult* result) {
  kernel::ScopedMutex lock(mutex_);
  *result = IclHangResult::None;
  MemStatus st = service_locked();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const uint64_t now = uncore_.time().now_us();
  if (engine_.preempt_timed_out(now)) [[unlikely]] return recover_locked(golden, result);   // 10.8: preemption not acknowledged
  const bool pending = count_ > 0 && at(0).submitted;
  const uint32_t completed = count_ > 0 ? at(0).context->completed_sequence() : 0;
  const uint64_t deadline = pending ? at(0).deadline_us : 0;
  intel_mem::HangVerdict verdict = intel_mem::HangVerdict::Idle;
  st = hang_.check(completed, pending, deadline, &verdict);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (verdict == intel_mem::HangVerdict::Suspect) *result = IclHangResult::Suspect;
  if (verdict != intel_mem::HangVerdict::Hung) return MemStatus::Ok;
  return recover_locked(golden, result);
}

MemStatus IntelIclScheduler::recover(ConstByteView golden, IclHangResult* result) {
  kernel::ScopedMutex lock(mutex_);
  *result = IclHangResult::None;
  const MemStatus st = service_locked();   // what finished before the error is retired first, so that it is not blamed
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return recover_locked(golden, result);
}

void IntelIclScheduler::abandon_all() {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    Request& r = at(i);
    timeline_.signal(r.fence, true);
    r.context->submission_failed();
    r = Request{};
  }
  head_ = 0;
  count_ = 0;
}

driver::FenceStatus IntelIclScheduler::wait(uint64_t fence, uint64_t timeout_us, ConstByteView golden) {
  driver::ITimeSource& time = uncore_.time();
  const uint64_t start = time.now_us();
  for (;;) {
    if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
    if (!config_.interrupts) (void)service();
    IclHangResult result = IclHangResult::None;
    (void)check_hang(golden, &result);
    if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
    if (result == IclHangResult::NeedsGtReset) [[unlikely]] return driver::FenceStatus::Failed;   // the caller resets the GT
    if (time.now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    time.delay_us(config_.poll_interval_us);
  }
}

}  // namespace hardware::intel_icl
