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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIvc.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::nv_tegra {

namespace {

// The one place a shared queue word is reached through a pointer: the queues are DMA memory aligned to 64 bytes (initialize() checks it), every offset
// used here is a multiple of 4 inside the queue's header, and the memory lives as long as the channel is initialized. The peer writes the other end's
// words at any time, hence the atomic accesses.
uint32_t* shared_word(ByteView queue, uint32_t offset) { return reinterpret_cast<uint32_t*>(queue.subview(offset, 4).data()); }

uint32_t load(ByteView queue, uint32_t offset) {
  driver::dma_invalidate(queue.subview(offset & ~(ivc::kAlign - 1), ivc::kAlign));
  return __atomic_load_n(shared_word(queue, offset), __ATOMIC_ACQUIRE);
}
void store(ByteView queue, uint32_t offset, uint32_t value) {
  __atomic_store_n(shared_word(queue, offset), value, __ATOMIC_RELEASE);
  driver::dma_clean(queue.subview(offset & ~(ivc::kAlign - 1), ivc::kAlign));
}

bool aligned(ByteView view) { return (driver::dma_bus_address(view.data()) & (ivc::kAlign - 1)) == 0; }

}  // namespace

bool NvTegraIvc::initialize(ByteView rx, ByteView tx, uint32_t frame_bytes, uint32_t frames) {
  const uint64_t bytes = ivc::queue_bytes(frame_bytes, frames);
  if (bytes == 0 || rx.size() != bytes || tx.size() != bytes || !aligned(rx) || !aligned(tx)) [[unlikely]] return false;
  const uint64_t r = driver::dma_bus_address(rx.data()), t = driver::dma_bus_address(tx.data());
  if (r < t + bytes && t < r + bytes) [[unlikely]] return false;   // the queues overlap
  rx_ = rx;
  tx_ = tx;
  frame_bytes_ = frame_bytes;
  frames_ = frames;
  tx_position_ = 0;
  rx_position_ = 0;
  return true;
}

void NvTegraIvc::reset() {
  if (!initialized()) [[unlikely]] return;
  store(tx_, ivc::kTxStateOffset, ivc::kSync);
}

bool NvTegraIvc::notified() {
  if (!initialized()) [[unlikely]] return false;
  const uint32_t peer = load(rx_, ivc::kTxStateOffset);
  const uint32_t own = load(tx_, ivc::kTxStateOffset);
  const bool clear_counters = peer == ivc::kSync || (own == ivc::kSync && peer == ivc::kAck);
  if (clear_counters) {
    // The peer is in SYNC or ACK and does not use the counters this end owns until it sees the new state.
    store(tx_, ivc::kTxCountOffset, 0);
    store(rx_, ivc::kRxCountOffset, 0);
    tx_position_ = 0;
    rx_position_ = 0;
    store(tx_, ivc::kTxStateOffset, peer == ivc::kSync ? ivc::kAck : ivc::kEstablished);
    return true;
  }
  if (own == ivc::kAck) {
    // The peer has left SYNC (it is in ACK or ESTABLISHED): it cleared its counters, as this end did when it moved to ACK.
    store(tx_, ivc::kTxStateOffset, ivc::kEstablished);
    return true;
  }
  return false;
}

bool NvTegraIvc::established() const {
  return initialized() && load(tx_, ivc::kTxStateOffset) == ivc::kEstablished;
}

uint32_t NvTegraIvc::in_flight(ByteView queue) const {
  const uint32_t written = load(queue, ivc::kTxCountOffset);
  const uint32_t taken = load(queue, ivc::kRxCountOffset);
  return written - taken;   // (both counters wrap at 2^32; the difference is what matters)
}

ByteView NvTegraIvc::frame(ByteView queue, uint32_t index) const {
  return queue.subview(ivc::kHeaderBytes + uint64_t{index} * frame_bytes_, frame_bytes_);
}

NvTegraIvc::Result NvTegraIvc::write(ConstByteView message) {
  if (!established()) [[unlikely]] return Result::NotEstablished;
  if (message.size() > max_message_bytes()) [[unlikely]] return Result::TooLarge;
  const uint32_t busy = in_flight(tx_);
  if (busy > frames_) [[unlikely]] return Result::Corrupt;
  if (busy == frames_) return Result::WouldBlock;
  const ByteView slot = frame(tx_, tx_position_);
  const uint32_t length = static_cast<uint32_t>(message.size());
  for (uint32_t i = 0; i < 4; ++i) slot[i] = static_cast<uint8_t>(length >> (8 * i));
  (void)slot.subview(ivc::kMessageHeaderBytes).copy_from(message);   // (fits: checked against max_message_bytes above)
  slot.subview(ivc::kMessageHeaderBytes + length).fill(0);
  driver::dma_clean(slot);
  // The frame is in memory before the count that hands it over.
  store(tx_, ivc::kTxCountOffset, load(tx_, ivc::kTxCountOffset) + 1);
  tx_position_ = tx_position_ + 1 == frames_ ? 0 : tx_position_ + 1;
  return Result::Ok;
}

bool NvTegraIvc::can_read() const {
  if (!established()) return false;
  const uint32_t ready = in_flight(rx_);
  return ready != 0 && ready <= frames_;
}

NvTegraIvc::Result NvTegraIvc::read(ByteView out, uint32_t* length) {
  *length = 0;
  if (!established()) [[unlikely]] return Result::NotEstablished;
  const uint32_t ready = in_flight(rx_);
  if (ready > frames_) [[unlikely]] return Result::Corrupt;
  if (ready == 0) return Result::WouldBlock;
  const ByteView slot = frame(rx_, rx_position_);
  driver::dma_invalidate(slot);
  uint32_t size = 0;
  for (uint32_t i = 0; i < 4; ++i) size |= uint32_t{slot[i]} << (8 * i);
  if (size > max_message_bytes()) [[unlikely]] return Result::Corrupt;
  if (size > out.size()) [[unlikely]] return Result::TooLarge;
  (void)out.copy_from(ConstByteView(slot.subview(ivc::kMessageHeaderBytes, size)));
  // The frame was copied out before its release.
  store(rx_, ivc::kRxCountOffset, load(rx_, ivc::kRxCountOffset) + 1);
  rx_position_ = rx_position_ + 1 == frames_ ? 0 : rx_position_ + 1;
  *length = size;
  return Result::Ok;
}

}  // namespace hardware::nv_tegra
