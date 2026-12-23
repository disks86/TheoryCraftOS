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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmJobManager.hpp"

namespace hardware::mali_valhall_jm {

namespace {

// The rounds of the completion loop (10.3 step 5) before the line is unmasked anyway: a device that keeps raising bits must not hold the thread.
constexpr uint32_t kMaxRounds = 64;

}  // namespace

const char* submit_error_name(SubmitError error) {
  switch (error) {
    case SubmitError::None: return "none";
    case SubmitError::BadArguments: return "bad arguments";
    case SubmitError::BadChain: return "job chain refused by the validator";
    case SubmitError::SlotRefuses: return "job slot does not take a job type of the chain";
    case SubmitError::QueueFull: return "job slot queue full";
    case SubmitError::DeviceLost: return "GPU lost after a failed reset";
  }
  return "unknown";
}

MaliValhallJmJobManager::MaliValhallJmJobManager(driver::IRegisterSpace& registers, driver::ITimeSource& time, MaliValhallJmMmu& mmu,
                                                 const JobManagerSettings& settings, IJobManagerHooks& hooks)
    : registers_(registers), time_(time), mmu_(mmu), settings_(settings), hooks_(hooks),
      slot_mask_(settings.js_present & ((1u << kMaxJobSlots) - 1u)) {}

void MaliValhallJmJobManager::reset_interrupts() {
  registers_.write32(reg::kJobIrqClear, interrupt_mask());
  registers_.write32(reg::kJobIrqMask, interrupt_mask());
}

// --- Submission (10.2)

SubmitError MaliValhallJmJobManager::submit(const ChainSubmission& chain, uint64_t* fence) {
  if (!fence || chain.slot >= kMaxJobSlots || (slot_mask_ & (1u << chain.slot)) == 0 || !chain.vm) [[unlikely]] return SubmitError::BadArguments;
  if (chain.first_job == 0 || (chain.first_job & (kJobRecordAlign - 1)) != 0) [[unlikely]] return SubmitError::BadArguments;
  uint32_t types = chain.job_types;
  if (!chain.memory.empty()) {
    ChainSummary summary;
    const ChainCheck check = check_chain(chain.memory, chain.memory_gpu_address, chain.first_job, &summary);
    __atomic_store_n(&last_check_, static_cast<uint8_t>(check), __ATOMIC_RELEASE);
    if (check != ChainCheck::Ok) [[unlikely]] return SubmitError::BadChain;
    types = summary.types;
  }
  if ((js_features_needed(types) & ~settings_.js_features[chain.slot]) != 0) [[unlikely]] return SubmitError::SlotRefuses;
  {
    kernel::ScopedMutex guard(mutex_);
    if (__atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) [[unlikely]] return SubmitError::DeviceLost;
    Slot& slot = slots_[chain.slot];
    if (slot.count >= kSlotQueueDepth) return SubmitError::QueueFull;   // (an ordinary outcome: wait for a fence and try again)
    Record& record = at(slot, slot.front + slot.count);
    record = Record();
    record.fence = timelines_[chain.slot].create();
    record.head = record.first_head = chain.first_job;
    record.vm = chain.vm;
    record.cycle_counter = chain.cycle_counter;
    record.compute_only = types != 0 && (types & ~kComputeContextTypes) == 0;
    record.protected_mode = chain.protected_mode;
    // 10.2 step 6: LATEST_FLUSH_ID when the chain was queued, 0 while the GPU is off (which forces the start flush).
    record.flush_id = powered() ? registers_.read32(reg::kLatestFlushId) : 0;
    if (record.cycle_counter) hooks_.cycle_counter_get();
    ++slot.count;
    *fence = record.fence;
    // Every slot: a chain of the other mode in this one may hold back, or release, the others (15.7).
    fill_all_locked();
  }
  check_timeouts();
  return SubmitError::None;
}

void MaliValhallJmJobManager::kick() {
  kernel::ScopedMutex guard(mutex_);
  fill_all_locked();
}

void MaliValhallJmJobManager::fill_all_locked() {
  // A refusal of protected mode in one slot can release chains of slots already passed: at most one more pass (a refusal fails every queued protected
  // chain, so the second pass cannot refuse again).
  for (uint32_t pass = 0; pass < 2; ++pass) {
    refill_again_ = false;
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
      if (slot_mask_ & (1u << n)) fill_locked(n);
    }
    if (!refill_again_) return;
  }
}

bool MaliValhallJmJobManager::any_on_hardware_locked() const {
  for (const Slot& slot : slots_) {
    if (slot.hw_count != 0) return true;
  }
  return false;
}

bool MaliValhallJmJobManager::other_mode_waiting_locked() const {
  for (const Slot& slot : slots_) {
    for (uint32_t i = 0; i < slot.count; ++i) {
      const Record& record = slot.ring[(slot.front + i) % kSlotQueueDepth];
      if (record.state != State::Queued) continue;
      if (record.protected_mode != protected_active_) return true;
      break;   // only each slot's oldest queued chain counts: the slot runs its chains in order
    }
  }
  return false;
}

MaliValhallJmJobManager::Gate MaliValhallJmJobManager::mode_gate_locked(bool protected_mode) {
  if (protected_mode == protected_active_) return other_mode_waiting_locked() ? Gate::Wait : Gate::Go;
  if (any_on_hardware_locked()) return Gate::Wait;   // 15.7 entry step 1 / exit step 1
  if (protected_mode) {
    if (hooks_.enter_protected_mode()) {
      __atomic_store_n(&protected_active_, true, __ATOMIC_RELEASE);
      __atomic_fetch_add(&protected_entries_, 1u, __ATOMIC_ACQ_REL);
      return Gate::Go;
    }
    // Not available: every protected chain waiting is failed; the normal ones go on.
    __atomic_fetch_add(&protected_refusals_, 1u, __ATOMIC_ACQ_REL);
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
      Slot& slot = slots_[n];
      for (uint32_t i = 0; i < slot.count; ++i) {
        Record& record = at(slot, slot.front + i);
        if (record.state == State::Queued && record.protected_mode) finish(n, record, true, kJsStatusUnknown, true);
      }
    }
    signal_all_locked();
    refill_again_ = true;
    return Gate::Refused;
  }
  // Leaving: the reset of 7.6 is the only way out. It forgot every address-space assignment, as after any recovery.
  __atomic_store_n(&protected_active_, false, __ATOMIC_RELEASE);
  if (!hooks_.exit_protected_mode()) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    fail_everything_locked(kJsStatusUnknown);
    registers_.write32(reg::kJobIrqMask, 0);
    return Gate::Wait;
  }
  return Gate::Go;
}

void MaliValhallJmJobManager::fill_locked(uint32_t n) {
  if (!powered() || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE) || reset_pending_) return;
  Slot& slot = slots_[n];
  while (slot.hw_count < 2) {
    // A parked chain still owns the NEXT registers until it is restarted.
    if (slot.hw_count != 0 && at(slot, slot.hw[slot.hw_count - 1]).parked) return;
    uint32_t position = slot.front;
    const uint32_t end = slot.front + slot.count;
    while (position != end && at(slot, position).state != State::Queued) ++position;
    if (position == end) return;
    const Gate gate = mode_gate_locked(at(slot, position).protected_mode);
    if (gate == Gate::Wait) return;
    if (gate == Gate::Refused) continue;   // this chain was one of those failed: look again
    if (!powered() || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) [[unlikely]] return;
    // 10.2 step 1 (and 6: the NEXT registers are written only while JS_COMMAND_NEXT reads 0).
    if (registers_.read32(slot_base(n) + reg::kJsCommandNext) != 0) return;
    if (!start_on_hardware(n, position)) return;
  }
}

bool MaliValhallJmJobManager::start_on_hardware(uint32_t n, uint32_t position) {
  Slot& slot = slots_[n];
  Record& record = at(slot, position);
  if (!record.has_as) {
    const Optional<uint32_t> as = mmu_.acquire(*record.vm);   // 10.2 step 2
    if (!as.has_value()) {
      if (mmu_.reset_needed()) [[unlikely]] reset_pending_ = true;   // an AS command timed out
      return false;                                                  // every AS busy: retried when a chain ends
    }
    record.as = static_cast<uint8_t>(*as);
    record.has_as = true;
  }
  record.chain_flag = (slot.sequence & 1u) != 0;
  ++slot.sequence;
  uint32_t config = reg::kJsConfigAddressSpace.place(record.as) | reg::kJsConfigThreadPri.place(kThreadPriority) |
                    reg::kJsConfigStartFlush.place(kFlushCleanInvalidate) | reg::kJsConfigEndFlush.place(kFlushCleanInvalidate) |
                    reg::kJsConfigJobChainFlag.place(record.chain_flag ? 1 : 0);
  if (settings_.flush_reduction) config |= reg::kJsConfigEnableFlushReduction.place(1);
  if (record.protected_mode) config |= reg::kJsConfigDisableDescriptorWrBk.place(1);   // 15.7 entry step 5
  const uint32_t base = slot_base(n);
  registers_.write64_split(base + reg::kJsHeadNext, record.head);                  // step 3
  registers_.write64_split(base + reg::kJsAffinityNext, settings_.shader_present);  // step 4
  registers_.write32(base + reg::kJsConfigNext, config);                           // step 5
  registers_.write32(base + reg::kJsFlushIdNext, record.flush_id);                 // step 6
  record.state = State::OnHardware;
  record.parked = false;
  record.running = slot.hw_count == 0;
  if (record.running) record.started_us = time_.now_us();
  slot.hw[slot.hw_count++] = position;
  registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandStart);            // step 7
  return true;
}

void MaliValhallJmJobManager::remove_hw(Slot& slot, uint32_t index) {
  if (index >= slot.hw_count) [[unlikely]] return;
  if (index == 0 && slot.hw_count == 2) slot.hw[0] = slot.hw[1];
  --slot.hw_count;
}

void MaliValhallJmJobManager::finish(uint32_t n, Record& record, bool failed, uint32_t status, bool release_as) {
  record.state = failed ? State::Failed : State::Done;
  record.status = status;
  record.parked = record.running = false;
  if (record.has_as && release_as) mmu_.release(record.as);
  record.has_as = false;
  if (record.cycle_counter) {
    hooks_.cycle_counter_put();
    record.cycle_counter = false;
  }
  if (failed) {
    last_failure_.slot = n;
    last_failure_.fence = record.fence;
    last_failure_.status = status;
    last_failure_.head = record.first_head;
    last_failure_.valid = true;
  }
}

void MaliValhallJmJobManager::signal_locked(uint32_t n) {
  Slot& slot = slots_[n];
  while (slot.count != 0) {
    const Record& record = at(slot, slot.front);
    if (record.state != State::Done && record.state != State::Failed) return;
    timelines_[n].signal(record.fence, record.state == State::Failed);
    ++slot.front;
    --slot.count;
  }
}

void MaliValhallJmJobManager::signal_all_locked() {
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) signal_locked(n);
}

// --- Completion (10.3)

bool MaliValhallJmJobManager::handle_interrupt() {
  if (!powered()) return false;
  const uint32_t status = registers_.read32(reg::kJobIrqStatus);
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  registers_.write32(reg::kJobIrqMask, 0);
  __atomic_store_n(&interrupt_pending_, true, __ATOMIC_RELEASE);
  if (work_) work_->signal();
  return true;
}

void MaliValhallJmJobManager::poll() {
  if (!__atomic_load_n(&interrupts_attached_, __ATOMIC_ACQUIRE)) (void)handle_interrupt();
  if (work_) {
    (void)work_->pump();
  } else if (__atomic_exchange_n(&interrupt_pending_, false, __ATOMIC_ACQ_REL)) {
    process();
  }
  check_timeouts();
}

void MaliValhallJmJobManager::process() {
  __atomic_store_n(&interrupt_pending_, false, __ATOMIC_RELEASE);
  kernel::ScopedMutex guard(mutex_);
  if (!powered()) return;   // (the resume resets the GPU and writes the mask again)
  for (uint32_t pass = 0; pass < kMaxRounds; ++pass) {
    for (uint32_t round = 0; round < kMaxRounds; ++round) {
      if (!process_round_locked(true)) break;
    }
    if (reset_pending_ || mmu_.reset_needed()) recover_locked();
    fill_all_locked();
    signal_all_locked();
    if (__atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) [[unlikely]] return;
    registers_.write32(reg::kJobIrqMask, interrupt_mask());
    // A chain that ended while the line was masked (one restarted or filled above) left its bit in RAWSTAT. A level-triggered line would fire
    // again now; an edge, or a poll that already ran, would not: look once more before leaving.
    const uint32_t raw = registers_.read32(reg::kJobIrqRawstat);
    if ((raw & interrupt_mask()) == 0 || raw == 0xFFFFFFFFu) return;
    registers_.write32(reg::kJobIrqMask, 0);
  }
  registers_.write32(reg::kJobIrqMask, interrupt_mask());
}

bool MaliValhallJmJobManager::process_round_locked(bool restart) {
  // RAWSTAT, not STATUS: the fast routine has masked the line.
  const uint32_t raw = registers_.read32(reg::kJobIrqRawstat);
  if (raw == 0 || raw == 0xFFFFFFFFu) return false;   // (all-ones: the GPU lost its power; the next resume resets it)
  const uint32_t failed_bits = (raw >> 16) & slot_mask_;
  // Step 2: the failed slots. NOP first, so that the queued chain does not start.
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    if ((failed_bits & (1u << n)) == 0) continue;
    const uint32_t base = slot_base(n);
    const bool next_queued = registers_.read32(base + reg::kJsCommandNext) != 0;
    registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
    const uint32_t status = registers_.read32(base + reg::kJsStatus);
    handle_failure_locked(n, next_queued, status);
  }
  // Step 3: clear what was seen; the write latches JOB_IRQ_JS_STATE.
  registers_.write32(reg::kJobIrqClear, raw);
  const uint32_t state = registers_.read32(reg::kJobIrqJsState);
  const uint64_t now = time_.now_us();
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    if ((slot_mask_ & (1u << n)) == 0 || (failed_bits & (1u << n)) != 0) continue;
    Slot& slot = slots_[n];
    uint32_t live = 0;
    for (uint32_t i = 0; i < slot.hw_count; ++i) live += at(slot, slot.hw[i]).parked ? 0u : 1u;
    const uint32_t still = ((state >> n) & 1u) + ((state >> (16 + n)) & 1u);
    const uint32_t finished = live > still ? live - still : 0u;
    if (finished == 0) continue;
    // kbase: a failure can race the state; a chain is reported done only if its failed bit is still clear. Otherwise the next round handles it.
    if ((registers_.read32(reg::kJobIrqRawstat) >> (16 + n)) & 1u) continue;
    for (uint32_t k = 0; k < finished; ++k) {
      finish(n, at(slot, slot.hw[0]), false, kJsStatusDone, true);
      remove_hw(slot, 0);
    }
    if (slot.hw_count != 0) {
      Record& next = at(slot, slot.hw[0]);
      if (!next.parked && !next.running) {
        next.running = true;
        next.started_us = now;
      }
    }
  }
  // Step 4: a chain parked by a failure starts again, unless a reset is pending.
  if (restart && !reset_pending_) {
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
      Slot& slot = slots_[n];
      if (slot.hw_count == 0) continue;
      Record& last = at(slot, slot.hw[slot.hw_count - 1]);
      if (!last.parked) continue;
      last.parked = false;
      if (slot.hw_count == 1) {
        last.running = true;
        last.started_us = now;
      }
      registers_.write32(slot_base(n) + reg::kJsCommandNext, reg::kJsCommandStart);
    }
  }
  return true;
}

void MaliValhallJmJobManager::handle_failure_locked(uint32_t n, bool next_queued, uint32_t status) {
  Slot& slot = slots_[n];
  // The chains on the hardware are the live ones (started or queued with START) followed by parked ones.
  uint32_t live = 0;
  while (live < slot.hw_count && !at(slot, slot.hw[live]).parked) ++live;
  if (live == 0) return;   // a stale bit: nothing of ours ran
  if (live == 2) {
    if (next_queued) {
      at(slot, slot.hw[1]).parked = true;   // the newer chain had not started: it waits in NEXT
    } else {
      finish(n, at(slot, slot.hw[0]), false, kJsStatusDone, true);   // the older one ended, the newer one started and failed
      remove_hw(slot, 0);
    }
  }
  Record& record = at(slot, slot.hw[0]);
  const uint32_t base = slot_base(n);
  if (status == kJsStatusStopped) {
    // A soft stop (only the recovery issues one). Resumable from JS_TAIL when it stopped at a job boundary (JS_TAIL = JS_HEAD); anything else
    // is an unknown state (10.3).
    const uint64_t tail = registers_.read64_split(base + reg::kJsTail);
    const uint64_t head = registers_.read64_split(base + reg::kJsHead);
    if (tail != 0 && tail == head && record.timeouts < kMaxChainTimeouts) {
      record.head = tail;
      record.state = State::Queued;
      record.running = record.parked = false;
      if (record.has_as) mmu_.release(record.as);   // (before the reset, which forgets every assignment)
      record.has_as = false;
      remove_hw(slot, 0);
      return;
    }
    finish(n, record, true, record.timeouts >= kMaxChainTimeouts ? kJsStatusStopped : kJsStatusUnknown, true);
    remove_hw(slot, 0);
    return;
  }
  // TERMINATED (hard stop: cancelled), or a fault (above 0x3F). TTRX_3076: a JOB_BUS_FAULT can hang later fragment jobs, so the GPU is reset.
  if ((status & 0xFFu) == kJsStatusJobBusFault && settings_.reset_after_bus_fault) reset_pending_ = true;
  finish(n, record, true, status, true);
  remove_hw(slot, 0);
}

// --- Timeouts and recovery (10.4, 15.3)

uint64_t MaliValhallJmJobManager::job_timeout_locked() const {
  if (!settings_.long_compute_rule) return kJobTimeoutUs;
  // Every chain that is queued or on the hardware: one context, and compute only.
  const MaliValhallJmVm* context = nullptr;
  for (const Slot& slot : slots_) {
    for (uint32_t i = 0; i < slot.count; ++i) {
      const Record& record = slot.ring[(slot.front + i) % kSlotQueueDepth];
      if (record.state != State::Queued && record.state != State::OnHardware) continue;
      if (!record.compute_only || (context && record.vm != context)) return kJobTimeoutUs;
      context = record.vm;
    }
  }
  return context ? kJobTimeoutUs * k9435TimeoutFactor : kJobTimeoutUs;
}

uint64_t MaliValhallJmJobManager::job_timeout_us() const {
  kernel::ScopedMutex guard(mutex_);
  return job_timeout_locked();
}

void MaliValhallJmJobManager::check_timeouts() {
  kernel::ScopedMutex guard(mutex_);
  if (__atomic_load_n(&lost_, __ATOMIC_ACQUIRE) || !powered()) return;
  const uint64_t limit = job_timeout_locked();
  auto expired = [&]() {
    const uint64_t now = time_.now_us();
    bool any = false;
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
      const Slot& slot = slots_[n];
      if (slot.hw_count == 0) continue;
      const Record& record = slot.ring[slot.hw[0] % kSlotQueueDepth];
      any |= record.running && !record.parked && now - record.started_us >= limit;
    }
    return any;
  };
  if (!reset_pending_ && !mmu_.reset_needed() && !expired()) return;
  // A chain that ended without its interrupt having been handled yet is not a hang: finish what the hardware reports first.
  for (uint32_t round = 0; round < kMaxRounds; ++round) {
    if (!process_round_locked(true)) break;
  }
  if (!reset_pending_ && !mmu_.reset_needed() && !expired()) {
    fill_all_locked();
    signal_all_locked();
    return;
  }
  const uint64_t now = time_.now_us();
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    Slot& slot = slots_[n];
    if (slot.hw_count == 0) continue;
    Record& record = at(slot, slot.hw[0]);
    if (record.running && !record.parked && now - record.started_us >= limit) {
      ++record.timeouts;
      __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_ACQ_REL);
    }
  }
  recover_locked();
  if (!__atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) registers_.write32(reg::kJobIrqMask, interrupt_mask());
}

bool MaliValhallJmJobManager::wait_slots_idle() {
  const uint32_t busy = slot_mask_ | (slot_mask_ << 16);
  const uint64_t start = time_.now_us();
  for (;;) {
    registers_.write32(reg::kJobIrqClear, 0);   // clears nothing; latches JOB_IRQ_JS_STATE (5.2)
    if ((registers_.read32(reg::kJobIrqJsState) & busy) == 0) return true;
    if (time_.now_us() - start >= kStopTimeoutUs) [[unlikely]] return false;
    time_.delay_us(kStopPollUs);
  }
}

void MaliValhallJmJobManager::recover_locked() {
  __atomic_fetch_add(&resets_, 1u, __ATOMIC_ACQ_REL);
  // 10.4: mask the job interrupt; NOP the queued chain and soft-stop the running one of every slot; wait until the slots are idle.
  registers_.write32(reg::kJobIrqMask, 0);
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    if ((slot_mask_ & (1u << n)) == 0) continue;
    Slot& slot = slots_[n];
    const uint32_t base = slot_base(n);
    const bool next_queued = registers_.read32(base + reg::kJsCommandNext) != 0;
    registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
    if (next_queued) {
      uint32_t live = 0;
      while (live < slot.hw_count && !at(slot, slot.hw[live]).parked) ++live;
      if (live != 0) at(slot, slot.hw[live - 1]).parked = true;   // the newest live chain had not started
    }
    registers_.write32(base + reg::kJsCommand, reg::kJsCommandSoftStop);
  }
  const bool idle = wait_slots_idle();
  (void)idle;   // (a slot that did not stop is in an unknown state: its chain is failed below; the reset follows either way)
  for (uint32_t round = 0; round < kMaxRounds; ++round) {
    if (!process_round_locked(false)) break;
  }
  // What the hardware still holds: parked chains go back to the queue, a chain that never reported its stop is lost.
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    Slot& slot = slots_[n];
    while (slot.hw_count != 0) {
      Record& record = at(slot, slot.hw[0]);
      if (record.parked) {
        record.state = State::Queued;
        record.parked = record.running = false;
        if (record.has_as) mmu_.release(record.as);
        record.has_as = false;
      } else {
        finish(n, record, true, kJsStatusUnknown, true);
      }
      remove_hw(slot, 0);
    }
  }
  reset_pending_ = false;
  mmu_.clear_reset_needed();
  // The reset also ends protected mode (15.7): the next protected chain enters it afresh.
  __atomic_store_n(&protected_active_, false, __ATOMIC_RELEASE);
  const bool ok = hooks_.full_reset();   // 7.6 (calls reset_interrupts())
  if (!ok) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    fail_everything_locked(kJsStatusUnknown);
    registers_.write32(reg::kJobIrqMask, 0);
    return;
  }
  // The reset forgot every address-space assignment: the queued chains acquire theirs again when they are put on the hardware.
  fill_all_locked();
  signal_all_locked();
}

void MaliValhallJmJobManager::fail_everything_locked(uint32_t status) {
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    Slot& slot = slots_[n];
    slot.hw_count = 0;
    for (uint32_t i = 0; i < slot.count; ++i) {
      Record& record = at(slot, slot.front + i);
      if (record.state == State::Queued || record.state == State::OnHardware) finish(n, record, true, status, false);
    }
  }
  signal_all_locked();
}

// --- Waiting and teardown

driver::FenceStatus MaliValhallJmJobManager::wait(uint32_t n, uint64_t fence, uint64_t timeout_us) {
  if (n >= kMaxJobSlots || (slot_mask_ & (1u << n)) == 0) [[unlikely]] return driver::FenceStatus::Failed;
  driver::FenceTimeline& timeline = timelines_[n];
  if (fence == 0 || fence > timeline.last_created()) [[unlikely]] return driver::FenceStatus::Failed;   // never handed out
  const uint64_t start = time_.now_us();
  for (;;) {
    const bool threaded = work_ && work_->threaded() && __atomic_load_n(&interrupts_attached_, __ATOMIC_ACQUIRE);
    const driver::FenceStatus status = timeline.wait(fence, threaded ? kWaitPollUs : 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    poll();
    const driver::FenceStatus after = timeline.wait(fence, 0);
    if (after != driver::FenceStatus::TimedOut) return after;
    if (time_.now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    if (!threaded) time_.delay_us(kWaitPollUs);
  }
}

bool MaliValhallJmJobManager::vm_on_hardware(const MaliValhallJmVm& vm) {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
    Slot& slot = slots_[n];
    for (uint32_t i = 0; i < slot.hw_count; ++i) {
      if (at(slot, slot.hw[i]).vm == &vm) return true;
    }
  }
  return false;
}

bool MaliValhallJmJobManager::cancel_context(const MaliValhallJmVm& vm, uint64_t timeout_us) {
  {
    kernel::ScopedMutex guard(mutex_);
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
      if ((slot_mask_ & (1u << n)) == 0) continue;
      Slot& slot = slots_[n];
      for (uint32_t i = 0; i < slot.count; ++i) {
        Record& record = at(slot, slot.front + i);
        if (record.vm == &vm && record.state == State::Queued) finish(n, record, true, kJsStatusTerminated, true);
      }
      const uint32_t base = slot_base(n);
      // Newest first: the chain in NEXT is taken back before the running one is stopped, so that it cannot start in its place.
      for (uint32_t i = slot.hw_count; i-- > 0;) {
        Record& record = at(slot, slot.hw[i]);
        if (record.vm != &vm) continue;
        if (record.parked) {
          finish(n, record, true, kJsStatusTerminated, true);
          remove_hw(slot, i);
          continue;
        }
        if (!record.running) {
          if (registers_.read32(base + reg::kJsCommandNext) != 0) {
            registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
            finish(n, record, true, kJsStatusTerminated, true);
            remove_hw(slot, i);
            continue;
          }
          // (it has started meanwhile: stop it below, by its own chain flag)
        }
        registers_.write32(base + reg::kJsCommand, record.chain_flag ? reg::kJsCommandHardStop1 : reg::kJsCommandHardStop0);
      }
    }
    fill_all_locked();
    signal_all_locked();
  }
  const uint64_t start = time_.now_us();
  while (vm_on_hardware(vm)) {
    poll();
    if (!vm_on_hardware(vm)) break;
    if (time_.now_us() - start >= timeout_us) [[unlikely]] {
      kernel::ScopedMutex guard(mutex_);
      if (!__atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) {
        recover_locked();
        if (!__atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) registers_.write32(reg::kJobIrqMask, interrupt_mask());
      }
      break;
    }
    time_.delay_us(kWaitPollUs);
  }
  return !device_lost();
}

// --- State

void MaliValhallJmJobManager::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (powered() && !__atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) {
    registers_.write32(reg::kJobIrqMask, 0);
    bool busy = false;
    for (uint32_t n = 0; n < kMaxJobSlots; ++n) {
      if ((slot_mask_ & (1u << n)) == 0 || slots_[n].hw_count == 0) continue;
      const uint32_t base = slot_base(n);
      registers_.write32(base + reg::kJsCommandNext, reg::kJsCommandNop);
      registers_.write32(base + reg::kJsCommand, reg::kJsCommandHardStop);
      busy = true;
    }
    if (busy) (void)wait_slots_idle();   // (a slot that does not stop is powered off with the GPU right after)
  }
  __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  fail_everything_locked(kJsStatusTerminated);
}

bool MaliValhallJmJobManager::idle() const {
  kernel::ScopedMutex guard(mutex_);
  for (const Slot& slot : slots_) {
    for (uint32_t i = 0; i < slot.count; ++i) {
      const State state = slot.ring[(slot.front + i) % kSlotQueueDepth].state;
      if (state == State::Queued || state == State::OnHardware) return false;
    }
  }
  return true;
}

uint32_t MaliValhallJmJobManager::queued(uint32_t n) const {
  if (n >= kMaxJobSlots) return 0;
  kernel::ScopedMutex guard(mutex_);
  const Slot& slot = slots_[n];
  uint32_t pending = 0;
  for (uint32_t i = 0; i < slot.count; ++i) {
    const State state = slot.ring[(slot.front + i) % kSlotQueueDepth].state;
    pending += (state == State::Queued || state == State::OnHardware) ? 1u : 0u;
  }
  return pending;
}

uint32_t MaliValhallJmJobManager::on_hardware(uint32_t n) const {
  if (n >= kMaxJobSlots) return 0;
  kernel::ScopedMutex guard(mutex_);
  return slots_[n].hw_count;
}

ChainFailure MaliValhallJmJobManager::last_failure() const {
  kernel::ScopedMutex guard(mutex_);
  return last_failure_;
}

}  // namespace hardware::mali_valhall_jm
