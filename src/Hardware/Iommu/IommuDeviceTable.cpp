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

#include "Hardware/Iommu/IommuDeviceTable.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

namespace {
constexpr uint64_t kPage = 4096, kAddressMask = 0x000FFFFFFFFFF000ull;
constexpr uint32_t kTableWords = kPage / 8, kBuses = 256;

// AMD-Vi device table entry (2.2.2.1), four words.
constexpr uint64_t kAmdValid = 1, kAmdTranslationValid = 2, kAmdReadWrite = uint64_t{3} << 61;
constexpr uint32_t kAmdModeShift = 9, kAmdEntryWords = 4;
constexpr uint32_t kAmdSystemManagementShift = 40;   // (word 1)
// VT-d context entry (9.3), two words: what the first one says about the request, and the address width of the tables in the second.
constexpr uint64_t kVtdPresent = 1, kVtdPassThrough = uint64_t{2} << 2;

// Identity mapped memory of the allocator, as everywhere in src/Hardware/Iommu.
uint64_t address_of(ArrayView<uint64_t> table) { return reinterpret_cast<uint64_t>(table.data()); }
ArrayView<uint64_t> context_table_at(uint64_t root_entry) { return ArrayView<uint64_t>(reinterpret_cast<uint64_t*>(root_entry & kAddressMask), kTableWords); }

void store(uint64_t& slot, uint64_t value) { __atomic_store_n(&slot, value, __ATOMIC_RELEASE); }
uint64_t load(const uint64_t& slot) { return __atomic_load_n(&slot, __ATOMIC_RELAXED); }
}  // namespace

bool IommuDeviceTable::initialize(allocators::IAllocator& allocator, IommuPageFormat format, const IommuPageTable& device_memory,
                                  const IommuPageTable& everything) {
  shutdown();
  allocator_ = &allocator;
  format_ = format;
  device_memory_ = device_memory.root();
  everything_ = everything.ready() ? everything.root() : 0;
  table_ = allocate_view<uint64_t>(allocator, amd() ? kAmdBytes / 8 : kTableWords, kPage);
  if (table_.empty()) [[unlikely]] return false;
  table_.fill(0);
  if (amd()) {
    for (uint32_t id = 0; id <= 0xFFFF; ++id)
      if (!set(static_cast<uint16_t>(id), DmaAccess::DeviceMemory)) [[unlikely]] return false;
    return true;
  }
  shared_ = allocate_view<uint64_t>(allocator, kTableWords, kPage);
  if (shared_.empty()) [[unlikely]] {
    shutdown();
    return false;
  }
  for (uint64_t i = 0; i < kTableWords; i += 2) write_context(shared_.subview(i, 2), DmaAccess::DeviceMemory);
  iommu_publish(shared_.data(), kPage, format_.coherent);
  for (uint32_t bus = 0; bus < kBuses; ++bus) table_[bus * 2] = address_of(shared_) | kVtdPresent;
  iommu_publish(table_.data(), kPage, format_.coherent);
  return true;
}

void IommuDeviceTable::shutdown() {
  if (!allocator_) return;
  if (!amd() && !shared_.empty()) {
    for (uint32_t bus = 0; bus < kBuses; ++bus) {
      ArrayView<uint64_t> contexts = context_table_at(table_[bus * 2]);
      if (contexts.data() != shared_.data()) release_view(*allocator_, contexts);
    }
  }
  release_view(*allocator_, shared_);
  release_view(*allocator_, table_);
  allocator_ = nullptr;
}

uint64_t IommuDeviceTable::root() const { return address_of(table_); }

// The entry is not valid while its halves do not fit together: a request in between is refused, and the device is not in use at that moment.
void IommuDeviceTable::write_context(ArrayView<uint64_t> entry, DmaAccess access) const {
  const bool all = access == DmaAccess::Everything;
  const uint64_t width = format_.levels - 2;   // 1: 39 bits, 3 levels; 2: 48 bits, 4 levels
  const uint64_t domain = all ? kIommuDomainEverything : kIommuDomainDeviceMemory;
  const uint64_t low = !all ? device_memory_ : everything_ ? everything_ : kVtdPassThrough;
  store(entry[0], 0);
  iommu_publish(entry.data(), 16, format_.coherent);
  store(entry[1], width | (domain << 8));
  iommu_publish(entry.data(), 16, format_.coherent);
  store(entry[0], low | kVtdPresent);
  iommu_publish(entry.data(), 16, format_.coherent);
}

ArrayView<uint64_t> IommuDeviceTable::allocate_spare(allocators::IAllocator& allocator) { return allocate_view<uint64_t>(allocator, kTableWords, kPage); }

bool IommuDeviceTable::set(uint16_t requester, DmaAccess access) {
  ArrayView<uint64_t> none;
  if (set(requester, access, &none)) return true;
  ArrayView<uint64_t> spare = allocate_spare(*allocator_);
  return !spare.empty() && set(requester, access, &spare);
}

bool IommuDeviceTable::set(uint16_t requester, DmaAccess access, ArrayView<uint64_t>* spare) {
  const bool all = access == DmaAccess::Everything;
  if (amd()) {
    const ArrayView<uint64_t> entry = table_.subview(uint64_t{requester} * kAmdEntryWords, kAmdEntryWords);
    const uint64_t kept = load(entry[1]) & (uint64_t{3} << kAmdSystemManagementShift);
    // (mode 0: no translation. An entry that is not valid would let everything through, so the old one stays valid until the new one is there.)
    store(entry[1], kept | (all ? kIommuDomainEverything : kIommuDomainDeviceMemory));
    store(entry[0], kAmdValid | kAmdTranslationValid | kAmdReadWrite | (all ? 0 : device_memory_ | (uint64_t{format_.levels} << kAmdModeShift)));
    return true;
  }
  const uint32_t bus = requester >> 8;
  ArrayView<uint64_t> contexts = context_table_at(table_[bus * 2]);
  if (contexts.data() == shared_.data()) {
    if (!all) return true;
    if (spare->size() != kTableWords) return false;
    contexts = *spare;
    if (!contexts.copy_from(shared_)) [[unlikely]] return false;
    *spare = {};
    write_context(contexts.subview((requester & 0xFFu) * 2, 2), access);
    iommu_publish(contexts.data(), kPage, format_.coherent);
    store(table_[bus * 2], address_of(contexts) | kVtdPresent);
    iommu_publish(&table_[bus * 2], 8, format_.coherent);
    return true;
  }
  write_context(contexts.subview((requester & 0xFFu) * 2, 2), access);
  return true;
}

DmaAccess IommuDeviceTable::access(uint16_t requester) const {
  if (amd()) return ((load(table_[uint64_t{requester} * kAmdEntryWords]) >> kAmdModeShift) & 7) ? DmaAccess::DeviceMemory : DmaAccess::Everything;
  const ArrayView<uint64_t> contexts = context_table_at(table_[(requester >> 8) * 2]);
  return ((load(contexts[(requester & 0xFFu) * 2 + 1]) >> 8) & 0xFFFF) == kIommuDomainEverything ? DmaAccess::Everything : DmaAccess::DeviceMemory;
}

void IommuDeviceTable::set_message_settings(uint16_t first, uint16_t last, uint8_t settings) {
  if (!amd() || table_.empty()) return;
  const uint64_t s = settings;
  // INIT, external interrupt and NMI (bits 0 to 2 of the setting), LINT0 and LINT1 (6 and 7) in word 2; system management messages (4 and 5) in word 1
  const uint64_t passed = ((s & 7) << 56) | (((s >> 6) & 3) << 62), management = ((s >> 4) & 3) << kAmdSystemManagementShift;
  for (uint32_t id = first; id <= last; ++id) {
    const ArrayView<uint64_t> entry = table_.subview(uint64_t{id} * kAmdEntryWords, kAmdEntryWords);
    entry[1] |= management;
    entry[2] |= passed;
  }
}

}  // namespace hardware
