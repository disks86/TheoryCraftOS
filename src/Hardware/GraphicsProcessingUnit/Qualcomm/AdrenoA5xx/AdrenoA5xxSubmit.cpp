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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

namespace {
constexpr adreno_cs::Generation kGen = adreno_cs::Generation::A5xx;

bool callable(uint64_t address, uint32_t dwords) { return dwords != 0 && dwords <= adreno_cs::kMaxIbDwords && (address & 3) == 0; }
}  // namespace

const char* submit_status_name(SubmitStatus status) {
  switch (status) {
    case SubmitStatus::Ok: return "ok";
    case SubmitStatus::BadRing: return "no such ring";
    case SubmitStatus::BadArgument: return "bad command buffer";
    case SubmitStatus::Full: return "ring full";
    case SubmitStatus::OutOfMemory: return "out of memory";
    case SubmitStatus::Hung: return "ring did not take the submit";
    case SubmitStatus::NotIdle: return "GPU did not go idle";
    case SubmitStatus::NotRunning: return "GPU not running";
  }
  return "unknown";
}

const char* preempt_state_name(PreemptState state) {
  switch (state) {
    case PreemptState::None: return "none";
    case PreemptState::Start: return "start";
    case PreemptState::Triggered: return "triggered";
    case PreemptState::Pending: return "pending";
    case PreemptState::Abort: return "abort";
    case PreemptState::Faulted: return "faulted";
  }
  return "unknown";
}

bool emit_a5xx_submit(adreno_cs::StreamWriter& out, const A5xxSubmitStream& p) {
  if (!out.ok()) [[unlikely]] return false;
  for (const adreno_cs::SubmitCmd& cmd : p.commands) {
    if (!callable(cmd.address, cmd.dwords)) [[unlikely]] {
      out.reject(adreno_cs::WriterError::BadArgument);
      return false;
    }
  }
  out.packet(op::kCpPreemptEnableGlobal, {2});
  out.packet(op::kCpSetProtectedMode, {0});
  out.write_register64(reg::kCpContextSwitchSaveAddrLo, p.record);
  out.packet(op::kCpSetProtectedMode, {1});
  out.packet(op::kCpPreemptEnableLocal, {0});
  out.packet(op::kCpYieldEnable, {2});
  const bool where_am_i = p.where_am_i && p.rptr_shadow != 0;
  const uint32_t shadow_lo = static_cast<uint32_t>(p.rptr_shadow), shadow_hi = static_cast<uint32_t>(p.rptr_shadow >> 32);
  uint32_t emitted = 0;
  for (const adreno_cs::SubmitCmd& cmd : p.commands) {
    if (adreno_cs::cmd_is_called(cmd.type, p.same_context)) {
      out.packet(op::kCpIndirectBufferPfe, {static_cast<uint32_t>(cmd.address), static_cast<uint32_t>(cmd.address >> 32), cmd.dwords});
      ++emitted;
    }
    // After each entry, called or not: a count that is a multiple of 32 (0 included) refreshes the read-pointer shadow.
    if (where_am_i && emitted % kWhereAmIEvery == 0) out.packet(op::kCpWhereAmI, {shadow_lo, shadow_hi});
  }
  out.packet(op::kCpSetRenderMode, {0, 0, 0, 0, 0});
  out.packet(op::kCpYieldEnable, {1});
  out.write_register(reg::kCpScratchReg + 2, p.seqno);
  out.packet(op::kCpEventWrite, {event::kCacheFlushTs | kCacheFlushTsIrq, static_cast<uint32_t>(p.fence_address),
                                 static_cast<uint32_t>(p.fence_address >> 32), p.seqno});
  out.packet(op::kCpContextSwitchYield, {0, 0, 1, 1});
  return out.ok();
}

void AdrenoA5xxScheduler::set_state(PreemptState state) {
  state_ = state;
  // A switch is in flight in every state but NONE and ABORT: CP_RB_WPTR is then left to the switch (section 10).
  cp_.set_switch_in_flight(state != PreemptState::None && state != PreemptState::Abort);
}

void AdrenoA5xxScheduler::reset_after_init() {
  set_state(PreemptState::None);
  next_ring_ = 0;
  watchdog_deadline_us_ = 0;
  cp_.set_current_ring(0);
  for (uint32_t& context : last_context_) context = 0;
  schedule_.forget_contexts();
}

bool AdrenoA5xxScheduler::keep_commands(uint32_t ring, ArrayView<const A5xxCommand> commands) {
  List<adreno_cs::SubmitCmd>& kept = commands_[ring];
  const uint64_t before = kept.count();
  if (commands.size() > ~uint64_t{0} - before || !kept.reserve(before + commands.size())) [[unlikely]] return false;
  for (const A5xxCommand& c : commands) {
    adreno_cs::SubmitCmd cmd;
    cmd.address = c.address;
    cmd.dwords = c.dwords;
    cmd.type = c.type;
    if (!kept.push_back(cmd)) [[unlikely]] {   // (not reached: the room was reserved)
      drop_newest_commands(ring, static_cast<uint32_t>(kept.count() - before));
      return false;
    }
  }
  return true;
}

void AdrenoA5xxScheduler::drop_newest_commands(uint32_t ring, uint32_t count) {
  List<adreno_cs::SubmitCmd>& kept = commands_[ring];
  for (uint32_t i = 0; i < count && kept.count() != 0; ++i) (void)kept.remove_at(kept.count() - 1);
}

bool AdrenoA5xxScheduler::build_stream(uint32_t ring, uint32_t seqno, bool same_context, ArrayView<const adreno_cs::SubmitCmd> commands,
                                       List<uint32_t>& words) {
  adreno_cs::StreamWriter out(kGen, words);
  A5xxSubmitStream p;
  p.record = rings_.record_address(ring);
  p.fence_address = rings_.memptrs(ring).address_of(adreno_cs::kMemptrsFence);
  p.rptr_shadow = rings_.shadow_address(ring);
  p.where_am_i = where_am_i_;
  p.seqno = seqno;
  p.same_context = same_context;
  p.commands = commands;
  return emit_a5xx_submit(out, p);
}

SubmitStatus AdrenoA5xxScheduler::submit(const A5xxSubmission& submission, uint64_t* fence) {
  const uint32_t ring = submission.ring;
  if (ring >= rings_.count()) [[unlikely]] return SubmitStatus::BadRing;
  if (submission.commands.empty() || submission.commands.size() > 0xFFFFFFFFu) [[unlikely]] return SubmitStatus::BadArgument;
  for (const A5xxCommand& c : submission.commands) {
    if (!callable(c.address, c.dwords)) [[unlikely]] return SubmitStatus::BadArgument;
    if (submission.copy_into_ring && c.contents.size() != c.dwords) [[unlikely]] return SubmitStatus::BadArgument;
  }
  if (submission.copy_into_ring) return submit_copied(submission, fence);
  if (schedule_.inflight(ring) >= kMaxInflight) return SubmitStatus::Full;

  // Everything that can fail for want of memory happens before the seqno is taken, so a refused submit leaves no trace.
  const uint32_t seqno = schedule_.last_issued(ring) + 1;
  const bool same_context = submission.context != 0 && last_context_[ring] == submission.context;
  const uint32_t count = static_cast<uint32_t>(submission.commands.size());
  if (!keep_commands(ring, submission.commands)) [[unlikely]] return SubmitStatus::OutOfMemory;
  List<uint32_t> words(allocator_);
  const ArrayView<const adreno_cs::SubmitCmd> kept = commands_[ring].view();
  if (!build_stream(ring, seqno, same_context, kept.last(count), words)) [[unlikely]] {
    drop_newest_commands(ring, count);
    return SubmitStatus::OutOfMemory;
  }
  const uint64_t number = timelines_[ring].create();
  uint32_t admitted = 0;
  if (schedule_.admit(ring, number, &admitted) != adreno_cs::AdrenoCsRingSchedule::Admit::Ok || admitted != seqno) [[unlikely]] {
    // Not reachable while the device serializes (inflight was checked above); the number is given up as failed so nobody waits for it.
    timelines_[ring].signal(number, true);
    drop_newest_commands(ring, count);
    return SubmitStatus::Full;
  }
  Slot& s = slot(ring, seqno);
  s.fence = number;
  s.commands = count;
  s.failed = false;
  last_context_[ring] = submission.context;
  *fence = number;
  if (cp_.write(ring, words.view()) != CpStatus::Ok) [[unlikely]] return SubmitStatus::Hung;
  uint32_t wptr = 0;
  (void)cp_.flush(ring, false, &wptr);   // never CP_WHERE_AM_I right after the yield the stream ends with; flush() cannot fail here
  trigger_preemption();
  return SubmitStatus::Ok;
}

SubmitStatus AdrenoA5xxScheduler::submit_copied(const A5xxSubmission& submission, uint64_t* fence) {
  const uint32_t ring = submission.ring;
  // Synchronous: only on the ring the CP is running, with no switch in flight.
  if (ring != cp_.current_ring() || state_ != PreemptState::None) [[unlikely]] return SubmitStatus::BadArgument;
  if (schedule_.inflight(ring) >= kMaxInflight) return SubmitStatus::Full;
  const uint32_t seqno = schedule_.last_issued(ring) + 1;
  const bool same_context = submission.context != 0 && last_context_[ring] == submission.context;
  const uint32_t count = static_cast<uint32_t>(submission.commands.size());
  if (!keep_commands(ring, submission.commands)) [[unlikely]] return SubmitStatus::OutOfMemory;
  List<uint32_t> words(allocator_);
  for (const A5xxCommand& c : submission.commands) {
    if (!adreno_cs::cmd_is_called(c.type, same_context)) continue;
    if (!words.append(c.contents)) [[unlikely]] {
      drop_newest_commands(ring, count);
      return SubmitStatus::OutOfMemory;
    }
  }
  const uint64_t number = timelines_[ring].create();
  uint32_t admitted = 0;
  if (schedule_.admit(ring, number, &admitted) != adreno_cs::AdrenoCsRingSchedule::Admit::Ok || admitted != seqno) [[unlikely]] {
    timelines_[ring].signal(number, true);
    drop_newest_commands(ring, count);
    return SubmitStatus::Full;
  }
  Slot& s = slot(ring, seqno);
  s.fence = number;
  s.commands = count;
  s.failed = false;
  last_context_[ring] = submission.context;
  *fence = number;
  if (cp_.write(ring, words.view()) != CpStatus::Ok) [[unlikely]] return SubmitStatus::Hung;
  (void)cp_.flush(ring, true);   // a synchronous flush: CP_WHERE_AM_I first
  if (cp_.wait_idle(ring) != CpStatus::Ok) [[unlikely]] return SubmitStatus::NotIdle;
  // No CACHE_FLUSH_TS in this mode: the CPU stores the seqno into memptrs.fence.
  adreno_cs::Memptrs& m = rings_.memptrs(ring);
  m.set_fence(seqno);
  m.clean();
  (void)retire();
  return SubmitStatus::Ok;
}

uint32_t AdrenoA5xxScheduler::ring_fence(uint32_t ring) {
  adreno_cs::Memptrs& m = rings_.memptrs(ring);
  m.invalidate();
  return m.fence();
}

uint32_t AdrenoA5xxScheduler::retire_ring(uint32_t ring, uint32_t completed) {
  return schedule_.retire(ring, completed, [&](uint64_t number, uint32_t seqno) {
    Slot& s = slot(ring, seqno);
    timelines_[ring].signal(number, s.failed);
    List<adreno_cs::SubmitCmd>& kept = commands_[ring];
    for (uint32_t i = 0; i < s.commands && kept.count() != 0; ++i) (void)kept.remove_at(0);
    s = Slot{};
  });
}

uint32_t AdrenoA5xxScheduler::retire() {
  uint32_t retired = 0;
  for (uint32_t ring = 0; ring < rings_.count(); ++ring) retired += retire_ring(ring, ring_fence(ring));
  return retired;
}

uint32_t AdrenoA5xxScheduler::on_fence_interrupt() {
  trigger_preemption();
  return retire();
}

bool AdrenoA5xxScheduler::work_pending() const {
  for (uint32_t ring = 0; ring < rings_.count(); ++ring) {
    if (schedule_.inflight(ring) != 0) return true;
  }
  return false;
}

void AdrenoA5xxScheduler::last_fences(uint32_t (&out)[kMaxRings]) const {
  for (uint32_t ring = 0; ring < kMaxRings; ++ring) out[ring] = schedule_.last_issued(ring);
}

bool AdrenoA5xxScheduler::ring_empty(uint32_t ring) {
  const uint32_t rptr = rings_.shadow_reader(ring).read_rptr();
  bool empty = rptr == rings_.ring(ring).committed();
  // The current ring also counts as busy while its fence lags its last submitted seqno.
  if (!empty && ring == cp_.current_ring()) empty = ring_fence(ring) == schedule_.last_issued(ring);
  return empty;
}

void AdrenoA5xxScheduler::trigger_preemption() {
  // 1.
  if (rings_.count() <= 1 || state_ != PreemptState::None) return;
  set_state(PreemptState::Start);
  // 2.
  uint32_t chosen = rings_.count();
  for (uint32_t ring = 0; ring < rings_.count(); ++ring) {
    if (!ring_empty(ring)) {
      chosen = ring;
      break;
    }
  }
  // 3.
  if (chosen == rings_.count() || chosen == cp_.current_ring()) {
    set_state(PreemptState::Abort);
    cp_.kick_current();
    set_state(PreemptState::None);
    return;
  }
  // 4 to 6.
  rings_.set_record_wptr(chosen, rings_.ring(chosen).committed());
  gpu_.write64_split(reg::byte(reg::kCpContextSwitchRestoreAddrLo), rings_.record_address(chosen));
  next_ring_ = chosen;
  watchdog_deadline_us_ = time_.now_us() + kPreemptTimeoutUs;
  set_state(PreemptState::Triggered);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the record reaches memory before the CP is told to switch
  gpu_.write32(reg::byte(reg::kCpContextSwitchCntl), 1);
}

bool AdrenoA5xxScheduler::on_preemption_interrupt() {
  if (state_ != PreemptState::Triggered) return true;   // not a switch of ours
  set_state(PreemptState::Pending);
  watchdog_deadline_us_ = 0;
  if (gpu_.read32(reg::byte(reg::kCpContextSwitchCntl)) != 0) [[unlikely]] {
    set_state(PreemptState::Faulted);
    return false;
  }
  cp_.set_current_ring(next_ring_);
  cp_.kick_current();
  set_state(PreemptState::None);
  trigger_preemption();
  return true;
}

bool AdrenoA5xxScheduler::preemption_timed_out() {
  if (state_ != PreemptState::Triggered || time_.now_us() < watchdog_deadline_us_) return false;
  set_state(PreemptState::Faulted);
  return true;
}

bool AdrenoA5xxScheduler::blame_hung(uint32_t ring, uint64_t* fence, uint32_t* seqno) {
  uint64_t number = 0;
  uint32_t oldest = 0;
  if (ring >= rings_.count() || !schedule_.oldest(ring, &number, &oldest)) return false;
  slot(ring, oldest).failed = true;
  adreno_cs::Memptrs& m = rings_.memptrs(ring);
  m.set_fence(oldest);
  m.clean();
  if (fence) *fence = number;
  if (seqno) *seqno = oldest;
  return true;
}

SubmitStatus AdrenoA5xxScheduler::resubmit() {
  List<uint32_t> words(allocator_);
  for (uint32_t ring = 0; ring < rings_.count(); ++ring) {
    SubmitStatus status = SubmitStatus::Ok;
    uint64_t offset = 0;
    const ArrayView<const adreno_cs::SubmitCmd> kept = commands_[ring].view();
    (void)schedule_.for_each_inflight(ring, [&](uint64_t, uint32_t seqno) {
      if (status != SubmitStatus::Ok) return;
      const uint32_t count = slot(ring, seqno).commands;
      if (count > kept.size() - offset) [[unlikely]] {   // (the lists cannot disagree: a refused submit takes its buffers out again)
        status = SubmitStatus::BadArgument;
        return;
      }
      const ArrayView<const adreno_cs::SubmitCmd> mine = kept.subview(offset, count);
      offset += count;
      words.clear();
      if (!build_stream(ring, seqno, false, mine, words)) [[unlikely]] {
        status = SubmitStatus::OutOfMemory;
        return;
      }
      if (cp_.write(ring, words.view()) != CpStatus::Ok) [[unlikely]] status = SubmitStatus::Hung;
    });
    if (status != SubmitStatus::Ok) [[unlikely]] return status;
    if (schedule_.inflight(ring) != 0) (void)cp_.flush(ring, false);
  }
  trigger_preemption();
  return SubmitStatus::Ok;
}

void AdrenoA5xxScheduler::abandon_all() {
  for (uint32_t ring = 0; ring < kMaxRings; ++ring) {
    (void)schedule_.for_each_inflight(ring, [&](uint64_t, uint32_t seqno) { slot(ring, seqno).failed = true; });
    (void)retire_ring(ring, schedule_.last_issued(ring));
  }
}

}  // namespace hardware::adreno_a5xx
