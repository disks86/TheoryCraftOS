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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Scheduler.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::intel_gen8 {

using intel_mem::ExeclistElement;
using intel_mem::ExeclistEvent;

namespace {

// Wrap-safe "a is at or past b" for 32-bit sequence numbers (10.9).
constexpr bool seqno_passed(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) >= 0; }

}  // namespace

uint32_t Gen8SchedContext::completed_seqno() const {
  if (config_.seqno_dword >= config_.timeline.size()) [[unlikely]] return 0;
  ArrayView<uint32_t> word = config_.timeline.subview(config_.seqno_dword, 1);
  driver::dma_invalidate(words_as_bytes(ArrayView<const uint32_t>(word)));   // the GPU wrote it; drop a stale line where not snooped
  return __atomic_load_n(&word[0], __ATOMIC_ACQUIRE);
}

void Gen8SchedContext::record_failed(uint32_t from, uint32_t through) {
  failed_[failed_next_] = FailedRange{from, through, true};
  failed_next_ = (failed_next_ + 1) % kFailedRanges;
}

bool Gen8SchedContext::seqno_failed(uint32_t seqno) const {
  bool failed = false;
  for (const FailedRange& r : failed_) failed |= r.valid & seqno_passed(seqno, r.from) & seqno_passed(r.through, seqno);
  return failed;
}

IntelGen8Scheduler::IntelGen8Scheduler(intel_mem::IntelMemExeclistEngine& engine, const Gen8DeviceInfo& device,
                                       const intel_mem::IntelMemDevice& mem_device, Gen8Engine which, uint32_t engine_hwsp_ggtt)
    : engine_(engine), device_(device), mem_device_(mem_device), which_(which), engine_hwsp_ggtt_(engine_hwsp_ggtt) {}

bool IntelGen8Scheduler::fence_signalled(const Gen8Fence& fence) {
  return fence.context != nullptr && seqno_passed(fence.context->completed_seqno(), fence.seqno);
}

uint32_t IntelGen8Scheduler::queued_requests() const {
  kernel::ScopedMutex lock(mutex_);
  return request_count_;
}

uint32_t IntelGen8Scheduler::unsubmitted_requests() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (uint32_t i = 0; i < request_count_; ++i) n += requests_[i].submitted ? 0u : 1u;
  return n;
}

MemStatus IntelGen8Scheduler::submit(Gen8SchedContext& ctx, const Gen8Submission& submission, Gen8Fence* fence) {
  const Gen8SchedContextConfig& c = ctx.config_;
  if (c.ring == nullptr || c.image == nullptr || c.seqno_dword >= c.timeline.size()) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (request_count_ == kMaxRequests) retire_locked();
  if (request_count_ == kMaxRequests) return MemStatus::Busy;

  Gen8RequestParams p;
  p.engine = which_;
  p.platform = device_.platform;
  p.seqno = ctx.next_seqno_;
  p.seqno_ggtt = c.seqno_ggtt;
  p.batch_address = submission.batch_address;
  p.batch_ppgtt = submission.batch_ppgtt;
  p.engine_hwsp_ggtt = engine_hwsp_ggtt_;
  for (uint32_t i = 0; i < 4; ++i) p.pdp[i] = c.pdp[i];
  const uint32_t dwords = IntelGen8Requests::request_dwords(p);

  intel_mem::IntelMemCommandWriter w;
  MemStatus s = c.ring->begin(dwords, &w);
  if (s == MemStatus::NoSpace) {
    retire_locked();   // completed requests give their ring space back
    s = c.ring->begin(dwords, &w);
    if (s == MemStatus::NoSpace) return MemStatus::Busy;
  }
  if (s != MemStatus::Ok) [[unlikely]] return s;
  Gen8RequestLayout layout;
  if ((s = IntelGen8Requests::emit_request(w, p, &layout)) != MemStatus::Ok) [[unlikely]] {
    c.ring->abandon();
    return s;
  }
  const uint32_t at = c.ring->reservation_offset();
  if ((s = c.ring->commit(w)) != MemStatus::Ok) [[unlikely]] return s;

  Request& r = requests_[request_count_++];
  r = Request{&ctx, p.seqno, at + layout.tail * 4, false};
  ctx.queued_tail_ = r.tail;
  ++ctx.next_seqno_;
  if (fence != nullptr) *fence = Gen8Fence{&ctx, p.seqno};
  return dequeue_locked();
}

MemStatus IntelGen8Scheduler::process_interrupt() {
  kernel::ScopedMutex lock(mutex_);
  ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  uint32_t count = 0;
  const MemStatus s = engine_.process_csb(ArrayView<ExeclistEvent>(events), &count);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < count; ++i)
    if (events[i].kind == intel_mem::ExeclistEventKind::Promoted) pending_[0] = pending_[1] = nullptr;
  release_tags_locked();
  retire_locked();
  return dequeue_locked();
}

MemStatus IntelGen8Scheduler::kick() {
  kernel::ScopedMutex lock(mutex_);
  retire_locked();
  return dequeue_locked();
}

void IntelGen8Scheduler::forget_all() {
  kernel::ScopedMutex lock(mutex_);
  request_count_ = 0;
  for (uint32_t t = 0; t < IntelGen8ContextIdPool::kTags; ++t) {
    Gen8SchedContext* ctx = by_tag_[t];
    if (ctx == nullptr) continue;
    (void)tags_.release(t);
    ctx->tag_ = -1;
    ctx->mark_image_modified();
    by_tag_[t] = nullptr;
  }
  pending_[0] = pending_[1] = nullptr;
}

bool IntelGen8Scheduler::fence_failed(const Gen8Fence& fence) const {
  if (fence.context == nullptr) [[unlikely]] return false;
  kernel::ScopedMutex lock(mutex_);
  return fence.context->seqno_failed(fence.seqno);
}

Gen8SchedContext* IntelGen8Scheduler::running_context() const {
  kernel::ScopedMutex lock(mutex_);
  ExeclistElement on[2];
  if (engine_.inflight(ArrayView<ExeclistElement>(on)) == 0 || on[0].tag >= IntelGen8ContextIdPool::kTags) return nullptr;
  return by_tag_[on[0].tag];
}

Gen8SchedContext* IntelGen8Scheduler::context_of_id(uint32_t context_id) const {
  uint32_t tag = 0;
  if (!IntelGen8ContextIdPool::tag_of(context_id, &tag)) return nullptr;
  kernel::ScopedMutex lock(mutex_);
  return by_tag_[tag];
}

uint32_t IntelGen8Scheduler::retired_total() const {
  kernel::ScopedMutex lock(mutex_);
  return retired_total_;
}

bool IntelGen8Scheduler::busy() const {
  kernel::ScopedMutex lock(mutex_);
  bool any = false;
  for (uint32_t i = 0; i < request_count_; ++i) any |= requests_[i].submitted;
  return any;
}

MemStatus IntelGen8Scheduler::recover(Gen8SchedContext* guilty, IGen8ContextRebuild* rebuild, Gen8RecoveryReport* report) {
  *report = Gen8RecoveryReport{};
  if (guilty != nullptr && rebuild == nullptr) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  retire_locked();   // what completed before the hang is done, not replayed
  for (uint32_t t = 0; t < IntelGen8ContextIdPool::kTags; ++t) {
    Gen8SchedContext* ctx = by_tag_[t];
    if (ctx == nullptr) continue;
    (void)tags_.release(t);
    ctx->tag_ = -1;
    by_tag_[t] = nullptr;
  }
  pending_[0] = pending_[1] = nullptr;

  MemStatus result = MemStatus::Ok;
  if (guilty != nullptr) {
    report->guilty = guilty;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < request_count_; ++i) {
      const Request r = requests_[i];
      if (r.context != guilty) {
        requests_[kept++] = r;
        continue;
      }
      if (report->cancelled == 0) report->first_cancelled = r.seqno;
      report->last_cancelled = r.seqno;
      ++report->cancelled;
    }
    request_count_ = kept;
    if (report->cancelled != 0) {
      guilty->record_failed(report->first_cancelled, report->last_cancelled);
      // The timeline reaches the last cancelled request, so that everything waiting on the context wakes (and sees fence_failed).
      const Gen8SchedContextConfig& c = guilty->config_;
      ArrayView<uint32_t> word = c.timeline.subview(c.seqno_dword, 1);
      __atomic_store_n(&word[0], report->last_cancelled, __ATOMIC_RELEASE);
      driver::dma_clean(words_as_bytes(ArrayView<const uint32_t>(word)));
    }
    const MemStatus rebuilt = rebuild->rebuild(*guilty);
    if (rebuilt != MemStatus::Ok) [[unlikely]] result = rebuilt;
    intel_mem::IntelMemRing& ring = *guilty->config_.ring;
    const uint32_t end = ring.tail();
    MemStatus s = ring.reset(end);
    if (s == MemStatus::Ok) s = guilty->config_.image->reset_ring(end);
    if (s != MemStatus::Ok && result == MemStatus::Ok) [[unlikely]] result = s;
    guilty->queued_tail_ = end;
    guilty->submit_state_ = Gen8ContextSubmitState{};
  }
  for (uint32_t i = 0; i < request_count_; ++i) {
    Gen8SchedContext* ctx = requests_[i].context;
    bool seen = false;
    for (uint32_t j = 0; j < i; ++j) seen |= requests_[j].context == ctx;
    if (seen) continue;
    bool on_hardware = false;
    for (uint32_t j = i; j < request_count_; ++j) on_hardware |= requests_[j].context == ctx && requests_[j].submitted;
    if (!on_hardware) continue;   // never sent: nothing to rewind
    // HEAD is where the last retired request ended: the start of the first unfinished one.
    const MemStatus s = ctx->config_.image->reset_ring(ctx->config_.ring->head());
    if (s != MemStatus::Ok && result == MemStatus::Ok) [[unlikely]] result = s;
    for (uint32_t j = i; j < request_count_; ++j)
      if (requests_[j].context == ctx) requests_[j].submitted = false;
    ctx->submit_state_ = Gen8ContextSubmitState{};   // image_dirty: force restore on the next submission
    ++report->replayed_contexts;
  }
  const MemStatus sent = dequeue_locked();
  return result != MemStatus::Ok ? result : sent;
}

void IntelGen8Scheduler::retire_locked() {
  uint32_t kept = 0;
  for (uint32_t i = 0; i < request_count_; ++i) {
    const Request r = requests_[i];
    // A context's requests complete in order: once one is not done, its later ones are not either.
    if (r.submitted && seqno_passed(r.context->completed_seqno(), r.seqno)) {
      (void)r.context->config_.ring->set_head(r.tail);   // the hardware's HEAD reached this request's tail
      ++retired_total_;
      continue;
    }
    requests_[kept++] = r;
  }
  request_count_ = kept;
}

void IntelGen8Scheduler::release_tags_locked() {
  ExeclistElement on[2];
  const uint32_t n = engine_.inflight(ArrayView<ExeclistElement>(on));
  const bool pending = engine_.pending();
  for (uint32_t t = 0; t < IntelGen8ContextIdPool::kTags; ++t) {
    Gen8SchedContext* ctx = by_tag_[t];
    if (ctx == nullptr) continue;
    bool held = pending && (pending_[0] == ctx || pending_[1] == ctx);
    for (uint32_t i = 0; i < n; ++i) held = held || on[i].tag == t;
    if (held) continue;
    (void)tags_.release(t);
    ctx->tag_ = -1;
    by_tag_[t] = nullptr;
  }
}

void IntelGen8Scheduler::mark_submitted(Gen8SchedContext& ctx) {
  for (uint32_t i = 0; i < request_count_; ++i)
    if (requests_[i].context == &ctx) requests_[i].submitted = true;
}

bool IntelGen8Scheduler::element_for(Gen8SchedContext& ctx, ExeclistElement* out, MemStatus* status) {
  *status = MemStatus::Ok;
  bool new_tag = false;
  if (ctx.tag_ < 0) {
    const Optional<uint32_t> tag = tags_.acquire();
    if (!tag.has_value()) return false;   // all 63 in use: wait for a switch-out
    ctx.tag_ = static_cast<int32_t>(*tag);
    by_tag_[*tag] = &ctx;
    new_tag = true;
  }
  const uint32_t tag = static_cast<uint32_t>(ctx.tag_);
  auto undo = [&] {
    if (!new_tag) return;
    (void)tags_.release(tag);
    by_tag_[tag] = nullptr;
    ctx.tag_ = -1;
  };
  // RING_TAIL in the image, with the store ordered before the ELSP write (set_tail stores with release and cleans the line).
  bool tail_force = false;
  MemStatus s = ctx.config_.image->set_tail(ctx.queued_tail_, &tail_force);
  if (s != MemStatus::Ok) [[unlikely]] {
    undo();
    *status = s;
    return false;
  }
  // set_tail also asks for a restore when the tail did not move forward (a ring wrap). That is harmless for a context that is not on
  // the hardware, but a forced restore of the running context would reload its stale saved HEAD: there the lite-restore rules of
  // gen8_force_restore alone decide (a wrapped tail is still a new tail the hardware samples).
  const bool force = gen8_force_restore(ctx.submit_state_, ctx.queued_tail_, !new_tag) || (new_tag && tail_force);
  Gen8DescriptorRequest d;
  d.lrca = ctx.config_.lrca;
  d.context_id = IntelGen8ContextIdPool::context_id(tag);
  d.legacy_32bit = device_.platform == Gen8Platform::Cherryview;
  d.force_restore = force;
  uint64_t descriptor = 0;
  if ((s = gen8_context_descriptor(mem_device_, d, &descriptor)) != MemStatus::Ok) [[unlikely]] {
    undo();
    *status = s;
    return false;
  }
  *out = ExeclistElement{descriptor, tag};
  return true;
}

MemStatus IntelGen8Scheduler::dequeue_locked() {
  if (engine_.pending()) return MemStatus::Ok;   // the previous pair has not been taken yet
  ExeclistElement on[2];
  const uint32_t running = engine_.inflight(ArrayView<ExeclistElement>(on));
  if (running >= 2) return MemStatus::Ok;        // both elements on the hardware: wait for a switch

  Gen8SchedContext* first = nullptr;
  Gen8SchedContext* second = nullptr;
  if (running == 1) {
    // No preemption on Gen8: only a lite restore of the running context, and only with new work (a larger tail).
    if (on[0].tag >= IntelGen8ContextIdPool::kTags) [[unlikely]] return MemStatus::Invalid;
    first = by_tag_[on[0].tag];
    if (first == nullptr) [[unlikely]] return MemStatus::Invalid;
    bool has_new = false;
    for (uint32_t i = 0; i < request_count_; ++i) has_new = has_new || (requests_[i].context == first && !requests_[i].submitted);
    if (!has_new) return MemStatus::Ok;
  }
  for (uint32_t i = 0; i < request_count_ && second == nullptr; ++i) {
    const Request& r = requests_[i];
    if (r.submitted || r.context == first) continue;
    if (first == nullptr) first = r.context;
    else second = r.context;
  }
  if (first == nullptr) return MemStatus::Ok;   // nothing to send

  ExeclistElement elements[2];
  MemStatus s = MemStatus::Ok;
  const Gen8ContextSubmitState first_state = first->submit_state_;
  const Gen8ContextSubmitState second_state = second != nullptr ? second->submit_state_ : Gen8ContextSubmitState{};
  if (!element_for(*first, &elements[0], &s)) {   // no free tag (Ok: wait for a switch-out) or a failure
    first->submit_state_ = first_state;
    return s;
  }
  uint32_t n = 1;
  if (second != nullptr) {
    MemStatus s2 = MemStatus::Ok;
    if (element_for(*second, &elements[1], &s2)) ++n;
    else {
      second->submit_state_ = second_state;
      second = nullptr;   // sent alone; the other goes in a later pair
    }
  }
  s = engine_.submit(ArrayView<const ExeclistElement>(elements, n));
  if (s != MemStatus::Ok) [[unlikely]] {
    // Not sent: the contexts keep their queued state; a tag taken for this pair goes back.
    release_tags_locked();
    first->submit_state_ = first_state;   // the submission element_for() recorded did not happen
    if (second != nullptr) second->submit_state_ = second_state;
    return s;
  }
  pending_[0] = first;
  pending_[1] = second;
  mark_submitted(*first);
  if (second != nullptr) mark_submitted(*second);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
