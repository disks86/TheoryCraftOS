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

#include "AgxChannel.hpp"
#include "AgxBarriers.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::agx {

using namespace channel;

namespace {
bool ring_fits(ByteView ring, uint32_t message_bytes, uint32_t count) {
  return message_bytes != 0 && count >= 2 && ring.size() / message_bytes >= count;
}
}  // namespace

// --- Send

bool AgxTxChannel::valid() const {
  return state_.size() >= layout_.bytes && (driver::dma_bus_address(state_.data()) & 3) == 0 && ring_fits(ring_, message_bytes_, count_);
}

uint32_t* AgxTxChannel::index_at(uint32_t offset) const { return reinterpret_cast<uint32_t*>(state_.subview(offset, 4).data()); }

uint32_t AgxTxChannel::read_index() const { return __atomic_load_n(index_at(layout_.read), __ATOMIC_ACQUIRE); }
uint32_t AgxTxChannel::write_index() const { return __atomic_load_n(index_at(layout_.write), __ATOMIC_ACQUIRE); }

Status AgxTxChannel::send(ConstByteView message, uint32_t* write_index_out) {
  *write_index_out = 0;
  if (!valid() || message.size() > message_bytes_) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  const uint32_t write = __atomic_load_n(index_at(layout_.write), __ATOMIC_RELAXED) % count_;   // ours: only the driver writes it
  const uint32_t next = (write + 1) % count_;
  const uint64_t start = time_.now_us();
  while (__atomic_load_n(index_at(layout_.read), __ATOMIC_ACQUIRE) == next) {
    if (time_.now_us() - start >= kConsumeTimeoutUs) [[unlikely]] return Status::TimedOut;
    time_.delay_us(kFullRetryUs);
  }
  ByteView slot = ring_.subview(uint64_t{write} * message_bytes_, message_bytes_);
  slot.first(message.size()).copy_from(message);
  slot.subview(message.size(), message_bytes_ - message.size()).fill(0);
  system_barrier();   // dsb sy: the message before its index
  __atomic_store_n(index_at(layout_.write), next, __ATOMIC_RELEASE);
  *write_index_out = next;
  return Status::Ok;
}

Status AgxTxChannel::wait_consumed(uint32_t write_index) {
  if (!valid()) [[unlikely]] return Status::Invalid;
  if (write_index >= count_) [[unlikely]] return Status::Invalid;
  const uint64_t start = time_.now_us();
  for (;;) {
    if (consumed(write_index)) return Status::Ok;
    const uint64_t waited = time_.now_us() - start;
    if (waited >= kConsumeTimeoutUs) [[unlikely]] return Status::TimedOut;
    time_.delay_us(waited < kBusyPollUs ? kBusyStepUs : kSleepPollUs);
  }
}

bool AgxTxChannel::consumed(uint32_t target) const {
  // The read index has reached `target` or gone past it: other senders may have queued behind the message since, so the firmware's read
  // index can be beyond `target` without ever having been equal to it while this waited. Measured back from the current write index (read
  // first: both only advance), the message is consumed when no more messages are pending than were queued after it.
  const uint32_t read = read_index() % count_;
  const uint32_t write = write_index() % count_;
  const uint32_t pending = (write + count_ - read) % count_;
  const uint32_t after = (write + count_ - target) % count_;
  return pending <= after;
}

// --- Receive

bool AgxRxChannel::valid() const {
  return state_.size() >= kStateBytes && (driver::dma_bus_address(state_.data()) & 3) == 0 && ring_fits(ring_, message_bytes_, count_);
}

uint32_t* AgxRxChannel::index_at(uint32_t offset) const { return reinterpret_cast<uint32_t*>(state_.subview(offset, 4).data()); }

AgxRxChannel::Receive AgxRxChannel::receive(ByteView out) {
  if (!valid() || out.size() < message_bytes_) [[unlikely]] return Receive::Corrupt;
  const uint32_t write = __atomic_load_n(index_at(kStateWrite), __ATOMIC_ACQUIRE);
  if (write >= count_) [[unlikely]] return Receive::Corrupt;
  if (write == read_) return Receive::Empty;
  read_barrier();   // the message the index announces is read after the index
  out.first(message_bytes_).copy_from(ring_.subview(uint64_t{read_} * message_bytes_, message_bytes_));
  read_ = (read_ + 1) % count_;
  __atomic_store_n(index_at(kStateRead), read_, __ATOMIC_RELEASE);
  return Receive::Message;
}

}  // namespace hardware::agx
