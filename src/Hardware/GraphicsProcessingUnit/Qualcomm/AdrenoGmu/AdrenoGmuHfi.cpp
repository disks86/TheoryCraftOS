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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfi.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::adreno_gmu {
namespace {

// The one place shared HFI memory is seen as 32-bit words. Safe: `bytes` is a 4-byte subview of the buffer at a multiple of 4 from its start,
// and init() refused a buffer that is not 4-byte aligned, so the word is aligned; the memory lives as long as the queue object uses it.
uint32_t* shared_word(ByteView bytes) { return reinterpret_cast<uint32_t*>(bytes.data()); }

}  // namespace

bool AdrenoGmuHfiQueues::init(ByteView memory, uint32_t gmu_address, HfiVersion version) {
  memory_ = ByteView();
  if (memory.size() < kBufferBytes || (driver::dma_bus_address(memory.data()) & 3) != 0 || (gmu_address & 3) != 0 ||
      gmu_address > UINT32_MAX - (kBufferBytes - 1)) [[unlikely]] {
    return false;
  }
  memory_ = memory.first(kBufferBytes);
  gmu_address_ = gmu_address;
  version_ = version;
  memory_.first(0x1000).fill(0);
  // Queue table header (section 9.2).
  store(0, 0);
  store(4, kTableSizeField);
  store(8, kTableHeaderDwords);
  store(12, kQueueHeaderDwords);
  store(16, kQueueCount);
  store(20, kQueueCount);
  for (uint32_t q = 0; q < kQueueCount; ++q) {
    const Queue queue = static_cast<Queue>(q);
    set_field(queue, kStatus, 1);
    set_field(queue, kAddress, gmu_address + data_offset(queue));
    set_field(queue, kType, (10u << 8) | queue_id(queue));
    set_field(queue, kSize, kQueueDwords);
    set_field(queue, kMessageSize, 0);
    set_field(queue, kDropped, 0);
    set_field(queue, kRxWatermark, 1);
    set_field(queue, kTxWatermark, 1);
    set_field(queue, kRxRequest, 1);
    set_field(queue, kTxRequest, 0);
    set_field(queue, kReadIndex, 0);
    set_field(queue, kWriteIndex, 0);
  }
  clean(0, 0x1000);
  return true;
}

uint32_t AdrenoGmuHfiQueues::queue_id(Queue queue) const {
  if (version_ == HfiVersion::V1 && queue != kCommand) return queue == kResponse ? 4u : 5u;
  return queue;
}

uint32_t AdrenoGmuHfiQueues::load(uint32_t byte_offset) const {
  return __atomic_load_n(shared_word(memory_.subview(byte_offset, 4)), __ATOMIC_ACQUIRE);
}

void AdrenoGmuHfiQueues::store(uint32_t byte_offset, uint32_t value) {
  __atomic_store_n(shared_word(memory_.subview(byte_offset, 4)), value, __ATOMIC_RELEASE);
}

void AdrenoGmuHfiQueues::clean(uint32_t byte_offset, uint32_t bytes) const { driver::dma_clean(memory_.subview(byte_offset, bytes)); }
void AdrenoGmuHfiQueues::invalidate(uint32_t byte_offset, uint32_t bytes) const { driver::dma_invalidate(memory_.subview(byte_offset, bytes)); }

uint32_t AdrenoGmuHfiQueues::field(Queue queue, HeaderField field) const {
  if (!ready() || queue >= kQueueCount) [[unlikely]] return 0;
  invalidate(header_offset(queue) + field * 4, 4);
  return load(header_offset(queue) + field * 4);
}

uint32_t AdrenoGmuHfiQueues::table_word(uint32_t index) const {
  if (!ready() || index >= kTableHeaderDwords) [[unlikely]] return 0;
  return load(index * 4);
}

AdrenoGmuHfiQueues::Status AdrenoGmuHfiQueues::write(Queue queue, ArrayView<const uint32_t> message) {
  if (!ready() || queue >= kQueueCount) [[unlikely]] return Status::NotReady;
  if (message.empty() || message.size() > 0xff) [[unlikely]] return Status::TooLarge;
  const uint32_t header = header_offset(queue);
  invalidate(header, kQueueHeaderDwords * 4);
  const uint32_t read = load(header + kReadIndex * 4);
  const uint32_t write = load(header + kWriteIndex * 4);
  if (read >= kQueueDwords || write >= kQueueDwords) [[unlikely]] return Status::Corrupt;
  const uint32_t length = static_cast<uint32_t>(message.size());
  // HFI v2 pads to a multiple of 4 dwords; the padding needs room too, or it would run over the reader's index.
  const uint32_t padded = version_ == HfiVersion::V2 ? (length + 3) & ~3u : length;
  const uint32_t free = (read - write - 1) & (kQueueDwords - 1);
  if (free < padded) {   // (a full queue is an outcome the GMU's pace can produce: no hint)
    set_field(queue, kDropped, load(header + kDropped * 4) + 1);
    clean(header + kDropped * 4, 4);
    return Status::Full;
  }
  const uint32_t data = data_offset(queue);
  uint32_t at = write;
  for (const uint32_t word : message) {
    store(data + at * 4, word);
    at = (at + 1) & (kQueueDwords - 1);
  }
  for (uint32_t i = length; i < padded; ++i) {
    store(data + at * 4, kPadding);
    at = (at + 1) & (kQueueDwords - 1);
  }
  clean(data, kQueueDwords * 4);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the words before the index (section 10.2 step 4)
  store(header + kWriteIndex * 4, at);
  clean(header + kWriteIndex * 4, 4);
  return Status::Ok;
}

AdrenoGmuHfiQueues::Status AdrenoGmuHfiQueues::read(Queue queue, ArrayView<uint32_t> out, uint32_t* dwords) {
  *dwords = 0;
  if (!ready() || queue >= kQueueCount) [[unlikely]] return Status::NotReady;
  const uint32_t header = header_offset(queue);
  invalidate(header, kQueueHeaderDwords * 4);
  const uint32_t read = load(header + kReadIndex * 4);
  const uint32_t write = load(header + kWriteIndex * 4);
  if (read >= kQueueDwords || write >= kQueueDwords) [[unlikely]] return Status::Corrupt;
  if (read == write) {
    set_field(queue, kRxRequest, 1);
    clean(header + kRxRequest * 4, 4);
    return Status::Empty;
  }
  const uint32_t data = data_offset(queue);
  invalidate(data, kQueueDwords * 4);
  const uint32_t first = load(data + read * 4);
  const uint32_t length = HfiHeader::dwords(first);
  const uint32_t available = (write - read) & (kQueueDwords - 1);
  if (length == 0 || length > available) [[unlikely]] return Status::Corrupt;
  if (length > out.size()) [[unlikely]] return Status::TooLarge;   // "a size larger than the reader's buffer means corrupted memory"
  uint32_t at = read;
  for (uint32_t i = 0; i < length; ++i) {
    out[i] = load(data + at * 4);
    at = (at + 1) & (kQueueDwords - 1);
  }
  if (version_ == HfiVersion::V2) at = ((at + 3) & ~3u) & (kQueueDwords - 1);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the words are read before the index frees them
  store(header + kReadIndex * 4, at);
  clean(header + kReadIndex * 4, 4);
  *dwords = length;
  return Status::Ok;
}

void AdrenoGmuHfiQueues::reset_indices() {
  if (!ready()) return;
  for (uint32_t q = 0; q < kQueueCount; ++q) {
    set_field(static_cast<Queue>(q), kReadIndex, 0);
    set_field(static_cast<Queue>(q), kWriteIndex, 0);
  }
  clean(0, 0x1000);
}

}  // namespace hardware::adreno_gmu
