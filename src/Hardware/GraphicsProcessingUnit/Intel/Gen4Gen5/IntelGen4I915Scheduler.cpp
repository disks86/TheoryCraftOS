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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4I915Scheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mi.hpp"

namespace hardware::intel_gen4 {

using intel_mem::I915EngineClass;
using intel_mem::IntelMemDmaFence;
namespace err = intel_mem::err;

namespace {

// The gen 4 MI_BATCH_BUFFER_START the execbuffer builds (IntelMemCommands): opcode 0x31, GTT (bits 7:6 = 2), bit 8 non-secure, one
// address dword.
constexpr uint32_t kBatchStartGtt = 0x18800080u;
constexpr uint32_t kBatchNonSecure = 1u << 8;

}  // namespace

IntelGen4I915Scheduler::IntelGen4I915Scheduler(IntelGen4Core& core, intel_mem::IntelMemI915DeviceState& device, driver::ITimeSource& time,
                                               allocators::IAllocator& allocator)
    : core_(core), device_(device), time_(time), allocator_(allocator), entries_(allocator), queues_{List<Entry*>(allocator), List<Entry*>(allocator)},
      by_token_(allocator) {
  recoveries_seen_ = core_.last_recovery().count;
  last_hang_check_us_ = time_.now_us();
}

IntelGen4I915Scheduler::~IntelGen4I915Scheduler() {
  kernel::ScopedMutex lock(mutex_);
  fail_all_locked();
}

IntelGen4I915Scheduler::Entry* IntelGen4I915Scheduler::entry_locked(uint64_t token) {
  Entry** found = by_token_.find(token);
  return found ? *found : nullptr;
}

// ---------------------------------------------------------------- the execbuffer's calls

uint32_t IntelGen4I915Scheduler::ring_space(intel_mem::IntelMemI915Context&, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                            SharedPointer<IntelMemDmaFence>* oldest) {
  kernel::ScopedMutex lock(mutex_);
  pump_locked();
  const uint64_t at = uint64_t{batch} * engines.siblings;
  if (at >= engines.engines.count()) [[unlikely]] return 0;
  const uint32_t packed = engines.engines[at];
  const uint32_t e = (packed & 0xffffu) == static_cast<uint32_t>(I915EngineClass::Video) ? 1u : 0u;
  uint32_t free_bytes = 0, outstanding = 0;
  if (core_.ring_space(engine_of(e), &free_bytes, &outstanding) != MemStatus::Ok) [[unlikely]] return 0;
  // Requests still waiting in the queue will take ring space too (and the ring holds at most 64 requests, 10.3).
  uint64_t waiting = 0;
  for (const Entry* entry : queues_[e]) waiting += entry->state != State::OnRing;
  const uint64_t held = waiting * kRequestBytes;
  uint32_t space = held >= free_bytes ? 0u : static_cast<uint32_t>(free_bytes - held);
  if (outstanding + waiting >= IntelGen4Submission::kMaxPending) space = 0;
  if (queues_[e].count() != 0) *oldest = queues_[e][0]->fence;
  return space;
}

int32_t IntelGen4I915Scheduler::create_request(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines,
                                               uint32_t batch, const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot) {
  return create_request_for(nullptr, context, engines, batch, params, slot);
}

void IntelGen4I915Scheduler::forget_sink(IIntelGen4I915ResetSink* sink) {
  kernel::ScopedMutex lock(mutex_);
  for (List<Entry*>& q : queues_) {
    for (Entry* entry : q) {
      if (entry->sink == sink) entry->sink = nullptr;
    }
  }
}

int32_t IntelGen4I915Scheduler::create_request_for(IIntelGen4I915ResetSink* sink, intel_mem::IntelMemI915Context&,
                                                   const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                                   const intel_mem::I915RequestParams&, intel_mem::I915RequestSlot* slot) {
  *slot = intel_mem::I915RequestSlot{};
  const uint64_t at = uint64_t{batch} * engines.siblings;
  if (engines.siblings == 0 || at >= engines.engines.count()) [[unlikely]] return -err::kInval;
  // Every engine class has one instance here, so a balanced slot's siblings are all the same engine: its first.
  const uint32_t packed = engines.engines[at];
  const uint16_t engine_class = static_cast<uint16_t>(packed & 0xffffu);
  const uint16_t instance = static_cast<uint16_t>(packed >> 16);
  uint32_t e = 0;
  if (engine_class == static_cast<uint16_t>(I915EngineClass::Render) && instance == 0) {
    e = 0;
  } else if (engine_class == static_cast<uint16_t>(I915EngineClass::Video) && instance == 0 && core_.features().video_ring) {
    e = 1;
  } else [[unlikely]] {
    return -err::kInval;
  }
  kernel::ScopedMutex lock(mutex_);
  if (device_.terminally_wedged() || !core_.running()) [[unlikely]] return -err::kIo;
  if (!by_token_.reserve(by_token_.count() + 1) || !queues_[e].reserve(queues_[e].count() + 1)) [[unlikely]] return -err::kNoMem;
  Entry* entry = entries_.emplace(allocator_);
  if (!entry) [[unlikely]] return -err::kNoMem;
  const uint64_t seqno = timelines_[e].create();
  entry->fence = SharedPointer<IntelMemDmaFence>::make(allocator_, allocator_, timelines_[e], seqno, engine_class);
  if (!entry->fence) [[unlikely]] {
    // The number is taken: it must still be signalled in order, so the entry stays as a skipped request.
    entry->state = State::Skipped;
  }
  entry->token = next_token_++;
  entry->seqno = seqno;
  entry->engine = e;
  entry->tag = next_tag_++;
  entry->sink = sink;
  if (next_tag_ == 0) next_tag_ = 1;   // 0 means "no tag" to the core
  (void)by_token_.put(entry->token, entry);   // reserved above
  (void)queues_[e].push_back(entry);
  if (!entry->fence) [[unlikely]] return -err::kNoMem;   // finished (failed) in order by retire; nobody else holds it
  slot->token = entry->token;
  slot->fence = entry->fence;
  return 0;
}

int32_t IntelGen4I915Scheduler::await(intel_mem::I915RequestSlot& slot, const SharedPointer<IntelMemDmaFence>& fence, bool submit_only) {
  if (!fence) [[unlikely]] return -err::kInval;
  kernel::ScopedMutex lock(mutex_);
  Entry* entry = entry_locked(slot.token);
  if (!entry || entry->state != State::Building) [[unlikely]] return -err::kInval;
  if (fence->signaled()) return 0;
  if (!entry->awaits.push_back(Await{fence, submit_only})) [[unlikely]] return -err::kNoMem;
  return 0;
}

int32_t IntelGen4I915Scheduler::emit(intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords) {
  kernel::ScopedMutex lock(mutex_);
  Entry* entry = entry_locked(slot.token);
  if (!entry || entry->state != State::Building || entry->emitted) [[unlikely]] return -err::kInval;
  // The only payload the gen 4 execbuffer builds: one MI_BATCH_BUFFER_START from the GGTT (no SOL reset before gen 7, no parser).
  if (dwords.size() != 2 || (dwords[0] & ~kBatchNonSecure) != kBatchStartGtt || (dwords[1] & 7) != 0) [[unlikely]] return -err::kInval;
  entry->user_batch = (dwords[0] & kBatchNonSecure) != 0;
  entry->batch = dwords[1];
  entry->emitted = true;
  return 0;
}

void IntelGen4I915Scheduler::queue(intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<intel_mem::I915RequestResources> resources) {
  kernel::ScopedMutex lock(mutex_);
  Entry* entry = entry_locked(slot.token);
  if (!entry || entry->state != State::Building) [[unlikely]] return;
  entry->resources = static_cast<SharedPointer<intel_mem::I915RequestResources>&&>(resources);
  entry->state = skip || !entry->emitted ? State::Skipped : State::Ready;
  pump_locked();
}

// ---------------------------------------------------------------- the engine side

bool IntelGen4I915Scheduler::may_start_locked(const Entry& entry) const {
  for (const Await& a : entry.awaits) {
    const IntelMemDmaFence& f = *a.fence;
    if (f.signaled()) continue;
    // One of this scheduler's requests: on its ring already is enough for the same engine (in-order ring), and for a submit fence.
    bool on_ring = false;
    for (uint32_t e = 0; e < kEngines; ++e) {
      if (f.kind() == IntelMemDmaFence::Kind::Request && f.timeline() == &timelines_[e] && f.seqno() <= last_on_ring_[e]) {
        on_ring = (e == entry.engine) || a.submit_only;
      }
    }
    if (!on_ring) return false;
  }
  return true;
}

void IntelGen4I915Scheduler::finish_locked(uint32_t e, Entry& entry, bool failed) {
  timelines_[e].signal(entry.seqno, failed);
  entry.resources = SharedPointer<intel_mem::I915RequestResources>();
  entry.awaits.clear();
  (void)by_token_.remove(entry.token);
  (void)entries_.erase(&entry);
}

void IntelGen4I915Scheduler::retire_locked() {
  for (uint32_t e = 0; e < kEngines; ++e) {
    List<Entry*>& q = queues_[e];
    while (q.count() != 0) {
      Entry& head = *q[0];
      bool failed = false;
      if (head.state == State::Skipped) {
        failed = true;
      } else if (head.state == State::OnRing && core_.passed(engine_of(e), head.hw_sequence)) {
        failed = core_.abandoned(engine_of(e), head.hw_sequence);
        if (failed && head.sink && head.resources && head.resources->context) {
          const IntelGen4Core::RecoveryRecord record = core_.last_recovery();
          const bool guilty = record.hung[e] && record.result[e].had_guilty && record.result[e].guilty_sequence == head.hw_sequence;
          if (guilty) head.sink->guilty(*head.resources->context);
          else head.sink->victim(*head.resources->context);
        }
      } else {
        break;   // still building, waiting or running
      }
      (void)q.remove_at(0);
      finish_locked(e, head, failed);
    }
  }
}

void IntelGen4I915Scheduler::submit_locked() {
  for (uint32_t e = 0; e < kEngines; ++e) {
    for (Entry* entry : queues_[e]) {
      if (entry->state == State::OnRing || entry->state == State::Skipped) continue;
      if (entry->state != State::Ready || !may_start_locked(*entry)) break;   // in order: the rest wait behind it
      uint32_t sequence = 0;
      const intel_mem::BatchMode mode = entry->user_batch ? intel_mem::BatchMode::User : intel_mem::BatchMode::Privileged;
      const MemStatus status = core_.submit_tagged(engine_of(e), entry->batch, mode, entry->tag, &sequence);
      if (status == MemStatus::NoSpace) break;   // the ring is full: the next pump tries again
      if (status != MemStatus::Ok) [[unlikely]] {
        entry->state = State::Skipped;   // not runnable (a bad address, the core stopped): failed in its turn
        continue;
      }
      entry->state = State::OnRing;
      entry->hw_sequence = sequence;
      entry->awaits.clear();
      last_on_ring_[e] = entry->seqno;
    }
  }
}

void IntelGen4I915Scheduler::notice_recovery_locked() {
  const IntelGen4Core::RecoveryRecord record = core_.last_recovery();
  if (record.count == recoveries_seen_) return;
  recoveries_seen_ = record.count;
  device_.count_reset();
  if (record.status != MemStatus::Ok) [[unlikely]] {
    device_.set_terminally_wedged(true);
    fail_all_locked();
  }
}

void IntelGen4I915Scheduler::fail_all_locked() {
  for (uint32_t e = 0; e < kEngines; ++e) {
    List<Entry*>& q = queues_[e];
    while (q.count() != 0) {
      Entry& head = *q[0];
      (void)q.remove_at(0);
      finish_locked(e, head, true);
    }
  }
}

void IntelGen4I915Scheduler::pump_locked() {
  core_.pump();
  bool on_rings = false;
  for (uint32_t e = 0; e < kEngines; ++e) {
    for (const Entry* entry : queues_[e]) on_rings |= entry->state == State::OnRing;
  }
  const uint64_t now = time_.now_us();
  if (!on_rings) {
    last_hang_check_us_ = now;   // 10.6 measures stalls of outstanding work only
  } else if (now - last_hang_check_us_ >= kHangCheckUs) {
    last_hang_check_us_ = now;
    bool recovered = false;
    (void)core_.check_hang(&recovered);   // a failed recovery is seen in the record below
  }
  notice_recovery_locked();
  retire_locked();
  if (device_.terminally_wedged()) [[unlikely]] {
    fail_all_locked();
    return;
  }
  submit_locked();
  retire_locked();
}

void IntelGen4I915Scheduler::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  fail_all_locked();
}

void IntelGen4I915Scheduler::pump() {
  kernel::ScopedMutex lock(mutex_);
  pump_locked();
}

uint32_t IntelGen4I915Scheduler::pending(Engine engine) {
  kernel::ScopedMutex lock(mutex_);
  return static_cast<uint32_t>(queues_[index(engine)].count());
}

uint32_t IntelGen4I915Scheduler::on_ring(Engine engine) {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Entry* entry : queues_[index(engine)]) n += entry->state == State::OnRing;
  return n;
}

// ---------------------------------------------------------------- waiting

intel_mem::IIntelMemFenceWaiter::Result IntelGen4I915Waiter::wait(const IntelMemDmaFence& fence, uint64_t timeout_ns) {
  const uint64_t start = time_.now_us();
  const bool forever = timeout_ns == kForeverNs;
  const uint64_t limit_us = forever ? 0 : timeout_ns / 1000u + (timeout_ns % 1000u != 0);
  for (;;) {
    if (fence.signaled()) return Result::Signaled;
    scheduler_.pump();
    if (fence.signaled()) return Result::Signaled;
    if (!forever && time_.now_us() - start >= limit_us) return Result::TimedOut;
    time_.delay_us(kStepUs);
  }
}

}  // namespace hardware::intel_gen4
