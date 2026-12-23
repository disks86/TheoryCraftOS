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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a7xx {

const char* submit_status_name(SubmitStatus status) {
  switch (status) {
    case SubmitStatus::Ok: return "ok";
    case SubmitStatus::Full: return "ring full of submits";
    case SubmitStatus::BadRequest: return "bad request";
    case SubmitStatus::OutOfMemory: return "out of memory";
    case SubmitStatus::RingFull: return "no ring space (CP stuck)";
    case SubmitStatus::Doorbell: return "WPTR write lost";
    case SubmitStatus::NotStarted: return "not started";
  }
  return "unknown";
}

const char* preempt_outcome_name(PreemptOutcome outcome) {
  switch (outcome) {
    case PreemptOutcome::None: return "none";
    case PreemptOutcome::Triggered: return "triggered";
    case PreemptOutcome::Completed: return "completed";
    case PreemptOutcome::Ignored: return "ignored";
    case PreemptOutcome::Failed: return "failed";
    case PreemptOutcome::WakeTimeout: return "GMU did not wake";
  }
  return "unknown";
}

AdrenoA7xxSubmitter::AdrenoA7xxSubmitter(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, AdrenoA7xxKernelBuffers& buffers,
                                         driver::ITimeSource& time, allocators::IAllocator& allocator)
    : map_(map), chip_(chip), buffers_(buffers), time_(time), allocator_(allocator), schedule_(kMaxRings) {}
// (The schedule covers every possible ring: the buffers may be allocated after construction, and submit() refuses a ring they do not have.)

void AdrenoA7xxSubmitter::restart() {
  kernel::ScopedMutex guard(mutex_);
  for (RingState& state : ring_state_) state = RingState{};
  __atomic_store_n(&current_, 0u, __ATOMIC_RELEASE);
  next_ = 0;
  deadline_us_ = 0;
  set_state(PreemptState::Idle);
  started_ = buffers_.allocated();
}

uint64_t AdrenoA7xxSubmitter::installed_ttbr0(uint32_t ring) const {
  kernel::ScopedMutex guard(mutex_);
  return ring < kMaxRings ? ring_state_[ring].ttbr0 : 0;
}

SubmitStatus AdrenoA7xxSubmitter::submit(const SubmitRequest& request, uint32_t* seqno) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SubmitStatus::NotStarted;
  if (request.ring >= buffers_.rings() || request.cmds.empty() || request.context_seqno == 0) [[unlikely]] return SubmitStatus::BadRequest;
  // Every admission goes through this lock, so the next sequence number is known before the stream is built: nothing is admitted for a submit
  // that never reaches the ring (a later fence would otherwise retire it as done).
  if (schedule_.inflight(request.ring) >= adreno_cs::kMaxInflightPerRing) return SubmitStatus::Full;
  const uint32_t next = schedule_.last_issued(request.ring) + 1;
  const SubmitStatus status = write_locked(request, next, true);
  if (status == SubmitStatus::Ok) *seqno = next;
  return status;
}

SubmitStatus AdrenoA7xxSubmitter::replay(const SubmitRequest& request, uint32_t seqno) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SubmitStatus::NotStarted;
  if (request.ring >= buffers_.rings() || request.cmds.empty() || request.context_seqno == 0 || seqno == 0) [[unlikely]]
    return SubmitStatus::BadRequest;
  return write_locked(request, seqno, false);
}

SubmitStatus AdrenoA7xxSubmitter::write_locked(const SubmitRequest& request, uint32_t next, bool admit) {
  using namespace reg::gpu;
  const uint32_t r = request.ring;
  RingState& state = ring_state_[r];
  const adreno_cs::Generation generation = cs_generation(chip_);
  adreno_cs::Memptrs& memptrs = buffers_.memptrs(r);

  adreno_cs::PageTableSwitch table;
  table.generation = generation;
  table.has_apriv = has_quirk(chip_, kQuirkHwApriv);
  table.ttbr0 = request.ttbr0;
  table.asid = request.asid;
  table.context_seqno = request.context_seqno;
  table.submit_seqno = next;
  table.memptrs = &memptrs;
  table.sysprof = request.sysprof;
  table.form = adreno_cs::TableUpdateForm::Linux4;
  table.perfctr_sram_init_cmd = kRbbmPerfctrSramInitCmd;
  table.perfctr_sram_init_status = kRbbmPerfctrSramInitStatus;
  const bool switch_table = request.ttbr0 != state.ttbr0;

  adreno_cs::SubmitParams params;
  params.generation = generation;
  params.has_apriv = table.has_apriv;
  params.ring_count = buffers_.rings();
  params.memptrs = &memptrs;
  params.rptr_shadow = buffers_.shadow_address(r);
  params.seqno = next;
  // A new page table means a new process: its context-restore buffers run too (and emit_submit only switches tables for a new context).
  params.same_context = state.context == request.context_seqno && !switch_table;
  params.pagetable = switch_table ? &table : nullptr;
  params.cmds = request.cmds;
  params.perfctr_cp0 = kRbbmPerfctrCp;
  params.kernel_postamble = buffers_.postamble_address();
  params.preempt_record = buffers_.preemption() ? buffers_.record_address(r) : 0;
  params.allow_preempt = request.allow_preempt && buffers_.preemption();

  List<uint32_t> stream(allocator_);
  adreno_cs::StreamWriter out(generation, stream);
  (void)adreno_cs::emit_submit(out, params);
  if (!out.ok()) [[unlikely]]
    return out.error() == adreno_cs::WriterError::OutOfMemory ? SubmitStatus::OutOfMemory : SubmitStatus::BadRequest;

  // Into the ring (space is waited for packet by packet). A ring that stays full for a second has a stuck CP; what was written is not
  // committed, and recovery resets the ring.
  adreno_cs::Ring& ring = buffers_.ring(r);
  class Rptr final : public adreno_cs::IRptrReader {
   public:
    Rptr(AdrenoA7xxKernelBuffers& buffers, uint32_t index) : buffers_(buffers), index_(index) {}
    uint32_t read_rptr() override { return buffers_.shadow_rptr(index_); }

   private:
    AdrenoA7xxKernelBuffers& buffers_;
    uint32_t index_;
  } rptr(buffers_, r);
  if (ring.write_stream(generation, stream.view(), rptr, time_) != adreno_cs::RingStatus::Ok) [[unlikely]] return SubmitStatus::RingFull;

  if (admit) {
    uint32_t admitted = 0;
    if (schedule_.admit(r, request.cookie, &admitted) != adreno_cs::AdrenoCsRingSchedule::Admit::Ok || admitted != next) [[unlikely]]
      return SubmitStatus::BadRequest;   // cannot happen: the lock is held since the check above
  }
  state.context = request.context_seqno;
  if (switch_table) {
    state.ttbr0 = request.ttbr0;
    state.asid = request.asid;
  }

  // Step 18: the doorbell only for the current ring with no switch in flight; otherwise the write pointer stays recorded in the ring
  // (committed()) and the preemption code writes it.
  const uint32_t wptr = ring.commit();
  if (r == current_ring() && preempt_state() == PreemptState::Idle) {
    if (!adreno_gmu::succeeded(write_wptr(map_, chip_, time_, wptr))) [[unlikely]] return SubmitStatus::Doorbell;
  }
  if (buffers_.preemption()) (void)trigger_locked();
  return SubmitStatus::Ok;
}

PreemptOutcome AdrenoA7xxSubmitter::fault_locked(PreemptOutcome outcome) {
  set_state(PreemptState::Faulted);
  deadline_us_ = 0;
  return outcome;
}

PreemptOutcome AdrenoA7xxSubmitter::trigger_locked() {
  using namespace reg::gpu;
  if (!started_ || !buffers_.preemption() || preempt_state() != PreemptState::Idle) return PreemptOutcome::None;
  // Step 1: the highest-priority ring whose read pointer differs from its write pointer.
  const uint32_t current = current_ring();
  uint32_t target = kMaxRings;
  for (uint32_t r = 0; r < buffers_.rings(); ++r) {
    if (buffers_.shadow_rptr(r) != buffers_.ring(r).committed()) {
      target = r;
      break;
    }
  }
  if (target == kMaxRings || target == current) return PreemptOutcome::None;

  set_state(PreemptState::Triggered);
  next_ = target;
  // Step 2.
  const RingState& state = ring_state_[target];
  buffers_.prepare_switch(target, state.ttbr0, state.asid, state.context, buffers_.ring(target).committed());
  // Step 3.
  adreno_gmu::set_preempt_keepalive(map_, true);
  // Step 4 (and KGSL's wake-on-fence poll after the first fenced write).
  if (!adreno_gmu::succeeded(write_context_switch64(map_, chip_, time_, kCpContextSwitchSmmuInfo, buffers_.smmu_info_address(target))))
      [[unlikely]] {
    adreno_gmu::set_preempt_keepalive(map_, false);
    return fault_locked(PreemptOutcome::Failed);
  }
  if (!wait_gmu_active(map_, chip_, time_)) [[unlikely]] {
    adreno_gmu::set_preempt_keepalive(map_, false);
    return fault_locked(PreemptOutcome::WakeTimeout);
  }
  if (!adreno_gmu::succeeded(
          write_context_switch64(map_, chip_, time_, kCpContextSwitchPrivNonSecureRestoreAddr, buffers_.record_address(target)))) [[unlikely]] {
    adreno_gmu::set_preempt_keepalive(map_, false);
    return fault_locked(PreemptOutcome::Failed);
  }
  // Step 5.
  deadline_us_ = time_.now_us() + kPreemptWatchdogUs;
  // Step 6.
  if (!adreno_gmu::succeeded(write_context_switch(map_, chip_, time_, kCpContextSwitchCntl, kContextSwitchTrigger))) [[unlikely]] {
    adreno_gmu::set_preempt_keepalive(map_, false);
    return fault_locked(PreemptOutcome::Failed);
  }
  return PreemptOutcome::Triggered;
}

PreemptOutcome AdrenoA7xxSubmitter::check_preemption() {
  kernel::ScopedMutex guard(mutex_);
  return trigger_locked();
}

PreemptOutcome AdrenoA7xxSubmitter::preemption_interrupt() {
  using namespace reg::gpu;
  kernel::ScopedMutex guard(mutex_);
  uint8_t expected = static_cast<uint8_t>(PreemptState::Triggered);
  if (!__atomic_compare_exchange_n(&state_, &expected, static_cast<uint8_t>(PreemptState::Pending), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
    return PreemptOutcome::Ignored;
  deadline_us_ = 0;
  if (kCpContextSwitchCntl_Stop.take(map_.gpu_read(kCpContextSwitchCntl)) != 0) [[unlikely]] return fault_locked(PreemptOutcome::Failed);
  __atomic_store_n(&current_, next_, __ATOMIC_RELEASE);
  if (!adreno_gmu::succeeded(write_wptr(map_, chip_, time_, buffers_.ring(next_).committed()))) [[unlikely]]
    return fault_locked(PreemptOutcome::Failed);
  set_state(PreemptState::Idle);
  adreno_gmu::set_preempt_keepalive(map_, false);
  // A request that arrived while this switch was in flight was skipped: look again now.
  const PreemptOutcome again = trigger_locked();
  return again == PreemptOutcome::None || again == PreemptOutcome::Triggered ? PreemptOutcome::Completed : again;
}

bool AdrenoA7xxSubmitter::preemption_watchdog_expired() {
  kernel::ScopedMutex guard(mutex_);
  if (preempt_state() != PreemptState::Triggered || deadline_us_ == 0 || time_.now_us() < deadline_us_) return false;
  (void)fault_locked(PreemptOutcome::Failed);
  return true;
}

}  // namespace hardware::adreno_a7xx
