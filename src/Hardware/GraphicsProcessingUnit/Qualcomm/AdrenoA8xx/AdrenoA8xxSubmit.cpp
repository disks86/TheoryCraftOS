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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a8xx {

namespace g = reg::gpu;
using adreno_cs::Generation;

const char* submit_status_name(SubmitStatus status) {
  switch (status) {
    case SubmitStatus::Ok: return "ok";
    case SubmitStatus::BadRequest: return "bad submit request";
    case SubmitStatus::NotRunning: return "GPU not running";
    case SubmitStatus::Full: return "ring has eight submits in flight";
    case SubmitStatus::Stream: return "submit stream could not be built";
    case SubmitStatus::Ring: return "ring full (CP stuck)";
    case SubmitStatus::Lost: return "CP_RB_WPTR write dropped by the GMU fence";
  }
  return "?";
}

uint32_t preempt_control(const PreemptConfig& config) {
  return g::kCpContextSwitchCntl_Level.place(config.level & 3u) | g::kCpContextSwitchCntl_UsesGmem.place(config.uses_gmem ? 1u : 0u) |
         g::kCpContextSwitchCntl_SkipSaveRestore.place(config.skip_save_restore ? 1u : 0u) | g::kCpContextSwitchCntl_Stop.place(1);
}

bool AdrenoA8xxSubmitter::start(AdrenoA8xxBuffers& buffers, const PreemptConfig& config, bool sysprof) {
  kernel::ScopedMutex guard(mutex_);
  if (!buffers.allocated() || buffers.rings() != schedule_.rings()) [[unlikely]] return false;
  buffers_ = &buffers;
  config_ = config;
  sysprof_ = sysprof;
  postamble_on_ = buffers.postamble_enabled();
  state_ = PreemptState::None;
  last_preempt_ = PreemptResult::Idle;
  current_ = next_ = 0;
  for (bool& flag : restore_wptr_) flag = false;
  schedule_.forget_contexts();
  return true;
}

void AdrenoA8xxSubmitter::stop() {
  kernel::ScopedMutex guard(mutex_);
  buffers_ = nullptr;
  state_ = PreemptState::None;
}

bool AdrenoA8xxSubmitter::running() const {
  kernel::ScopedMutex guard(mutex_);
  return buffers_ != nullptr;
}

uint32_t AdrenoA8xxSubmitter::current_ring() const {
  kernel::ScopedMutex guard(mutex_);
  return current_;
}
uint32_t AdrenoA8xxSubmitter::next_ring() const {
  kernel::ScopedMutex guard(mutex_);
  return next_;
}
PreemptState AdrenoA8xxSubmitter::preempt_state() const {
  kernel::ScopedMutex guard(mutex_);
  return state_;
}
PreemptResult AdrenoA8xxSubmitter::last_preempt() const {
  kernel::ScopedMutex guard(mutex_);
  return last_preempt_;
}
bool AdrenoA8xxSubmitter::restore_pending(uint32_t ring) const {
  kernel::ScopedMutex guard(mutex_);
  return ring < kMaxRings && restore_wptr_[ring];
}
void AdrenoA8xxSubmitter::set_sysprof(bool sysprof) {
  kernel::ScopedMutex guard(mutex_);
  sysprof_ = sysprof;
}

SubmitResult AdrenoA8xxSubmitter::submit(const SubmitRequest& request) {
  SubmitResult result;
  kernel::ScopedMutex guard(mutex_);
  if (buffers_ == nullptr) [[unlikely]] {
    result.status = SubmitStatus::NotRunning;
    return result;
  }
  if (request.ring >= schedule_.rings() || request.cmds.empty() || request.context_seqno == 0) [[unlikely]] {
    result.status = SubmitStatus::BadRequest;
    return result;
  }
  if (schedule_.inflight(request.ring) >= adreno_cs::kMaxInflightPerRing) {
    result.status = SubmitStatus::Full;
    return result;
  }
  const uint32_t ring_index = request.ring;
  adreno_cs::Ring& ring = buffers_->ring(ring_index);
  adreno_cs::Memptrs& memptrs = buffers_->memptrs(ring_index);
  // The schedule hands out last_issued + 1; the stream needs the number before the submit is admitted (admission comes after the stream was
  // built, so that a refused stream leaves nothing in flight).
  const uint32_t seqno = schedule_.last_issued(ring_index) + 1;

  // Step 2 decides from the ring's last context; switch_context() records the new one, so it runs once the stream is known to be good.
  // Peek first: a context that ran last is "same" only when it is non-zero, which the request guarantees.
  adreno_cs::PageTableSwitch table;
  table.generation = Generation::A8xx;
  table.has_apriv = true;
  table.ttbr0 = request.ttbr0;
  table.asid = 0;
  table.context_seqno = request.context_seqno;
  table.submit_seqno = seqno;
  table.memptrs = &memptrs;
  table.sysprof = sysprof_;
  table.form = adreno_cs::TableUpdateForm::Linux4;
  table.perfctr_sram_init_cmd = g::kRbbmPerfctrSramInitCmd;
  table.perfctr_sram_init_status = g::kRbbmPerfctrSramInitStatus;
  table.slice_perfctr_sram_init_cmd = g::kRbbmSlicePerfctrSramInitCmd;

  const bool same_context = schedule_.switch_context(ring_index, request.context_seqno);

  adreno_cs::SubmitParams params;
  params.generation = Generation::A8xx;
  params.has_apriv = true;
  params.ring_count = schedule_.rings();
  params.memptrs = &memptrs;
  params.seqno = seqno;
  params.same_context = same_context;
  params.pagetable = request.has_pagetable ? &table : nullptr;
  params.cmds = request.cmds;
  params.perfctr_cp0 = g::kRbbmPerfctrCp.at(0);
  params.preempt_record = buffers_->record_address(ring_index);
  params.kernel_postamble = buffers_->postamble_address();
  params.allow_preempt = request.allow_preempt;

  List<uint32_t> stream(allocator_);
  adreno_cs::StreamWriter out(Generation::A8xx, stream);
  const adreno_cs::SubmitEmitted emitted = adreno_cs::emit_submit(out, params);
  if (!out.ok()) [[unlikely]] {
    // Nothing reached the ring: the context did not run, so the next submit of any context switches again.
    schedule_.forget_contexts();
    result.status = out.error() == adreno_cs::WriterError::OutOfMemory ? SubmitStatus::Stream : SubmitStatus::BadRequest;
    return result;
  }

  uint32_t admitted = 0;
  if (schedule_.admit(ring_index, request.cookie, &admitted) != adreno_cs::AdrenoCsRingSchedule::Admit::Ok || admitted != seqno) [[unlikely]] {
    schedule_.forget_contexts();
    result.status = SubmitStatus::Full;
    return result;
  }
  result.seqno = seqno;
  result.fence = timeline_[ring_index].create();
  result.switched_table = !same_context && request.has_pagetable;

  // Step 17: the doorbell only for the current ring and with no switch in flight; otherwise the write pointer is restored after the switch.
  const bool doorbell = state_ == PreemptState::None && ring_index == current_;
  const AdrenoA8xxCp::FlushStatus flush = cp_.write_and_flush(ring, memptrs, stream.view(), doorbell);
  if (flush == AdrenoA8xxCp::FlushStatus::Ring) [[unlikely]] {
    // The submit is admitted but never reached the CP: recovery abandons or replays it with the others.
    result.status = SubmitStatus::Ring;
    return result;
  }
  if (flush == AdrenoA8xxCp::FlushStatus::Lost) [[unlikely]] {
    result.status = SubmitStatus::Lost;
    return result;
  }
  result.doorbell = doorbell;
  if (!doorbell) restore_wptr_[ring_index] = true;
  // Step 18.
  if (emitted.check_preemption) last_preempt_ = try_preempt_locked();
  return result;
}

PreemptResult AdrenoA8xxSubmitter::try_preempt() {
  kernel::ScopedMutex guard(mutex_);
  last_preempt_ = try_preempt_locked();
  return last_preempt_;
}

void AdrenoA8xxSubmitter::keepalive(bool on) { gmu_.gmu_write(g::kGmuPwrColPreemptKeepalive, on ? 1u : 0u); }

void AdrenoA8xxSubmitter::refresh_current_locked() {
  if (!restore_wptr_[current_]) return;
  if (cp_.ring_doorbell(buffers_->ring(current_).committed()) != AdrenoA8xxCp::FlushStatus::Lost) restore_wptr_[current_] = false;
}

PreemptResult AdrenoA8xxSubmitter::try_preempt_locked() {
  if (buffers_ == nullptr || schedule_.rings() < 2) return PreemptResult::Idle;
  // Step 1.
  if (state_ != PreemptState::None) return PreemptResult::Busy;
  state_ = PreemptState::Start;
  const uint32_t target = schedule_.ring_to_run(current_);
  if (target == current_) {
    refresh_current_locked();
    state_ = PreemptState::None;
    return PreemptResult::Idle;
  }
  // Step 2.
  const uint32_t control = preempt_control(config_);
  adreno_cs::Memptrs& memptrs = buffers_->memptrs(target);
  memptrs.invalidate();
  const uint64_t ttbr0 = memptrs.ttbr0();
  const uint32_t context_idr = memptrs.context_id();
  ByteView info = buffers_->smmu_info(target);
  ByteView record = buffers_->record(target);
  {
    // A ring that never switched tables has no TTBR0 in its memstore: its block keeps the global table hw_init wrote (status file).
    if (ttbr0 != 0) {
      ByteWriter table(info.subview(kSmmuInfoTtbr0Offset, 8));
      table.le64(ttbr0);
    }
    ByteWriter context(info.subview(kSmmuInfoContextIdrOffset, 4));
    context.le32(context_idr);
    ByteWriter wptr(record.subview(kRecordWptrOffset, 4));
    wptr.le32(buffers_->ring(target).committed());
    AdrenoA8xxGpuMemory::clean(info.first(adreno_cs::kSmmuInfoHeaderBytes));
    AdrenoA8xxGpuMemory::clean(record.first(adreno_cs::kA6xxRecordHeaderBytes));
  }
  restore_wptr_[target] = false;
  // Step 3.
  keepalive(true);
  auto fault = [&]() {
    state_ = PreemptState::Faulted;
    return PreemptResult::Fault;
  };
  // Step 4.
  if (!adreno_gmu::succeeded(
          fenced_write64(aperture_, gmu_, time_, g::kCpContextSwitchSmmuInfo, buffers_->smmu_info_address(target), kFenceMaskPreemption))) [[unlikely]]
    return fault();
  if (!adreno_gmu::succeeded(fenced_write64(aperture_, gmu_, time_, g::kCpContextSwitchPrivNonSecureRestoreAddr, buffers_->record_address(target),
                                            kFenceMaskPreemption))) [[unlikely]]
    return fault();
  // Step 5.
  triggered_at_us_ = time_.now_us();
  const bool want_postamble = !sysprof_;
  if (want_postamble != postamble_on_) {
    if (buffers_->set_postamble(want_postamble) == BufferStatus::Ok) postamble_on_ = want_postamble;
  }
  next_ = target;
  state_ = PreemptState::Triggered;
  // Step 6.
  if (!adreno_gmu::succeeded(fenced_write(aperture_, gmu_, time_, g::kCpContextSwitchCntl, control, kFenceMaskPreemption))) [[unlikely]]
    return fault();
  return PreemptResult::Triggered;
}

PreemptResult AdrenoA8xxSubmitter::preemption_done() {
  kernel::ScopedMutex guard(mutex_);
  if (buffers_ == nullptr || state_ != PreemptState::Triggered) {
    last_preempt_ = PreemptResult::Spurious;
    return last_preempt_;
  }
  uint32_t cntl;
  {
    AdrenoA8xxAperture::Scope scope(aperture_);
    cntl = scope.read(g::kCpContextSwitchCntl);
  }
  // Step 7. A GPU that does not answer reads all-ones, STOP included: a failed switch.
  if (g::kCpContextSwitchCntl_Stop.take(cntl) != 0) [[unlikely]] {
    state_ = PreemptState::Faulted;
    last_preempt_ = PreemptResult::Fault;
    return last_preempt_;
  }
  current_ = next_;
  keepalive(false);
  state_ = PreemptState::None;
  if (cp_.ring_doorbell(buffers_->ring(current_).committed()) == AdrenoA8xxCp::FlushStatus::Lost) [[unlikely]] {
    state_ = PreemptState::Faulted;
    last_preempt_ = PreemptResult::Fault;
    return last_preempt_;
  }
  restore_wptr_[current_] = false;
  // A higher-priority ring may have received work while the switch ran.
  const PreemptResult again = try_preempt_locked();
  last_preempt_ = again == PreemptResult::Fault ? PreemptResult::Fault : PreemptResult::Completed;
  return last_preempt_;
}

bool AdrenoA8xxSubmitter::check_watchdog() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ == PreemptState::Faulted) return true;
  if (state_ != PreemptState::Triggered) return false;
  if (time_.now_us() - triggered_at_us_ < kPreemptTimeoutUs) return false;
  state_ = PreemptState::Faulted;
  last_preempt_ = PreemptResult::Fault;
  return true;
}

}  // namespace hardware::adreno_a8xx
