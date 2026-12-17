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

#include "Hardware/Iommu/IommuUnit.hpp"
#include "Utility/AllocatedView.hpp"
#include <initializer_list>

namespace hardware {

namespace {
constexpr uint64_t kQueueBytes = 4096, kEntryBytes = 16;
constexpr uint32_t kEntries = kQueueBytes / kEntryBytes, kWords = kEntryBytes / 4;

constexpr uint64_t kDeviceTable = 0x00, kCommandBuffer = 0x08, kEventLog = 0x10, kControl = 0x18, kExclusionBase = 0x20, kExclusionLimit = 0x28,
                   kExtendedFeatures = 0x30, kCommandHead = 0x2000, kCommandTail = 0x2008, kEventHead = 0x2010, kEventTail = 0x2018, kStatus = 0x2020;
constexpr uint64_t kEnable = 1u << 0, kTunnel = 1u << 1, kEventLogEnable = 1u << 2, kInvalidationTimeout1s = 4u << 5, kPassPosted = 1u << 8,
                   kResponsePassPosted = 1u << 9, kCoherent = 1u << 10, kIsochronous = 1u << 11, kCommandBufferEnable = 1u << 12;
constexpr uint64_t kFeatureInvalidateAll = 1u << 6;
constexpr uint64_t kLength256 = uint64_t{8} << 56;       // of the command buffer and the event log: 2^8 entries
constexpr uint64_t kDeviceTablePages = 511;             // (2 MiB of 4 KiB pages, less one)
constexpr uint32_t kStatusOverflow = 1u << 0, kStatusEventRunning = 1u << 3;

constexpr uint32_t kCompletionWait = 1u << 28, kInvalidateDevice = 2u << 28, kInvalidatePages = 3u << 28, kInvalidateAll = 8u << 28;
constexpr uint64_t kPagesSize = 1, kPagesDirectories = 2;   // the address says how many pages; tables above them changed as well
constexpr uint32_t kEventIllegalEntry = 1, kEventPageFault = 2;
constexpr uint32_t kAttempts = kDmaRemappingAttempts;

uint64_t address_of(const void* memory) { return reinterpret_cast<uint64_t>(memory); }   // (memory is identity mapped)
}  // namespace

bool AmdViUnit::fail() {
  broken_ = true;
  return false;
}

bool AmdViUnit::start(uint64_t device_table, allocators::IAllocator& allocator) {
  allocator_ = &allocator;
  commands_ = allocate_view<uint32_t>(allocator, kQueueBytes / 4, kQueueBytes);
  events_ = allocate_view<uint32_t>(allocator, kQueueBytes / 4, kQueueBytes);
  done_ = allocate_view<uint64_t>(allocator, 8, 64);
  if (commands_.empty() || events_.empty() || done_.empty()) [[unlikely]] return false;
  commands_.fill(0);
  events_.fill(0);
  done_.fill(0);
  // Off first, with everything the firmware had on (its logs, its interrupt remapping): the addresses may only change then.
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::AmdVi, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return fail();
  registers_.write64(kControl, 0);
  for (uint32_t i = 0; registers_.read32(kStatus) & (kStatusEventRunning | 1u << 4); ++i)
    if (i == kAttempts) [[unlikely]] return fail();
  registers_.write64(kDeviceTable, device_table | kDeviceTablePages);
  registers_.write64(kCommandBuffer, address_of(commands_.data()) | kLength256);
  registers_.write64(kEventLog, address_of(events_.data()) | kLength256);
  for (const uint64_t pointer : {kCommandHead, kCommandTail, kEventHead, kEventTail}) registers_.write64(pointer, 0);
  registers_.write64(kExclusionBase, 0);
  registers_.write64(kExclusionLimit, 0);
  registers_.write32(kStatus, registers_.read32(kStatus));   // (its bits are cleared by writing ones)
  // What the firmware's table asks for (the flags of the IVHD block), and our two queues.
  const uint64_t f = unit_.flags;
  const uint64_t control = kEventLogEnable | kCommandBufferEnable | kInvalidationTimeout1s | kCoherent | ((f & 1) ? kTunnel : 0) |
                           ((f & 2) ? kPassPosted : 0) | ((f & 4) ? kResponsePassPosted : 0) | ((f & 8) ? kIsochronous : 0);
  registers_.write64(kControl, control);
  registers_.write64(kControl, control | kEnable);
  if (!registers_.wait32(kControl, kEnable, kEnable, kAttempts)) [[unlikely]] return fail();
  return flush_all();
}

void AmdViUnit::stop() {
  if (!allocator_) return;
  // (A unit that does not let go keeps its memory: it might still write there.)
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::AmdVi, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return;
  registers_.write64(kControl, 0);
  release_view(*allocator_, commands_);
  release_view(*allocator_, events_);
  release_view(*allocator_, done_);
  allocator_ = nullptr;
}

bool AmdViUnit::command(uint32_t w0, uint32_t w1, uint64_t w23) {
  if (broken_) [[unlikely]] return false;
  const uint32_t next = (tail_ + 1) % kEntries;
  for (uint32_t i = 0; registers_.read32(kCommandHead) / kEntryBytes == next; ++i)   // full
    if (i == kAttempts) [[unlikely]] return fail();
  const ArrayView<uint32_t> slot = commands_.subview(uint64_t{tail_} * kWords, kWords);
  slot[0] = w0;
  slot[1] = w1;
  slot[2] = static_cast<uint32_t>(w23);
  slot[3] = static_cast<uint32_t>(w23 >> 32);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  tail_ = next;
  registers_.write64(kCommandTail, uint64_t{tail_} * kEntryBytes);
  return true;
}

bool AmdViUnit::wait() {
  const uint64_t at = address_of(done_.data()), value = ++sequence_;
  if (!command(static_cast<uint32_t>(at) | 1, static_cast<uint32_t>(at >> 32) | kCompletionWait, value)) [[unlikely]] return false;
  for (uint32_t i = 0; __atomic_load_n(&done_[0], __ATOMIC_ACQUIRE) != value; ++i) {
    if (i == kAttempts) [[unlikely]] return fail();
    (void)registers_.read32(kStatus);   // (about a microsecond)
  }
  return true;
}

bool AmdViUnit::flush_all() {
  if (registers_.read64(kExtendedFeatures) & kFeatureInvalidateAll) return command(0, kInvalidateAll, 0) && wait();
  for (uint32_t id = 0; id <= 0xFFFF; ++id)
    if (!command(id, kInvalidateDevice, 0)) [[unlikely]] return false;
  // The domain numbers are the firmware's too, with other tables: every one is dropped.
  for (uint32_t domain = 0; domain <= 0xFFFF; ++domain)
    if (!command(0, kInvalidatePages | domain, 0x7FFFFFFFFFFFF000ull | kPagesSize | kPagesDirectories)) [[unlikely]] return false;
  return wait();
}

bool AmdViUnit::flush_requester(uint32_t requester) { return command(requester, kInvalidateDevice, 0) && wait(); }

bool AmdViUnit::flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) {
  // One command takes a page, or a naturally aligned power of two of them: then the address bits below the half of the size are ones. The smallest
  // such block around the range.
  uint64_t address = base;
  const uint64_t differ = base ^ (base + bytes - 1);
  if (differ >= 4096) address = ((base | ((uint64_t{1} << (63 - __builtin_clzll(differ))) - 1)) & ~uint64_t{4095}) | kPagesSize;
  return command(0, kInvalidatePages | domain, address | kPagesDirectories) && wait();
}

bool AmdViUnit::next_fault(IommuFault* fault, bool* lost) {
  if (events_.empty()) return false;
  if (registers_.read32(kStatus) & kStatusOverflow) [[unlikely]] {   // the log has stopped: empty it, and start it again
    *lost = true;
    const uint32_t control = registers_.read32(kControl);
    registers_.write32(kControl, control & ~static_cast<uint32_t>(kEventLogEnable));
    (void)registers_.wait32(kStatus, kStatusEventRunning, 0, kAttempts);
    events_.fill(0);
    registers_.write64(kEventHead, 0);
    registers_.write64(kEventTail, 0);
    registers_.write32(kStatus, kStatusOverflow);
    registers_.write32(kControl, control | static_cast<uint32_t>(kEventLogEnable));
    return false;
  }
  const uint32_t head = registers_.read32(kEventHead) / kEntryBytes % kEntries;
  if (head == registers_.read32(kEventTail) / kEntryBytes % kEntries) return false;
  const ArrayView<uint32_t> entry = events_.subview(uint64_t{head} * kWords, kWords);
  uint32_t code = 0;
  for (uint32_t i = 0; i < 1000 && code == 0; ++i) code = __atomic_load_n(&entry[1], __ATOMIC_ACQUIRE) >> 28;   // (the tail may be ahead of the data)
  fault->requester = static_cast<uint16_t>(entry[0]);
  fault->reason = static_cast<uint8_t>(code);
  fault->request = code == kEventPageFault || code == kEventIllegalEntry;
  fault->write = (entry[1] >> 21) & 1;
  fault->address = entry[2] | (uint64_t{entry[3]} << 32);
  entry.fill(0);
  registers_.write64(kEventHead, uint64_t{(head + 1) % kEntries} * kEntryBytes);
  return true;
}

}  // namespace hardware
