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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Submission.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::intel_gen4 {

IntelGen4Submission::IntelGen4Submission(IntelGen4Mmio& mmio, IntelGen4Engine& engine, GenIndex gen)
    : mmio_(mmio), engine_(engine), gen_(gen) {}

MemStatus IntelGen4Submission::init(ArrayView<uint32_t> ring, uint64_t ring_ggtt, ArrayView<uint32_t> status, uint64_t status_address,
                                    const intel_mem::IntelMemDevice& device, uint32_t first_sequence) {
  ready_ = false;
  if (!engine_.present()) [[unlikely]] return MemStatus::Unsupported;
  const uint64_t bytes = ring.size_bytes();
  // RING_CTL's length field counts pages (bits 20:12); 7.3 asks for a power-of-two page count.
  if (bytes == 0 || (bytes & (bytes - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (status.size() < kStatusDwords || (status_address & 0xFFFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus status_of_ring = ring_.init(ring, ring_ggtt, device, true);
  if (status_of_ring != MemStatus::Ok) [[unlikely]] return status_of_ring;
  status_ = status.first(kStatusDwords);
  status_address_ = status_address;
  if (first_sequence == 0) first_sequence = 1;
  __atomic_store_n(&next_sequence_, first_sequence, __ATOMIC_RELEASE);
  write_status_sequence(first_sequence - 1);
  first_ = count_ = 0;
  sampled_ = false;
  for (uint32_t& f : failures_) __atomic_store_n(&f, 0u, __ATOMIC_RELEASE);
  ready_ = true;
  return MemStatus::Ok;
}

void IntelGen4Submission::write_status_sequence(uint32_t sequence) {
  __atomic_store_n(&status_[kSequenceDword], sequence, __ATOMIC_RELEASE);
}

uint32_t IntelGen4Submission::completed() const {
  if (status_.size() == 0) [[unlikely]] return 0;
  if (status_invalidate_) driver::dma_invalidate(status_.subview(Slice(kSequenceDword, 1)).cast<const uint8_t>());
  return __atomic_load_n(&status_[kSequenceDword], __ATOMIC_ACQUIRE);
}

bool IntelGen4Submission::failed(uint32_t sequence) const {
  if (sequence == 0) return false;
  bool found = false;
  for (const uint32_t& f : failures_) found |= __atomic_load_n(&f, __ATOMIC_ACQUIRE) == sequence;
  return found;
}

void IntelGen4Submission::remember_failure(uint32_t sequence) {
  __atomic_store_n(&failures_[failure_next_], sequence, __ATOMIC_RELEASE);
  failure_next_ = (failure_next_ + 1) % kRememberedFailures;
}

MemStatus IntelGen4Submission::start(bool reset_path) {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  EngineStart s;
  s.ring_bytes = ring_.size();
  s.ring_ggtt = static_cast<uint32_t>(ring_.ggtt());
  s.head = ring_.head();
  s.tail = ring_.tail();
  s.status_page = status_address_;
  s.reset_path = reset_path;
  sampled_ = false;
  return engine_.start(s);
}

void IntelGen4Submission::retire() {
  const uint32_t done = completed();
  while (count_ != 0) {
    const Pending& p = slot(0);
    if (!sequence_passed(done, p.sequence)) break;   // requests complete in order: the rest are later
    (void)ring_.set_head(p.end);                      // an offset the ring itself produced: always valid
    first_ = (first_ + 1) % kMaxPending;
    --count_;
  }
}

MemStatus IntelGen4Submission::reserve(uint32_t dwords, IntelMemCommandWriter* writer) {
  MemStatus status = ring_.begin(dwords, writer);
  if (status != MemStatus::NoSpace) return status;
  retire();
  status = ring_.begin(dwords, writer);
  if (status != MemStatus::NoSpace) return status;
  // 10.3: the driver's record of HEAD is not enough; read the register. It never runs past the end of a submitted request, so it is
  // safe to take as the software HEAD.
  // A HEAD outside the ring means the register did not answer sensibly (all-ones reads as 0x1FFFFC).
  if (ring_.set_head(engine_.head()) != MemStatus::Ok) [[unlikely]] return MemStatus::Invalid;
  return ring_.begin(dwords, writer);
}

MemStatus IntelGen4Submission::submit(Request request, uint32_t context_tag, uint32_t* sequence) {
  *sequence = 0;
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (request.engine != engine_.engine()) [[unlikely]] return MemStatus::BadArgument;
  if (count_ == kMaxPending) {
    retire();
    if (count_ == kMaxPending) return MemStatus::NoSpace;   // ordinary: wait for the oldest request
  }
  uint32_t next = __atomic_load_n(&next_sequence_, __ATOMIC_ACQUIRE);
  request.sequence = next;
  IntelMemCommandWriter writer;
  const MemStatus reserved = reserve(request_dwords(gen_, request), &writer);
  if (reserved != MemStatus::Ok) return reserved;
  const MemStatus emitted = emit_request(gen_, request, writer);
  if (emitted != MemStatus::Ok) [[unlikely]] {
    ring_.abandon();
    return emitted;
  }
  const MemStatus committed = ring_.commit(writer);
  if (committed != MemStatus::Ok) [[unlikely]] return committed;
  Pending& p = slot(count_);
  p.sequence = next;
  p.end = ring_.tail();
  p.context = context_tag;
  ++count_;
  ++next;
  if (next == 0) next = 1;   // 0 marks "no failure" in the failed list
  __atomic_store_n(&next_sequence_, next, __ATOMIC_RELEASE);
  *sequence = request.sequence;
  // Section 6: the chipset flush before the GPU reads what the CPU wrote. TAIL is written even if the flush fails (the request is in the
  // table now and must reach the hardware or a recovery); the failure is reported.
  const MemStatus flushed = flush_ ? flush_->flush() : MemStatus::Ok;
  const MemStatus tail = engine_.write_tail(ring_.tail());
  if (flushed != MemStatus::Ok) [[unlikely]] return flushed;
  return tail;
}

MemStatus IntelGen4Submission::wait(uint32_t sequence, uint64_t timeout_us, IntelGen4Interrupts* interrupts, IIntelGen4Pump* pump,
                                    bool* failed_out) {
  *failed_out = false;
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (!sequence_passed(last_submitted(), sequence)) [[unlikely]] return MemStatus::BadArgument;
  if (passed(sequence)) {
    *failed_out = failed(sequence);
    return MemStatus::Ok;
  }
  bool waiter = false;
  if (interrupts != nullptr) waiter = interrupts->add_waiter(engine_.engine()) == MemStatus::Ok;
  driver::ITimeSource& time = mmio_.time();
  const uint64_t start = time.now_us();
  MemStatus result = MemStatus::Timeout;
  for (;;) {
    if (pump != nullptr) pump->pump();
    if (passed(sequence)) {   // also the second compare of 14.3, right after the unmask
      result = MemStatus::Ok;
      break;
    }
    if (time.now_us() - start >= timeout_us) break;
    time.delay_us(kWaitStepUs);
  }
  if (waiter) (void)interrupts->remove_waiter(engine_.engine());
  if (result == MemStatus::Ok) *failed_out = failed(sequence);
  return result;
}

MemStatus IntelGen4Submission::check_hang(HangVerdict* verdict) {
  *verdict = HangVerdict::Idle;
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  retire();
  if (count_ == 0) {
    sampled_ = false;
    return MemStatus::Ok;
  }
  const uint32_t acthd = engine_.acthd();
  const uint32_t done = completed();
  if (acthd == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  bool released = false;
  const MemStatus release = engine_.release_ring_wait(&released);
  if (release != MemStatus::Ok) [[unlikely]] return release;
  if (released) {
    *verdict = HangVerdict::RingWaitReleased;
    sampled_ = false;
    return MemStatus::Ok;
  }
  const bool stalled = sampled_ && acthd == last_acthd_ && done == last_completed_;
  sampled_ = true;
  last_acthd_ = acthd;
  last_completed_ = done;
  *verdict = stalled ? HangVerdict::Hung : HangVerdict::Progress;
  return MemStatus::Ok;
}

MemStatus IntelGen4Submission::recover(RecoveryResult* result) {
  *result = RecoveryResult{};
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  retire();
  if (count_ != 0) {
    const Pending guilty = slot(0);
    result->had_guilty = true;
    result->guilty_sequence = guilty.sequence;
    result->guilty_context = guilty.context;
    remember_failure(guilty.sequence);
    write_status_sequence(guilty.sequence);   // the engine is stopped: nothing else writes the page now
    (void)ring_.set_head(guilty.end);
    first_ = (first_ + 1) % kMaxPending;
    --count_;
    result->requeued = count_;
  } else {
    (void)ring_.reset(ring_.tail());   // nothing outstanding: an empty ring at the current tail
  }
  sampled_ = false;
  return start(true);
}

MemStatus IntelGen4Submission::suspend() {
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  retire();
  if (count_ != 0) [[unlikely]] return MemStatus::BadArgument;
  bool idle_timeout = false;
  return engine_.stop(false, &idle_timeout);
}

}  // namespace hardware::intel_gen4
