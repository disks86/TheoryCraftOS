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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnIommu.hpp"

namespace hardware::rknn {

using namespace iommu;

const char* iommu_status_name(IommuStatus status) {
  static constexpr const char* kNames[] = {"ok",
                                           "the IOMMU does not respond",
                                           "the IOMMU did not reset",
                                           "the IOMMU did not stall",
                                           "the IOMMU did not enable paging",
                                           "the IOMMU did not leave stall",
                                           "the IOMMU did not disable paging",
                                           "no address space",
                                           "too many IOMMUs on one address space"};
  const uint32_t index = static_cast<uint32_t>(status);
  return ArrayView<const char* const>(kNames)[index < sizeof(kNames) / sizeof(kNames[0]) ? index : 1];
}

// --- RknnAddressSpace

namespace {
constexpr uint64_t kFirstIova = kPageBytes;
constexpr uint64_t kIovaBytes = (uint64_t{1} << 32) - 2 * uint64_t{kPageBytes};
}  // namespace

bool RknnAddressSpace::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (builder_.ready()) return true;
  if (!builder_.initialize(RknnPageFormat::shape())) [[unlikely]] return false;
  if (builder_.root() >= kPhysicalAddressLimit || !ranges_.reset(kFirstIova, kIovaBytes)) [[unlikely]] {
    builder_.shutdown();
    return false;
  }
  return true;
}

bool RknnAddressSpace::ready() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.ready();
}

uint64_t RknnAddressSpace::directory() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.root();
}

bool RknnAddressSpace::map(uint64_t physical, uint64_t bytes, uint32_t* iova) {
  *iova = 0;
  if (bytes == 0 || bytes > kIovaBytes || (physical & (kPageBytes - 1)) != 0) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kPageBytes - 1) & ~uint64_t{kPageBytes - 1};
  if (physical >= kPhysicalAddressLimit || rounded > kPhysicalAddressLimit - physical) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return false;
  const Optional<uint64_t> at = ranges_.allocate(rounded, kPageBytes);
  if (!at) [[unlikely]] return false;
  if (builder_.map(*at, physical, rounded, kEntryReadable | kEntryWritable) != driver::PageTableBuilder::Result::Done) [[unlikely]] {
    (void)ranges_.release(*at);   // (just allocated: it is there)
    return false;
  }
  const uint32_t first = static_cast<uint32_t>(*at);
  const uint32_t last = static_cast<uint32_t>(*at + rounded - kPageBytes);
  // Only the first and the last page can share a cached table entry with an older mapping.
  for (RknnIommu* attached : attached_) {
    if (!attached) continue;
    attached->zap(first);
    if (last != first) attached->zap(last);
  }
  *iova = first;
  return true;
}

bool RknnAddressSpace::unmap(uint32_t iova, uint64_t bytes) {
  if (bytes == 0 || bytes > kIovaBytes) [[unlikely]] return false;
  const uint64_t rounded = (bytes + kPageBytes - 1) & ~uint64_t{kPageBytes - 1};
  kernel::ScopedMutex guard(mutex_);
  const Optional<RangeAllocator<kMaxMappings>::Range> range = ranges_.allocation_containing(iova);
  if (!range || range->start != iova || range->bytes != rounded) [[unlikely]] return false;
  if (!builder_.unmap(iova, rounded)) [[unlikely]] return false;
  (void)ranges_.release(iova);   // (found above; the free table has room for one range per allocation)
  for (RknnIommu* attached : attached_) {
    if (!attached) continue;
    for (uint64_t offset = 0; offset < rounded; offset += kPageBytes) attached->zap(static_cast<uint32_t>(iova + offset));
  }
  return true;
}

Optional<uint64_t> RknnAddressSpace::translate(uint32_t iova) const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.translate(iova);
}

uint32_t RknnAddressSpace::mapping_count() const {
  kernel::ScopedMutex guard(mutex_);
  return ranges_.allocation_count();
}

uint64_t RknnAddressSpace::free_bytes() const {
  kernel::ScopedMutex guard(mutex_);
  return ranges_.free_bytes();
}

uint32_t RknnAddressSpace::table_count() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.table_count();
}

bool RknnAddressSpace::attach(RknnIommu* iommu) {
  kernel::ScopedMutex guard(mutex_);
  RknnIommu** free_slot = nullptr;
  for (RknnIommu*& slot : attached_) {
    if (slot == iommu) return true;
    if (!slot && !free_slot) free_slot = &slot;
  }
  if (!free_slot) [[unlikely]] return false;
  *free_slot = iommu;
  return true;
}

void RknnAddressSpace::detach(RknnIommu* iommu) {
  kernel::ScopedMutex guard(mutex_);
  for (RknnIommu*& slot : attached_)
    if (slot == iommu) slot = nullptr;
}

// --- RknnIommu

RknnIommu::RknnIommu(ArrayView<driver::IRegisterSpace* const> instances, driver::ITimeSource& time) : time_(time) {
  for (driver::IRegisterSpace* instance : instances) {
    if (instance && count_ < kMaxInstances) instances_[count_++] = instance;
  }
}

void RknnIommu::command(uint32_t value) {
  each([value](driver::IRegisterSpace& mmu) { mmu.write32(kCommand, value); });
}

bool RknnIommu::poll_status(uint32_t mask, uint32_t expected) {
  return driver::IRegisterSpace::poll(time_, kPollLimitUs, kPollIntervalUs, [&] {
    bool all = true;
    for (uint32_t i = 0; i < count_; ++i) all &= (instances_[i]->read32(kStatus) & mask) == expected;
    return all;
  });
}

// Step 1. Stall exists only while paging is on; an instance with a fault pending never stalls, so a fault the firmware left is acknowledged first.
bool RknnIommu::stall() {
  bool any_paging = false, all_stalled = true;
  each([&](driver::IRegisterSpace& mmu) {
    const uint32_t status = mmu.read32(kStatus);
    any_paging |= (status & kStatusPagingEnabled) != 0;
    all_stalled &= (status & kStatusStallActive) != 0;
  });
  if (!any_paging || all_stalled) return true;
  each([](driver::IRegisterSpace& mmu) {
    if (mmu.read32(kStatus) & kStatusPageFaultActive) mmu.write32(kCommand, kCommandPageFaultDone);
  });
  command(kCommandEnableStall);
  return poll_status(kStatusStallActive, kStatusStallActive);
}

bool RknnIommu::unstall() {
  bool any_stalled = false;
  each([&](driver::IRegisterSpace& mmu) { any_stalled |= (mmu.read32(kStatus) & kStatusStallActive) != 0; });
  if (!any_stalled) return true;
  command(kCommandDisableStall);
  return poll_status(kStatusStallActive, 0);
}

// Step 2.
IommuStatus RknnIommu::force_reset() {
  bool alive = true;
  each([&](driver::IRegisterSpace& mmu) {
    mmu.write32(kDteAddr, kResetTestPattern);
    alive &= mmu.read32(kDteAddr) == kResetTestPattern;
  });
  if (!alive) [[unlikely]] return IommuStatus::NotResponding;
  command(kCommandForceReset);
  const auto all_zero = [&] {
    bool zero = true;
    for (uint32_t i = 0; i < count_; ++i) zero &= instances_[i]->read32(kDteAddr) == 0;
    return zero;
  };
  if (all_zero()) return IommuStatus::Ok;
  time_.delay_us(kResetSecondLookUs);
  return all_zero() ? IommuStatus::Ok : IommuStatus::ResetFailed;
}

IommuStatus RknnIommu::enable(RknnAddressSpace& space) {
  const uint64_t directory = space.directory();
  if (count_ == 0 || directory == 0 || directory >= kPhysicalAddressLimit) [[unlikely]] return IommuStatus::NoAddressSpace;
  if (enabled()) (void)disable();   // (a second enable moves the IOMMU to the new space)
  if (!space.attach(this)) [[unlikely]] return IommuStatus::TooManyAttached;
  __atomic_store_n(&armed_, true, __ATOMIC_RELEASE);
  IommuStatus status = IommuStatus::Ok;
  if (!stall()) [[unlikely]] status = IommuStatus::StallTimeout;
  if (status == IommuStatus::Ok && !skip_reset_) status = force_reset();
  if (status == IommuStatus::Ok) {
    // Step 3. DTE_ADDR takes the directory as a directory entry would point at it, valid bit included.
    const uint32_t dte = pack_address(directory) | kEntryValid;
    each([dte](driver::IRegisterSpace& mmu) {
      mmu.write32(kDteAddr, dte);
      mmu.write32(kCommand, kCommandZapCache);
      mmu.write32(kIntMask, kInterruptPageFault | kInterruptBusError);
      mmu.set_bits32(kAutoGating, kAutoGatingDisableFetchLimit);
    });
    // Step 4.
    command(kCommandEnablePaging);
    if (!poll_status(kStatusPagingEnabled, kStatusPagingEnabled)) [[unlikely]] status = IommuStatus::EnableTimeout;
  }
  // Step 5.
  if (status == IommuStatus::Ok && !unstall()) [[unlikely]] status = IommuStatus::UnstallTimeout;
  if (status != IommuStatus::Ok) [[unlikely]] {
    each([](driver::IRegisterSpace& mmu) { mmu.write32(kIntMask, 0); });
    __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
    space.detach(this);
    return status;
  }
  space_ = &space;
  __atomic_store_n(&enabled_, true, __ATOMIC_RELEASE);
  return IommuStatus::Ok;
}

IommuStatus RknnIommu::disable() {
  if (!__atomic_load_n(&armed_, __ATOMIC_ACQUIRE)) return IommuStatus::Ok;
  __atomic_store_n(&enabled_, false, __ATOMIC_RELEASE);   // no more zaps
  IommuStatus status = IommuStatus::Ok;
  if (!stall()) [[unlikely]] status = IommuStatus::StallTimeout;
  command(kCommandDisablePaging);
  if (!poll_status(kStatusPagingEnabled, 0) && status == IommuStatus::Ok) [[unlikely]] status = IommuStatus::DisableTimeout;
  each([](driver::IRegisterSpace& mmu) {
    mmu.write32(kIntMask, 0);
    mmu.write32(kDteAddr, 0);
  });
  if (!unstall() && status == IommuStatus::Ok) [[unlikely]] status = IommuStatus::UnstallTimeout;
  __atomic_store_n(&armed_, false, __ATOMIC_RELEASE);
  if (space_) space_->detach(this);
  space_ = nullptr;
  return status;
}

void RknnIommu::zap_all() {
  if (!enabled()) return;
  command(kCommandZapCache);
}

void RknnIommu::zap(uint32_t iova) {
  if (!enabled()) return;
  each([iova](driver::IRegisterSpace& mmu) { mmu.write32(kZapOneLine, iova); });
}

bool RknnIommu::handle_interrupt() {
  if (!__atomic_load_n(&armed_, __ATOMIC_ACQUIRE)) return false;
  bool handled = false;
  for (uint32_t i = 0; i < count_; ++i) {
    driver::IRegisterSpace& mmu = *instances_[i];
    const uint32_t status = mmu.read32(kIntStatus);
    if (status == 0 || status == ~uint32_t{0}) continue;   // not this instance's (all-ones: it lost its clock; nothing to acknowledge)
    handled = true;
    if (status & kInterruptPageFault) {
      const uint32_t address = mmu.read32(kPageFaultAddr);
      const bool write = (mmu.read32(kStatus) & kStatusPageFaultIsWrite) != 0;
      __atomic_store_n(&last_fault_, uint64_t{address} | uint64_t{write} << 32 | uint64_t{1} << 33, __ATOMIC_RELEASE);
      __atomic_fetch_add(&faults_, 1u, __ATOMIC_ACQ_REL);
      mmu.write32(kCommand, kCommandZapCache);
      mmu.write32(kCommand, kCommandPageFaultDone);
    }
    if (status & kInterruptBusError) __atomic_fetch_add(&bus_errors_, 1u, __ATOMIC_ACQ_REL);
    mmu.write32(kIntClear, status);
  }
  return handled;
}

IommuFault RknnIommu::last_fault() const {
  const uint64_t word = __atomic_load_n(&last_fault_, __ATOMIC_ACQUIRE);
  IommuFault fault;
  fault.address = static_cast<uint32_t>(word);
  fault.write = ((word >> 32) & 1u) != 0;
  fault.valid = ((word >> 33) & 1u) != 0;
  return fault;
}

}  // namespace hardware::rknn
