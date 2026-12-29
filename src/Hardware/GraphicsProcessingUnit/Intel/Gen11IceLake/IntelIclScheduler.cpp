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
      hang_(uncore, engine_info(engine.engine()).engine_class, engine_info(engine.engine()).instance), slicer_(config.timeslice_us) {}

uint32_t IntelIclScheduler::outstanding() const {
  kernel::ScopedMutex lock(mutex_);
  return count_;
}

uint64_t IntelIclScheduler::slice_deadline_us() const {
  kernel::ScopedMutex lock(mutex_);
  return slicer_.armed() ? slicer_.deadline() : 0;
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
  Request& r = queue_[count_];
  r = Request{&context, head, tail, sequence, context.timeline().create(), 0, false};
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
    if (queue_[i].context == &context) {
      oldest = queue_[i].head;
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

void IntelIclScheduler::remove_locked(uint32_t index) {
  for (uint32_t i = index; i + 1 < count_; ++i) queue_[i] = queue_[i + 1];
  --count_;
  queue_[count_] = Request{};
}

void IntelIclScheduler::retire_locked() {
  // A context's requests run in ring order and sit in the queue in that order, so each context's fences are signalled in order; requests
  // of different contexts finish in whatever order the scheduling ran them.
  uint32_t i = 0;
  while (i < count_) {
    const Request& r = queue_[i];
    if (!passed(r.context->completed_sequence(), r.sequence)) {
      ++i;
      continue;
    }
    r.context->timeline().signal(r.fence);
    remove_locked(i);
  }
}

uint32_t IntelIclScheduler::on_hardware(IntelIclContext** first, IntelIclContext** second) const {
  intel_mem::ExeclistElement inflight[2];
  const uint32_t n = engine_.execlist().inflight(ArrayView<intel_mem::ExeclistElement>(inflight, 2));
  IntelIclContext* found[2] = {nullptr, nullptr};
  for (uint32_t e = 0; e < n && e < 2; ++e) {
    const uint32_t image = intel_mem::descriptor_context(inflight[e].descriptor);
    for (uint32_t i = 0; i < count_; ++i) {
      if (static_cast<uint32_t>(queue_[i].context->image_ggtt()) == image) {
        found[e] = queue_[i].context;
        break;
      }
    }
  }
  *first = found[0];
  *second = found[1];
  return n;
}

bool IntelIclScheduler::waiting(const IntelIclContext* context) const {
  for (uint32_t i = 0; i < count_; ++i)
    if (queue_[i].context == context && !queue_[i].submitted) return true;
  return false;
}

IntelIclContext* IntelIclScheduler::best_waiting(const IntelIclContext* a, const IntelIclContext* b, const IntelIclContext* after) const {
  // The queue is in arrival order, so the first request found of each context is its oldest: on equal priority and stamp the context
  // that has waited longest wins. Without timeslicing contexts of one priority run in the order their requests came (no stamps).
  const bool slicing = config_.timeslice_us != 0;
  IntelIclContext* best = nullptr;
  for (uint32_t i = 0; i < count_; ++i) {
    const Request& r = queue_[i];
    IntelIclContext* c = r.context;
    if (r.submitted || c == a || c == b || c == after || c == best) continue;
    if (best == nullptr || c->priority() > best->priority() ||
        (slicing && c->priority() == best->priority() && c->run_stamp() < best->run_stamp()))
      best = c;
  }
  return best;
}

uint32_t IntelIclScheduler::runnable_at(int32_t priority) const {
  uint32_t contexts = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const IntelIclContext* c = queue_[i].context;
    if (c->priority() != priority) continue;
    bool seen = false;
    for (uint32_t j = 0; j < i && !seen; ++j) seen = queue_[j].context == c;
    contexts += !seen;
  }
  return contexts;
}

void IntelIclScheduler::mark_submitted(const IntelIclContext* context, uint64_t deadline_us) {
  for (uint32_t i = 0; i < count_; ++i) {
    Request& r = queue_[i];
    if (r.context != context || r.submitted) continue;
    r.submitted = true;
    r.deadline_us = deadline_us;
  }
}

void IntelIclScheduler::put_back(IntelIclContext* context) {
  // Off the hardware (preempted or displaced from element 1): its requests wait again, and its next submission loads the image the
  // hardware saved (force restore), whatever its tail.
  for (uint32_t i = 0; i < count_; ++i)
    if (queue_[i].context == context) queue_[i].submitted = false;
  context->submission_failed();
}

uint32_t IntelIclScheduler::oldest_running() const {
  IntelIclContext* first = nullptr;
  IntelIclContext* second = nullptr;
  (void)on_hardware(&first, &second);
  uint32_t any = kNone;
  for (uint32_t i = 0; i < count_; ++i) {
    if (!queue_[i].submitted) continue;
    if (queue_[i].context == first) return i;
    if (any == kNone) any = i;
  }
  return any;
}

void IntelIclScheduler::observe_switch_locked() {
  IntelIclContext* first = nullptr;
  IntelIclContext* second = nullptr;
  (void)on_hardware(&first, &second);
  if (first == running_) return;
  running_ = first;
  const uint64_t now = uncore_.time().now_us();
  if (first != nullptr) first->set_run_stamp(++stamps_);
  slicer_.switched(now);   // a new slice for the context that now runs
}

MemStatus IntelIclScheduler::submit_locked(IntelIclContext* first, IntelIclContext* second, bool preempt) {
  IclElement elements[2];
  uint32_t n = 0;
  elements[n++] = IclElement{first, first->ring_end(), first->software_id()};
  if (second != nullptr) elements[n++] = IclElement{second, second->ring_end(), second->software_id()};
  const uint64_t now = uncore_.time().now_us();
  const ArrayView<const IclElement> list(elements, n);
  const MemStatus st = preempt ? engine_.preempt(list, now) : engine_.submit(list);
  if (st != MemStatus::Ok) return st;   // Busy is ordinary (an acknowledge outstanding); the caller passes other failures up
  const uint64_t deadline = now + config_.request_timeout_us;
  mark_submitted(first, deadline);
  if (second != nullptr) mark_submitted(second, deadline);
  return MemStatus::Ok;
}

MemStatus IntelIclScheduler::feed_locked() {
  if (count_ == 0 || engine_.execlist().pending()) return MemStatus::Ok;
  IntelIclContext* x = nullptr;
  IntelIclContext* y = nullptr;
  const uint32_t running = on_hardware(&x, &y);
  const bool slicing = config_.timeslice_us != 0;
  IntelIclContext* best = best_waiting(x, y, nullptr);
  // A context goes into element 1 only where it cannot take part in the slice of element 0's (a lower priority) or without
  // timeslicing: a context sitting in element 1 cannot be timesliced in, and once preempted its image is the hardware's.
  auto behind = [&](const IntelIclContext* front, IntelIclContext* candidate) -> IntelIclContext* {
    if (candidate == nullptr) return nullptr;
    return !slicing || candidate->priority() < front->priority() ? candidate : nullptr;
  };
  MemStatus st = MemStatus::Ok;
  if (running == 0) {
    if (best == nullptr) return MemStatus::Ok;
    st = submit_locked(best, behind(best, best_waiting(x, y, best)), false);
  } else if (x == nullptr) {
    return MemStatus::Ok;   // element 0's context has finished all it had; its switch event comes next
  } else if (best != nullptr && best->priority() > x->priority()) {
    // 10.8 preemption for a context of a higher priority: the new order is [waiting...]; the preempted context waits again.
    st = submit_locked(best, behind(best, best_waiting(x, y, best)), true);
    if (st == MemStatus::Ok) {
      put_back(x);
      if (y != nullptr) put_back(y);
      ++priority_preemptions_;
    }
  } else if (waiting(x)) {
    // A lite restore: the running context's new tail (10.4), with a context behind it when it ran alone.
    st = submit_locked(x, running == 1 ? behind(x, best) : nullptr, false);
    if (st == MemStatus::Ok && running == 2 && y != nullptr) put_back(y);   // the new queue replaced element 1
  } else {
    return MemStatus::Ok;   // the hardware switches when the running contexts finish, or the slice runs out
  }
  if (st == MemStatus::Busy) return MemStatus::Ok;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  observe_switch_locked();
  return MemStatus::Ok;
}

MemStatus IntelIclScheduler::timeslice_locked() {
  if (config_.timeslice_us == 0) return MemStatus::Ok;
  IntelIclContext* x = nullptr;
  IntelIclContext* y = nullptr;
  const uint32_t running = on_hardware(&x, &y);
  const uint64_t now = uncore_.time().now_us();
  if (running == 0 || x == nullptr) {
    slicer_.update(0, now);
    return MemStatus::Ok;
  }
  slicer_.update(runnable_at(x->priority()), now);
  if (!slicer_.expired(now) || engine_.execlist().pending()) return MemStatus::Ok;
  IntelIclContext* next = best_waiting(x, y, nullptr);
  if (next == nullptr || next->priority() < x->priority()) return MemStatus::Ok;   // the other one sits in element 1 already
  IntelIclContext* second = best_waiting(x, y, next);
  if (second != nullptr && second->priority() >= next->priority()) second = nullptr;
  const MemStatus st = submit_locked(next, second, true);
  if (st == MemStatus::Busy) return MemStatus::Ok;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  put_back(x);   // behind the others of its priority: its stamp is the newest once `next` runs
  if (y != nullptr) put_back(y);
  ++timeslices_;
  slicer_.switched(now);
  return MemStatus::Ok;
}

MemStatus IntelIclScheduler::service_locked() {
  intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  uint32_t n = 0;
  MemStatus st = engine_.process_csb(ArrayView<intel_mem::ExeclistEvent>(events, intel_mem::IntelMemExeclistEngine::kMaxEvents), &n);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  retire_locked();
  observe_switch_locked();
  st = timeslice_locked();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return feed_locked();
}

MemStatus IntelIclScheduler::service() {
  kernel::ScopedMutex lock(mutex_);
  return service_locked();
}

MemStatus IntelIclScheduler::recover_locked(ConstByteView golden, IclHangResult* result) {
  ++recoveries_;
  // The guilty request: the oldest unfinished one of the context that ran (found before the reset forgets the hardware's queue).
  retire_locked();
  const uint32_t guilty_index = oldest_running();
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
  running_ = nullptr;
  slicer_.update(0, uncore_.time().now_us());
  if (guilty_index != kNone) {
    const Request guilty = queue_[guilty_index];
    guilty.context->timeline().signal(guilty.fence, true);
    remove_locked(guilty_index);
    st = guilty.context->repair(guilty.tail, golden);
    if (st != MemStatus::Ok) [[unlikely]] {
      *result = IclHangResult::NeedsGtReset;
      return MemStatus::Ok;
    }
  }
  // Every other request goes to the hardware again; its context reloads.
  for (uint32_t i = 0; i < count_; ++i) {
    queue_[i].submitted = false;
    queue_[i].context->submission_failed();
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
  const uint32_t oldest = oldest_running();
  const bool pending = oldest != kNone;
  const uint32_t completed = pending ? queue_[oldest].context->completed_sequence() : 0;
  const uint64_t deadline = pending ? queue_[oldest].deadline_us : 0;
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
    Request& r = queue_[i];
    r.context->timeline().signal(r.fence, true);
    r.context->submission_failed();
    r = Request{};
  }
  count_ = 0;
  running_ = nullptr;
  slicer_.update(0, uncore_.time().now_us());
}

driver::FenceStatus IntelIclScheduler::wait(IntelIclContext& context, uint64_t fence, uint64_t timeout_us, ConstByteView golden) {
  driver::ITimeSource& time = uncore_.time();
  driver::FenceTimeline& timeline = context.timeline();
  const uint64_t start = time.now_us();
  for (;;) {
    if (timeline.finished(fence)) return timeline.wait(fence, 0);
    if (!config_.interrupts) (void)service();
    IclHangResult result = IclHangResult::None;
    (void)check_hang(golden, &result);
    if (timeline.finished(fence)) return timeline.wait(fence, 0);
    if (result == IclHangResult::NeedsGtReset) [[unlikely]] return driver::FenceStatus::Failed;   // the caller resets the GT
    if (time.now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    time.delay_us(config_.poll_interval_us);
  }
}

}  // namespace hardware::intel_icl
