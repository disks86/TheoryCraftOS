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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklClient.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRequest.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_skl {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = IntelSklGt::kPage;

// The CPU's view of a client buffer as dwords. Safe: the memory is page aligned, its size a multiple of the page, and the view lives no
// longer than the buffer it is taken from (members of the same object).
ArrayView<uint32_t> dwords_of(ByteView bytes) {
  return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), static_cast<uint32_t>(bytes.size() / 4));
}

// Sequence numbers wrap: `a` is at or after `b`.
constexpr bool at_or_after(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) >= 0; }

}  // namespace

// ---------------------------------------------------------------- IntelSklClientBuffer

ArrayView<uint32_t> IntelSklClientBuffer::dwords() const { return dwords_of(view()); }

MemStatus IntelSklClientBuffer::allocate(IntelSklGt& gt, uint64_t bytes, CacheLevel cache) {
  release();
  if (bytes == 0 || bytes > UINT64_MAX - (kPage - 1)) [[unlikely]] return MemStatus::BadArgument;
  if (!gt.accepting() || !gt.vm_) [[unlikely]] return MemStatus::NotReady;
  MemStatus st = gt.allocate(buffer_, (bytes + kPage - 1) & ~(kPage - 1), cache);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  {
    kernel::ScopedMutex lock(gt.vm_lock_);
    st = gt.vm_->map(buffer_.ggtt, buffer_.memory.bus(), buffer_.memory.size(), ObjectKind::Default,
                     gt.vm_->page_size_for(buffer_.ggtt, buffer_.memory.bus(), buffer_.memory.size()));
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    gt.release(buffer_);
    return st;
  }
  gt_ = &gt;
  mapped_ = true;
  return MemStatus::Ok;
}

void IntelSklClientBuffer::release() {
  if (!gt_) return;
  IntelSklGt& gt = *gt_;
  // The PPGTT mapping first (only in the run that made it: after a stop the tables are gone), then the GGTT entries and the memory.
  if (mapped_ && gt.vm_ && buffer_.epoch == gt.epoch()) {
    kernel::ScopedMutex lock(gt.vm_lock_);
    (void)gt.vm_->unmap(buffer_.ggtt, buffer_.memory.size());   // best effort: the next request's TLB invalidation drops stale entries
  }
  mapped_ = false;
  gt.release(buffer_);
  gt_ = nullptr;
}

// ---------------------------------------------------------------- IntelSklClientContext

MemStatus IntelSklClientContext::create() {
  if (created()) [[unlikely]] return MemStatus::Busy;
  IntelSklGt& gt = gt_;
  const uint32_t index = static_cast<uint32_t>(engine_);
  if (!gt.accepting() || !gt.engines_[index] || !gt.vm_) [[unlikely]] return MemStatus::NotReady;
  const bool render = engine_ == Engine::Rcs0;
  if (render && (!gt.golden_ || !gt.golden_->valid())) [[unlikely]] return MemStatus::NotReady;
  epoch_ = gt.epoch();
  MemStatus st = image_.allocate(gt, uint64_t{context_pages(gt.identity_, engine_)} * kPage);
  if (st == MemStatus::Ok) st = ring_.allocate(gt, kRingBytes);
  if (st != MemStatus::Ok) [[unlikely]] {
    destroy();
    return st;
  }
  IntelSklContextConfig config;
  config.engine = engine_;
  config.image_ggtt = image_.address();
  config.ring_ggtt = ring_.address();
  config.ring_size = kRingBytes;
  config.pml4 = gt.vm_->pml4();
  if (render) {
    config.indirect_batch_ggtt = gt.indirect_.ggtt;
    config.indirect_batch_bytes = gt.indirect_bytes_;
  }
  intel_mem::ContextSetup setup;
  st = gen9_context_setup(gt.identity_, gt.topology_, config, &setup);
  if (st == MemStatus::Ok) {
    // 7.4: the render state of a new context comes from the golden image; the other engines have no render state (13).
    st = render ? context_.create_from_golden(setup, dwords_of(image_.view()), gt.golden_->bytes())
                : context_.create(setup, dwords_of(image_.view()));
  }
  if (st != MemStatus::Ok) [[unlikely]] {
    destroy();
    return st;
  }
  // 10.2: IDs are software's; unique among the contexts that may share a submission. Kernel contexts use 1 to 5.
  uint32_t id = 0;
  do {
    id = __atomic_fetch_add(&gt.next_software_id_, 1u, __ATOMIC_ACQ_REL) & ((1u << kSoftwareIdBits) - 1);
  } while (id < kFirstSoftwareId);
  software_id_ = id;
  generation_ = gt.engine_generation(engine_);
  submitted_ = lost_through_ = 0;
  lost_from_ = 1;
  have_lost_ = false;
  next_ = 0;
  first_ = render;
  image_.clean();
  return MemStatus::Ok;
}

void IntelSklClientContext::destroy() {
  if (image_.valid() && submitted_ != 0 && epoch_ == gt_.epoch()) {
    // Best effort: the GGTT entries go back to scratch before the memory is freed, so a context still on the engine reaches no reused
    // memory even if this gives up.
    (void)wait(submitted_, gt_.options_.context_timeout_us);
    kernel::ScopedMutex lane(gt_.lanes_[static_cast<uint32_t>(engine_)].lock);
    if (gt_.accepting()) (void)wait_engine_idle(gt_.resources_.time->now_us() + gt_.options_.context_timeout_us);
  }
  ring_.release();
  image_.release();
  software_id_ = 0;
  submitted_ = 0;
}

uint32_t IntelSklClientContext::breadcrumb() const {
  if (!image_.valid()) return 0;
  image_.invalidate();
  const ArrayView<uint32_t> page = dwords_of(image_.view());
  return __atomic_load_n(&page[kSequenceByte / 4], __ATOMIC_ACQUIRE);
}

bool IntelSklClientContext::lost(uint32_t sequence) const {
  return have_lost_ && at_or_after(sequence, lost_from_) && at_or_after(lost_through_, sequence);
}

bool IntelSklClientContext::completed(uint32_t sequence) const {
  if (sequence == 0 || !at_or_after(submitted_, sequence) || lost(sequence)) return false;
  return at_or_after(breadcrumb(), sequence);
}

// A reset of the engine since the last look: whatever had not completed by now is lost (conservatively: a request that completes in the
// window between the reset's announcement and the reset itself is counted lost too). Older lost ranges merge with the new one.
void IntelSklClientContext::note_resets() {
  const uint32_t generation = gt_.engine_generation(engine_);
  if (generation == generation_) return;
  generation_ = generation;
  rewind_ = true;
  const uint32_t from = breadcrumb() + 1;
  if (!at_or_after(submitted_, from)) return;   // nothing outstanding
  if (!have_lost_) lost_from_ = from;
  lost_through_ = submitted_;
  have_lost_ = true;
}

MemStatus IntelSklClientContext::wait_engine_idle(uint64_t deadline) {
  IntelSklEngine* engine = gt_.engines_[static_cast<uint32_t>(engine_)].get();
  if (!engine) [[unlikely]] return MemStatus::NotReady;
  driver::ITimeSource& time = *gt_.resources_.time;
  for (;;) {
    intel_mem::ExeclistElement inflight[2];
    if (!engine->execlists().pending() && engine->execlists().inflight(ArrayView<intel_mem::ExeclistElement>(inflight)) == 0) {
      return MemStatus::Ok;
    }
    gt_.drain_csb(engine_);
    if (time.now_us() >= deadline) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(gt_.options_.poll_interval_us);
  }
}

MemStatus IntelSklClientContext::build_prologue(ArrayView<uint32_t> space, uint32_t* dwords) const {
  IntelSklWaList list;
  context_workarounds(gt_.identity_, gt_.topology_, list);
  intel_mem::IntelMemCommandWriter w(space);
  const MemStatus st = emit_context_workarounds(intel_mem::IntelMemCommands(gt_.device_), w, list);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  *dwords = static_cast<uint32_t>(w.count());
  return MemStatus::Ok;
}

MemStatus IntelSklClientContext::submit(uint64_t batch, uint32_t* sequence) {
  if (!created()) [[unlikely]] return MemStatus::NotReady;
  if ((batch & 3) != 0 || batch >= (uint64_t{1} << 48)) [[unlikely]] return MemStatus::BadArgument;
  IntelSklGt& gt = gt_;
  kernel::ScopedMutex lane(gt.lanes_[static_cast<uint32_t>(engine_)].lock);
  if (epoch_ != gt.epoch()) [[unlikely]] return MemStatus::Invalid;
  if (!gt.accepting()) [[unlikely]] return MemStatus::NotReady;
  driver::ITimeSource& time = *gt.resources_.time;
  const uint64_t deadline = time.now_us() + gt.options_.context_timeout_us;
  note_resets();

  uint32_t prologue_space[kMaxPrologueDwords];
  uint32_t prologue_dwords = 0;
  if (first_) {
    const MemStatus st = build_prologue(ArrayView<uint32_t>(prologue_space), &prologue_dwords);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  const uint32_t number = submitted_ + 1 == 0 ? 1 : submitted_ + 1;
  RequestConfig config;
  config.engine = engine_;
  config.batch = batch;
  config.sequence_ggtt = sequence_address();
  config.sequence = number;
  config.prologue = ArrayView<const uint32_t>(prologue_space).first(prologue_dwords);
  const uint32_t dwords = request_dwords(gt.identity_, config);
  if (dwords == 0 || dwords * 4 > kRingBytes / 2) [[unlikely]] return MemStatus::BadArgument;

  // The engine idle first (10.6: never preempt), which also means every earlier request of this context left the ring.
  MemStatus st = wait_engine_idle(deadline);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  note_resets();   // a reset while draining
  const ArrayView<uint32_t> ring = dwords_of(ring_.view());
  if (rewind_) {
    // 15.6: skip what the reset left in the ring; the next submission restores the whole context.
    st = context_.reset_ring(next_);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    rewind_ = false;
  }
  uint32_t start = next_;
  if (uint64_t{start} + uint64_t{dwords} * 4 > kRingBytes) {
    // The rest of the ring as MI_NOOPs; the request starts again at 0 (the engine has passed everything, see above).
    for (uint32_t i = start / 4; i < kRingBytes / 4; ++i) ring[i] = intel_mem::cmd::kMiNoop;
    start = 0;
  }
  intel_mem::IntelMemCommandWriter w(ring.subview(start / 4, (kRingBytes - start) / 4));
  RequestOffsets offsets;
  st = emit_request(intel_mem::IntelMemCommands(gt.device_), gt.identity_, config, w, &offsets);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const uint32_t tail = (start + offsets.tail * 4) % kRingBytes;
  const uint32_t end = (start + offsets.end * 4) % kRingBytes;
  ring_.clean();
  bool force = false;
  st = context_.set_tail(tail, &force);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  image_.clean();
  Gen9DescriptorConfig dc;
  dc.image_ggtt = image_.address();
  dc.software_id = software_id_;
  dc.force_restore = force;
  uint64_t descriptor = 0;
  st = gen9_descriptor(gt.identity_, dc, &descriptor);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  const intel_mem::ExeclistElement element[1] = {{descriptor, software_id_}};
  {
    intel_mem::IntelMemWellHold hold(*gt.forcewake_);   // 10.2 step 2: ELSP is not shadowed
    if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
    st = gt.engines_[static_cast<uint32_t>(engine_)]->execlists().submit(ArrayView<const intel_mem::ExeclistElement>(element));
  }
  if (st != MemStatus::Ok) [[unlikely]] return st;
  submitted_ = number;
  next_ = end;
  first_ = false;
  *sequence = number;
  return MemStatus::Ok;
}

MemStatus IntelSklClientContext::wait(uint32_t sequence, uint64_t timeout_us) {
  if (!created() || sequence == 0 || !at_or_after(submitted_, sequence)) [[unlikely]] return MemStatus::Invalid;
  IntelSklGt& gt = gt_;
  driver::ITimeSource& time = *gt.resources_.time;
  const uint64_t deadline = time.now_us() + timeout_us;
  IntelSklGt::Lane& lane = gt.lanes_[static_cast<uint32_t>(engine_)];
  for (;;) {
    if (completed(sequence)) return MemStatus::Ok;
    note_resets();
    if (lost(sequence)) [[unlikely]] return MemStatus::Invalid;
    if (epoch_ != gt.epoch()) [[unlikely]] return MemStatus::Invalid;
    // Without interrupts the status buffer is this waiter's to process, so the engine is seen idle again; never while a life-cycle
    // operation (which reads it itself) has the lanes closed.
    if (!gt.interrupts_delivered() && lane.lock.try_lock()) {
      if (gt.accepting()) gt.drain_csb(engine_);
      lane.lock.unlock();
    }
    if (time.now_us() >= deadline) [[unlikely]] return MemStatus::Timeout;
    time.delay_us(gt.options_.poll_interval_us);
  }
}

}  // namespace hardware::intel_skl
