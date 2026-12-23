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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuContextQueue.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_gmu {
namespace {

// The one place the shared queue is seen as 32-bit words. Safe: `bytes` is a 4-byte subview at a multiple of 4 from the start of a buffer
// that init() checked to be 4-byte aligned; the buffer lives as long as the queue object uses it.
uint32_t* queue_word(ByteView bytes) { return reinterpret_cast<uint32_t*>(bytes.data()); }

constexpr uint32_t kDoorbellFirst = 2, kSyncObjectShift = 5, kMaxRingLevel = 4;

}  // namespace

bool build_issue_cmd(const IssueCmd& command, uint32_t sequence, ArrayView<uint32_t> out, uint32_t* dwords) {
  const uint32_t count = static_cast<uint32_t>(command.ibs.size());
  if (command.ibs.size() > kBigIbMaxIbs) [[unlikely]] return false;
  const bool indirect = count > kIssueCmdMaxInlineIbs;
  if (indirect && command.big_ib_list == 0) [[unlikely]] return false;
  if ((command.flags & kIssueProfiling) != 0 && command.profile_address == 0) [[unlikely]] return false;
  const uint32_t length = kIssueCmdFixedDwords + (indirect ? 0 : count * 3);
  if (out.size() < length) [[unlikely]] return false;
  out[0] = HfiHeader::make(kHfiIssueCmd, length, HfiHeader::kTypeCommand, sequence);
  out[1] = command.context;
  out[2] = command.flags | (indirect ? kIssueIndirect : 0u);
  out[3] = command.timestamp;
  out[4] = static_cast<uint32_t>(command.profile_address);
  out[5] = static_cast<uint32_t>(command.profile_address >> 32);
  out[6] = count;
  out[7] = indirect ? command.big_ib_list : 0;
  if (!indirect) {
    uint32_t at = kIssueCmdFixedDwords;
    for (const HwschedIb& ib : command.ibs) {
      out[at] = static_cast<uint32_t>(ib.address);
      out[at + 1] = static_cast<uint32_t>(ib.address >> 32);
      out[at + 2] = ib.dwords;
      at += 3;
    }
  }
  *dwords = length;
  return true;
}

bool write_big_ib_list(ByteView memory, ArrayView<const HwschedIb> ibs) {
  if (ibs.size() > kBigIbMaxIbs || memory.size() / 12 < ibs.size()) [[unlikely]] return false;
  ByteWriter writer(memory);
  for (const HwschedIb& ib : ibs) {
    writer.le32(static_cast<uint32_t>(ib.address));
    writer.le32(static_cast<uint32_t>(ib.address >> 32));
    writer.le32(ib.dwords);
  }
  driver::dma_clean(memory.first(ibs.size() * 12));
  return true;
}

bool submission_doorbell(uint32_t q, bool pending_sync_object, uint32_t* bit) {
  if (q > kMaxRingLevel) [[unlikely]] return false;
  *bit = kDoorbellFirst + q + (pending_sync_object ? kSyncObjectShift : 0u);
  return true;
}

bool AdrenoGmuContextQueue::init(ByteView memory, uint32_t gmu_address, uint32_t hw_fence_buffer, uint32_t hw_fence_bytes) {
  memory_ = ByteView();
  if (memory.size() < kBytes || (driver::dma_bus_address(memory.data()) & 3) != 0 || (gmu_address & 3) != 0 ||
      gmu_address > UINT32_MAX - (kBytes - 1)) [[unlikely]] {
    return false;
  }
  memory_ = memory.first(kBytes);
  gmu_address_ = gmu_address;
  memory_.fill(0);
  store(kVersion * 4, 0);
  store(kStartAddress * 4, gmu_address + kHeaderDwords * 4);
  store(kSizeDwords * 4, kDataDwords);
  store(kHwFenceBuffer * 4, hw_fence_buffer);
  store(kHwFenceBytes * 4, hw_fence_bytes);
  driver::dma_clean(memory_);
  return true;
}

uint32_t AdrenoGmuContextQueue::load(uint32_t byte_offset) const {
  const ByteView word = memory_.subview(byte_offset, 4);
  driver::dma_invalidate(word);
  return __atomic_load_n(queue_word(word), __ATOMIC_ACQUIRE);
}

void AdrenoGmuContextQueue::store(uint32_t byte_offset, uint32_t value) {
  __atomic_store_n(queue_word(memory_.subview(byte_offset, 4)), value, __ATOMIC_RELEASE);
}

uint32_t AdrenoGmuContextQueue::field(HeaderField field) const { return ready() ? load(field * 4) : 0; }

uint32_t AdrenoGmuContextQueue::data_word(uint32_t index) const {
  return ready() && index < kDataDwords ? load((kHeaderDwords + index) * 4) : 0;
}

AdrenoGmuContextQueue::Status AdrenoGmuContextQueue::free_dwords(uint32_t* out) const {
  if (!ready()) [[unlikely]] return Status::NotReady;
  const uint32_t read = load(kReadIndex * 4);
  const uint32_t write = load(kWriteIndex * 4);
  if (read >= kDataDwords || write >= kDataDwords) [[unlikely]] return Status::Corrupt;
  *out = write >= read ? kDataDwords - (write - read) : read - write;
  return Status::Ok;
}

AdrenoGmuContextQueue::Status AdrenoGmuContextQueue::write(ArrayView<const uint32_t> message) {
  if (!ready()) [[unlikely]] return Status::NotReady;
  if (message.empty() || message.size() > kIssueCmdMaxDwords) [[unlikely]] return Status::TooLarge;
  uint32_t space = 0;
  const Status status = free_dwords(&space);
  if (status != Status::Ok) [[unlikely]] return status;
  const uint32_t length = static_cast<uint32_t>(message.size());
  const uint32_t padded = (length + 3) & ~3u;
  // As KGSL: full unless strictly more room than the padded message, so the write index never catches up with the read index.
  if (space <= padded) return Status::Full;
  const uint32_t first = load(kWriteIndex * 4);
  uint32_t write = first;
  for (uint32_t i = 0; i < padded; ++i) {
    store((kHeaderDwords + write) * 4, i < length ? message[i] : kPadding);
    write = write + 1 == kDataDwords ? 0 : write + 1;
  }
  // Clean what was written: one run up to the end of the data area, and the wrapped rest from its start.
  const uint32_t before_end = kDataDwords - first < padded ? kDataDwords - first : padded;
  driver::dma_clean(memory_.subview((kHeaderDwords + first) * 4, before_end * 4));
  if (padded > before_end) driver::dma_clean(memory_.subview(kHeaderDwords * 4, (padded - before_end) * 4));
  // The message words reach memory before the index that publishes them.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  store(kWriteIndex * 4, write);
  driver::dma_clean(memory_.subview(kWriteIndex * 4, 4));
  return Status::Ok;
}

}  // namespace hardware::adreno_gmu
