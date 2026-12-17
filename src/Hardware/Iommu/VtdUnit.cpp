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

namespace hardware {

namespace {
constexpr uint64_t kQueueBytes = 4096, kEntryBytes = 16;
constexpr uint32_t kEntries = kQueueBytes / kEntryBytes;

constexpr uint64_t kCapability = 0x08, kExtended = 0x10, kGlobalCommand = 0x18, kGlobalStatus = 0x1C, kRootTable = 0x20, kContextCommand = 0x28,
                   kFaultStatus = 0x34, kFaultControl = 0x38, kQueueHead = 0x80, kQueueTail = 0x88, kQueueAddress = 0x90;
constexpr uint32_t kTranslation = 1u << 31, kSetRootTable = 1u << 30, kWriteBufferFlush = 1u << 27, kQueueEnable = 1u << 26;
constexpr uint32_t kKeptStatus = 0x96FFFFFF;            // the status without the commands that act once
constexpr uint32_t kFaultMask = 1u << 31, kFaultOverflow = 1u << 0, kQueueErrors = 7u << 4;

constexpr uint64_t kContextGlobal = (uint64_t{1} << 63) | (uint64_t{1} << 61);
constexpr uint64_t kTranslationGo = uint64_t{1} << 63;
constexpr uint64_t kGlobal = 1, kDomain = 2, kPages = 3;   // how much of the translation cache
constexpr uint64_t kQueueContext = 0x1, kQueueTranslation = 0x2, kQueueWait = 0x5;
constexpr uint32_t kAttempts = kDmaRemappingAttempts;

uint64_t address_of(const void* memory) { return reinterpret_cast<uint64_t>(memory); }   // (memory is identity mapped)
uint64_t translation_registers(uint64_t extended) { return ((extended >> 8) & 0x3FF) * 16; }
uint64_t fault_records(uint64_t capability) { return ((capability >> 24) & 0x3FF) * 16; }
uint32_t fault_record_count(uint64_t capability) { return ((capability >> 40) & 0xFF) + 1; }
}  // namespace

VtdUnit::Capabilities VtdUnit::capabilities(const MmioRegion& registers) {
  const uint64_t c = registers.read64(kCapability), e = registers.read64(kExtended);
  Capabilities out;
  out.widths = (c >> 8) & 0x1F;
  out.large_pages = (c >> 34) & 1;
  out.coherent = e & 1;
  out.queue = (e >> 1) & 1;
  out.pass_through = (e >> 6) & 1;
  const uint64_t translation_end = translation_registers(e) + 16, faults_end = fault_records(c) + uint64_t{fault_record_count(c)} * 16;
  const uint64_t end = translation_end > faults_end ? translation_end : faults_end;
  out.register_bytes = end > kDmaRemappingRegisterBytes ? (end + 4095) & ~uint64_t{4095} : kDmaRemappingRegisterBytes;
  return out;
}

bool VtdUnit::fail() {
  broken_ = true;
  return false;
}

bool VtdUnit::global_command(uint32_t bit, bool on) {
  const uint32_t kept = registers_.read32(kGlobalStatus) & kKeptStatus;
  registers_.write32(kGlobalCommand, on ? kept | bit : kept & ~bit);
  return registers_.wait32(kGlobalStatus, bit, on ? bit : 0, kAttempts) || fail();
}

bool VtdUnit::flush_write_buffer() {
  if (!((capability_ >> 4) & 1)) return true;
  registers_.write32(kGlobalCommand, (registers_.read32(kGlobalStatus) & kKeptStatus) | kWriteBufferFlush);
  return registers_.wait32(kGlobalStatus, kWriteBufferFlush, 0, kAttempts) || fail();
}

bool VtdUnit::start(uint64_t device_table, allocators::IAllocator& allocator) {
  allocator_ = &allocator;
  capability_ = registers_.read64(kCapability);
  extended_ = registers_.read64(kExtended);
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::VtD, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return fail();
  if ((registers_.read32(kGlobalStatus) & kQueueEnable) && !global_command(kQueueEnable, false)) [[unlikely]] return false;   // the firmware's queue
  if ((extended_ >> 1) & 1) {
    queue_ = allocate_view<uint64_t>(allocator, kQueueBytes / 8, kQueueBytes);
    done_ = allocate_view<uint32_t>(allocator, 16, 64);
    if (queue_.empty() || done_.empty()) [[unlikely]] return false;
    queue_.fill(0);
    done_.fill(0);
    iommu_publish(queue_.data(), kQueueBytes, coherent_);
    registers_.write64(kQueueTail, 0);
    registers_.write64(kQueueAddress, address_of(queue_.data()));   // (256 entries of 16 bytes)
    if (!global_command(kQueueEnable, true)) [[unlikely]] return false;
    queued_ = true;
  }
  registers_.write32(kFaultControl, kFaultMask);                      // faults are looked for, they do not interrupt
  const uint64_t records = fault_records(capability_);
  for (uint32_t i = 0; i < fault_record_count(capability_); ++i) registers_.write32(records + uint64_t{i} * 16 + 12, 1u << 31);
  registers_.write32(kFaultStatus, kFaultOverflow | kQueueErrors);

  registers_.write64(kRootTable, device_table);                       // (bits 11:10 zero: root and context entries of 128 bits)
  if (!flush_write_buffer()) [[unlikely]] return false;
  registers_.write32(kGlobalCommand, (registers_.read32(kGlobalStatus) & kKeptStatus) | kSetRootTable);
  if (!registers_.wait32(kGlobalStatus, kSetRootTable, kSetRootTable, kAttempts)) [[unlikely]] return fail();
  return flush_contexts() && flush_translations(kGlobal, 0, 0) && global_command(kTranslation, true);
}

void VtdUnit::stop() {
  if (!allocator_) return;
  // (A unit that does not let go keeps its memory: it might still write there.)
  if (turn_off_dma_remapping(DmaRemappingUnit::Kind::VtD, registers_) == DmaRemappingOutcome::Stuck) [[unlikely]] return;
  if (queued_ && !global_command(kQueueEnable, false)) [[unlikely]] return;
  queued_ = false;
  release_view(*allocator_, queue_);
  release_view(*allocator_, done_);
  allocator_ = nullptr;
}

// Puts one request into the queue, with a wait behind it that has the unit write `sequence_` when everything before is done.
bool VtdUnit::queue_command(uint64_t low, uint64_t high) {
  if (broken_) [[unlikely]] return false;
  // (There is always room: the queue is empty when this starts.)
  const uint32_t value = ++sequence_;
  const uint64_t entries[2][2] = {{low, high}, {kQueueWait | (1u << 5) | (1u << 6) | (uint64_t{value} << 32), address_of(done_.data())}};
  for (const uint64_t (&entry)[2] : entries) {
    const ArrayView<uint64_t> slot = queue_.subview(uint64_t{tail_} * 2, 2);
    slot[0] = entry[0];
    slot[1] = entry[1];
    iommu_publish(slot.data(), kEntryBytes, coherent_);
    tail_ = (tail_ + 1) % kEntries;
  }
  registers_.write64(kQueueTail, uint64_t{tail_} * kEntryBytes);
  for (uint32_t i = 0; __atomic_load_n(&done_[0], __ATOMIC_ACQUIRE) != value; ++i) {
    if (i == kAttempts || (registers_.read32(kFaultStatus) & kQueueErrors)) [[unlikely]] return fail();
  }
  return true;
}

bool VtdUnit::flush_contexts() {
  if (broken_) [[unlikely]] return false;
  if (queued_) return queue_command(kQueueContext | (kGlobal << 4), 0);
  registers_.write64(kContextCommand, kContextGlobal);
  return registers_.wait32(kContextCommand + 4, 1u << 31, 0, kAttempts) || fail();
}

// `address_and_order`: for kPages, the first page and (low bits) the power of two of how many.
bool VtdUnit::flush_translations(uint64_t kind, uint16_t domain, uint64_t address_and_order) {
  if (broken_) [[unlikely]] return false;
  const uint64_t drain = (capability_ >> 54) & 3;   // which of writes (bit 0) and reads (bit 1) under way can be waited for
  if (queued_) return queue_command(kQueueTranslation | (kind << 4) | (drain << 6) | (uint64_t{domain} << 16), address_and_order);
  const uint64_t at = translation_registers(extended_);
  if (kind == kPages) registers_.write64(at, address_and_order);
  registers_.write64(at + 8, kTranslationGo | (kind << 60) | (drain << 48) | (uint64_t{domain} << 32));
  return registers_.wait32(at + 12, 1u << 31, 0, kAttempts) || fail();
}

bool VtdUnit::flush_requester(uint16_t requester) {
  (void)requester;   // (all contexts: a bus may have got a table of its own, which changes the root entry)
  return flush_write_buffer() && flush_contexts() && flush_translations(kGlobal, 0, 0);
}

bool VtdUnit::flush_pages(uint16_t domain, uint64_t base, uint64_t bytes) {
  if (!flush_write_buffer()) [[unlikely]] return false;
  // Pages go as a naturally aligned power of two of them, up to a size the unit names: the smallest such block around the range, or the whole domain.
  const uint64_t differ = (base ^ (base + bytes - 1)) >> 12;
  const uint64_t order = differ ? 64 - __builtin_clzll(differ) : 0;
  if (!((capability_ >> 39) & 1) || order > ((capability_ >> 48) & 0x3F)) return flush_translations(kDomain, domain, 0);
  return flush_translations(kPages, domain, (base & ~((uint64_t{4096} << order) - 1)) | order);
}

bool VtdUnit::pages_added(uint16_t domain, uint64_t base, uint64_t bytes) {
  if ((capability_ >> 7) & 1) return flush_pages(domain, base, bytes);   // caching mode: an emulated unit, which remembers what was missing too
  return flush_write_buffer();
}

bool VtdUnit::next_fault(IommuFault* fault, bool* lost) {
  if (!capability_) return false;
  if (registers_.read32(kFaultStatus) & kFaultOverflow) [[unlikely]] {
    *lost = true;
    registers_.write32(kFaultStatus, kFaultOverflow);
  }
  const uint64_t records = fault_records(capability_);
  const uint32_t count = fault_record_count(capability_);
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = records + uint64_t{next_record_ % count} * 16;
    const uint32_t top = registers_.read32(at + 12);
    if (!(top >> 31)) {
      ++next_record_;
      continue;
    }
    fault->requester = static_cast<uint16_t>(registers_.read32(at + 8));
    fault->write = !((top >> 30) & 1);
    fault->reason = static_cast<uint8_t>(top);
    fault->request = true;
    fault->address = registers_.read64(at) & ~uint64_t{4095};
    registers_.write32(at + 12, 1u << 31);   // (cleared by writing a one)
    ++next_record_;
    return true;
  }
  return false;
}

}  // namespace hardware
