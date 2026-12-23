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

#include "AgxMailbox.hpp"
#include "AgxBarriers.hpp"
#include "AgxRegisters.hpp"

namespace hardware::agx {

bool AgxMailbox::valid() const { return asc_.length() >= reg::kMailboxBase + reg::kMailboxBytes; }

void AgxMailbox::start_coprocessor() { asc_.set_bits32(reg::kAscCpuControl, reg::kAscCpuControlRun); }

bool AgxMailbox::coprocessor_running() { return (asc_.read32(reg::kAscCpuControl) & reg::kAscCpuControlRun) != 0; }

Status AgxMailbox::send(MailboxMessage message) {
  kernel::ScopedMutex guard(send_lock_);
  const bool room = driver::IRegisterSpace::poll(time_, kSendTimeoutUs, kSendPollUs,
                                                 [&] { return (asc_.read32(reg::kMailboxBase + reg::kA2iControl) & reg::kControlFull) == 0; });
  if (!room) [[unlikely]] return Status::TimedOut;
  write_barrier();
  asc_.write64(reg::kMailboxBase + reg::kA2iSend0, message.payload);
  asc_.write64(reg::kMailboxBase + reg::kA2iSend1, message.endpoint);
  __atomic_add_fetch(&sent_, 1, __ATOMIC_RELAXED);
  return Status::Ok;
}

bool AgxMailbox::has_message() { return (asc_.read32(reg::kMailboxBase + reg::kI2aControl) & reg::kControlEmpty) == 0; }

bool AgxMailbox::read_fifo(MailboxMessage* out) {
  if (!has_message()) return false;
  const uint64_t payload = asc_.read64(reg::kMailboxBase + reg::kI2aRecv0);
  const uint64_t word1 = asc_.read64(reg::kMailboxBase + reg::kI2aRecv1);
  read_barrier();
  out->payload = payload;
  out->endpoint = static_cast<uint8_t>(word1 & reg::kRecv1EndpointMask);
  return true;
}

bool AgxMailbox::receive(MailboxMessage* out) {
  const uint32_t tail = ring_tail_;   // ours
  if (__atomic_load_n(&ring_head_, __ATOMIC_ACQUIRE) != tail) {
    *out = ring_[tail % kRingEntries];
    __atomic_store_n(&ring_tail_, tail + 1, __ATOMIC_RELEASE);
  } else if (interrupt_driven() || !read_fifo(out)) {
    return false;
  }
  __atomic_add_fetch(&received_, 1, __ATOMIC_RELAXED);
  return true;
}

bool AgxMailbox::drain_from_interrupt() {
  if (!has_message()) return false;   // not ours (or already drained)
  // One producer at a time. The interrupt controller does not deliver one line to two cores at once, but a caller standing in for it
  // (a wait loop) might: the second one leaves the FIFO to the first, which drains until it is empty.
  if (__atomic_exchange_n(&draining_, true, __ATOMIC_ACQUIRE)) return true;
  uint32_t head = ring_head_;
  for (;;) {
    if (head - __atomic_load_n(&ring_tail_, __ATOMIC_ACQUIRE) >= kRingEntries) [[unlikely]] {
      __atomic_add_fetch(&ring_full_, 1, __ATOMIC_RELAXED);
      break;   // the rest stays in the FIFO: the line stays asserted and the routine runs again once the consumer made room
    }
    MailboxMessage message;
    if (!read_fifo(&message)) break;
    ring_[head % kRingEntries] = message;
    ++head;
    __atomic_store_n(&ring_head_, head, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&draining_, false, __ATOMIC_RELEASE);
  return true;
}

// --- Interrupt path

bool AgxMailboxInterrupts::on_interrupt(void* context) {
  AgxMailboxInterrupts* self = static_cast<AgxMailboxInterrupts*>(context);
  if (!self->mailbox_.drain_from_interrupt()) return false;
  self->work_.signal();
  return true;
}

void AgxMailboxInterrupts::start(driver::IInterruptLines* lines, const driver::PlatformInterrupt* recv_not_empty, driver::DeferredWork::Routine dispatch,
                                 void* context) {
  stop();
  fell_back_ = false;
  (void)work_.start("agx-mailbox", dispatch, context);   // false: pumped from poll()
  started_ = true;
  // Interrupt-driven before the line is attached: from the first interrupt on, only the routine reads the FIFO.
  if (lines && recv_not_empty) {
    mailbox_.set_interrupt_driven(true);
    attached_ = lines->attach(recv_not_empty->number, recv_not_empty->level, recv_not_empty->active_high, &on_interrupt, this, "agx-mailbox");
    if (!attached_) mailbox_.set_interrupt_driven(false);
  }
  if (attached_) {
    lines_ = lines;
    line_ = recv_not_empty->number;
  }
  // A message that was waiting before the line was attached raised no interrupt: the first poll() (or the watchdog) finds it.
  if (mailbox_.has_message()) work_.signal();
}

void AgxMailboxInterrupts::detach() {
  if (attached_) lines_->detach(line_, &on_interrupt, this);   // returns when no core is inside the routine
  attached_ = false;
  lines_ = nullptr;
  mailbox_.set_interrupt_driven(false);   // what is still in the ring is taken first by receive()
}

void AgxMailboxInterrupts::stop() {
  detach();
  if (started_) work_.stop();
  started_ = false;
  waiting_ = false;
}

void AgxMailboxInterrupts::poll() {
  if (!started_) return;
  if (attached_) {
    if (!mailbox_.has_message()) {
      waiting_ = false;
    } else if (!waiting_) {
      waiting_ = true;
      waiting_since_ = time_.now_us();
    } else if (time_.now_us() - waiting_since_ >= kInterruptGraceUs) [[unlikely]] {
      detach();   // the line never fired: poll from now on
      fell_back_ = true;
      waiting_ = false;
    }
  }
  if (!attached_ && mailbox_.has_message()) work_.signal();
  if (!work_.threaded()) (void)work_.pump();
}

}  // namespace hardware::agx
