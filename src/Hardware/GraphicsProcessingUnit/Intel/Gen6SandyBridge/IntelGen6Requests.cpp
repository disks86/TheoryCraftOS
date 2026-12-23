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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Semaphores.hpp"

namespace hardware::intel_gen6 {

using intel_mem::CacheLevel;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kSequenceDword = kStatusSequenceOffset / 4;   // dword 0x40 of the status page
// The smallest request (a video or blitter tail: 6 dwords) bounds how many fit in a ring.
constexpr uint32_t kSmallestRequestBytes = 24;

constexpr bool in_mask(uint8_t mask, uint32_t engine) { return ((mask >> engine) & 1u) != 0; }

}  // namespace

// ---------------------------------------------------------------- IntelGen6Activity

uint32_t IntelGen6Activity::dependencies(bool write, Dependency* out) const {
  uint64_t need[kEngineCount] = {};
  if (write_ != 0) need[static_cast<uint32_t>(write_engine_) % kEngineCount] = write_;
  if (write) {
    for (uint32_t e = 0; e < kEngineCount; ++e) need[e] = read_[e] > need[e] ? read_[e] : need[e];
  }
  uint32_t n = 0;
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    if (need[e] != 0) out[n++] = Dependency{static_cast<Engine>(e), need[e]};
  }
  return n;
}

void IntelGen6Activity::mark(Engine engine, uint64_t fence, bool write) {
  const uint32_t e = static_cast<uint32_t>(engine) % kEngineCount;
  if (write) {
    // The write followed every earlier use (dependencies()), so they are ordered before it: only the write needs remembering.
    for (uint64_t& r : read_) r = 0;
    write_ = fence;
    write_engine_ = engine;
    return;
  }
  read_[e] = fence > read_[e] ? fence : read_[e];
}

bool IntelGen6Activity::busy(const IntelGen6Requests& requests) const {
  if (write_ != 0 && !requests.completed(write_engine_, write_)) return true;
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    if (read_[e] != 0 && !requests.completed(static_cast<Engine>(e), read_[e])) return true;
  }
  return false;
}

MemStatus IntelGen6Activity::wait(IntelGen6Requests& requests, bool write, uint64_t timeout_us) const {
  Dependency deps[kMaxDependencies];
  const uint32_t n = dependencies(write, deps);
  for (uint32_t i = 0; i < n; ++i) {
    const MemStatus st = requests.wait(deps[i].engine, deps[i].fence, timeout_us);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- construction

UniquePointer<IntelGen6Requests> IntelGen6Requests::create(IntelGen6Gt& gt, allocators::IAllocator& allocator, driver::ITimeSource& time,
                                                           const RequestsConfig& config) {
  if (config.first_sequence == 0 || config.first_sequence > sem::kLastSequence || config.wait_step_us == 0 || config.max_pending == 0 ||
      config.heartbeat_periods == 0) [[unlikely]] {
    return {};
  }
  return UniquePointer<IntelGen6Requests>::make(allocator, gt, allocator, time, config);
}

IntelGen6Requests::IntelGen6Requests(IntelGen6Gt& gt, allocators::IAllocator& allocator, driver::ITimeSource& time, const RequestsConfig& config)
    : gt_(gt), allocator_(allocator), time_(time), config_(config), engines_{{allocator}, {allocator}, {allocator}}, contexts_(allocator) {}

IntelGen6Requests::~IntelGen6Requests() {
  if (started()) stop();
}

bool IntelGen6Requests::started() const {
  kernel::ScopedMutex lock(mutex_);
  return started_;
}

bool IntelGen6Requests::wedged() const {
  kernel::ScopedMutex lock(mutex_);
  return wedged_;
}

uint32_t IntelGen6Requests::breadcrumb(const EngineState& e) const { return __atomic_load_n(&e.status[kSequenceDword], __ATOMIC_ACQUIRE); }

// ---------------------------------------------------------------- contexts

MemStatus IntelGen6Requests::bind_context(IntelGen6Context& context) {
  // 10.5: LLC (Linux's level on this LLC part; the per-process status page inside must be snooped memory, never stolen memory).
  return gt_.bind_contiguous(context.buffer_.bus(), context.buffer_.size(), CacheLevel::Cached, intel_mem::GgttPlacement{}, &context.ggtt_);
}

void IntelGen6Requests::release_context(IntelGen6Context& context) {
  if (context.ggtt_ != 0) (void)gt_.unbind(context.ggtt_, context.view_.size());   // the GGTT may already be gone (GT stopped)
  context.ggtt_ = 0;
  if (current_ == &context) current_ = nullptr;
  (void)contexts_.erase(&context);
}

MemStatus IntelGen6Requests::create_context(IntelGen6Context** out) {
  *out = nullptr;
  kernel::ScopedMutex lock(mutex_);
  if (!started_ || !gt_.default_context_ready()) [[unlikely]] return MemStatus::NotReady;
  if (wedged_) [[unlikely]] return MemStatus::Invalid;
  IntelGen6Context* c = contexts_.emplace();
  if (!c) [[unlikely]] return MemStatus::OutOfMemory;
  if (!c->buffer_.allocate(allocator_, default_.view_.size(), 4096, driver::DmaZone::Below4G)) [[unlikely]] {
    (void)contexts_.erase(c);
    return MemStatus::OutOfMemory;
  }
  c->view_ = c->buffer_.view();
  c->owned_ = true;
  // A copy of the saved default image: restored at its first switch (the golden state).
  (void)c->view_.copy_from(ConstByteView(default_.view_.data(), default_.view_.size()));
  c->saved_ = true;
  const MemStatus st = bind_context(*c);
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)contexts_.erase(c);
    return st;
  }
  *out = c;
  return MemStatus::Ok;
}

const IntelGen6Context* IntelGen6Requests::current_context() const {
  kernel::ScopedMutex lock(mutex_);
  return current_;
}

MemStatus IntelGen6Requests::switch_to_kernel(uint64_t timeout_us) {
  uint64_t fence = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (current_ == nullptr || current_ == kernel_ || !kernel_) return MemStatus::Ok;
    Submission s;
    s.engine = Engine::Render;
    s.context = kernel_;
    const MemStatus st = submit_locked(s, &fence);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return wait(Engine::Render, fence, timeout_us);
}

MemStatus IntelGen6Requests::destroy_context(IntelGen6Context* context) {
  uint64_t last = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (!context || !contexts_.contains(context) || context == kernel_) [[unlikely]] return MemStatus::BadArgument;
    last = context->last_fence_;
  }
  MemStatus st = last != 0 ? wait(Engine::Render, last, config_.idle_timeout_us) : MemStatus::Ok;
  // A failed request still left the context (the reset cleared CCID): Invalid is no reason to keep it.
  if (st == MemStatus::Invalid) st = MemStatus::Ok;
  if (st != MemStatus::Ok) [[unlikely]] return st;
  bool current = false;
  {
    kernel::ScopedMutex lock(mutex_);
    current = current_ == context;
  }
  if (current) {
    st = switch_to_kernel(config_.idle_timeout_us);
    if (st != MemStatus::Ok && st != MemStatus::Invalid) [[unlikely]] return st;
  }
  kernel::ScopedMutex lock(mutex_);
  if (context->last_fence_ != last || current_ == context) [[unlikely]] return MemStatus::Busy;   // used again meanwhile
  release_context(*context);
  return MemStatus::Ok;
}

void IntelGen6Requests::reset_to_default_locked(IntelGen6Context* context) {
  // 15.5 step 10: the context current at the hang may be corrupt: its next use restores the default image.
  if (!context || context == &default_ || !gt_.default_context_ready()) return;
  (void)context->view_.copy_from(ConstByteView(default_.view_.data(), default_.view_.size()));
  context->saved_ = true;
}

// ---------------------------------------------------------------- start and stop

void IntelGen6Requests::unwind_start() {
  if (golden_ggtt_ != 0) (void)gt_.unbind(golden_ggtt_, golden_.size());
  golden_ggtt_ = 0;
  golden_.release();
  if (kernel_) release_context(*kernel_);
  kernel_ = nullptr;
  current_ = nullptr;
  started_ = false;
}

MemStatus IntelGen6Requests::start() {
  uint64_t golden_fence = 0, saved_fence = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (started_) [[unlikely]] return MemStatus::Busy;
    if (!gt_.running() || gt_.context_image_ggtt() == 0) [[unlikely]] return MemStatus::NotReady;
    engine_mask_ = gt_.engine_mask();
    const intel_mem::IntelMemDevice device = gt_.identity().device();
    for (uint32_t i = 0; i < kEngineCount; ++i) {
      EngineState& e = engines_[i];
      const Engine engine = static_cast<Engine>(i);
      e.in_use = in_mask(engine_mask_, i);
      e.inflight.clear();
      e.held.clear();
      e.heartbeat_fence = 0;
      e.heartbeat_age = 0;
      if (!e.in_use) continue;
      const EngineMemory& m = gt_.engine_memory(engine);
      if (!m.started) [[unlikely]] return MemStatus::NotReady;
      // Rings are mapped uncached (5.1): the reservations are written back from the CPU caches on commit.
      MemStatus st = e.ring.init(m.ring.cast<uint32_t>(), m.ring_ggtt, device, true);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      // The software ring starts where the engine is (0 after the GT's bring-up, a reset or a resume; elsewhere after an earlier stop()).
      uint32_t head = 0;
      st = gt_.engines().read_head(engine, &head);
      if (st == MemStatus::Ok) st = e.ring.reset(head & ~7u);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      e.status = m.status.cast<uint32_t>();
      e.at.status_page = m.status_ggtt;
      e.at.scratch = engine == Engine::Render ? gt_.pipe_control_scratch() : m.status_ggtt + kStatusScratchOffset;
      const uint64_t capacity = m.ring.size() / kSmallestRequestBytes + 2;
      if (!e.inflight.reserve(capacity) || !e.held.reserve(capacity + config_.max_pending)) [[unlikely]] return MemStatus::OutOfMemory;
      e.next_seq = config_.first_sequence;
      __atomic_store_n(&e.status[kSequenceDword], config_.first_sequence - 1u, __ATOMIC_RELEASE);
    }
    if (config_.semaphores) {
      const MemStatus st = reset_semaphore_mailboxes(gt_.uncore(), engine_mask_);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
    // The template: the GT's default image (not saved yet: its first switch inhibits the restore).
    default_.view_ = gt_.context_image_view();
    default_.ggtt_ = gt_.context_image_ggtt();
    default_.saved_ = false;
    default_.kernel_ = true;
    default_.last_fence_ = 0;
    gt_.set_default_context_ready(false);
    // The kernel context (15.7, 10.5): empty, first entered with restore inhibit right after the golden state, so it inherits it.
    kernel_ = contexts_.emplace();
    if (!kernel_) [[unlikely]] return MemStatus::OutOfMemory;
    if (!kernel_->buffer_.allocate(allocator_, default_.view_.size(), 4096, driver::DmaZone::Below4G)) [[unlikely]] {
      (void)contexts_.erase(kernel_);
      kernel_ = nullptr;
      return MemStatus::OutOfMemory;
    }
    kernel_->view_ = kernel_->buffer_.view();
    kernel_->owned_ = true;
    kernel_->kernel_ = true;
    MemStatus st = bind_context(*kernel_);
    if (st != MemStatus::Ok) [[unlikely]] {
      (void)contexts_.erase(kernel_);
      kernel_ = nullptr;
      return st;
    }
    // The golden buffer (D11): two pages (10.3's prefetch page), bound in the GGTT, run privileged.
    if (!golden_.allocate(allocator_, kGoldenBufferBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] {
      unwind_start();
      return MemStatus::OutOfMemory;
    }
    st = gt_.bind_contiguous(golden_.bus(), golden_.size(), CacheLevel::Cached, intel_mem::GgttPlacement{}, &golden_ggtt_);
    if (st == MemStatus::Ok) st = build_golden_state(golden_.view().cast<uint32_t>(), golden_ggtt_);
    if (st != MemStatus::Ok) [[unlikely]] {
      unwind_start();
      return st;
    }
    current_ = nullptr;
    restart_due_ = false;
    wedged_ = false;
    suspended_ = false;
    parked_ = false;
    (void)gt_.consume_context_lost();   // CCID is 0 now; the first switch says so itself
    started_ = true;
    // Request 1: the default image with restore inhibit, the golden batch. Request 2: the kernel context, which saves the default image.
    Submission golden;
    golden.engine = Engine::Render;
    golden.batch = golden_ggtt_;
    golden.privileged = true;
    golden.context = &default_;
    st = submit_locked(golden, &golden_fence);
    if (st == MemStatus::Ok) {
      Submission save;
      save.engine = Engine::Render;
      save.context = kernel_;
      st = submit_locked(save, &saved_fence);
    }
    if (st != MemStatus::Ok) [[unlikely]] {
      fail_all_locked();
      unwind_start();
      return st;
    }
  }
  MemStatus st = wait(Engine::Render, golden_fence, config_.idle_timeout_us);
  if (st == MemStatus::Ok) st = wait(Engine::Render, saved_fence, config_.idle_timeout_us);
  kernel::ScopedMutex lock(mutex_);
  if (st != MemStatus::Ok || !default_.saved_) [[unlikely]] {
    fail_all_locked();
    unwind_start();
    return st == MemStatus::Ok ? MemStatus::Invalid : st;
  }
  // The golden buffer is no longer needed: the default image holds its state.
  (void)gt_.unbind(golden_ggtt_, golden_.size());
  golden_ggtt_ = 0;
  golden_.release();
  gt_.set_default_context_ready(true);
  return MemStatus::Ok;
}

void IntelGen6Requests::stop() {
  if (!started()) return;
  (void)wait_all(config_.idle_timeout_us);
  (void)switch_to_kernel(config_.idle_timeout_us);
  kernel::ScopedMutex lock(mutex_);
  fail_all_locked();
  // Every context, the kernel's last (the hardware may still name it in CCID: the GT stops next).
  ObjectCursor cursor;
  while (contexts_.first(&cursor)) {
    IntelGen6Context* c = contexts_.element(cursor);
    if (c == kernel_) {
      if (!contexts_.next(&cursor)) break;
      c = contexts_.element(cursor);
    }
    release_context(*c);
  }
  unwind_start();
  gt_.set_default_context_ready(false);
}

// ---------------------------------------------------------------- submission

bool IntelGen6Requests::dependency_ready(Engine engine, uint64_t fence) const {
  return engines_[index(engine)].timeline.finished(fence);
}

const IntelGen6Requests::Record* IntelGen6Requests::find_inflight(Engine engine, uint64_t fence) const {
  for (const Record& r : engines_[index(engine)].inflight.view()) {
    if (r.fence == fence) return &r;
  }
  return nullptr;
}

MemStatus IntelGen6Requests::submit(const Submission& submission, uint64_t* fence) {
  kernel::ScopedMutex lock(mutex_);
  return submit_locked(submission, fence);
}

MemStatus IntelGen6Requests::submit_locked(const Submission& s, uint64_t* fence) {
  *fence = 0;
  const uint32_t i = static_cast<uint32_t>(s.engine);
  if (i >= kEngineCount) [[unlikely]] return MemStatus::BadArgument;
  if (!started_ || suspended_) [[unlikely]] return MemStatus::NotReady;
  if (wedged_) [[unlikely]] return MemStatus::Invalid;
  EngineState& e = engines_[i];
  if (!e.in_use) [[unlikely]] return MemStatus::Unsupported;
  if ((s.batch & 3u) != 0 || s.batch >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (s.context && (s.engine != Engine::Render || (s.context != &default_ && !contexts_.contains(s.context)))) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  Record r;
  r.batch = s.batch;
  r.privileged = s.privileged;
  r.context = s.context;
  for (const Dependency& d : s.after) {
    const uint32_t de = static_cast<uint32_t>(d.engine);
    if (de >= kEngineCount || d.fence == 0 || d.fence > engines_[de].timeline.last_created()) [[unlikely]] return MemStatus::BadArgument;
    if (de == i) continue;   // the same ring runs in order
    r.after[de] = d.fence > r.after[de] ? d.fence : r.after[de];
  }
  if (e.held.count() >= config_.max_pending) [[unlikely]] return MemStatus::Busy;
  r.fence = e.timeline.create();
  if (r.context) r.context->last_fence_ = r.fence;
  *fence = r.fence;
  return queue_locked(s.engine, static_cast<Record&&>(r));
}

MemStatus IntelGen6Requests::queue_locked(Engine engine, Record&& record) {
  EngineState& e = engines_[index(engine)];
  if (!e.held.push_back(static_cast<Record&&>(record))) [[unlikely]] return MemStatus::OutOfMemory;   // reserved: does not happen
  flush_held_locked();
  return MemStatus::Ok;
}

// Writes one request into its ring (10.3 to 10.6): [MI_SET_CONTEXT] [address-space switch] [semaphore waits] [invalidate, batch start]
// tail [semaphore signals]. NoSpace leaves everything as it was (the request stays held).
MemStatus IntelGen6Requests::write_locked(Engine engine, Record& r) {
  EngineState& e = engines_[index(engine)];
  const bool render = engine == Engine::Render;
  // Sequence numbers: never past kLastSequence (10.6: no wrap between a signal and its wait; the breadcrumb compare is plain too).
  if (e.next_seq > sem::kLastSequence) [[unlikely]] {
    restart_due_ = true;
    return MemStatus::NoSpace;
  }
  // The context (render): the requested one, or the current one, or the kernel context when CCID is 0.
  IntelGen6Context* target = nullptr;
  bool lost = false;
  ContextSwitch sw;
  if (render) {
    lost = gt_.consume_context_lost();
    if (lost) current_ = nullptr;
    target = r.context ? r.context : (current_ ? current_ : kernel_);
  }
  const bool do_switch = render && target != current_;
  bool reload = gt_.consume_directory_reload(engine);
  const uint32_t directory = gt_.directory_base();
  if (do_switch && directory != 0) reload = true;   // the restore loads the directory registers from the image: load ours after it
  if (do_switch) {
    sw.image = target->ggtt_;
    sw.saved_before = target->saved_;
    sw.mappings_changed = reload;
    sw.scratch = e.at.scratch;
  }
  // Semaphore waits for dependencies already written to another ring (otherwise the request is not here: flush_held_locked).
  uint32_t waits[kEngineCount] = {};
  uint32_t wait_count = 0;
  if (config_.semaphores) {
    for (uint32_t d = 0; d < kEngineCount; ++d) {
      if (r.after[d] == 0 || dependency_ready(static_cast<Engine>(d), r.after[d])) continue;
      const Record* dep = find_inflight(static_cast<Engine>(d), r.after[d]);
      if (!dep) [[unlikely]] {
        if (reload) gt_.rearm_directory_reload(engine);   // (a lost context needs nothing: current_ stays null)
        return MemStatus::NoSpace;   // not written yet: wait in software
      }
      waits[d] = dep->seq;
      ++wait_count;
    }
  }
  uint32_t dwords = tail_dwords(engine);
  if (do_switch) dwords += context_switch_dwords(sw);
  if (reload && directory != 0) dwords += address_space_switch_dwords(engine);
  dwords += wait_count * sem::kWaitDwords;
  if (r.batch != 0) dwords += invalidate_dwords(engine) + kBatchStartDwords;
  if (config_.semaphores) dwords += semaphore_signal_dwords(engine, engine_mask_);

  IntelMemCommandWriter w;
  MemStatus st = e.ring.begin(dwords, &w);
  if (st != MemStatus::Ok) {
    if (reload) gt_.rearm_directory_reload(engine);
    return st;   // NoSpace: retire and try again later
  }
  const uint32_t seq = e.next_seq;
  if (do_switch) st = emit_context_switch(sw, w);
  if (st == MemStatus::Ok && reload && directory != 0) st = emit_address_space_switch(engine, e.at, directory, w);
  for (uint32_t d = 0; st == MemStatus::Ok && d < kEngineCount; ++d) {
    if (waits[d] != 0) st = emit_semaphore_wait(engine, static_cast<Engine>(d), waits[d], w);
  }
  if (st == MemStatus::Ok && r.batch != 0) st = emit_invalidate(engine, e.at, w);
  if (st == MemStatus::Ok && r.batch != 0) st = emit_batch_start(w, r.batch, r.privileged);
  if (st == MemStatus::Ok) st = emit_tail(engine, e.at, seq, w);
  if (st == MemStatus::Ok && config_.semaphores) st = emit_semaphore_signal(engine, seq, engine_mask_, w);
  if (st == MemStatus::Ok) st = e.ring.commit(w);
  if (st != MemStatus::Ok) [[unlikely]] {
    e.ring.abandon();
    if (reload) gt_.rearm_directory_reload(engine);
    return st;
  }
  ++e.next_seq;
  r.seq = seq;
  r.tail = e.ring.tail();
  if (render) {
    if (do_switch) {
      // The switch saves the outgoing context into its image (when CCID names one).
      if (current_) current_->saved_ = true;
      current_ = target;
    }
    r.ran_in = target;
    target->last_fence_ = r.fence > target->last_fence_ ? r.fence : target->last_fence_;
  }
  if (parked_) {
    (void)gt_.unpark();   // a failure leaves the GT at its idle frequency: slower, still correct
    parked_ = false;
  }
  const MemStatus tail = gt_.engines().write_tail(engine, e.ring.tail());
  if (tail == MemStatus::Timeout) ++tail_timeouts_;   // 10.3: the video engine's sleep indicator; logged, the tail is written
  return MemStatus::Ok;
}

// The oldest held request of an engine, if its dependencies allow it and its ring has room. False: nothing was written.
bool IntelGen6Requests::write_held_locked(uint32_t i) {
  EngineState& e = engines_[i];
  Record& r = e.held[0];
  for (uint32_t d = 0; d < kEngineCount; ++d) {
    if (r.after[d] == 0 || dependency_ready(static_cast<Engine>(d), r.after[d])) continue;
    // 10.6: with semaphores a dependency already in another ring becomes a hardware wait; otherwise the request waits here.
    if (!config_.semaphores || find_inflight(static_cast<Engine>(d), r.after[d]) == nullptr) return false;
  }
  MemStatus st = write_locked(static_cast<Engine>(i), r);
  if (st == MemStatus::NoSpace) {
    if (restart_due_) return false;
    // A full ring: move the head past what has completed and try once more.
    const uint32_t done = breadcrumb(e);
    bool moved = false;
    while (e.inflight.count() != 0 && e.inflight[0].seq <= done) {
      (void)e.ring.set_head(e.inflight[0].tail);
      e.timeline.signal(e.inflight[0].fence, e.inflight[0].failed);
      (void)e.inflight.remove_at(0);
      moved = true;
    }
    if (!moved) return false;
    st = write_locked(static_cast<Engine>(i), r);
    if (st == MemStatus::NoSpace) return false;
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    // Not writable at all (an argument the encoders refuse): it is failed and written as an empty request, so that its fence is still
    // signalled in order.
    r.batch = 0;
    r.failed = true;
    r.context = nullptr;
    if (write_locked(static_cast<Engine>(i), r) != MemStatus::Ok) return false;
  }
  if (!e.inflight.push_back(static_cast<Record&&>(r))) [[unlikely]] return false;   // reserved for the ring's capacity
  (void)e.held.remove_at(0);
  return true;
}

void IntelGen6Requests::flush_held_locked() {
  if (restart_due_ && idle_locked()) {
    if (!restart_locked()) [[unlikely]] return;
  }
  // Until nothing moves: a request written to one ring can let a held one of another ring follow it (semaphores).
  for (bool progress = true; progress;) {
    progress = false;
    for (uint32_t i = 0; i < kEngineCount; ++i) {
      while (engines_[i].in_use && engines_[i].held.count() != 0 && !restart_due_ && write_held_locked(i)) progress = true;
    }
  }
}

bool IntelGen6Requests::idle_locked() const {
  for (const EngineState& e : engines_) {
    if (e.inflight.count() != 0) return false;
  }
  return true;
}

// 10.6: every engine idle, the mailboxes and the image copies cleared, the breadcrumbs and numbers back to the start.
bool IntelGen6Requests::restart_locked() {
  if (config_.semaphores) {
    if (reset_semaphore_mailboxes(gt_.uncore(), engine_mask_) != MemStatus::Ok) [[unlikely]] return false;
    const bool ppgtt = gt_.directory_base() != 0;
    ObjectCursor cursor;
    for (bool more = contexts_.first(&cursor); more; more = contexts_.next(&cursor)) {
      IntelGen6Context* c = contexts_.element(cursor);
      IntelGen6ContextImage image(c->view_, ppgtt);
      (void)image.clear_mailboxes();
    }
    IntelGen6ContextImage image(default_.view_, ppgtt);
    (void)image.clear_mailboxes();
  }
  for (EngineState& e : engines_) {
    if (!e.in_use) continue;
    e.next_seq = 1;
    __atomic_store_n(&e.status[kSequenceDword], 0u, __ATOMIC_RELEASE);
  }
  restart_due_ = false;
  ++restarts_;
  return true;
}

// ---------------------------------------------------------------- completion

void IntelGen6Requests::retire_locked() {
  for (EngineState& e : engines_) {
    if (!e.in_use) continue;
    const uint32_t done = breadcrumb(e);
    while (e.inflight.count() != 0 && e.inflight[0].seq <= done) {
      (void)e.ring.set_head(e.inflight[0].tail);
      e.timeline.signal(e.inflight[0].fence, e.inflight[0].failed);
      (void)e.inflight.remove_at(0);
    }
    if (e.heartbeat_fence != 0 && e.timeline.finished(e.heartbeat_fence)) {
      e.heartbeat_fence = 0;
      e.heartbeat_age = 0;
    }
  }
  flush_held_locked();
  if (!parked_ && started_ && !suspended_ && idle_locked()) {
    bool held = false;
    for (const EngineState& e : engines_) held = held || e.held.count() != 0;
    if (!held) {
      (void)gt_.park();   // 15.1, 15.2: the last request retired
      parked_ = true;
    }
  }
}

void IntelGen6Requests::retire() {
  kernel::ScopedMutex lock(mutex_);
  if (started_) retire_locked();
}

void IntelGen6Requests::on_interrupt(const EngineInterrupts& events) {
  bool any = false;
  for (uint16_t ev : events.events) any = any || ev != 0;
  if (any) retire();
}

bool IntelGen6Requests::completed(Engine engine, uint64_t fence) const { return engines_[index(engine)].timeline.finished(fence); }

MemStatus IntelGen6Requests::wait(Engine engine, uint64_t fence, uint64_t timeout_us) {
  const uint32_t i = static_cast<uint32_t>(engine);
  if (i >= kEngineCount || fence == 0 || fence > engines_[i].timeline.last_created()) [[unlikely]] return MemStatus::BadArgument;
  driver::FenceTimeline& timeline = engines_[i].timeline;
  auto result = [&]() { return timeline.wait(fence, 0) == driver::FenceStatus::Failed ? MemStatus::Invalid : MemStatus::Ok; };
  if (timeline.finished(fence)) return result();
  retire();
  if (timeline.finished(fence)) return result();
  // 14.2: the engine's user interrupt open while someone waits; 15.2: a waiting client boosts the frequency.
  const bool waiter = gt_.interrupts().add_waiter(engine) == MemStatus::Ok;
  const bool boost = gt_.rps().enabled() && gt_.rps().add_boost() == MemStatus::Ok;
  const uint64_t start = time_.now_us();
  uint64_t slept = 0;
  MemStatus st = MemStatus::Timeout;
  for (;;) {
    retire();
    if (timeline.finished(fence)) {
      st = result();
      break;
    }
    const uint64_t now = time_.now_us();
    const uint64_t elapsed = now - start > slept ? now - start : slept;
    if (elapsed >= timeout_us || wedged()) break;
    if (config_.poll) config_.poll->poll();
    if (config_.interrupts) {
      (void)timeline.wait(fence, config_.wait_step_us);   // woken by the deferred work's retire()
    } else {
      time_.delay_us(config_.wait_step_us);
    }
    slept += config_.wait_step_us;
  }
  if (st == MemStatus::Timeout && timeline.finished(fence)) st = result();
  if (boost) (void)gt_.rps().remove_boost();
  if (waiter) (void)gt_.interrupts().remove_waiter(engine);
  return st;
}

MemStatus IntelGen6Requests::wait_all(uint64_t timeout_us) {
  for (uint32_t i = 0; i < kEngineCount; ++i) {
    if (!engines_[i].in_use) continue;
    const uint64_t last = engines_[i].timeline.last_created();
    if (last == 0) continue;
    const MemStatus st = wait(static_cast<Engine>(i), last, timeout_us);
    if (st != MemStatus::Ok && st != MemStatus::Invalid) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

void IntelGen6Requests::fail_all_locked() {
  for (EngineState& e : engines_) {
    for (const Record& r : e.inflight.view()) e.timeline.signal(r.fence, true);
    for (const Record& r : e.held.view()) e.timeline.signal(r.fence, true);
    e.inflight.clear();
    e.held.clear();
    e.heartbeat_fence = 0;
    e.heartbeat_age = 0;
  }
}

// ---------------------------------------------------------------- power

MemStatus IntelGen6Requests::idle(uint64_t timeout_us) {
  MemStatus st = wait_all(timeout_us);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = switch_to_kernel(timeout_us);
  return st == MemStatus::Invalid ? MemStatus::Ok : st;
}

MemStatus IntelGen6Requests::suspend() {
  if (!started()) [[unlikely]] return MemStatus::NotReady;
  MemStatus st = idle(config_.idle_timeout_us);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  kernel::ScopedMutex lock(mutex_);
  st = gt_.suspend();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  suspended_ = true;
  parked_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen6Requests::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (!started_ || !suspended_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus st = gt_.resume();
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 15.7: the ring registers are lost and the engines restarted empty at 0; context images and status pages (system memory) are kept.
  for (EngineState& e : engines_) {
    if (e.in_use) (void)e.ring.reset(0);
  }
  if (config_.semaphores) (void)reset_semaphore_mailboxes(gt_.uncore(), engine_mask_);
  current_ = nullptr;
  suspended_ = false;
  parked_ = false;
  flush_held_locked();
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- hangs (15.5, 15.6)

MemStatus IntelGen6Requests::heartbeat(HeartbeatReport* report) {
  *report = HeartbeatReport{};
  kernel::ScopedMutex lock(mutex_);
  if (!started_ || suspended_ || wedged_) return MemStatus::Ok;
  retire_locked();
  uint8_t hung = 0;
  for (uint32_t i = 0; i < kEngineCount; ++i) {
    EngineState& e = engines_[i];
    const Engine engine = static_cast<Engine>(i);
    if (!e.in_use) continue;
    if (e.inflight.count() == 0 && e.held.count() == 0) {
      e.heartbeat_fence = 0;
      e.heartbeat_age = 0;
      continue;
    }
    if (e.heartbeat_fence == 0) {
      // A heartbeat behind the engine's work (keeping the render context).
      Submission beat;
      beat.engine = engine;
      uint64_t fence = 0;
      if (e.held.count() < config_.max_pending && submit_locked(beat, &fence) == MemStatus::Ok) {
        e.heartbeat_fence = fence;
        e.heartbeat_age = 0;
      }
      continue;
    }
    // Progress since the last call (a breadcrumb passed), or nothing of this engine's own in the ring (held back behind another
    // engine's work): not this engine's hang.
    const uint32_t seen = breadcrumb(e);
    if (seen != e.last_seen || e.inflight.count() == 0) {
      e.last_seen = seen;
      e.heartbeat_age = 0;
      continue;
    }
    if (++e.heartbeat_age < config_.heartbeat_periods) continue;
    // 15.6: parked in a semaphore wait whose signals have all completed: the signal was lost (its signaller was reset); end the wait.
    bool semaphore = false, event = false;
    if (gt_.engines().waiting(engine, &semaphore, &event) == MemStatus::Ok && semaphore && e.inflight.count() != 0) {
      const Record& oldest = e.inflight[0];
      bool lost = true;
      bool waited = false;
      for (uint32_t d = 0; d < kEngineCount; ++d) {
        if (oldest.after[d] == 0) continue;
        waited = true;
        lost = lost && dependency_ready(static_cast<Engine>(d), oldest.after[d]);
      }
      if (waited && lost && gt_.engines().release_wait(engine, IntelGen6Engines::kCtlSemaphoreWait) == MemStatus::Ok) {
        report->released = static_cast<uint8_t>(report->released | (1u << i));
        ++released_;
        e.heartbeat_age = 0;
        continue;
      }
      if (waited && !lost) continue;   // waiting on another engine's work: that engine's own heartbeat decides
    }
    hung = static_cast<uint8_t>(hung | (1u << i));
  }
  report->hung = hung;
  if (hung == 0) return MemStatus::Ok;
  report->recovery = recover_locked(hung);
  return report->recovery;
}

MemStatus IntelGen6Requests::recover(uint8_t hung) {
  kernel::ScopedMutex lock(mutex_);
  if (!started_) [[unlikely]] return MemStatus::NotReady;
  return recover_locked(hung & engine_mask_);
}

MemStatus IntelGen6Requests::recover_locked(uint8_t hung) {
  ++hangs_;
  retire_locked();
  // 15.6: the error record first, while the engines still show where they stopped.
  if (capture_errors(gt_.uncore(), engine_mask_, &last_error_) != MemStatus::Ok) last_error_ = ErrorRecord{};
  last_error_.time_us = time_.now_us();
  // Step 10: the guilty request of each hung engine is the oldest one that has not completed.
  for (uint32_t i = 0; i < kEngineCount; ++i) {
    EngineState& e = engines_[i];
    if (in_mask(hung, i) && e.inflight.count() != 0) e.inflight[0].failed = true;
  }
  // The render context current at the hang: the one the oldest incomplete render request runs in, or the last one written.
  IntelGen6Context* at_hang = engines_[0].inflight.count() != 0 ? engines_[0].inflight[0].ran_in : current_;
  last_reset_ = ResetReport{};
  const MemStatus st = gt_.recover(&last_reset_);
  if (st != MemStatus::Ok) [[unlikely]] {
    wedged_ = true;   // 15.5 step 4: the GPU is dead; every waiter is released with a failure
    fail_all_locked();
    return st;
  }
  parked_ = false;
  current_ = nullptr;   // CCID is 0 after the reset
  reset_to_default_locked(at_hang);
  if (config_.semaphores) (void)reset_semaphore_mailboxes(gt_.uncore(), engine_mask_);
  for (EngineState& e : engines_) {
    if (!e.in_use) continue;
    (void)e.ring.reset(0);   // 7.4 started each ring empty at offset 0
    e.heartbeat_fence = 0;
    e.heartbeat_age = 0;
    // The guilty request is skipped (its fence fails; everything before it had completed), the rest go back in front of the held ones.
    uint64_t at = 0;
    for (uint64_t n = 0; n < e.inflight.count(); ++n) {
      Record& r = e.inflight[n];
      if (r.failed) {
        e.timeline.signal(r.fence, true);
        continue;
      }
      r.seq = 0;
      r.ran_in = nullptr;
      if (e.held.insert(at, static_cast<Record&&>(r))) {
        ++at;
        ++replayed_;
      } else {
        e.timeline.signal(r.fence, true);   // reserved for this: does not happen
      }
    }
    e.inflight.clear();
  }
  flush_held_locked();
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- counters

uint32_t IntelGen6Requests::hangs() const {
  kernel::ScopedMutex lock(mutex_);
  return hangs_;
}
uint32_t IntelGen6Requests::released_waits() const {
  kernel::ScopedMutex lock(mutex_);
  return released_;
}
uint32_t IntelGen6Requests::restarts() const {
  kernel::ScopedMutex lock(mutex_);
  return restarts_;
}
uint32_t IntelGen6Requests::replayed() const {
  kernel::ScopedMutex lock(mutex_);
  return replayed_;
}
uint32_t IntelGen6Requests::tail_timeouts() const {
  kernel::ScopedMutex lock(mutex_);
  return tail_timeouts_;
}
uint32_t IntelGen6Requests::pending(Engine engine) const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(engines_[index(engine)].held.count());
}
uint32_t IntelGen6Requests::in_flight(Engine engine) const {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(engines_[index(engine)].inflight.count());
}
uint32_t IntelGen6Requests::next_sequence(Engine engine) const {
  kernel::ScopedMutex lock(mutex_);
  return engines_[index(engine)].next_seq;
}

}  // namespace hardware::intel_gen6
