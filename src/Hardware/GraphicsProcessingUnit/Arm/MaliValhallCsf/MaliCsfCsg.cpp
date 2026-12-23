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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCsg.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMcu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

namespace ci = reg::csg_input;
namespace co = reg::csg_output;
namespace cr = reg::csg_req;
namespace si = reg::cs_input;
namespace so = reg::cs_output;
namespace sr = reg::cs_req;
namespace gi = reg::glb_input;
namespace go = reg::glb_output;
namespace gr = reg::glb_req;
namespace rp = reg::ring_page;

const char* csg_state_name(CsgState state) {
  switch (state) {
    case CsgState::Free: return "free";
    case CsgState::Bound: return "bound";
    case CsgState::Active: return "active";
    case CsgState::Suspended: return "suspended";
    case CsgState::Terminated: return "terminated";
    case CsgState::Unknown: return "unknown";
  }
  return "invalid";
}

namespace {
constexpr uint32_t kCsgEvents = cr::kSyncUpdate | cr::kIdle | cr::kProgressTimerEvent;
constexpr uint32_t kCsEvents = sr::kFatal | sr::kFault | sr::kProtmPending | sr::kTilerOom;   // 0xCC000000 (10.7)
static_assert(kCsEvents == 0xCC000000u);
constexpr uint32_t kGlbEvents = 0x07F00000u;
constexpr uint32_t kPointerPageBytes = 0x2000;
constexpr uint32_t kMinRingBytes = 64;

constexpr bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }
constexpr uint32_t endpoint_word(const GroupBinding& g) {
  return (g.max_compute & 0xFF) | (g.max_fragment & 0xFF) << 8 | (g.max_tiler & 0xF) << 16 | (g.priority & 0xF) << 28;
}
}  // namespace

void MaliCsfCsgSlots::reset_all() {
  for (Slot& s : slots_) s = Slot{};
}

Status MaliCsfCsgSlots::ring(uint32_t doorbell) {
  if (doorbell >= doorbells_) [[unlikely]] return Status::InvalidArgument;
  gpu_.write32(reg::kDoorbellBase + reg::kDoorbellStride * doorbell, 1);
  return Status::Ok;
}

void MaliCsfCsgSlots::ring_global_doorbell(uint32_t slots) {
  request_toggle(window_, layout_.glb_input + gi::kDoorbellReq, layout_.glb_output + go::kDoorbellAck, slots);
  (void)ring(0);   // (doorbell 0 exists whenever the MCU booted: MaliCsfMcu checked the count)
}

// --- Binding (10.4, 10.5).

bool MaliCsfCsgSlots::valid_binding(uint32_t slot, const GroupBinding& group, ArrayView<const QueueBinding> queues) const {
  if (slot >= slot_count()) return false;
  if (group.priority > 15 || group.as == 0 || group.as > 15 || group.max_compute > 0xFF || group.max_fragment > 0xFF || group.max_tiler > 0xF)
    return false;
  if (queues.empty() || queues.size() > stream_count()) return false;
  uint32_t seen = 0;
  for (const QueueBinding& q : queues) {
    if (q.cs >= stream_count() || (seen >> q.cs) & 1) return false;
    seen |= 1u << q.cs;
    if (!power_of_two(q.ringbuf_size) || q.ringbuf_size < kMinRingBytes || q.priority > 15) return false;
    if (q.pointers_va == 0 || (q.pointers_va & 0xFFF) != 0 || q.pointers_va > 0xFFFFFFFFull - kPointerPageBytes) return false;
    if (!q.pointers || q.pointers->length() < kPointerPageBytes) return false;
    // 10.4 step 1: insert must not be below the firmware's extract.
    if (q.pointers->read64(rp::kInsert) < q.pointers->read64(rp::kExtract)) return false;
  }
  return true;
}

Status MaliCsfCsgSlots::bind(uint32_t slot, const GroupBinding& group, ArrayView<const QueueBinding> queues, uint32_t* queues_with_work) {
  *queues_with_work = 0;
  if (!valid_binding(slot, group, queues)) [[unlikely]] return Status::InvalidArgument;
  Slot& s = slots_[slot];
  if (s.state != CsgState::Free) [[unlikely]] return Status::Busy;
  s = Slot{};
  const uint32_t doorbell = queue_doorbell(slot);
  for (const QueueBinding& q : queues) {
    driver::IRegisterSpace& p = *q.pointers;
    // 10.4 step 1: the host's copy of the extract point.
    const uint64_t extract = p.read64(rp::kExtract);
    p.write64(rp::kHostExtract, extract);
    // Steps 2..4.
    window_.write64_split(cs_input(slot, q.cs, si::kRingbufBase), q.ringbuf_base);
    window_.write32(cs_input(slot, q.cs, si::kRingbufSize), q.ringbuf_size);
    window_.write64_split(cs_input(slot, q.cs, si::kRingbufInput), q.pointers_va);
    window_.write64_split(cs_input(slot, q.cs, si::kRingbufOutput), q.pointers_va + rp::kExtract);
    window_.write32(cs_input(slot, q.cs, si::kConfig), (q.priority & 0xF) | (doorbell & 0xFF) << 8);
    window_.write32(cs_input(slot, q.cs, si::kAckIrqMask), 0xFFFFFFFFu);
    // Step 5.
    request_config(window_, cs_input(slot, q.cs, si::kReq), sr::kIdleSyncWait | sr::kIdleEmpty | sr::kStateMask,
                   sr::kIdleSyncWait | sr::kIdleEmpty | kCsStart);
    // Step 6.
    if (p.read64(rp::kInsert) != extract) *queues_with_work |= 1u << q.cs;
    s.pointers[q.cs] = q.pointers;
    s.queues |= 1u << q.cs;
  }
  // 10.5 steps 3..6.
  window_.write64_split(csg_input(slot, ci::kAllowCompute), group.allow_compute);
  window_.write64_split(csg_input(slot, ci::kAllowFragment), group.allow_fragment);
  window_.write32(csg_input(slot, ci::kAllowOther), group.allow_other);
  if (layout_.endpoint_req2()) window_.write64_split(csg_input(slot, ci::kEndpointReq2), endpoint_word(group));
  else window_.write32(csg_input(slot, ci::kEndpointReq), endpoint_word(group));
  window_.write32(csg_input(slot, ci::kConfig), group.as & 0xF);
  window_.write64_split(csg_input(slot, ci::kSuspendBuf), group.suspend_buf);
  window_.write64_split(csg_input(slot, ci::kProtmSuspendBuf), group.protm_suspend_buf);
  window_.write32(csg_input(slot, ci::kAckIrqMask), 0xFFFFFFFFu);
  request_toggle(window_, csg_input(slot, ci::kDoorbellReq), csg_output(slot, co::kDoorbellAck), s.queues);
  s.priority = group.priority;
  s.state = CsgState::Bound;
  return Status::Ok;
}

Status MaliCsfCsgSlots::unbind(uint32_t slot) {
  if (slot >= kMaxResidentSlots) [[unlikely]] return Status::InvalidArgument;
  if (slots_[slot].state == CsgState::Active) [[unlikely]] return Status::Busy;
  slots_[slot] = Slot{};
  return Status::Ok;
}

Status MaliCsfCsgSlots::set_priority(uint32_t slot, uint32_t priority) {
  if (slot >= slot_count() || priority > 15 || slots_[slot].state == CsgState::Free) [[unlikely]] return Status::InvalidArgument;
  const uint32_t offset = csg_input(slot, layout_.endpoint_req2() ? ci::kEndpointReq2 : ci::kEndpointReq);
  window_.write32(offset, (window_.read32(offset) & 0x0FFFFFFFu) | priority << 28);
  return Status::Ok;
}

Status MaliCsfCsgSlots::kick(uint32_t slot) {
  if (slot >= slot_count() || slots_[slot].state != CsgState::Active) [[unlikely]] return Status::InvalidArgument;
  return ring(queue_doorbell(slot));
}

// --- Batches (10.5).

void MaliCsfCsgSlots::stop_queues(uint32_t slot) {
  for (uint32_t queues = slots_[slot].queues; queues != 0; queues &= queues - 1) {
    const uint32_t cs = static_cast<uint32_t>(__builtin_ctz(queues));
    request_config(window_, cs_input(slot, cs, si::kReq), sr::kStateMask, kCsStop);
  }
}

CsStatus MaliCsfCsgSlots::read_cs_status(uint32_t slot, uint32_t cs) {
  CsStatus st;
  if (slot >= layout_.group_num || cs >= layout_.groups[slot].stream_num) [[unlikely]] return st;
  st.cmd_ptr = window_.read64_split(cs_output(slot, cs, so::kStatusCmdPtr));
  st.wait = window_.read32(cs_output(slot, cs, so::kStatusWait));
  st.req_resource = window_.read32(cs_output(slot, cs, so::kStatusReqResource));
  st.wait_sync_ptr = window_.read64_split(cs_output(slot, cs, so::kStatusWaitSyncPtr));
  const uint64_t high = st.sync64() ? window_.read32(cs_output(slot, cs, so::kStatusWaitSyncValueHi)) : 0;
  st.wait_sync_value = window_.read32(cs_output(slot, cs, so::kStatusWaitSyncValue)) | high << 32;
  st.scoreboards = window_.read32(cs_output(slot, cs, so::kStatusScoreboards)) & 0xFFFF;
  st.blocked_reason = window_.read32(cs_output(slot, cs, so::kStatusBlockedReason)) & 0xF;
  return st;
}

MaliCsfCsgSlots::HeapCounters MaliCsfCsgSlots::read_heap_counters(uint32_t slot, uint32_t cs) {
  HeapCounters c;
  if (slot >= layout_.group_num || cs >= layout_.groups[slot].stream_num) [[unlikely]] return c;
  c.vt_start = window_.read32(cs_output(slot, cs, so::kHeapVtStart));
  c.vt_end = window_.read32(cs_output(slot, cs, so::kHeapVtEnd));
  c.frag_end = window_.read32(cs_output(slot, cs, so::kHeapFragEnd));
  c.heap_address = window_.read64_split(cs_output(slot, cs, so::kHeapAddress));
  return c;
}

uint64_t MaliCsfCsgSlots::firmware_extract(uint32_t slot, uint32_t cs) {
  if (slot >= kMaxResidentSlots || cs >= kMaxCsSlots || !slots_[slot].pointers[cs]) [[unlikely]] return 0;
  return slots_[slot].pointers[cs]->read64(rp::kExtract);
}

void MaliCsfCsgSlots::read_waits(uint32_t slot) {
  Slot& s = slots_[slot];
  for (uint32_t queues = s.queues; queues != 0; queues &= queues - 1) {
    const uint32_t cs = static_cast<uint32_t>(__builtin_ctz(queues));
    const CsStatus st = read_cs_status(slot, cs);
    driver::IRegisterSpace& p = *s.pointers[cs];
    const bool empty = p.read64(rp::kInsert) == p.read64(rp::kExtract);
    CsWait& w = s.waits[cs];
    w.known = true;
    w.idle = st.blocked_reason == static_cast<uint32_t>(CsBlockedReason::Unblocked) && empty && st.scoreboards == 0;
    w.sync_wait = st.blocked_reason == static_cast<uint32_t>(CsBlockedReason::SyncWait);
    w.sync64 = st.sync64();
    w.condition = st.condition();
    w.sync_ptr = w.sync_wait ? st.wait_sync_ptr : 0;
    w.reference = w.sync_wait ? st.wait_sync_value : 0;
  }
}

void MaliCsfCsgSlots::after_ack(uint32_t slot, uint32_t mask, CsgBatchResult* result) {
  Slot& s = slots_[slot];
  if (mask & cr::kEndpointConfig) {
    const uint32_t word = window_.read32(csg_input(slot, layout_.endpoint_req2() ? ci::kEndpointReq2 : ci::kEndpointReq));
    s.priority = word >> 28;
  }
  if (mask & cr::kStateMask) {
    const uint32_t value = window_.read32(csg_output(slot, co::kAck)) & cr::kStateMask;
    CsgState next = CsgState::Unknown;
    if (value == kCsgStart || value == kCsgResume) next = CsgState::Active;
    else if (value == kCsgSuspend) next = CsgState::Suspended;
    else if (value == kCsgTerminate) next = CsgState::Terminated;
    if (s.state == CsgState::Active && (next == CsgState::Suspended || next == CsgState::Terminated)) stop_queues(slot);
    if (next == CsgState::Unknown) [[unlikely]] result->unknown_state |= 1u << slot;
    if (next == CsgState::Active) s.idle = false;
    s.state = next;
    if (next == CsgState::Suspended) read_waits(slot);
  }
  if (mask & cr::kStatusUpdate) {
    read_waits(slot);
    s.idle = (window_.read32(csg_output(slot, co::kStatusState)) & 1) != 0;
  }
}

Status MaliCsfCsgSlots::run(const CsgBatch& batch, CsgBatchResult* result) {
  *result = CsgBatchResult{};
  const uint32_t slots = batch.slots();
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    if (slot >= slot_count() || slots_[slot].state == CsgState::Free) [[unlikely]] return Status::InvalidArgument;
  }
  if (slots == 0) return Status::Ok;
  uint32_t masks[kMaxResidentSlots] = {};
  // Step 1.
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    const uint32_t toggles = batch.toggles(slot);
    const uint32_t mask = toggles | (batch.has_state(slot) ? cr::kStateMask : 0u);
    const uint32_t ack = window_.read32(csg_output(slot, co::kAck));
    const uint32_t value = (batch.has_state(slot) ? batch.state(slot) : 0u) | ((ack ^ toggles) & toggles);
    request_config(window_, csg_input(slot, ci::kReq), mask, value);
    masks[slot] = mask;
  }
  // Step 2.
  ring_global_doorbell(slots);
  // Step 3: one 100 ms budget for the batch.
  const uint64_t start = time_.now_us();
  bool dead = false;
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    const uint64_t elapsed = time_.now_us() - start;
    const uint64_t remaining = elapsed >= kAckTimeoutUs ? 0 : kAckTimeoutUs - elapsed;
    const Status s = wait_ack(window_, csg_input(slot, ci::kReq), csg_output(slot, co::kAck), masks[slot], time_, remaining, hook_);
    if (s == Status::Ok) {
      result->acked |= 1u << slot;
      after_ack(slot, masks[slot], result);
      continue;
    }
    // Step 4: the caller decides.
    result->timed_out |= 1u << slot;
    dead |= s == Status::NotResponding;
  }
  if (dead) [[unlikely]] return Status::NotResponding;
  return result->timed_out ? Status::Timeout : Status::Ok;
}

Status MaliCsfCsgSlots::suspend(uint32_t slots, FlushStep flush, SuspendResult* result) {
  *result = SuspendResult{};
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    if (slot >= slot_count() || slots_[slot].state != CsgState::Active) [[unlikely]] return Status::InvalidArgument;
  }
  if (slots == 0) return Status::Ok;
  CsgBatch batch;
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) batch.request_state(static_cast<uint32_t>(__builtin_ctz(rest)), kCsgSuspend);
  CsgBatchResult r;
  Status status = run(batch, &r);
  result->timed_out = r.timed_out;
  if (r.timed_out) {
    // Terminate the ones that did not suspend; the ones that answer neither are taken as terminated.
    CsgBatch kill;
    for (uint32_t rest = r.timed_out; rest != 0; rest &= rest - 1) kill.request_state(static_cast<uint32_t>(__builtin_ctz(rest)), kCsgTerminate);
    CsgBatchResult k;
    (void)run(kill, &k);
    result->lost = k.timed_out;
    for (uint32_t rest = k.timed_out; rest != 0; rest &= rest - 1) {
      const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
      if (slots_[slot].state == CsgState::Active) stop_queues(slot);
      slots_[slot].state = CsgState::Terminated;
    }
  }
  for (uint32_t slot = 0; slot < kMaxResidentSlots; ++slot) {
    if (((slots >> slot) & 1) == 0) continue;
    if (slots_[slot].state == CsgState::Suspended) result->suspended |= 1u << slot;
    else result->terminated |= 1u << slot;   // (Terminated, or Unknown: neither can resume)
  }
  if (result->suspended && flush.routine) {
    const Status f = flush.routine(flush.context);
    if (f != Status::Ok) [[unlikely]] {
      // The suspend buffers may not have reached memory: those groups cannot resume.
      result->flush_failed = true;
      for (uint32_t rest = result->suspended; rest != 0; rest &= rest - 1) slots_[__builtin_ctz(rest)].state = CsgState::Terminated;
      result->terminated |= result->suspended;
      result->suspended = 0;
      if (status == Status::Ok) status = f;
    }
  }
  return status;
}

Status MaliCsfCsgSlots::terminate(uint32_t slots, uint32_t* lost) {
  *lost = 0;
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    if (slot >= slot_count() || slots_[slot].state == CsgState::Free) [[unlikely]] return Status::InvalidArgument;
  }
  CsgBatch batch;
  for (uint32_t rest = slots; rest != 0; rest &= rest - 1) batch.request_state(static_cast<uint32_t>(__builtin_ctz(rest)), kCsgTerminate);
  CsgBatchResult r;
  const Status status = run(batch, &r);
  *lost = r.timed_out;
  for (uint32_t rest = r.timed_out; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    if (slots_[slot].state == CsgState::Active) stop_queues(slot);
    slots_[slot].state = CsgState::Terminated;
  }
  return status;
}

// --- Events (10.7).

void MaliCsfCsgSlots::handle_group(uint32_t slot, IMaliCsfEventSink& sink) {
  const bool report = slot < slot_count() && slots_[slot].state != CsgState::Free;
  const uint32_t req = window_.read32(csg_input(slot, ci::kReq)), ack = window_.read32(csg_output(slot, co::kAck));
  const uint32_t irq_req = window_.read32(csg_output(slot, co::kCsIrqReq)), irq_ack = window_.read32(csg_input(slot, ci::kCsIrqAck));
  if (req == ack && irq_req == irq_ack) return;
  // Steps 2, 3.
  window_.write32(csg_input(slot, ci::kCsIrqAck), irq_req);
  const uint32_t events = (req ^ ack) & kCsgEvents;
  if (events) acknowledge(window_, csg_input(slot, ci::kReq), csg_output(slot, co::kAck), events);
  if (!report && (events || irq_req != irq_ack)) ++spurious_;
  // Step 4.
  if (report && (events & cr::kIdle)) {
    slots_[slot].idle = true;
    sink.group_idle(slot);
  }
  if (report && (events & cr::kProgressTimerEvent)) sink.progress_timeout(slot, window_.read32(csg_output(slot, co::kResourceDep)));
  // Step 5.
  const uint32_t streams = layout_.groups[slot].stream_num;
  const uint32_t stream_mask = streams >= 32 ? 0xFFFFFFFFu : (1u << streams) - 1;
  uint32_t doorbell_cs = 0;
  for (uint32_t changed = (irq_req ^ irq_ack) & stream_mask; changed != 0; changed &= changed - 1) {
    const uint32_t cs = static_cast<uint32_t>(__builtin_ctz(changed));
    const uint32_t cs_events = pending_bits(window_, cs_input(slot, cs, si::kReq), cs_output(slot, cs, so::kAck), kCsEvents);
    const bool mine = report && ((slots_[slot].queues >> cs) & 1);
    if (!mine && cs_events) ++spurious_;
    if (mine && (cs_events & sr::kFatal)) {
      CsException fatal;
      fatal.word = window_.read32(cs_output(slot, cs, so::kFatal));
      fatal.info = window_.read64_split(cs_output(slot, cs, so::kFatalInfo));
      sink.queue_fatal(slot, cs, fatal);
    }
    if (mine && (cs_events & sr::kFault)) {
      CsException fault;
      fault.word = window_.read32(cs_output(slot, cs, so::kFault));
      fault.info = window_.read64_split(cs_output(slot, cs, so::kFaultInfo));
      sink.queue_fault(slot, cs, fault);
    }
    if (mine && (cs_events & sr::kTilerOom)) sink.tiler_oom(slot, cs);
    if (mine && (cs_events & sr::kProtmPending)) sink.protm_pending(slot, cs);
    if (cs_events & (sr::kFatal | sr::kFault))
      acknowledge(window_, cs_input(slot, cs, si::kReq), cs_output(slot, cs, so::kAck), cs_events & (sr::kFatal | sr::kFault));
    if (cs_events & (sr::kFault | sr::kTilerOom)) doorbell_cs |= 1u << cs;
  }
  // Step 6.
  if (report && (events & cr::kSyncUpdate)) sink.sync_update(slot);
  // Step 7.
  if (doorbell_cs) request_toggle(window_, csg_input(slot, ci::kDoorbellReq), csg_output(slot, co::kDoorbellAck), doorbell_cs);
  ring_global_doorbell(1u << slot);
}

void MaliCsfCsgSlots::handle_job_irq(uint32_t status, IMaliCsfEventSink& sink) {
  if (status & kJobIrqGlobal) {
    const uint32_t glb = pending_bits(window_, layout_.glb_input + gi::kReq, layout_.glb_output + go::kAck, kGlbEvents);
    if (glb & gr::kIdle) {
      acknowledge(window_, layout_.glb_input + gi::kReq, layout_.glb_output + go::kAck, gr::kIdle);
      sink.global_idle();
    }
  }
  for (uint32_t groups = status & ~kJobIrqGlobal; groups != 0; groups &= groups - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(groups));
    if (slot >= layout_.group_num) [[unlikely]] {
      ++spurious_;   // (no such CSG: nothing to read)
      continue;
    }
    handle_group(slot, sink);
  }
}

Status MaliCsfCsgSlots::answer_tiler_oom(uint32_t slot, uint32_t cs, uint64_t chunk) {
  if (slot >= slot_count() || slots_[slot].state != CsgState::Active || cs >= kMaxCsSlots || ((slots_[slot].queues >> cs) & 1) == 0) [[unlikely]]
    return Status::InvalidArgument;
  if (pending_bits(window_, cs_input(slot, cs, si::kReq), cs_output(slot, cs, so::kAck), sr::kTilerOom) == 0) [[unlikely]] return Status::NotFound;
  window_.write64_split(cs_input(slot, cs, si::kHeapStart), chunk);
  window_.write64_split(cs_input(slot, cs, si::kHeapEnd), chunk);
  acknowledge(window_, cs_input(slot, cs, si::kReq), cs_output(slot, cs, so::kAck), sr::kTilerOom);
  request_toggle(window_, csg_input(slot, ci::kDoorbellReq), csg_output(slot, co::kDoorbellAck), 1u << cs);
  ring_global_doorbell(1u << slot);
  return Status::Ok;
}

}  // namespace hardware::mali_csf
