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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Submission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWopcm.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

using intel_uc::UcSharedDwords;
using intel_uc::UcSubmitStatus;

// One exec queue: its context buffer and sequence buffer in the GGTT, the ring bookkeeping, the GuC's view of it and its jobs.
struct IntelXe2Submission::Queue {
  explicit Queue(allocators::IAllocator& allocator) : jobs(allocator), child_starts(allocator), scratch(allocator), retired(allocator) {}

  kernel::Mutex mutex;
  Xe2QueueDesc desc;
  bool kernel = false;
  uint64_t token = 0;                 // its token (set once it is in the table)
  bool user_killed = false;           // the token is gone (under the backend's mutex)
  EngineId engine = EngineId::Count;  // the first engine of its mask
  Xe2ContextLayout layout;
  intel_uc::UcGgttAllocation lrc, seqno;
  UcSharedDwords ring, image, indirect, seq;
  uint32_t ggtt = 0;                  // the buffer's GGTT address (the ring starts it)
  uint32_t tail = 0;                  // bytes, qword aligned
  uint32_t next_job_start = 0;        // where the next job's ring content begins (it includes what was written before it)
  intel_uc::UcGucContext context;
  driver::FenceTimeline timeline;
  List<PendingJob> jobs;              // a circle of `capacity` entries
  uint32_t job_head = 0, job_count = 0, capacity = 0;
  bool needs_kick = false;            // the tail moved while the GT was stopped
  bool reset = false;
  // Teardown.
  bool dying = false;
  Xe2BanCause cause = Xe2BanCause::None;
  bool disable_sent = false;
  bool disable_resent = false;
  uint8_t ban_pending = 0;            // atomic: Xe2BanCause + 1, set by the CT receive path (or a secondary's timeout)
  bool finished = false;              // the teardown is over: its memory is released (or parked in its primary)

  // A parallel queue's children (10.4): contexts 1 to width - 1, each with its own buffer and ring; the sequence buffer is the parent's.
  struct Child {
    intel_uc::UcGgttAllocation lrc;
    UcSharedDwords ring, image, indirect;
    uint32_t ggtt = 0, tail = 0, next_job_start = 0;
    EngineId engine = EngineId::Count;
  };
  uint32_t width = 1;
  Child children[kParallelMaxWidth - 1];
  List<uint32_t> child_starts;        // per job slot, width - 1 ring offsets: where each child's part of that job begins
  List<uint32_t> scratch;             // (width - 1) x kMaxJobDwords: the children's parts of a job before they go into the rings
  intel_uc::UcWorkQueue work_queue;   // in the parent's parallel scratch area
  UcSharedDwords meet;                // the parallel meeting points: go, then each child's line (IntelXe2Jobs.hpp)

  // Multi-queue groups (10.8).
  Xe2GroupRole role = Xe2GroupRole::None;
  intel_uc::UcGgttAllocation cgp_memory;   // the primary's context group page
  intel_uc::UcContextGroup cgp;
  uint64_t group_generation = 0;      // the primary: bumped at every registration (the page is rewritten from position 0)
  uint64_t positions = 0;             // the primary: positions in use (bit 0: itself)
  List<SharedPointer<Queue>> retired; // the primary: removed secondaries whose memory waits for the group to go (see the status file)
  uint8_t group_dead = 0;             // the primary (atomic): banned or destroyed, so the group is
  SharedPointer<Queue> primary;       // a secondary: its group's primary (keeps the group page and the GuC's context alive)
  uint32_t position = 0;              // a secondary: its position in the group page (1 to 63)
  uint64_t page_generation = 0;       // a secondary: the primary's generation its entry was synced in (0: never)
  bool removal_sent = false;          // a secondary being torn down: its entry was cleared and synced

  PendingJob& job(uint32_t i) { return jobs[(job_head + i) % capacity]; }
  uint32_t slot(uint32_t i) const { return (job_head + i) % capacity; }
  bool in_page(const Queue& p) const { return page_generation != 0 && page_generation == p.group_generation; }
};

namespace {

Xe2SubmitStatus from_uc(UcSubmitStatus s) {
  switch (s) {
    case UcSubmitStatus::Ok: return Xe2SubmitStatus::Ok;
    case UcSubmitStatus::BadArgument:
    case UcSubmitStatus::NotSupported: return Xe2SubmitStatus::BadArgument;
    case UcSubmitStatus::NoIds: return Xe2SubmitStatus::NoSpace;
    case UcSubmitStatus::OutOfMemory: return Xe2SubmitStatus::OutOfMemory;
    case UcSubmitStatus::WrongState: return Xe2SubmitStatus::NotReady;
    case UcSubmitStatus::Banned: return Xe2SubmitStatus::Banned;
    case UcSubmitStatus::Transport:
    case UcSubmitStatus::QueueTimeout:
    case UcSubmitStatus::QueueError: return Xe2SubmitStatus::Transport;
  }
  return Xe2SubmitStatus::Transport;
}

Xe2BanCause from_ban(intel_uc::UcBanReason r) {
  switch (r) {
    case intel_uc::UcBanReason::ContextReset: return Xe2BanCause::ContextReset;
    case intel_uc::UcBanReason::CatError: return Xe2BanCause::CatError;
    case intel_uc::UcBanReason::UncorrectableError: return Xe2BanCause::UncorrectableError;
    case intel_uc::UcBanReason::MultiQueueError: return Xe2BanCause::MultiQueueError;
    case intel_uc::UcBanReason::ModeChangeTimeout: return Xe2BanCause::ModeChangeTimeout;
    case intel_uc::UcBanReason::GroupSyncTimeout: return Xe2BanCause::GroupSyncTimeout;
  }
  return Xe2BanCause::ContextReset;
}

// The actions UcSubmission sends (a refusal of one of them is its to handle).
bool submission_action(uint16_t action) {
  namespace abi = intel_uc::abi;
  return action == abi::kActionSchedContext || action == abi::kActionSchedContextModeSet || action == abi::kActionRegisterContext ||
         action == abi::kActionDeregisterContext || action == abi::kActionRegisterContextMultiLrc ||
         action == abi::kActionRegisterContextMultiQueue || action == abi::kActionMultiQueueContextCgpSync ||
         action == abi::kActionHost2gucUpdateContextPolicies || action == abi::kActionSetContextPriority ||
         action == abi::kActionSetContextExecutionQuantum || action == abi::kActionSetContextPreemptionTimeout;
}

constexpr EngineClass kClasses[] = {EngineClass::Render, EngineClass::Video, EngineClass::VideoEnhance,
                                    EngineClass::Copy,   EngineClass::Other, EngineClass::Compute};

// A view of `count` dwords at byte `offset` of a block (empty when it does not lie inside or is not dword aligned).
UcSharedDwords dwords_at(const intel_uc::UcGgttAllocation& block, uint64_t offset, uint64_t bytes) {
  ByteView part;
  if (!block.cpu().try_subview(offset, bytes, &part)) [[unlikely]] return UcSharedDwords();
  return UcSharedDwords(part);
}
ArrayView<uint32_t> plain_dwords(const intel_uc::UcGgttAllocation& block, uint64_t offset, uint64_t bytes) {
  ByteView part;
  ArrayView<uint32_t> out;
  if (!block.cpu().try_subview(offset, bytes, &part) || !part.try_cast<uint32_t>(&out)) [[unlikely]] return ArrayView<uint32_t>();
  return out;
}

// 10.2: whether `dwords` (padded to a qword) fit in a ring behind `tail`, keeping kRingGuardBytes free before `oldest`, the start of
// the oldest unfinished job.
bool ring_fits(uint32_t ring_bytes, uint32_t tail, uint32_t oldest, uint64_t dwords) {
  const uint64_t bytes = (dwords + (dwords & 1)) * 4;
  const uint32_t used = (tail - oldest) & (ring_bytes - 1);
  return bytes + used + kRingGuardBytes <= ring_bytes;
}
// Writes `dwords` at `tail` (wrapping), padded with MI_NOOP to a qword; returns the new tail.
uint32_t ring_write(const UcSharedDwords& ring, uint32_t ring_bytes, uint32_t tail, ArrayView<const uint32_t> dwords) {
  const uint32_t words = ring_bytes / 4;
  uint32_t at = tail / 4;
  for (const uint32_t d : dwords) {
    ring.store(at, d);
    at = (at + 1) & (words - 1);
  }
  if (dwords.size() & 1) {
    ring.store(at, kMiNoop);
    at = (at + 1) & (words - 1);
  }
  return (at * 4) & (ring_bytes - 1);
}
// The ring tail of an image (or of its indirect ring state page), with the commands before it published first.
void store_tail(intel_uc::UcGgttAllocation& lrc, const Xe2ContextLayout& layout, const UcSharedDwords& ring, const UcSharedDwords& image,
                const UcSharedDwords& indirect, uint32_t tail) {
  UcSharedDwords::publish_fence();
  if (layout.has_indirect_ring) {
    indirect.store(reg::kIndirectCtxRingTail, tail);
    lrc.cpu_wrote(indirect.subview(reg::kIndirectCtxRingTail, 1).bytes());
  } else {
    image.store(reg::kCtxRingTail, tail);
    lrc.cpu_wrote(image.subview(reg::kCtxRingTail, 1).bytes());
  }
  lrc.cpu_wrote(ring.bytes());
}
void store_head(const Xe2ContextLayout& layout, const UcSharedDwords& image, const UcSharedDwords& indirect, uint32_t head) {
  if (layout.has_indirect_ring) {
    indirect.store(reg::kIndirectCtxRingHead, head);
  } else {
    image.store(reg::kCtxRingHead, head);
  }
}

bool multi_queue_class(const Xe2Identity& identity, EngineClass engine_class) {
  return identity.graphics != nullptr && identity.graphics->multi_queue &&
         (engine_class == EngineClass::Copy || engine_class == EngineClass::Compute);
}

}  // namespace

const char* submit_status_name(Xe2SubmitStatus status) {
  switch (status) {
    case Xe2SubmitStatus::Ok: return "ok";
    case Xe2SubmitStatus::BadArgument: return "bad argument";
    case Xe2SubmitStatus::NoQueue: return "no such queue";
    case Xe2SubmitStatus::OutOfMemory: return "out of memory";
    case Xe2SubmitStatus::NoSpace: return "ring full";
    case Xe2SubmitStatus::Banned: return "banned";
    case Xe2SubmitStatus::Killed: return "killed";
    case Xe2SubmitStatus::Wedged: return "wedged";
    case Xe2SubmitStatus::NotReady: return "GuC not ready";
    case Xe2SubmitStatus::Transport: return "GuC transport";
  }
  return "?";
}

const char* ban_cause_name(Xe2BanCause cause) {
  switch (cause) {
    case Xe2BanCause::None: return "none";
    case Xe2BanCause::ContextReset: return "context reset";
    case Xe2BanCause::CatError: return "CAT error";
    case Xe2BanCause::UncorrectableError: return "uncorrectable error";
    case Xe2BanCause::MultiQueueError: return "multi-queue error";
    case Xe2BanCause::ModeChangeTimeout: return "mode change timeout";
    case Xe2BanCause::GroupSyncTimeout: return "group sync timeout";
    case Xe2BanCause::GroupGone: return "group gone";
    case Xe2BanCause::JobTimeout: return "job timeout";
    case Xe2BanCause::Killed: return "killed";
    case Xe2BanCause::Wedged: return "wedged";
    case Xe2BanCause::Lost: return "lost in a GT reset";
  }
  return "?";
}

IntelXe2Submission::IntelXe2Submission(const Xe2SubmissionParts& parts, const Xe2SubmissionConfig& config)
    : parts_(parts), config_(config), identity_(*parts.identity), allocator_(*parts.allocator), time_(*parts.time), queues_(*parts.allocator) {
  for (uint32_t g = 0; g < 2; ++g) {
    gts_[g].listener.owner = this;
    gts_[g].listener.gt = g == 0 ? Gt::Primary : Gt::Media;
  }
}

IntelXe2Submission::~IntelXe2Submission() {
  worker_.stop();
  // The GuC's tables go first (they point into the queues), then the queues and their memory.
  for (GtState& g : gts_) {
    __atomic_store_n(&g.ready, false, __ATOMIC_RELEASE);
    if (g.submission.has_value()) g.submission->release();
    g.submission.reset();
  }
  // Secondaries and their primaries point at each other (parked secondaries): break the circles first.
  ObjectCursor cursor;
  for (bool more = queues_.first(&cursor); more; more = queues_.next(&cursor)) {
    Queue& q = *queues_.element(cursor)->value;
    q.retired.clear();
    q.primary = SharedPointer<Queue>();
  }
  queues_.clear();
}

bool IntelXe2Submission::start_worker() {
  worker_started_ = worker_.start("xe2-submit", &IntelXe2Submission::work_routine, this);
  return worker_started_;
}

void IntelXe2Submission::set_gt_config(Gt gt, EngineMask gt_engines, bool indirect_ring_state, bool thread_group_preemption) {
  EngineMask own = 0;
  for (const Xe2Engine& e : intel_xe2::engines()) {
    if (e.gt == gt) own |= engine_bit(e.id);
  }
  kernel::ScopedMutex guard(mutex_);
  const EngineMask now = fused_engines();
  __atomic_store_n(&config_.engines, (now & ~own) | (gt_engines & own), __ATOMIC_RELEASE);
  config_.indirect_ring_state[index(gt)] = indirect_ring_state;
  config_.thread_group_preemption[index(gt)] = thread_group_preemption;
}

void IntelXe2Submission::work_routine(void* context) { static_cast<IntelXe2Submission*>(context)->process(); }

void IntelXe2Submission::count(uint64_t Xe2SubmissionCounters::*field, uint64_t n) {
  (void)__atomic_fetch_add(&(counters_.*field), n, __ATOMIC_RELAXED);
}

Xe2SubmissionCounters IntelXe2Submission::counters() const {
  Xe2SubmissionCounters out;
  const uint64_t Xe2SubmissionCounters::*fields[] = {
      &Xe2SubmissionCounters::jobs,     &Xe2SubmissionCounters::completed,   &Xe2SubmissionCounters::failed,
      &Xe2SubmissionCounters::timeouts, &Xe2SubmissionCounters::bans,        &Xe2SubmissionCounters::resubmitted,
      &Xe2SubmissionCounters::gt_resets_requested, &Xe2SubmissionCounters::unattributed_cat_errors,
      &Xe2SubmissionCounters::golden_images, &Xe2SubmissionCounters::queues_released, &Xe2SubmissionCounters::wq_items,
      &Xe2SubmissionCounters::group_syncs};
  for (const auto field : fields) {
    const_cast<uint64_t&>(out.*field) = __atomic_load_n(&(counters_.*field), __ATOMIC_RELAXED);
  }
  return out;
}

// --- Engines of a class: logical instances are numbered in engine order among the fused engines of the class on the GT (the order
// IntelXe2Gt gives the GuC in the ADS).

uint32_t IntelXe2Submission::class_logical_mask(Gt gt, EngineClass engine_class) const {
  uint32_t n = 0;
  for (const Xe2Engine& e : engines()) {
    if (e.gt != gt || e.engine_class != engine_class || (fused_engines() & engine_bit(e.id)) == 0) continue;
    ++n;
  }
  return n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1u;
}

EngineId IntelXe2Submission::logical_engine(Gt gt, EngineClass engine_class, uint32_t logical) const {
  uint32_t n = 0;
  for (const Xe2Engine& e : engines()) {
    if (e.gt != gt || e.engine_class != engine_class || (fused_engines() & engine_bit(e.id)) == 0) continue;
    if (n++ == logical) return e.id;
  }
  return EngineId::Count;
}

// --- The GT's UcSubmission

Xe2SubmitStatus IntelXe2Submission::ensure_submission(Gt gt) {
  GtState& g = gts_[index(gt)];
  kernel::ScopedMutex guard(mutex_);
  if (g.submission.has_value()) return Xe2SubmitStatus::Ok;
  intel_uc::UcCtChannel* ct = parts_.host->guc_ct(gt);
  if (!ct) [[unlikely]] return Xe2SubmitStatus::NotReady;
  intel_uc::UcSubmission& s = g.submission.emplace(allocator_, *ct, time_, parts_.host->guc_submission_version(gt), false);
  s.set_listener(&g.listener);
  const UcSubmitStatus init = s.init(*parts_.ggtt, parts_.host->guc_ggtt_floor(gt), intel_uc::kGucGgttTop);
  if (init != UcSubmitStatus::Ok) [[unlikely]] {
    g.submission.reset();
    return from_uc(init);
  }
  __atomic_store_n(&g.stopped, false, __ATOMIC_RELEASE);
  __atomic_store_n(&g.ready, true, __ATOMIC_RELEASE);   // only now may the paths without mutex_ use it
  return Xe2SubmitStatus::Ok;
}

// --- Queues

Xe2SubmitStatus IntelXe2Submission::build_lrc(const Xe2QueueDesc& desc, EngineId engine_id, const Xe2ContextLayout& layout,
                                              intel_uc::UcGgttAllocation& lrc, UcSharedDwords* ring, UcSharedDwords* image_words,
                                              UcSharedDwords* indirect, uint32_t* tail) {
  GtState& g = gts_[index(desc.gt)];
  const uint16_t version = identity_.graphics_version();
  if (!lrc.allocate(*parts_.ggtt, layout.total_bytes, intel_uc::UcMemoryPlace::System, parts_.host->guc_ggtt_floor(desc.gt),
                    intel_uc::kGucGgttTop)) [[unlikely]]
    return Xe2SubmitStatus::OutOfMemory;
  const uint32_t ggtt = static_cast<uint32_t>(lrc.ggtt());
  *ring = dwords_at(lrc, 0, layout.ring_bytes);
  *image_words = dwords_at(lrc, layout.image_offset, layout.image_bytes);
  if (layout.has_indirect_ring) *indirect = dwords_at(lrc, layout.indirect_ring_offset, kContextPageBytes);
  if (!ring->valid() || !image_words->valid() || (layout.has_indirect_ring && !indirect->valid())) [[unlikely]]
    return Xe2SubmitStatus::OutOfMemory;

  // 10.3: the image, from the class's golden image when there is one.
  Xe2ContextSetup setup;
  setup.ggtt_address = ggtt;
  setup.layout = layout;
  setup.ring_tail = 0;
  setup.has_vm = desc.has_vm;
  setup.root_table_entry = desc.root_table_entry;
  setup.asid_valid = desc.asid_valid;
  setup.asid = desc.asid;
  setup.run_alone = desc.run_alone;
  setup.protected_content = desc.protected_content;
  setup.thread_group_preemption = config_.thread_group_preemption[index(desc.gt)];
  if (parts_.memirq && parts_.memirq->valid() && !parts_.memirq->context_setup(engine_id, config_.msix_vector, &setup)) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;
  const ArrayView<uint32_t> image = plain_dwords(lrc, layout.image_offset, layout.image_bytes);
  const ArrayView<uint32_t> indirect_page =
      layout.has_indirect_ring ? plain_dwords(lrc, layout.indirect_ring_offset, kContextPageBytes) : ArrayView<uint32_t>();
  const Optional<ByteBuffer>& golden = g.golden[static_cast<uint32_t>(desc.engine_class) % 6];
  const bool from_golden = golden.has_value() && golden->size() != 0;
  if (from_golden) {
    ByteView target;
    if (!lrc.cpu().try_subview(layout.pphwsp_offset, golden->size(), &target) || !target.copy_from(golden->view())) [[unlikely]]
      return Xe2SubmitStatus::BadArgument;
  } else {
    if (!write_image_skeleton(image, engine_id, version, setup.memory_interrupts, setup.msix)) [[unlikely]] return Xe2SubmitStatus::BadArgument;
    if (layout.has_indirect_ring && !write_indirect_ring_skeleton(indirect_page, engine_id)) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  }
  if (!write_context_values(image, indirect_page, engine_id, version, identity_, setup, from_golden)) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;

  // 10.4: the workaround batch.
  Xe2CommandWriter wa(plain_dwords(lrc, layout.wa_batch_offset, kContextPageBytes));
  if (!write_wa_batch(wa, ggtt, layout, config_.virtual_function)) [[unlikely]] return Xe2SubmitStatus::BadArgument;

  // 10.3: the first ring content, then the start-of-context state of 11.2 (G1).
  List<uint32_t> first(allocator_);
  const uint32_t start_dwords = desc.context_start ? context_start_dwords(desc.engine_class, desc.start) : 0;
  if (desc.context_start && start_dwords == 0) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  if (!first.resize(start_dwords + 8)) [[unlikely]] return Xe2SubmitStatus::OutOfMemory;
  Xe2CommandWriter w(first.view());
  if (!write_ring_prologue(w, desc.disable_state_cache_perf_fix)) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  if (desc.context_start && !emit_context_start(w, desc.engine_class, engine(engine_id).base, desc.start)) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;
  if (!ring_fits(layout.ring_bytes, 0, 0, w.written().size())) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  *tail = ring_write(*ring, layout.ring_bytes, 0, w.written());
  store_tail(lrc, layout, *ring, *image_words, *indirect, *tail);
  return Xe2SubmitStatus::Ok;
}

Xe2SubmitStatus IntelXe2Submission::make_queue(const Xe2QueueDesc& desc, bool kernel, SharedPointer<Queue>* out) {
  if (desc.gt != Gt::Primary && desc.gt != Gt::Media) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  GtState& g = gts_[index(desc.gt)];
  if (__atomic_load_n(&g.wedged, __ATOMIC_ACQUIRE)) [[unlikely]] return Xe2SubmitStatus::Wedged;
  const Xe2SubmitStatus ready = ensure_submission(desc.gt);
  if (ready != Xe2SubmitStatus::Ok) [[unlikely]] return ready;
  const uint32_t present = class_logical_mask(desc.gt, desc.engine_class);
  // Parallel queues: video classes only (1.5), at most 10 contexts (GuCHuC.md 10.4), and every child's instance must exist. With no
  // mask the parent may go wherever its children fit.
  const uint32_t width = desc.width;
  const uint32_t mask = desc.logical_mask != 0 ? desc.logical_mask : width >= 1 && width <= kParallelMaxWidth ? present >> (width - 1) : present;
  if (present == 0 || mask == 0 || (mask & ~present) != 0) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  const bool video = desc.engine_class == EngineClass::Video || desc.engine_class == EngineClass::VideoEnhance;
  if (width == 0 || width > kParallelMaxWidth || (width > 1 && (!video || kernel || desc.group != Xe2GroupRole::None))) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;
  if (((uint64_t{mask} << (width - 1)) & ~uint64_t{present}) != 0) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  // A work item carries each ring tail in 11 bits of qwords (GuCHuC.md 10.4): parallel rings are at most 16 KiB.
  if (width > 1 && desc.ring_bytes > 2048 * 8) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  // Multi-queue groups: copy and compute on the parts that have them (10.8).
  const bool grouped = desc.group != Xe2GroupRole::None;
  if (grouped && (kernel || !multi_queue_class(identity_, desc.engine_class) || desc.group_priority > 2)) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;
  const EngineId engine_id = logical_engine(desc.gt, desc.engine_class, static_cast<uint32_t>(__builtin_ctz(mask)));
  if (engine_id == EngineId::Count) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  if (desc.has_vm == false && (desc.root_table_entry != 0)) [[unlikely]] return Xe2SubmitStatus::BadArgument;

  const uint16_t version = identity_.graphics_version();
  const bool indirect = config_.indirect_ring_state[index(desc.gt)] && desc.gt == Gt::Primary;
  Xe2ContextLayout layout;
  if (!context_layout(desc.engine_class, version, desc.ring_bytes, indirect, false, &layout)) [[unlikely]] return Xe2SubmitStatus::BadArgument;

  SharedPointer<Queue> queue = SharedPointer<Queue>::make(allocator_, allocator_);
  if (!queue) [[unlikely]] return Xe2SubmitStatus::OutOfMemory;
  Queue& q = *queue;
  q.desc = desc;
  q.desc.logical_mask = mask;
  q.kernel = kernel;
  q.engine = engine_id;
  q.layout = layout;
  q.width = width;
  q.role = desc.group;
  q.capacity = desc.ring_bytes / kMinJobBytes;
  if (!q.jobs.resize(q.capacity)) [[unlikely]] return Xe2SubmitStatus::OutOfMemory;
  if (width > 1 && (!q.child_starts.resize(uint64_t{q.capacity} * (width - 1)) || !q.scratch.resize(uint64_t{kMaxJobDwords} * (width - 1))))
    [[unlikely]]
    return Xe2SubmitStatus::OutOfMemory;

  const uint64_t floor = parts_.host->guc_ggtt_floor(desc.gt);
  const Xe2SubmitStatus built = build_lrc(desc, engine_id, layout, q.lrc, &q.ring, &q.image, &q.indirect, &q.tail);
  if (built != Xe2SubmitStatus::Ok) [[unlikely]] return built;
  q.ggtt = static_cast<uint32_t>(q.lrc.ggtt());
  // 10.2: the sequence buffer (the first job is number 1).
  if (!q.seqno.allocate(*parts_.ggtt, kSeqnoBufferBytes, intel_uc::UcMemoryPlace::System, floor, intel_uc::kGucGgttTop)) [[unlikely]]
    return Xe2SubmitStatus::OutOfMemory;   // (the context block goes with the queue)
  q.seq = dwords_at(q.seqno, 0, kSeqnoBufferBytes);
  if (!q.seq.valid()) [[unlikely]] return Xe2SubmitStatus::OutOfMemory;
  if (!init_seqno_buffer(plain_dwords(q.seqno, 0, kSeqnoBufferBytes), 1)) [[unlikely]] return Xe2SubmitStatus::OutOfMemory;

  uint64_t descriptor = 0;
  if (!context_descriptor(pphwsp_ggtt(q.ggtt, layout), desc.has_vm, grouped, desc.group_priority, &descriptor)) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;
  q.context.kind = intel_uc::UcContextKind::Single;
  q.context.guc_class = guc_class(desc.engine_class);
  q.context.submit_mask = mask;
  q.context.descriptor = descriptor;
  q.context.policies = desc.policies;
  if (kernel) q.context.policies.priority = intel_uc::UcPriority::Kernel;
  q.context.owner = &q;

  // Parallel: the children on the next instances, and the work queue in the parent's scratch area (GuCHuC.md 10.4).
  if (width > 1) {
    for (uint32_t i = 1; i < width; ++i) {
      Queue::Child& c = q.children[i - 1];
      c.engine = logical_engine(desc.gt, desc.engine_class, static_cast<uint32_t>(__builtin_ctz(mask)) + i);
      if (c.engine == EngineId::Count) [[unlikely]] return Xe2SubmitStatus::BadArgument;
      const Xe2SubmitStatus child = build_lrc(desc, c.engine, layout, c.lrc, &c.ring, &c.image, &c.indirect, &c.tail);
      if (child != Xe2SubmitStatus::Ok) [[unlikely]] return child;
      c.ggtt = static_cast<uint32_t>(c.lrc.ggtt());
      if (!context_descriptor(pphwsp_ggtt(c.ggtt, layout), desc.has_vm, false, 0, &q.context.child_descriptors[i - 1])) [[unlikely]]
        return Xe2SubmitStatus::BadArgument;
    }
    ByteView area;
    if (!q.lrc.cpu().try_subview(uint64_t{layout.pphwsp_offset} + kPphwspParallelScratch, kContextPageBytes - kPphwspParallelScratch, &area) ||
        !q.work_queue.attach(area, pphwsp_ggtt(q.ggtt, layout) + uint64_t{kPphwspParallelScratch}, g.submission->work_queue_layout())) [[unlikely]]
      return Xe2SubmitStatus::BadArgument;
    q.meet = dwords_at(q.lrc, uint64_t{layout.pphwsp_offset} + kPphwspParallelScratch + kParallelGoOffset,
                       kParallelJoinOffset - kParallelGoOffset + uint64_t{kParallelJoinStride} * (width - 1));
    if (q.meet.count() == 0) [[unlikely]] return Xe2SubmitStatus::BadArgument;
    q.context.kind = intel_uc::UcContextKind::Parallel;
    q.context.width = static_cast<uint8_t>(width);
    q.context.work_queue = &q.work_queue;
  }
  // A group's primary: the context group page (10.8).
  if (q.role == Xe2GroupRole::Primary) {
    if (!q.cgp_memory.allocate(*parts_.ggtt, intel_uc::kUcCgpBytes, intel_uc::UcMemoryPlace::System, floor, intel_uc::kGucGgttTop) ||
        !q.cgp.attach(q.cgp_memory.cpu(), q.cgp_memory.ggtt())) [[unlikely]]
      return Xe2SubmitStatus::OutOfMemory;
    q.context.kind = intel_uc::UcContextKind::MultiQueuePrimary;
    q.context.group = &q.cgp;
    q.positions = 1;
  }
  q.lrc.cpu_wrote(q.lrc.cpu());
  q.seqno.cpu_wrote(q.seqno.cpu());
  *out = queue;
  return Xe2SubmitStatus::Ok;
}

Xe2SubmitStatus IntelXe2Submission::insert_queue(const SharedPointer<Queue>& queue, uint64_t* token) {
  kernel::ScopedMutex guard(mutex_);
  const uint64_t t = next_token_++;
  queue->token = t;
  if (!queues_.put(t, queue)) [[unlikely]] return Xe2SubmitStatus::OutOfMemory;
  *token = t;
  return Xe2SubmitStatus::Ok;
}

Xe2SubmitStatus IntelXe2Submission::join_group(const SharedPointer<Queue>& queue, const SharedPointer<Queue>& primary) {
  Queue& q = *queue;
  Queue& p = *primary;
  kernel::ScopedMutex hold(p.mutex);
  if (p.dying || __atomic_load_n(&p.group_dead, __ATOMIC_ACQUIRE)) [[unlikely]] return Xe2SubmitStatus::Banned;
  // Up to 64 positions; removed secondaries wait in the primary until the group goes, at most as many again.
  if (p.positions == ~uint64_t{0} || p.retired.count() >= intel_uc::kUcCgpPositions) [[unlikely]] return Xe2SubmitStatus::NoSpace;
  const uint32_t position = static_cast<uint32_t>(__builtin_ctzll(~p.positions));
  p.positions |= uint64_t{1} << position;
  q.position = position;
  q.primary = primary;
  return Xe2SubmitStatus::Ok;
}

Xe2SubmitStatus IntelXe2Submission::create_queue(const Xe2QueueDesc& desc, uint64_t* token) {
  if (!token) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  SharedPointer<Queue> primary;
  if (desc.group == Xe2GroupRole::Secondary) {
    primary = find_queue(desc.group_primary);
    if (!primary) [[unlikely]] return Xe2SubmitStatus::NoQueue;
    const Xe2QueueDesc& pd = primary->desc;
    // 10.8: one engine set and one address space for the whole group.
    const uint32_t mask = desc.logical_mask != 0 ? desc.logical_mask : class_logical_mask(desc.gt, desc.engine_class);
    const bool same = primary->role == Xe2GroupRole::Primary && pd.gt == desc.gt && pd.engine_class == desc.engine_class &&
                      pd.logical_mask == mask && pd.has_vm == desc.has_vm && pd.root_table_entry == desc.root_table_entry;
    if (!same) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  }
  SharedPointer<Queue> queue;
  const Xe2SubmitStatus made = make_queue(desc, false, &queue);
  if (made != Xe2SubmitStatus::Ok) [[unlikely]] return made;
  if (primary) {
    const Xe2SubmitStatus joined = join_group(queue, primary);
    if (joined != Xe2SubmitStatus::Ok) [[unlikely]] return joined;
  }
  return insert_queue(queue, token);
}

Xe2SubmitStatus IntelXe2Submission::create_kernel_queue(const Xe2QueueDesc& desc, uint64_t* token) {
  if (!token || desc.group != Xe2GroupRole::None || desc.width != 1) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  SharedPointer<Queue> queue;
  const Xe2SubmitStatus made = make_queue(desc, true, &queue);
  if (made != Xe2SubmitStatus::Ok) [[unlikely]] return made;
  return insert_queue(queue, token);
}

SharedPointer<IntelXe2Submission::Queue> IntelXe2Submission::find_queue(uint64_t token) {
  kernel::ScopedMutex guard(mutex_);
  SharedPointer<Queue>* q = queues_.find(token);
  if (!q || (*q)->user_killed) return SharedPointer<Queue>();
  return *q;
}

uint32_t IntelXe2Submission::queue_count() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(queues_.count());
}

// --- The ring

Xe2SubmitStatus IntelXe2Submission::write_ring_locked(Queue& q, ArrayView<const uint32_t> dwords) {
  const uint32_t oldest = q.job_count ? q.job(0).ring_start : q.next_job_start;
  if (!ring_fits(q.layout.ring_bytes, q.tail, oldest, dwords.size())) [[unlikely]] return Xe2SubmitStatus::NoSpace;
  q.tail = ring_write(q.ring, q.layout.ring_bytes, q.tail, dwords);
  return Xe2SubmitStatus::Ok;
}

void IntelXe2Submission::set_tail_locked(Queue& q) {
  store_tail(q.lrc, q.layout, q.ring, q.image, q.indirect, q.tail);
  for (uint32_t i = 1; i < q.width; ++i) {
    Queue::Child& c = q.children[i - 1];
    if (c.lrc.valid()) store_tail(c.lrc, q.layout, c.ring, c.image, c.indirect, c.tail);
  }
}

void IntelXe2Submission::set_head_locked(Queue& q, uint32_t head) {
  store_head(q.layout, q.image, q.indirect, head);
  // A parallel queue's children go back to the start of the same job.
  for (uint32_t i = 1; i < q.width; ++i) {
    Queue::Child& c = q.children[i - 1];
    const uint32_t child_head = q.job_count ? q.child_starts[uint64_t{q.slot(0)} * (q.width - 1) + (i - 1)] : c.next_job_start;
    store_head(q.layout, c.image, c.indirect, child_head);
  }
  set_tail_locked(q);
}

Xe2SubmitStatus IntelXe2Submission::register_locked(Queue& q) {
  GtState& g = gts_[index(q.desc.gt)];
  const UcSubmitStatus r = g.submission->register_context(q.context);
  if (r != UcSubmitStatus::Ok) [[unlikely]] return from_uc(r);
  // The registration cleared the parallel scratch area (the work queue and the meeting points with it). A job that a reset cut short
  // runs again with its number, so every point is set to the number before the oldest job: 0 would match a job numbered 0 after the
  // 32-bit wrap, and a parent that found its children's points already set would not wait for them.
  if (q.width > 1) {
    const uint32_t before = static_cast<uint32_t>(q.job_count ? q.job(0).fence : q.timeline.last_created() + 1) - 1;
    q.meet.store(0, before);
    for (uint32_t i = 1; i < q.width; ++i) {
      const uint32_t line = (kParallelJoinOffset - kParallelGoOffset + kParallelJoinStride * (i - 1)) / 4;
      q.meet.store(line, before);
      q.meet.store(line + kParallelDoneOffset / 4, before);
    }
    UcSharedDwords::publish_fence();
    q.lrc.cpu_wrote(q.meet.bytes());
  }
  // A primary's registration rewrote its group page from position 0: every secondary's entry must be written again.
  if (q.role == Xe2GroupRole::Primary) ++q.group_generation;
  return Xe2SubmitStatus::Ok;
}

Xe2SubmitStatus IntelXe2Submission::group_ready_locked(Queue& q, Queue& p) {
  GtState& g = gts_[index(q.desc.gt)];
  if (p.dying || __atomic_load_n(&p.group_dead, __ATOMIC_ACQUIRE)) [[unlikely]] return Xe2SubmitStatus::Banned;
  if (!(p.context.state() & intel_uc::kUcCtxRegistered)) {
    const Xe2SubmitStatus r = register_locked(p);
    if (r != Xe2SubmitStatus::Ok) [[unlikely]] return r;
  }
  if (q.in_page(p)) return Xe2SubmitStatus::Ok;
  // GuCHuC.md 10.8: the entry (the low half of the secondary's descriptor) and a sync naming the primary.
  const UcSubmitStatus s = g.submission->group_update(p.context, q.position, static_cast<uint32_t>(q.context.descriptor));
  // A sync that never completed banned the group (and asked for a GT reset).
  if (s == UcSubmitStatus::QueueTimeout || s == UcSubmitStatus::Banned) [[unlikely]] return Xe2SubmitStatus::Banned;
  if (s != UcSubmitStatus::Ok) [[unlikely]] return from_uc(s);
  q.page_generation = p.group_generation;
  count(&Xe2SubmissionCounters::group_syncs);
  return Xe2SubmitStatus::Ok;
}

Xe2SubmitStatus IntelXe2Submission::kick_locked(Queue& q) {
  GtState& g = gts_[index(q.desc.gt)];
  if (stopped(g) || !ready(g)) {
    q.needs_kick = true;   // written; guc_restarted() sends it
    return Xe2SubmitStatus::Ok;
  }
  set_tail_locked(q);
  UcSubmitStatus s = UcSubmitStatus::Ok;
  if (q.width > 1) {
    // GuCHuC.md 10.4: one work item with every context's tail in qwords, parent first.
    uint32_t tails[kParallelMaxWidth];
    tails[0] = q.tail / 8;
    for (uint32_t i = 1; i < q.width; ++i) tails[i] = q.children[i - 1].tail / 8;
    s = g.submission->submit_parallel(q.context, ArrayView<const uint32_t>(tails, q.width));
    if (s == UcSubmitStatus::Ok) count(&Xe2SubmissionCounters::wq_items);
  } else if (q.role == Xe2GroupRole::Secondary) {
    // 10.8: a secondary is scheduled through its primary.
    Queue& p = *q.primary;
    kernel::ScopedMutex hold(p.mutex);
    const Xe2SubmitStatus ready = group_ready_locked(q, p);
    if (ready == Xe2SubmitStatus::Banned) [[unlikely]] return Xe2SubmitStatus::Ok;   // the group's teardown fails the job
    if (ready == Xe2SubmitStatus::Transport) [[unlikely]] {
      s = UcSubmitStatus::Transport;
    } else if (ready != Xe2SubmitStatus::Ok) [[unlikely]] {
      return ready;
    } else {
      s = g.submission->schedule(p.context);
    }
  } else {
    s = g.submission->schedule(q.context);
  }
  if (s == UcSubmitStatus::Transport || s == UcSubmitStatus::QueueError) [[unlikely]] {
    // The GuC did not take it: the job stays in the ring and goes again after the reset this asks for.
    q.needs_kick = true;
    count(&Xe2SubmissionCounters::gt_resets_requested);
    parts_.host->request_gt_reset(q.desc.gt);
    return Xe2SubmitStatus::Ok;
  }
  if (s == UcSubmitStatus::QueueTimeout) [[unlikely]] {
    // The work queue stayed full for 2 s: UcSubmission asked for the GT reset; the job goes again after it.
    q.needs_kick = true;
    return Xe2SubmitStatus::Ok;
  }
  q.needs_kick = false;
  return s == UcSubmitStatus::Banned ? Xe2SubmitStatus::Ok : from_uc(s);   // a ban that just arrived fails the job through the teardown
}

Xe2SubmitStatus IntelXe2Submission::submit_locked(Queue& q, const Xe2Job* user, const Xe2MigrationJob* migration,
                                                  ArrayView<const uint64_t> batches, uint64_t* fence) {
  GtState& g = gts_[index(q.desc.gt)];
  if (__atomic_load_n(&g.wedged, __ATOMIC_ACQUIRE)) [[unlikely]] return Xe2SubmitStatus::Wedged;
  if (q.dying) [[unlikely]] return q.cause == Xe2BanCause::Killed ? Xe2SubmitStatus::Killed
                                 : q.cause == Xe2BanCause::Wedged ? Xe2SubmitStatus::Wedged : Xe2SubmitStatus::Banned;
  if (q.job_count >= q.capacity) [[unlikely]] return Xe2SubmitStatus::NoSpace;
  if (q.width > 1 && (!user || batches.size() != q.width)) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  // 10.2: registered before its first submission (registration also sends the policies). A secondary is never registered itself.
  if (q.role != Xe2GroupRole::Secondary && !stopped(g) && ready(g) && !(q.context.state() & intel_uc::kUcCtxRegistered)) {
    const Xe2SubmitStatus r = register_locked(q);
    if (r != Xe2SubmitStatus::Ok) [[unlikely]] return r;
  }
  const uint64_t number = q.timeline.last_created() + 1;
  Xe2JobContext c;
  c.engine_class = q.desc.engine_class;
  c.gt_has_render = (fused_engines() & engine_bit(EngineId::Rcs0)) != 0;
  c.multi_queue = q.role != Xe2GroupRole::None;
  c.context_ggtt = q.ggtt;
  c.pphwsp_ggtt = pphwsp_ggtt(q.ggtt, q.layout);
  c.seqno_ggtt = static_cast<uint32_t>(q.seqno.ggtt());
  c.image_timestamp_ggtt = image_slot_ggtt(q.ggtt, q.layout, reg::kCtxTimestamp);
  c.virtual_function = config_.virtual_function;
  uint32_t local[kMaxJobDwords];
  Xe2CommandWriter w{ArrayView<uint32_t>(local)};
  bool emitted = false;
  if (migration) {
    Xe2MigrationJob j = *migration;
    j.seqno = static_cast<uint32_t>(number);
    emitted = emit_migration_job(w, c, j);
  } else if (q.width > 1) {
    Xe2Job j = *user;
    j.seqno = static_cast<uint32_t>(number);
    j.batch_address = batches[0];
    Xe2ParallelSlot slot;
    slot.width = q.width;
    slot.scratch_ggtt = c.pphwsp_ggtt + kPphwspParallelScratch;
    emitted = emit_parallel_job(w, c, j, slot);
  } else {
    Xe2Job j = *user;
    j.seqno = static_cast<uint32_t>(number);
    emitted = emit_job(w, c, j);
  }
  if (!emitted || !w.ok()) [[unlikely]] return Xe2SubmitStatus::BadArgument;

  // A parallel job's other parts, each into its share of the scratch list; then every ring is checked before any is written.
  uint32_t child_dwords[kParallelMaxWidth - 1] = {};
  for (uint32_t i = 1; i < q.width; ++i) {
    const Queue::Child& child = q.children[i - 1];
    Xe2JobContext cc = c;
    cc.context_ggtt = child.ggtt;
    cc.pphwsp_ggtt = pphwsp_ggtt(child.ggtt, q.layout);
    cc.image_timestamp_ggtt = image_slot_ggtt(child.ggtt, q.layout, reg::kCtxTimestamp);
    Xe2Job j = *user;
    j.seqno = static_cast<uint32_t>(number);
    j.batch_address = batches[i];
    j.user_fence = false;   // the parent writes it once every part is done
    Xe2ParallelSlot slot;
    slot.index = i;
    slot.width = q.width;
    slot.scratch_ggtt = c.pphwsp_ggtt + kPphwspParallelScratch;
    Xe2CommandWriter cw(q.scratch.view().subview(uint64_t{kMaxJobDwords} * (i - 1), kMaxJobDwords));
    if (!emit_parallel_job(cw, cc, j, slot) || !cw.ok()) [[unlikely]] return Xe2SubmitStatus::BadArgument;
    child_dwords[i - 1] = static_cast<uint32_t>(cw.written().size());
    const uint32_t oldest = q.job_count ? q.child_starts[uint64_t{q.slot(0)} * (q.width - 1) + (i - 1)] : child.next_job_start;
    if (!ring_fits(q.layout.ring_bytes, child.tail, oldest, child_dwords[i - 1])) [[unlikely]] return Xe2SubmitStatus::NoSpace;
  }
  const uint32_t start = q.next_job_start;
  const Xe2SubmitStatus written = write_ring_locked(q, w.written());
  if (written != Xe2SubmitStatus::Ok) [[unlikely]] return written;
  const uint32_t slot_index = q.slot(q.job_count);
  for (uint32_t i = 1; i < q.width; ++i) {
    Queue::Child& child = q.children[i - 1];
    q.child_starts[uint64_t{slot_index} * (q.width - 1) + (i - 1)] = child.next_job_start;
    const ArrayView<const uint32_t> part = q.scratch.view().subview(uint64_t{kMaxJobDwords} * (i - 1), child_dwords[i - 1]);
    child.tail = ring_write(child.ring, q.layout.ring_bytes, child.tail, part);
    child.next_job_start = child.tail;
  }
  PendingJob& p = q.job(q.job_count);
  p.fence = q.timeline.create();
  p.submitted_us = time_.now_us();
  p.ring_start = start;
  p.ring_end = q.tail;
  ++q.job_count;
  q.next_job_start = q.tail;
  count(&Xe2SubmissionCounters::jobs);
  *fence = p.fence;
  return kick_locked(q);
}

Xe2SubmitStatus IntelXe2Submission::submit(uint64_t token, const Xe2SubmitJob& job, uint64_t* fence) {
  if (!fence) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  SharedPointer<Queue> queue = find_queue(token);
  if (!queue) [[unlikely]] return Xe2SubmitStatus::NoQueue;
  Queue& q = *queue;
  // A batch in the GGTT is for the kernel's own queues only.
  if ((!job.batch_ppgtt && !q.kernel) || (job.batch_ppgtt && !q.desc.has_vm)) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  if ((q.width > 1) != !job.parallel_batches.empty()) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  Xe2Job j;
  j.batch_address = job.batch_address;
  j.batch_ppgtt = job.batch_ppgtt;
  j.invalidate_tlb = job.invalidate_tlb;
  j.user_fence = job.user_fence;
  j.fence_address = job.fence_address;
  j.fence_value = job.fence_value;
  kernel::ScopedMutex guard(q.mutex);
  return submit_locked(q, &j, nullptr, job.parallel_batches, fence);
}

Xe2SubmitStatus IntelXe2Submission::submit_migration(Gt gt, const Xe2MigrationJob& job, uint64_t* fence) {
  if (!fence) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  uint64_t token = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    token = gts_[index(gt)].migration;
  }
  SharedPointer<Queue> queue = token ? find_queue(token) : SharedPointer<Queue>();
  if (!queue) [[unlikely]] return Xe2SubmitStatus::NoQueue;
  kernel::ScopedMutex guard(queue->mutex);
  return submit_locked(*queue, nullptr, &job, ArrayView<const uint64_t>(), fence);
}

// --- Completion

void IntelXe2Submission::retire_locked(Queue& q) {
  if (q.job_count == 0 || !q.seq.valid()) return;
  q.seqno.device_wrote(q.seq.subview(0, 1).bytes());
  const uint32_t completed = q.seq.load(kSeqnoCompleted / 4);
  UcSharedDwords::consume_fence();
  while (q.job_count) {
    PendingJob& p = q.job(0);
    if (static_cast<int32_t>(completed - static_cast<uint32_t>(p.fence)) < 0) break;
    const uint64_t number = p.fence;
    q.timeline.signal(number);
    q.job_head = (q.job_head + 1) % q.capacity;
    --q.job_count;
    count(&Xe2SubmissionCounters::completed);
    notify_listener(q, number, false);
  }
}

void IntelXe2Submission::notify_listener(const Queue& q, uint64_t fence, bool failed) {
  IXe2JobListener* listener = __atomic_load_n(&parts_.listener, __ATOMIC_ACQUIRE);
  if (listener) listener->job_signalled(q.token, fence, failed);
}

uint64_t IntelXe2Submission::migration_token(Gt gt) {
  kernel::ScopedMutex guard(mutex_);
  return gts_[index(gt)].migration;
}

void IntelXe2Submission::fail_jobs_locked(Queue& q) {
  retire_locked(q);
  while (q.job_count) {
    const uint64_t number = q.job(0).fence;
    q.timeline.signal(number, true);
    q.job_head = (q.job_head + 1) % q.capacity;
    --q.job_count;
    count(&Xe2SubmissionCounters::failed);
    notify_listener(q, number, true);
  }
  q.next_job_start = q.tail;
  for (uint32_t i = 1; i < q.width; ++i) q.children[i - 1].next_job_start = q.children[i - 1].tail;
}

void IntelXe2Submission::check_timeout_locked(Queue& q, uint64_t now) {
  if (q.dying || q.job_count == 0 || q.desc.long_running || stopped(gts_[index(q.desc.gt)])) return;
  const PendingJob& oldest = q.job(0);
  if (now - oldest.submitted_us < config_.job_timeout_us) return;
  count(&Xe2SubmissionCounters::timeouts);
  begin_teardown_locked(q, Xe2BanCause::JobTimeout);
  // A secondary cannot be preempted or reset alone (10.8: every scheduling message names the primary): the group goes.
  if (q.role == Xe2GroupRole::Secondary && q.primary) {
    uint8_t expected = 0;
    (void)__atomic_compare_exchange_n(&q.primary->ban_pending, &expected, static_cast<uint8_t>(static_cast<uint8_t>(Xe2BanCause::JobTimeout) + 1),
                                      false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    worker_.signal();
  }
}

void IntelXe2Submission::begin_teardown_locked(Queue& q, Xe2BanCause cause) {
  if (q.dying) return;
  q.dying = true;
  q.cause = cause;
  if (cause != Xe2BanCause::Killed) count(&Xe2SubmissionCounters::bans);
  if (q.role == Xe2GroupRole::Primary) __atomic_store_n(&q.group_dead, uint8_t{1}, __ATOMIC_RELEASE);
}

bool IntelXe2Submission::advance_secondary_teardown_locked(const SharedPointer<Queue>& queue) {
  Queue& q = *queue;
  retire_locked(q);
  GtState& g = gts_[index(q.desc.gt)];
  Queue& p = *q.primary;
  kernel::ScopedMutex hold(p.mutex);
  auto leave = [&]() {
    fail_jobs_locked(q);
    p.positions &= ~(uint64_t{1} << q.position);
  };
  if (p.dying || __atomic_load_n(&p.group_dead, __ATOMIC_ACQUIRE)) {
    // The group stops with its primary: once the GuC has let the primary go, nothing runs the secondary any more.
    if (p.context.guc_id() != intel_uc::kUcGucIdInvalid && p.lrc.valid()) return false;
    leave();
    return true;
  }
  if (!q.in_page(p) || !(p.context.state() & intel_uc::kUcCtxRegistered)) {
    // The GuC's page does not name it (never submitted, or the group was registered again since): it may go now.
    leave();
    return true;
  }
  if (stopped(g) || !ready(g)) return false;
  if (!q.removal_sent) {
    // 10.8: its entry cleared (descriptor 0: no valid context) and synced.
    const UcSubmitStatus s = g.submission->group_update(p.context, q.position, 0);
    if (s == UcSubmitStatus::Ok) {
      q.removal_sent = true;
      count(&Xe2SubmissionCounters::group_syncs);
    } else if (s == UcSubmitStatus::Transport) [[unlikely]] {
      count(&Xe2SubmissionCounters::gt_resets_requested);
      parts_.host->request_gt_reset(q.desc.gt);
    }
    return false;   // a sync time-out banned the group: the next pass takes the branch above
  }
  if (p.context.state() & intel_uc::kUcCtxGroupSyncPending) return false;
  // The GuC has the page without it. When it stops reading a removed position's context the document does not say, so the memory
  // waits in the primary until the group goes (see the status file).
  leave();
  if (!p.retired.push_back(queue)) [[unlikely]] return false;   // kept as it is: tried again on the next pass
  q.finished = true;
  return true;
}

bool IntelXe2Submission::advance_teardown_locked(Queue& q) {
  retire_locked(q);
  GtState& g = gts_[index(q.desc.gt)];
  const uint16_t state = q.context.state();
  if (q.context.guc_id() == intel_uc::kUcGucIdInvalid) {   // never registered, or deregistered
    fail_jobs_locked(q);
    return true;
  }
  if (!ready(g)) return false;
  if (!(state & intel_uc::kUcCtxRegistered)) {
    // Its GuC state was lost in a GT reset: nothing to tell the GuC once it runs again.
    if (stopped(g)) return false;
    fail_jobs_locked(q);
    return g.submission->forget(q.context) == UcSubmitStatus::Ok;
  }
  // A mode change that timed out: the GT reset that UcSubmission asked for decides.
  if (q.cause == Xe2BanCause::ModeChangeTimeout || q.cause == Xe2BanCause::GroupSyncTimeout) return false;
  if (stopped(g)) return false;
  if (state & (intel_uc::kUcCtxPendingEnable | intel_uc::kUcCtxPendingDisable)) return false;
  if (state & intel_uc::kUcCtxEnabled) {
    if (q.disable_sent) {
      // A ban that arrives while the disable is pending (the GuC reset the engine on the 1 us preemption timeout) drops the pending
      // state, so the disable's completion is not matched and the context still reads enabled: disable it once more (see the status
      // file, integration request for GuCHuC). A second loss is UcSubmission's mode-change timeout (GT reset).
      if (!(state & intel_uc::kUcCtxBanned) || (state & intel_uc::kUcCtxPendingDisable) || q.disable_resent) return false;
      q.disable_resent = true;
    }
    // GuCHuC.md 10.3: preempt at once (1 us preemption timeout), then disable.
    const UcSubmitStatus s = g.submission->disable(q.context, true);
    if (s == UcSubmitStatus::Ok) {
      q.disable_sent = true;
    } else if (s == UcSubmitStatus::Transport) [[unlikely]] {
      count(&Xe2SubmissionCounters::gt_resets_requested);
      parts_.host->request_gt_reset(q.desc.gt);
    }
    return false;
  }
  // Disabled: the engine no longer runs it, so its unfinished jobs can be failed; then the GuC forgets it.
  fail_jobs_locked(q);
  if (!(state & intel_uc::kUcCtxDestroyed)) {
    const UcSubmitStatus s = g.submission->deregister(q.context);
    if (s == UcSubmitStatus::Transport) [[unlikely]] {
      count(&Xe2SubmissionCounters::gt_resets_requested);
      parts_.host->request_gt_reset(q.desc.gt);
    }
  }
  return false;   // DEREGISTER_CONTEXT_DONE frees the id; the next pass releases the memory
}

void IntelXe2Submission::release_queue_memory(Queue& q) {
  q.ring = UcSharedDwords();
  q.meet = UcSharedDwords();
  q.image = UcSharedDwords();
  q.indirect = UcSharedDwords();
  q.seq = UcSharedDwords();
  q.work_queue = intel_uc::UcWorkQueue();
  q.context.work_queue = nullptr;
  q.lrc.release();
  q.seqno.release();
  for (Queue::Child& c : q.children) {
    c.ring = UcSharedDwords();
    c.image = UcSharedDwords();
    c.indirect = UcSharedDwords();
    c.lrc.release();
  }
  q.cgp = intel_uc::UcContextGroup();
  q.context.group = nullptr;
  q.cgp_memory.release();
  // A primary: the group is gone, and with it the secondaries parked here. Nothing else touches a parked (finished) queue.
  for (SharedPointer<Queue>& r : q.retired) {
    Queue& parked = *r;
    parked.ring = parked.image = parked.indirect = parked.seq = UcSharedDwords();
    parked.lrc.release();
    parked.seqno.release();
  }
  q.retired.clear();
}

void IntelXe2Submission::process() {
  kernel::ScopedMutex serial(process_mutex_);
  for (GtState& g : gts_) (void)__atomic_exchange_n(&g.irq_pending, 0u, __ATOMIC_ACQ_REL);
  for (;;) {
    constexpr uint32_t kBatch = 16;
    uint64_t done[kBatch];
    uint32_t n = 0;
    {
      kernel::ScopedMutex guard(mutex_);
      const uint64_t now = time_.now_us();
      ObjectCursor cursor;
      for (bool more = queues_.first(&cursor); more; more = queues_.next(&cursor)) {
        auto* entry = queues_.element(cursor);
        const SharedPointer<Queue>& queue = entry->value;
        Queue& q = *queue;
        kernel::ScopedMutex hold(q.mutex);
        if (q.finished) {
          if (q.user_killed && n < kBatch) done[n++] = entry->key;
          continue;
        }
        const uint8_t banned = __atomic_exchange_n(&q.ban_pending, uint8_t{0}, __ATOMIC_ACQ_REL);
        if (banned) begin_teardown_locked(q, static_cast<Xe2BanCause>(banned - 1));
        if (q.role == Xe2GroupRole::Secondary && __atomic_load_n(&q.primary->group_dead, __ATOMIC_ACQUIRE)) {
          begin_teardown_locked(q, Xe2BanCause::GroupGone);
        }
        retire_locked(q);
        check_timeout_locked(q, now);
        if (!q.dying) continue;
        const bool over = q.role == Xe2GroupRole::Secondary ? advance_secondary_teardown_locked(queue) : advance_teardown_locked(q);
        if (over) {
          if (!q.finished) release_queue_memory(q);   // (a parked secondary keeps its memory in its primary)
          q.finished = true;
          count(&Xe2SubmissionCounters::queues_released);
          if (q.user_killed && n < kBatch) done[n++] = entry->key;
        }
      }
      for (uint32_t i = 0; i < n; ++i) (void)queues_.remove(done[i]);
    }
    if (n < kBatch) break;
  }
  for (GtState& g : gts_) {
    if (ready(g) && !stopped(g)) (void)g.submission->check_timeouts();
  }
}

void IntelXe2Submission::poll() {
  for (uint32_t i = 0; i < 2; ++i) {
    const Gt gt = i == 0 ? Gt::Primary : Gt::Media;
    if (!ready(gts_[i])) continue;
    intel_uc::UcCtChannel* ct = parts_.host->guc_ct(gt);
    if (ct && ct->enabled()) (void)ct->try_receive();
  }
  process();
}

void IntelXe2Submission::engine_interrupt(EngineId id, uint16_t bits) {
  if (static_cast<uint32_t>(id) >= kEngineCount || (bits & kIrqUser) == 0) return;
  (void)__atomic_fetch_or(&gts_[index(engine(id).gt)].irq_pending, 1u, __ATOMIC_ACQ_REL);
  worker_.signal();
}

driver::FenceStatus IntelXe2Submission::wait_queue(const SharedPointer<Queue>& queue, uint64_t fence, uint64_t timeout_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    const driver::FenceStatus status = queue->timeline.wait(fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    const uint64_t elapsed = time_.now_us() - start;
    if (elapsed >= timeout_us) return driver::FenceStatus::TimedOut;
    poll();
    const driver::FenceStatus again = queue->timeline.wait(fence, 0);
    if (again != driver::FenceStatus::TimedOut) return again;
    const uint64_t left = timeout_us - elapsed;
    time_.delay_us(left < kWaitStepUs ? left : kWaitStepUs);
  }
}

driver::FenceStatus IntelXe2Submission::wait(uint64_t token, uint64_t fence, uint64_t timeout_us) {
  SharedPointer<Queue> queue = find_queue(token);
  if (!queue) [[unlikely]] return driver::FenceStatus::TimedOut;
  return wait_queue(queue, fence, timeout_us);
}

driver::FenceStatus IntelXe2Submission::wait_migration(Gt gt, uint64_t fence, uint64_t timeout_us) {
  uint64_t token = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    token = gts_[index(gt)].migration;
  }
  return wait(token, fence, timeout_us);
}

void IntelXe2Submission::kill_queue(uint64_t token) {
  {
    kernel::ScopedMutex guard(mutex_);
    SharedPointer<Queue>* found = queues_.find(token);
    if (!found || (*found)->user_killed) return;
    Queue& q = **found;
    q.user_killed = true;
    kernel::ScopedMutex hold(q.mutex);
    begin_teardown_locked(q, Xe2BanCause::Killed);
    for (GtState& g : gts_) {
      if (g.migration == token) g.migration = 0;
    }
  }
  process();
}

bool IntelXe2Submission::queue_state(uint64_t token, Xe2QueueState* out) {
  SharedPointer<Queue> queue = find_queue(token);
  if (!queue || !out) [[unlikely]] return false;
  Queue& q = *queue;
  kernel::ScopedMutex guard(q.mutex);
  retire_locked(q);
  out->pending = q.job_count;
  out->last_fence = q.timeline.last_created();
  out->completed = q.timeline.last_signalled();
  out->banned = q.dying;
  out->reset = q.reset;
  out->cause = q.cause;
  out->guc_id = q.context.guc_id();
  return true;
}

Xe2SubmitStatus IntelXe2Submission::set_policies(uint64_t token, const intel_uc::UcContextPolicies& policies, uint8_t which) {
  SharedPointer<Queue> queue = find_queue(token);
  if (!queue) [[unlikely]] return Xe2SubmitStatus::NoQueue;
  Queue& q = *queue;
  // A secondary has no GuC context of its own (10.8): the group's policies are its primary's.
  if (q.role == Xe2GroupRole::Secondary) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  kernel::ScopedMutex guard(q.mutex);
  if (q.dying) [[unlikely]] return Xe2SubmitStatus::Banned;
  if (which & intel_uc::kUcPolicyQuantum) q.context.policies.quantum_us = policies.quantum_us;
  if (which & intel_uc::kUcPolicyPreemptTimeout) q.context.policies.preempt_timeout_us = policies.preempt_timeout_us;
  if (which & intel_uc::kUcPolicyPriority) q.context.policies.priority = q.kernel ? intel_uc::UcPriority::Kernel : policies.priority;
  if (which & intel_uc::kUcPolicyPreemptToIdle) q.context.policies.preempt_to_idle = policies.preempt_to_idle;
  if (which & intel_uc::kUcPolicySlpc) q.context.policies.slpc_flags = policies.slpc_flags;
  GtState& g = gts_[index(q.desc.gt)];
  if (stopped(g) || !ready(g) || !(q.context.state() & intel_uc::kUcCtxRegistered)) return Xe2SubmitStatus::Ok;
  return from_uc(g.submission->update_policies(q.context, which));
}

Xe2SubmitStatus IntelXe2Submission::set_group_priority(uint64_t token, uint8_t priority) {
  SharedPointer<Queue> queue = find_queue(token);
  if (!queue) [[unlikely]] return Xe2SubmitStatus::NoQueue;
  Queue& q = *queue;
  if (q.role == Xe2GroupRole::None || priority > 2) [[unlikely]] return Xe2SubmitStatus::BadArgument;
  kernel::ScopedMutex guard(q.mutex);
  if (q.dying) [[unlikely]] return Xe2SubmitStatus::Banned;
  uint64_t descriptor = 0;
  if (!context_descriptor(pphwsp_ggtt(q.ggtt, q.layout), q.desc.has_vm, true, priority, &descriptor)) [[unlikely]]
    return Xe2SubmitStatus::BadArgument;
  if (q.role == Xe2GroupRole::Primary) {
    if (q.context.state() & intel_uc::kUcCtxRegistered) [[unlikely]] return Xe2SubmitStatus::BadArgument;
    q.context.descriptor = descriptor;
    q.desc.group_priority = priority;
    return Xe2SubmitStatus::Ok;
  }
  q.context.descriptor = descriptor;
  q.desc.group_priority = priority;
  Queue& p = *q.primary;
  kernel::ScopedMutex hold(p.mutex);
  GtState& g = gts_[index(q.desc.gt)];
  if (!q.in_page(p) || stopped(g) || !ready(g)) return Xe2SubmitStatus::Ok;   // written at its next submission
  q.page_generation = 0;
  return group_ready_locked(q, p);
}

ConstByteView IntelXe2Submission::golden_image(Gt gt, EngineClass engine_class) const {
  const Optional<ByteBuffer>& g = gts_[index(gt)].golden[static_cast<uint32_t>(engine_class) % 6];
  return g.has_value() ? g->view() : ConstByteView();
}

// --- IXe2GtClient

bool IntelXe2Submission::record_class(Gt gt, EngineClass engine_class, EngineId first, intel_uc::UcAds& ads) {
  Xe2WaTarget target;
  if (!parts_.host->workaround_target(gt, &target)) [[unlikely]] return false;
  Xe2RegisterList list;
  if (build_context_list(target, engine_class, list).status != ListStatus::Ok) [[unlikely]] return false;
  const Xe2GtWorkarounds wa = gt_workarounds(identity_, gt);
  const bool explicit_3d = wa.render_image_state_14019789679 && engine_class == EngineClass::Render;
  uint32_t logical = 0;
  for (uint32_t i = 0; i < 32; ++i) {
    if (logical_engine(gt, engine_class, i) == first) {
      logical = i;
      break;
    }
  }

  // 10.4 step 2: the batch (in the GGTT), and step 3's empty batch after it.
  const uint64_t dwords = uint64_t{list.size()} * 32 + (explicit_3d ? explicit_3d_state_dwords() : 0) + 64;
  const uint64_t bytes = (dwords * 4 + 4095) & ~uint64_t{4095};
  intel_uc::UcGgttAllocation batch;
  if (!batch.allocate(*parts_.ggtt, bytes, intel_uc::UcMemoryPlace::System, parts_.host->guc_ggtt_floor(gt), intel_uc::kGucGgttTop)) [[unlikely]]
    return false;
  const ArrayView<uint32_t> batch_dwords = plain_dwords(batch, 0, bytes);
  Xe2CommandWriter w(batch_dwords.first(batch_dwords.size() - 2));
  if (!emit_default_image_job(w, first, gt, list, *parts_.steering, explicit_3d, identity_.graphics_version()) || !w.ok()) [[unlikely]]
    return false;
  const uint32_t empty_dword = static_cast<uint32_t>(batch_dwords.size() - 2);
  batch_dwords[empty_dword] = kMiBatchBufferEnd;
  batch_dwords[empty_dword + 1] = kMiNoop;
  batch.cpu_wrote(batch.cpu());

  Xe2QueueDesc desc;
  desc.gt = gt;
  desc.engine_class = engine_class;
  desc.logical_mask = 1u << logical;
  SharedPointer<Queue> a, b;
  if (make_queue(desc, true, &a) != Xe2SubmitStatus::Ok || make_queue(desc, true, &b) != Xe2SubmitStatus::Ok) [[unlikely]] return false;
  uint64_t token_a = 0, token_b = 0;
  if (insert_queue(a, &token_a) != Xe2SubmitStatus::Ok) [[unlikely]] return false;
  if (insert_queue(b, &token_b) != Xe2SubmitStatus::Ok) [[unlikely]] {
    kill_queue(token_a);
    return false;
  }
  Xe2SubmitJob job;
  job.batch_ppgtt = false;
  job.batch_address = batch.ggtt();
  uint64_t fence_a = 0, fence_b = 0;
  bool ok = submit(token_a, job, &fence_a) == Xe2SubmitStatus::Ok;
  job.batch_address = batch.ggtt() + uint64_t{empty_dword} * 4;
  ok = ok && submit(token_b, job, &fence_b) == Xe2SubmitStatus::Ok;
  ok = ok && wait_queue(a, fence_a, config_.job_timeout_us) == driver::FenceStatus::Done;
  ok = ok && wait_queue(b, fence_b, config_.job_timeout_us) == driver::FenceStatus::Done;
  if (ok) {
    // 10.4 step 4: the first context was switched out and saved; its status page and image are the golden image.
    Queue& q = *a;
    kernel::ScopedMutex guard(q.mutex);
    const Xe2ContextLayout& l = q.layout;
    const uint32_t end = l.has_indirect_ring ? l.indirect_ring_offset + kContextPageBytes : l.image_offset + l.image_bytes;
    ByteView saved;
    ok = q.lrc.cpu().try_subview(l.pphwsp_offset, end - l.pphwsp_offset, &saved);
    if (ok) {
      q.lrc.device_wrote(saved);
      Optional<ByteBuffer>& keep = gts_[index(gt)].golden[static_cast<uint32_t>(engine_class) % 6];
      ByteBuffer& copy = keep.emplace(allocator_);
      ok = copy.append(saved);
      if (!ok) [[unlikely]] keep.reset();
      const ByteView slot = ads.golden_context(guc_class(engine_class));
      if (ok && !slot.empty()) {
        ok = slot.at_most(saved.size()).copy_from(ConstByteView(saved).at_most(slot.size()));
        ads.golden_written(guc_class(engine_class));
      }
      if (ok) count(&Xe2SubmissionCounters::golden_images);
    }
  }
  kill_queue(token_a);
  kill_queue(token_b);
  // The batch must outlive the jobs: both are done, or the queues were banned and their jobs failed after the disable.
  return ok;
}

bool IntelXe2Submission::record_golden_contexts(Gt gt, intel_uc::UcAds& ads) {
  if (ensure_submission(gt) != Xe2SubmitStatus::Ok) [[unlikely]] return false;
  if (!parts_.steering) [[unlikely]] return false;
  for (const EngineClass c : kClasses) {
    const EngineId first = logical_engine(gt, c, 0);
    if (first == EngineId::Count) continue;
    if (!record_class(gt, c, first, ads)) [[unlikely]] return false;
  }
  return true;
}

bool IntelXe2Submission::create_migration(Gt gt) {
  if (class_logical_mask(gt, EngineClass::Copy) == 0) return true;   // a GT without a copy engine has no migration context (9.8)
  if (ensure_submission(gt) != Xe2SubmitStatus::Ok) [[unlikely]] return false;
  const IntelXe2Migrate* migrate = parts_.migrate[index(gt)];
  if (!migrate || !migrate->ready()) [[unlikely]] return false;
  Xe2QueueDesc desc;
  desc.gt = gt;
  desc.engine_class = EngineClass::Copy;
  desc.logical_mask = 1;   // the first copy engine
  desc.has_vm = true;
  desc.root_table_entry = pte_table(migrate->vm_root(), config_.migrate_table_pat_index, false);
  SharedPointer<Queue> queue;
  if (make_queue(desc, true, &queue) != Xe2SubmitStatus::Ok) [[unlikely]] return false;
  uint64_t token = 0;
  if (insert_queue(queue, &token) != Xe2SubmitStatus::Ok) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  gts_[index(gt)].migration = token;
  return true;
}

void IntelXe2Submission::destroy_migration(Gt gt) {
  uint64_t token = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    token = gts_[index(gt)].migration;
    gts_[index(gt)].migration = 0;
  }
  if (token) kill_queue(token);
}

void IntelXe2Submission::stop_scheduling(Gt gt) {
  kernel::ScopedMutex guard(mutex_);
  __atomic_store_n(&gts_[index(gt)].stopped, true, __ATOMIC_RELEASE);
}

void IntelXe2Submission::guc_restarted(Gt gt) {
  if (ensure_submission(gt) != Xe2SubmitStatus::Ok) [[unlikely]] return;
  GtState& g = gts_[index(gt)];
  g.submission->reset_all_contexts();
  {
    kernel::ScopedMutex guard(mutex_);
    const uint64_t now = time_.now_us();
    __atomic_store_n(&g.stopped, false, __ATOMIC_RELEASE);
    // Primaries and ungrouped queues first, then the secondaries (which need their primary registered again).
    for (uint32_t pass = 0; pass < 2; ++pass) {
      const bool secondaries = pass == 1;
      ObjectCursor cursor;
      for (bool more = queues_.first(&cursor); more; more = queues_.next(&cursor)) {
        Queue& q = *queues_.element(cursor)->value;
        if (q.desc.gt != gt || (q.role == Xe2GroupRole::Secondary) != secondaries) continue;
        kernel::ScopedMutex hold(q.mutex);
        if (q.finished) continue;
        retire_locked(q);
        const uint8_t banned = __atomic_exchange_n(&q.ban_pending, uint8_t{0}, __ATOMIC_ACQ_REL);
        if (banned) begin_teardown_locked(q, static_cast<Xe2BanCause>(banned - 1));
        if (q.dying || !q.lrc.valid()) continue;   // the teardown forgets it and fails its jobs (the GuC knows nothing of it now)
        if (q.job_count == 0 && !q.needs_kick) continue;   // registered again at its next submission
        // 15.4 step 5: run the unfinished jobs again from the oldest one.
        q.reset = true;
        for (uint32_t i = 0; i < q.job_count; ++i) q.job(i).submitted_us = now;
        set_head_locked(q, q.job_count ? q.job(0).ring_start : q.next_job_start);
        if (q.role != Xe2GroupRole::Secondary && register_locked(q) != Xe2SubmitStatus::Ok) [[unlikely]] {
          begin_teardown_locked(q, Xe2BanCause::Lost);
          continue;
        }
        count(&Xe2SubmissionCounters::resubmitted, q.job_count);
        (void)kick_locked(q);   // a secondary registers its primary and its entry here
      }
    }
  }
  process();
}

void IntelXe2Submission::wedged(Gt gt) {
  GtState& g = gts_[index(gt)];
  __atomic_store_n(&g.wedged, true, __ATOMIC_RELEASE);
  if (ready(g)) g.submission->reset_all_contexts();
  {
    kernel::ScopedMutex guard(mutex_);
    __atomic_store_n(&g.stopped, true, __ATOMIC_RELEASE);
    ObjectCursor cursor;
    for (bool more = queues_.first(&cursor); more; more = queues_.next(&cursor)) {
      Queue& q = *queues_.element(cursor)->value;
      if (q.desc.gt != gt) continue;
      kernel::ScopedMutex hold(q.mutex);
      fail_jobs_locked(q);
      if (!q.dying) {
        q.dying = true;
        q.cause = Xe2BanCause::Wedged;
      }
      if (ready(g) && q.context.guc_id() != intel_uc::kUcGucIdInvalid) (void)g.submission->forget(q.context);
      if (!q.finished) release_queue_memory(q);
      q.finished = true;
    }
  }
  process();
}

bool IntelXe2Submission::on_guc_event(Gt gt, uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) {
  GtState& g = gts_[index(gt)];
  if (!ready(g)) return false;
  return g.submission->handle_event(action, data0, payload);
}

bool IntelXe2Submission::on_fast_request_failed(Gt gt, uint16_t, uint16_t action, uint16_t error, uint16_t) {
  GtState& g = gts_[index(gt)];
  if (!ready(g) || !submission_action(action)) return false;
  g.submission->fast_request_failed(action, error);
  return true;
}

// --- The listener (CT receive path: atomics and a signal only)

void IntelXe2Submission::GtListener::on_mode_done(intel_uc::UcGucContext&, bool) { owner->worker_.signal(); }
void IntelXe2Submission::GtListener::on_deregistered(intel_uc::UcGucContext&) { owner->worker_.signal(); }
void IntelXe2Submission::GtListener::on_banned(intel_uc::UcGucContext& context, intel_uc::UcBanReason reason) {
  Queue* q = static_cast<Queue*>(context.owner);
  if (q) __atomic_store_n(&q->ban_pending, static_cast<uint8_t>(static_cast<uint8_t>(from_ban(reason)) + 1), __ATOMIC_RELEASE);
  owner->worker_.signal();
}
void IntelXe2Submission::GtListener::on_unattributed_cat_error(uint32_t) {
  owner->count(&Xe2SubmissionCounters::unattributed_cat_errors);
}
void IntelXe2Submission::GtListener::on_gt_reset(intel_uc::UcGtResetReason, uint32_t, uint32_t, uint32_t) {
  owner->count(&Xe2SubmissionCounters::gt_resets_requested);
  owner->parts_.host->request_gt_reset(gt);
}
void IntelXe2Submission::GtListener::on_group_synced(intel_uc::UcGucContext&) { owner->worker_.signal(); }

}  // namespace hardware::intel_xe2
