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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDefaultContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGtt.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::IntelMemDmaFence;

namespace {

constexpr uint64_t kPageBytes = 4096;
constexpr uint64_t kGpuLimit = 1ull << 48;

uint64_t round_page(uint64_t bytes) { return (bytes + kPageBytes - 1) & ~(kPageBytes - 1); }

// Sequence numbers wrap: `seq` is done once the PPHWSP's value has reached it.
bool sequence_done(uint32_t seq, uint32_t completed) { return static_cast<int32_t>(completed - seq) >= 0; }

ConstByteView bytes_of_words(ArrayView<uint32_t> words) {
  return ConstByteView(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);   // dwords as bytes for cache maintenance
}

}  // namespace

XeHpgScheduler::XeHpgScheduler(IntelXeHpgDevice& device, allocators::IAllocator& allocator, driver::ITimeSource& time)
    : device_(device), allocator_(allocator), time_(time), contexts_(allocator) {}

XeHpgScheduler::~XeHpgScheduler() { stop(); }

uint16_t XeHpgScheduler::user_class(EngineClass engine_class) {
  switch (engine_class) {
    case EngineClass::Render: return 0;
    case EngineClass::Copy: return 1;
    case EngineClass::Video: return 2;
    case EngineClass::VideoEnhance: return 3;
    case EngineClass::Compute: return 4;
    default: return IntelMemDmaFence::kNoClass;
  }
}

uint64_t hang_replay_bytes(EngineClass engine_class) {
  const bool large = engine_class == EngineClass::Render || engine_class == EngineClass::Compute;
  return (large ? 13u : 1u) * kPageBytes;
}

bool XeHpgScheduler::engine_index(GtKind gt, EngineClass engine_class, uint32_t instance, uint32_t* index) const {
  for (uint32_t i = 0; i < engine_count_; ++i) {
    const Engine& e = engines_[i];
    if (e.gt == gt && e.engine->engine_class == engine_class && e.engine->instance == instance) {
      *index = i;
      return true;
    }
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------------------- start, stop

XeHpgStatus XeHpgScheduler::start() {
  kernel::ScopedMutex guard(mutex_);
  if (started_) [[unlikely]] return XeHpgStatus::Busy;
  if (!device_.running()) [[unlikely]] return XeHpgStatus::NotReady;
  const GtKind kinds[2] = {GtKind::Primary, GtKind::Media};
  for (GtKind kind : kinds) {
    const XeHpgGtState* g = device_.gt(kind);
    if (!g) continue;
    for (uint32_t i = 0; i < g->engines.count; ++i) {
      if (g->engines.engines[i].engine_class == EngineClass::Other) continue;   // GSCCS0: the GSC firmware's commands only (13)
      if (!device_.default_context(kind, g->engines.engines[i].engine_class)) [[unlikely]] {
        engine_count_ = 0;
        return XeHpgStatus::NotReady;
      }
      const XeHpgStatus st = make_engine(kind, i);
      if (st != XeHpgStatus::Ok) [[unlikely]] {
        for (uint32_t k = 0; k < engine_count_; ++k) engines_[k] = Engine{};
        engine_count_ = 0;
        return st;
      }
    }
  }
  started_ = true;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgScheduler::make_engine(GtKind gt, uint32_t index) {
  if (engine_count_ >= 2 * kMaxEngines) [[unlikely]] return XeHpgStatus::Invalid;
  const XeHpgGtState* g = device_.gt(gt);
  intel_mem::IntelMemUncore* uncore = device_.uncore(gt);
  if (!g || !uncore) [[unlikely]] return XeHpgStatus::NotReady;
  Engine& e = engines_[engine_count_];
  e = Engine{};
  e.engine = &g->engines.engines[index];
  e.gt = gt;
  ArrayView<uint32_t> page;
  uint64_t page_ggtt = 0;
  if (!device_.engine_status_page(gt, index, &page, &page_ggtt)) [[unlikely]] return XeHpgStatus::NotReady;
  intel_mem::ExeclistConfig config;
  XeHpgStatus st = execlist_config(*e.engine, page, page_ggtt, &config);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  e.port = UniquePointer<intel_mem::IntelMemExeclistEngine>::make(allocator_, *uncore, config);
  if (!e.port) [[unlikely]] return XeHpgStatus::OutOfMemory;
  st = from_mem_status(e.port->reset_csb());
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = make_idle(e);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    e = Engine{};
    return st;
  }
  ++engine_count_;
  return XeHpgStatus::Ok;
}

// 10.3: the idle context of an engine (two MI_NOOPs, software ID 0) in its own block: an empty PML4 page, the image, the ring.
XeHpgStatus XeHpgScheduler::make_idle(Engine& e) {
  const XeHpgIdentity& identity = device_.identity();
  intel_mem::ContextImageLayout layout;
  XeHpgStatus st = from_mem_status(intel_mem::context_image_layout(identity.mem(), e.engine->engine_class, kContextFlavour, &layout));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const uint64_t image_bytes = round_page(layout.total_bytes);
  const uint64_t image_at = kPageBytes, ring_at = image_at + image_bytes, total = ring_at + kPageBytes;
  if (!e.idle_memory.allocate(allocator_, total, kPageBytes)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  ArrayView<uint32_t> words;
  if (!e.idle_memory.view().try_cast<uint32_t>(&words)) [[unlikely]] return XeHpgStatus::Invalid;
  intel_mem::IntelMemGgtt* ggtt = device_.ggtt();
  if (!ggtt) [[unlikely]] return XeHpgStatus::NotReady;
  intel_mem::GgttPlacement placement;
  uint64_t rounded = 0;
  st = ggtt_placement(identity, total, false, &placement, &rounded);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = from_mem_status(ggtt->allocate(rounded, placement, &e.idle_ggtt));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = from_mem_status(ggtt->bind_contiguous(e.idle_ggtt, e.idle_memory.bus(), total, intel_mem::CacheLevel::Cached, false));
  if (st == XeHpgStatus::Ok) st = invalidate_ggtt(*device_.uncore(GtKind::Primary), device_.uncore(GtKind::Media), nullptr);
  XeHpgContextParams params;
  params.image_ggtt = e.idle_ggtt + image_at;
  params.ring_ggtt = e.idle_ggtt + ring_at;
  params.ring_size = static_cast<uint32_t>(kPageBytes);
  params.pml4 = e.idle_memory.bus();
  intel_mem::ContextSetup setup;
  if (st == XeHpgStatus::Ok) st = context_setup(identity, *e.engine, params, &setup);
  intel_mem::IntelMemLogicalContext idle(identity.mem());
  if (st == XeHpgStatus::Ok) st = from_mem_status(idle.create(setup, words.subview(image_at / 4, image_bytes / 4)));
  intel_mem::IntelMemCommandWriter writer(words.subview(ring_at / 4, kPageBytes / 4));
  if (st == XeHpgStatus::Ok) st = emit_idle_ring(writer);
  bool force = false;
  if (st == XeHpgStatus::Ok) st = from_mem_status(idle.set_tail(kIdleRingTail, &force));
  if (st == XeHpgStatus::Ok) st = idle_context_descriptor(identity, params.image_ggtt, &e.idle_descriptor);
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    (void)ggtt->release(e.idle_ggtt);
    e.idle_ggtt = 0;
    return st;
  }
  e.idle_memory.clean();
  return XeHpgStatus::Ok;
}

void XeHpgScheduler::stop() {
  stop_worker();
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  // Every job fails; contexts on the hardware are preempted by the idle context and waited for (100 ms), else their engine is reset.
  for (uint32_t i = 0; i < engine_count_; ++i) {
    Engine& e = engines_[i];
    if (e.running == 0 && e.pending == 0) continue;
    const intel_mem::ExeclistElement idle[1] = {{e.idle_descriptor, kIdleTag}};
    bool gone = e.port->submit(ArrayView<const intel_mem::ExeclistElement>(idle)) == intel_mem::MemStatus::Ok;
    if (gone) {
      gone = false;
      const uint64_t deadline = time_.now_us() + 100'000;
      while (!gone) {
        handle_events(i);
        gone = e.running == 0 && e.pending == 0 && !e.idle_pending;
        if (gone || time_.now_us() >= deadline) break;
        time_.delay_us(100);
      }
    }
    if (!gone) (void)device_.reset_engine(e.gt, e.engine->engine_class, e.engine->instance, nullptr);
  }
  ObjectCursor cursor;
  for (bool more = contexts_.first(&cursor); more; more = contexts_.next(&cursor)) {
    Context& c = *contexts_.element(cursor)->value;
    fail_jobs(c, true);
    release(c);
  }
  contexts_.clear();
  intel_mem::IntelMemGgtt* ggtt = device_.ggtt();
  for (uint32_t i = 0; i < engine_count_; ++i) {
    Engine& e = engines_[i];
    if (ggtt && e.idle_ggtt != 0) (void)ggtt->release(e.idle_ggtt);
    e = Engine{};
  }
  if (intel_mem::IntelMemUncore* primary = device_.uncore(GtKind::Primary))
    (void)invalidate_ggtt(*primary, device_.uncore(GtKind::Media), nullptr);
  engine_count_ = 0;
  started_ = false;
}

bool XeHpgScheduler::start_worker() {
  if (worker_) return true;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  worker_ = kernel::spawn(&XeHpgScheduler::worker_main, this, "intel-xehpg-sched");
  return worker_ != nullptr;
}

void XeHpgScheduler::stop_worker() {
  if (!worker_) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  wake_.set();
  (void)kernel::join(worker_, 0);
  worker_ = nullptr;
}

void XeHpgScheduler::worker_main(void* context) {
  XeHpgScheduler* self = static_cast<XeHpgScheduler*>(context);
  while (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
    (void)self->wake_.wait(kTickUs);
    if (__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) break;
    self->process();
  }
}

// ------------------------------------------------------------------------------------------------------------------------- contexts

XeHpgScheduler::Context* XeHpgScheduler::find(uint32_t id) {
  SharedPointer<Context>* found = contexts_.find(id);
  return found ? found->get() : nullptr;
}

XeHpgStatus XeHpgScheduler::create_context(const XeHpgContextDesc& desc, uint32_t* id) {
  *id = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return XeHpgStatus::NotReady;
  uint32_t index = 0;
  if (!engine_index(desc.gt, desc.engine_class, desc.instance, &index)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (desc.pml4 == 0 || (desc.pml4 % kPageBytes) != 0 || (desc.scratch_va % kPageBytes) != 0 || desc.scratch_va >= kGpuLimit)
    [[unlikely]] return XeHpgStatus::BadArgument;
  if (static_cast<uint32_t>(desc.priority) >= kPriorityLevels) [[unlikely]] return XeHpgStatus::BadArgument;
  if (desc.replay.size() > hang_replay_bytes(desc.engine_class)) [[unlikely]] return XeHpgStatus::BadArgument;
  const XeHpgIdentity& identity = device_.identity();
  Engine& e = engines_[index];
  const intel_mem::IntelMemGoldenContext* golden = device_.default_context(desc.gt, desc.engine_class);
  if (!golden) [[unlikely]] return XeHpgStatus::NotReady;
  // The hang-replay state over the start of the default image (the xe order: default first, the replay state on top of it).
  ByteBuffer replayed(allocator_);
  ConstByteView source = golden->bytes();
  if (desc.replay.size() != 0) {
    if (!replayed.append(source)) [[unlikely]] return XeHpgStatus::OutOfMemory;
    const uint64_t n = desc.replay.size() < source.size() ? desc.replay.size() : source.size();
    (void)replayed.writable_view().first(n).copy_from(desc.replay.first(n));
    source = replayed.view();
  }
  intel_mem::ContextImageLayout layout;
  XeHpgStatus st = from_mem_status(intel_mem::context_image_layout(identity.mem(), desc.engine_class, kContextFlavour, &layout));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  SharedPointer<Context> made = SharedPointer<Context>::make(allocator_, allocator_, identity.mem());
  if (!made) [[unlikely]] return XeHpgStatus::OutOfMemory;
  Context& c = *made;
  c.engine = index;
  c.priority = desc.priority;
  c.timeslice_us = desc.timeslice_us != 0 ? desc.timeslice_us : kDefaultTimesliceUs;
  c.job_timeout_us = desc.job_timeout_us != 0 ? desc.job_timeout_us : kJobTimeoutUs;
  c.ban = desc.ban;
  c.fast_hang_us = desc.fast_hang_us;
  const uint64_t object_bytes = round_page(layout.total_bytes);
  const uint64_t total = object_bytes + kContextRingBytes;
  if (!c.memory.allocate(allocator_, total, kPageBytes)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  ArrayView<uint32_t> words;
  if (!c.memory.view().try_cast<uint32_t>(&words)) [[unlikely]] return XeHpgStatus::Invalid;
  c.image = words.subview(0, object_bytes / 4);
  c.ring = words.subview(object_bytes / 4, kContextRingBytes / 4);

  intel_mem::IntelMemGgtt* ggtt = device_.ggtt();
  intel_mem::GgttPlacement placement;
  uint64_t rounded = 0;
  st = ggtt_placement(identity, total, false, &placement, &rounded);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = from_mem_status(ggtt->allocate(rounded, placement, &c.ggtt));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  c.image_ggtt = c.ggtt;
  st = from_mem_status(ggtt->bind_contiguous(c.ggtt, c.memory.bus(), total, intel_mem::CacheLevel::Cached, false));
  if (st == XeHpgStatus::Ok) st = invalidate_ggtt(*device_.uncore(GtKind::Primary), device_.uncore(GtKind::Media), nullptr);

  // 10.1 / 10.5: first the image from the default (to know its slots), then the restore-time batches, then the image with them.
  XeHpgContextParams params;
  params.image_ggtt = c.image_ggtt;
  params.ring_ggtt = c.ggtt + object_bytes;
  params.ring_size = kContextRingBytes;
  params.pml4 = desc.pml4;
  intel_mem::ContextSetup setup;
  if (st == XeHpgStatus::Ok) st = context_setup(identity, *e.engine, params, &setup);
  if (st == XeHpgStatus::Ok) st = from_mem_status(c.logical.create_from_golden(setup, c.image, source));
  if (st == XeHpgStatus::Ok && layout.indirect_context_batch != 0) {
    uint32_t bytes = 0;
    st = build_indirect_context_batch(identity, *e.engine, c.logical, c.image.subview(layout.indirect_context_batch / 4, kPageBytes / 4),
                                      &bytes);
    params.indirect_context_batch = c.ggtt + layout.indirect_context_batch;
    params.indirect_context_bytes = bytes;
  }
  if (st == XeHpgStatus::Ok && layout.per_context_batch != 0) {
    uint32_t bytes = 0;
    bool needed = false;
    st = build_per_context_batch(identity, *e.engine, desc.scratch_va, c.image.subview(layout.per_context_batch / 4, kPageBytes / 4),
                                 &bytes, &needed);
    if (needed) params.per_context_batch = c.ggtt + layout.per_context_batch;
  }
  if (st == XeHpgStatus::Ok) st = context_setup(identity, *e.engine, params, &setup);
  if (st == XeHpgStatus::Ok) st = from_mem_status(c.logical.create_from_golden(setup, c.image, source));
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    (void)ggtt->release(c.ggtt);
    c.ggtt = 0;
    return st;
  }
  c.memory.clean();
  const uint32_t new_id = next_id_ == 0xFFFFFFFEu ? 1 : next_id_ + 1;
  c.id = new_id;
  if (!contexts_.put(new_id, made)) [[unlikely]] {
    (void)ggtt->release(c.ggtt);
    return XeHpgStatus::OutOfMemory;
  }
  next_id_ = new_id;
  *id = new_id;
  return XeHpgStatus::Ok;
}

void XeHpgScheduler::release(Context& c) {
  if (c.ggtt == 0) return;
  if (intel_mem::IntelMemGgtt* ggtt = device_.ggtt()) {
    (void)ggtt->release(c.ggtt);
    if (intel_mem::IntelMemUncore* primary = device_.uncore(GtKind::Primary))
      (void)invalidate_ggtt(*primary, device_.uncore(GtKind::Media), nullptr);
  }
  c.ggtt = 0;
}

void XeHpgScheduler::destroy_context(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Context* c = find(id);
  if (!c || c->dead) return;
  c->dead = true;
  fail_jobs(*c, true);
  dequeue(*c);
  Engine& e = engines_[c->engine];
  if (c->on_hardware && !e.idle_pending) {
    // Preempted by the idle context; freed when it has switched out (free_dead).
    const intel_mem::ExeclistElement idle[1] = {{e.idle_descriptor, kIdleTag}};
    if (e.port->submit(ArrayView<const intel_mem::ExeclistElement>(idle)) == intel_mem::MemStatus::Ok) e.idle_pending = true;
  }
  free_dead();
}

void XeHpgScheduler::free_dead() {
  // (One at a time: removing from the dictionary while walking it is not allowed.)
  for (bool again = true; again;) {
    again = false;
    ObjectCursor cursor;
    for (bool more = contexts_.first(&cursor); more; more = contexts_.next(&cursor)) {
      Context& c = *contexts_.element(cursor)->value;
      if (!c.dead || c.on_hardware) continue;
      const uint32_t id = c.id;
      release(c);
      (void)contexts_.remove(id);
      again = true;
      break;
    }
  }
}

XeHpgStatus XeHpgScheduler::set_priority(uint32_t id, XeHpgPriority priority) {
  kernel::ScopedMutex guard(mutex_);
  if (static_cast<uint32_t>(priority) >= kPriorityLevels) [[unlikely]] return XeHpgStatus::BadArgument;
  Context* c = find(id);
  if (!c || c->dead) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool was = c->queued;
  dequeue(*c);
  c->priority = priority;
  if (was) enqueue(*c);
  return XeHpgStatus::Ok;
}

bool XeHpgScheduler::context_state(uint32_t id, XeHpgContextState* out) {
  kernel::ScopedMutex guard(mutex_);
  Context* c = find(id);
  if (!c) return false;
  out->jobs_in_flight = static_cast<uint32_t>(c->jobs.count());
  out->banned = c->banned;
  out->reset = c->reset;
  out->engine = c->engine;
  out->guilty = c->guilty;
  out->innocent = c->innocent;
  return true;
}

bool XeHpgScheduler::ring_state(uint32_t id, uint32_t* free, SharedPointer<IntelMemDmaFence>* oldest) {
  kernel::ScopedMutex guard(mutex_);
  Context* c = find(id);
  if (!c) return false;
  if (c->on_hardware) complete(*c);
  const XeHpgIdentity& identity = device_.identity();
  uint32_t queued = 0;
  for (const Job& j : c->jobs) {
    if (j.written) continue;
    XeHpgJob job;
    job.engine = engines_[c->engine].engine;
    job.user_fence = j.user_fence;
    job.payload = ArrayView<const uint32_t>(j.payload, j.payload_count);
    queued += job_dwords(identity, job) * 4;
  }
  const uint32_t ring = ring_free(*c);
  *free = ring > queued ? ring - queued : 0;
  *oldest = c->jobs.count() != 0 ? c->jobs[0].fence : SharedPointer<IntelMemDmaFence>();
  return true;
}

bool XeHpgScheduler::read_image(uint32_t id, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  Context* c = find(id);
  if (!c) return false;
  const ConstByteView image = bytes_of_words(c->image);
  if (out.size() > image.size()) [[unlikely]] return false;
  return out.copy_from(image.first(out.size()));
}

// ------------------------------------------------------------------------------------------------------------------------- jobs

XeHpgStatus XeHpgScheduler::submit(uint32_t id, const XeHpgJobDesc& desc, SharedPointer<IntelMemDmaFence>* fence) {
  if (desc.payload.size() > kMaxJobPayloadDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  if (desc.payload.size() == 0 && ((desc.batch & 3u) != 0 || desc.batch >= kGpuLimit)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (desc.fence && (desc.fence->kind() != IntelMemDmaFence::Kind::Standalone || desc.fence->signaled())) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (desc.user_fence && ((desc.user_fence_address & 7u) != 0 || desc.user_fence_address >= kGpuLimit)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  {
    kernel::ScopedMutex guard(mutex_);
    Context* c = find(id);
    if (!c || c->dead) [[unlikely]] return XeHpgStatus::BadArgument;
    if (c->banned) [[unlikely]] return XeHpgStatus::Busy;
    Job job;
    job.batch = desc.batch;
    job.ppgtt = desc.ppgtt;
    job.tlb_invalidate = desc.tlb_invalidate;
    job.user_fence = desc.user_fence;
    job.user_fence_address = desc.user_fence_address;
    job.user_fence_value = desc.user_fence_value;
    ArrayView<uint32_t>(job.payload).first(desc.payload.size()).copy_from(desc.payload);
    job.payload_count = static_cast<uint32_t>(desc.payload.size());
    job.fence = desc.fence ? desc.fence
                           : SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, false,
                                                                   user_class(engines_[c->engine].engine->engine_class));
    if (!job.fence) [[unlikely]] return XeHpgStatus::OutOfMemory;
    if (desc.waits.size() != 0) {
      if (desc.wait) [[unlikely]] return XeHpgStatus::BadArgument;
      job.wait = IntelMemDmaFence::merge(allocator_, desc.waits);
      if (!job.wait) [[unlikely]] return XeHpgStatus::OutOfMemory;
    } else {
      job.wait = desc.wait;
    }
    if (job.wait && job.wait->signaled()) job.wait = SharedPointer<IntelMemDmaFence>();
    if (desc.reserved && c->reserved == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    job.sequence = c->next_sequence;
    *fence = job.fence;
    // A reserved slot is capacity the list already has: this push does not allocate.
    if (!c->jobs.push_back(static_cast<Job&&>(job))) [[unlikely]] {
      *fence = SharedPointer<IntelMemDmaFence>();
      return XeHpgStatus::OutOfMemory;
    }
    if (desc.reserved) --c->reserved;
    c->next_sequence = c->next_sequence == 0xFFFFFFFFu ? 1 : c->next_sequence + 1;
    if (!c->on_hardware) enqueue(*c);
    kick(c->engine);
  }
  wake_.set();
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgScheduler::reserve_job(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Context* c = find(id);
  if (!c || c->dead) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t wanted = c->jobs.count() + uint64_t{c->reserved} + 1;
  if (c->reserved == 0xFFFFFFFFu || !c->jobs.reserve(wanted)) [[unlikely]] return XeHpgStatus::OutOfMemory;
  ++c->reserved;
  return XeHpgStatus::Ok;
}

void XeHpgScheduler::release_job(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Context* c = find(id);
  if (c && c->reserved != 0) --c->reserved;
}

bool XeHpgScheduler::ready(const Job& j) const { return !j.wait || j.wait->signaled(); }

void XeHpgScheduler::fail_jobs(Context& c, bool written_too) {
  for (uint64_t i = 0; i < c.jobs.count();) {
    Job& j = c.jobs[i];
    if (j.written && !written_too) {
      ++i;
      continue;
    }
    (void)j.fence->signal(true);
    (void)c.jobs.remove_at(i);
  }
}

uint32_t XeHpgScheduler::ring_free(const Context& c) const {
  uint32_t head = c.tail;
  for (const Job& j : c.jobs) {
    if (j.written) {
      head = j.ring_start;
      break;
    }
  }
  const uint32_t used = (c.tail - head + kContextRingBytes) % kContextRingBytes;
  return kContextRingBytes - used - 8;   // TAIL never reaches HEAD: an empty ring has them equal
}

// Writes the ready jobs (in order, up to the first that waits) into the ring while it has room (10.4). True when one was written.
bool XeHpgScheduler::write_jobs(Context& c) {
  const XeHpgIdentity& identity = device_.identity();
  const XeHpgEngine& engine = *engines_[c.engine].engine;
  bool wrote = false;
  for (Job& j : c.jobs) {
    if (j.written) continue;
    if (!ready(j)) break;
    XeHpgJob job;
    job.engine = &engine;
    job.batch = j.batch;
    job.ppgtt = j.ppgtt;
    job.sequence = j.sequence;
    job.status_page = c.image_ggtt;
    job.tlb_invalidate = j.tlb_invalidate;
    job.user_fence = j.user_fence;
    job.user_fence_address = j.user_fence_address;
    job.user_fence_value = j.user_fence_value;
    job.payload = ArrayView<const uint32_t>(j.payload, j.payload_count);
    const uint32_t bytes = job_dwords(identity, job) * 4;
    const uint32_t to_end = kContextRingBytes - c.tail;
    const uint32_t needed = bytes <= to_end ? bytes : to_end + bytes;
    if (needed > ring_free(c)) break;
    if (bytes > to_end) {
      for (uint32_t at = c.tail / 4; at < kContextRingBytes / 4; ++at) c.ring[at] = 0;   // MI_NOOP to the end, then from the start
      driver::dma_clean(bytes_of_words(c.ring.subview(c.tail / 4, to_end / 4)));
      c.tail = 0;
    }
    intel_mem::IntelMemCommandWriter w(c.ring.subview(c.tail / 4, bytes / 4));
    if (emit_job(identity, job, w) != XeHpgStatus::Ok) [[unlikely]] {
      (void)j.fence->signal(true);   // cannot happen for a checked job: failed rather than run half-written
      break;
    }
    driver::dma_clean(bytes_of_words(c.ring.subview(c.tail / 4, bytes / 4)));
    j.ring_start = c.tail;
    c.tail = (c.tail + bytes) % kContextRingBytes;
    j.ring_end = c.tail;
    j.written = true;
    wrote = true;
  }
  return wrote;
}

// 10.3 steps 1 to 4: the tail into the image, the descriptor into the port. A context already on the hardware is a lite restore.
XeHpgStatus XeHpgScheduler::submit_context(Engine& e, Context& c) {
  bool force = false;
  XeHpgStatus st = from_mem_status(c.logical.set_tail(c.tail, &force));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  driver::dma_clean(bytes_of_words(c.logical.register_state()));
  const bool lite = c.on_hardware;
  if (!lite) c.software_id = device_.software_ids().next();
  uint64_t descriptor = 0;
  st = context_descriptor(device_.identity(), c.image_ggtt, c.software_id, force || c.force_restore, &descriptor);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const intel_mem::ExeclistElement element[1] = {{descriptor, c.id}};
  st = from_mem_status(e.port->submit(ArrayView<const intel_mem::ExeclistElement>(element)));
  if (st != XeHpgStatus::Ok) return st;   // Busy: the previous submission is not acknowledged yet (tried again by process())
  c.force_restore = false;
  e.pending = c.id;
  if (!lite) {
    c.on_hardware = true;
    const uint64_t now = time_.now_us();
    for (Job& j : c.jobs)
      if (j.written) j.started_us = now;   // the timeout of each job counts from its context's start on the engine
  } else {
    const uint64_t now = time_.now_us();
    for (Job& j : c.jobs)
      if (j.written && j.started_us == 0) j.started_us = now;
  }
  return XeHpgStatus::Ok;
}

void XeHpgScheduler::enqueue(Context& c) {
  if (c.queued || c.dead || c.banned || c.jobs.count() == 0) return;
  c.queued = true;
  c.ticket = ++next_ticket_;
}

void XeHpgScheduler::dequeue(Context& c) { c.queued = false; }

XeHpgScheduler::Context* XeHpgScheduler::next_runnable(uint32_t index, uint32_t minimum) {
  Context* best = nullptr;
  ObjectCursor cursor;
  for (bool more = contexts_.first(&cursor); more; more = contexts_.next(&cursor)) {
    Context& c = *contexts_.element(cursor)->value;
    if (!c.queued || c.engine != index || static_cast<uint32_t>(c.priority) < minimum || c.jobs.count() == 0) continue;
    if (!c.jobs[0].written && !ready(c.jobs[0])) continue;   // its first job still waits
    if (best && (best->priority > c.priority || (best->priority == c.priority && best->ticket < c.ticket))) continue;
    best = &c;
  }
  return best;
}

// The PPHWSP's completed sequence number (10.4 step 11): the jobs up to it are done.
void XeHpgScheduler::complete(Context& c) {
  driver::dma_invalidate(bytes_of_words(c.image.subview(0, 16)));
  const uint32_t completed = __atomic_load_n(&c.image[kHwspCompleted / 4], __ATOMIC_ACQUIRE);
  while (c.jobs.count() != 0) {
    Job& j = c.jobs[0];
    if (!j.written || !sequence_done(j.sequence, completed)) break;
    (void)j.fence->signal(false);
    (void)c.jobs.remove_at(0);
  }
}

// Something to run on an engine: more of the running context (lite restore), a timeslice, or the next context.
void XeHpgScheduler::kick(uint32_t index) {
  Engine& e = engines_[index];
  if (e.pending != 0 || e.idle_pending) return;   // one submission at a time (10.3)
  uint32_t minimum = 0;
  if (e.running != 0) {
    Context* c = find(e.running);
    if (!c) return;
    if (write_jobs(*c)) (void)submit_context(e, *c);
    if (e.pending != 0) return;
    // A waiting context of the same or a higher priority gets the engine once the running one has had its slice (the software timeslice
    // of MemoryAndSubmission.md 10.5).
    if (c->jobs.count() == 0 || time_.now_us() - e.slice_started_us < c->timeslice_us) return;
    minimum = static_cast<uint32_t>(c->priority);
  }
  Context* next = next_runnable(index, minimum);
  if (!next) return;
  (void)write_jobs(*next);
  if (next->jobs.count() == 0 || !next->jobs[0].written) return;   // no room in its ring yet
  dequeue(*next);
  if (submit_context(e, *next) != XeHpgStatus::Ok) enqueue(*next);
}

void XeHpgScheduler::handle_events(uint32_t index) {
  Engine& e = engines_[index];
  intel_mem::ExeclistEvent events[intel_mem::IntelMemExeclistEngine::kMaxEvents];
  uint32_t count = 0;
  if (e.port->process_csb(ArrayView<intel_mem::ExeclistEvent>(events), &count) != intel_mem::MemStatus::Ok) [[unlikely]] return;
  for (uint32_t k = 0; k < count; ++k) {
    const intel_mem::ExeclistEvent& ev = events[k];
    switch (ev.kind) {
      case intel_mem::ExeclistEventKind::Promoted:
        e.pending = 0;
        if (ev.tag == kIdleTag) {
          e.running = 0;
        } else if (e.running != ev.tag) {
          e.running = ev.tag;
          e.slice_started_us = time_.now_us();
        }
        break;
      case intel_mem::ExeclistEventKind::SwitchedOut: {
        if (ev.tag == kIdleTag) {
          e.idle_pending = false;
          break;
        }
        if (e.running == ev.tag) e.running = 0;
        if (e.pending == ev.tag) e.pending = 0;
        Context* c = find(ev.tag);
        if (!c) break;
        c->on_hardware = false;
        complete(*c);
        if (!c->dead) enqueue(*c);   // preempted (or more jobs came): back to its queue
        break;
      }
      case intel_mem::ExeclistEventKind::Idle:
        if (e.pending == 0) e.running = 0;
        e.idle_pending = false;
        break;
    }
  }
  if (e.running != 0)
    if (Context* c = find(e.running)) complete(*c);
}

void XeHpgScheduler::check_timeout(uint32_t index) {
  Engine& e = engines_[index];
  if (e.running == 0) return;
  Context* c = find(e.running);
  if (!c) return;
  for (const Job& j : c->jobs) {
    if (!j.written) break;
    if (j.started_us != 0 && time_.now_us() - j.started_us >= c->job_timeout_us) hang(index);
    return;
  }
}

// 15.4: the engine (or, if that fails, its GT) is reset; the running context is guilty, the others the reset took are replayed.
void XeHpgScheduler::hang(uint32_t index) {
  Engine& e = engines_[index];
  const GtKind gt = e.gt;
  const uint32_t guilty = e.running;
  __atomic_fetch_add(&hangs_, 1u, __ATOMIC_RELAXED);
  uint32_t affected = 0;
  XeHpgStatus st = device_.reset_engine(gt, e.engine->engine_class, e.engine->instance, &affected);
  bool whole_gt = false;
  if (st != XeHpgStatus::Ok) [[unlikely]] {
    st = device_.reset_gt(gt);
    whole_gt = true;
  }
  const XeHpgGtState* g = device_.gt(gt);
  for (uint32_t k = 0; k < engine_count_; ++k) {
    Engine& other = engines_[k];
    if (other.gt != gt) continue;
    uint32_t bit = 0;
    for (uint32_t i = 0; g && i < g->engines.count; ++i)
      if (&g->engines.engines[i] == other.engine) bit = 1u << i;
    if (!whole_gt && (affected & bit) == 0 && k != index) continue;
    (void)other.port->reset_csb();
    const uint32_t ids[2] = {other.running, other.pending};
    other.running = other.pending = 0;
    other.idle_pending = false;
    for (uint32_t id : ids) {
      Context* c = id != 0 && id != kIdleTag ? find(id) : nullptr;
      if (!c || !c->on_hardware) continue;
      c->on_hardware = false;
      c->reset = true;
      complete(*c);
      const bool is_guilty = id == guilty;
      if (is_guilty) ++c->guilty;
      else ++c->innocent;
      const uint64_t now = time_.now_us();
      bool ban = st != XeHpgStatus::Ok || (is_guilty && c->ban == XeHpgBanPolicy::Always);
      if (is_guilty && c->ban == XeHpgBanPolicy::Repeated && c->last_guilty_us != 0 && now - c->last_guilty_us < c->fast_hang_us) ban = true;
      if (is_guilty) c->last_guilty_us = now != 0 ? now : 1;
      if (is_guilty && !ban) {
        // The guilty job fails and the ring resumes after it (MemoryAndSubmission.md 15.3: head past the guilty request); the context's
        // engine state comes back from its image as for an innocent one.
        uint32_t head = c->tail;
        bool failed_one = false;
        for (uint64_t i = 0; i < c->jobs.count(); ++i) {
          Job& j = c->jobs[i];
          if (!j.written) continue;
          if (!failed_one) {
            (void)j.fence->signal(true);
            head = j.ring_end;
            (void)c->jobs.remove_at(i);
            failed_one = true;
            --i;
            continue;
          }
          head = j.ring_start;
          break;
        }
        (void)c->logical.reset_ring(head);
        c->force_restore = true;
        enqueue(*c);
        continue;
      }
      if (ban) {
        c->banned = true;
        fail_jobs(*c, true);
        (void)c->logical.reset_ring(c->tail);
        dequeue(*c);
      } else {
        // Innocent: its unfinished jobs run again from the first one.
        uint32_t head = c->tail;
        for (Job& j : c->jobs)
          if (j.written) {
            head = j.ring_start;
            break;
          }
        (void)c->logical.reset_ring(head);
        c->force_restore = true;
        enqueue(*c);
      }
    }
  }
}

void XeHpgScheduler::process() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  for (uint32_t i = 0; i < engine_count_; ++i) {
    handle_events(i);
    check_timeout(i);
  }
  free_dead();
  for (uint32_t i = 0; i < engine_count_; ++i) kick(i);
  // A submission made by kick() on the model completes at once; its events are collected on the next call.
}

bool XeHpgScheduler::idle() {
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = contexts_.first(&cursor); more; more = contexts_.next(&cursor))
    if (contexts_.element(cursor)->value->jobs.count() != 0) return false;
  return true;
}

}  // namespace hardware::intel_xehpg
