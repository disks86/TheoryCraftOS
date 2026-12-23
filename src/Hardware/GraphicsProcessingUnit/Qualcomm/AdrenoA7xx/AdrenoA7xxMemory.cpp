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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxMemory.hpp"

namespace hardware::adreno_a7xx {

namespace {

bool contains(const adreno_cs::VaRange& range, uint64_t address) {
  return range.bytes != 0 && address >= range.start && address - range.start < range.bytes;
}

// `bytes` rounded up to whole pages; false for 0 or a size that wraps.
[[nodiscard]] bool page_round(uint64_t bytes, uint64_t* out) {
  if (bytes == 0 || bytes > ~uint64_t{0} - (kGpuPage - 1)) [[unlikely]] return false;
  *out = (bytes + kGpuPage - 1) & ~(kGpuPage - 1);
  return true;
}

}  // namespace

const char* memory_status_name(MemoryStatus status) {
  static constexpr const char* kNames[] = {"ok", "out of memory", "bad SMMU configuration", "not initialized", "no context bank",
                                           "TLB flush timed out"};
  const uint32_t index = static_cast<uint32_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// ------------------------------------------------------------------------------------------------------------------- GPU (9.1, 9.2)

AdrenoA7xxGpuMemory::AdrenoA7xxGpuMemory(allocators::IAllocator& allocator, const GpuSmmuConfig& config)
    : allocator_(allocator), config_(config),
      kernel_(allocator, adreno_cs::SpaceKind::Kernel, config.ias, config.coherent_walk), allocations_(allocator) {}

AdrenoA7xxGpuMemory::~AdrenoA7xxGpuMemory() {
  // Buffers still allocated go with this object; their mappings go with the kernel table.
  kernel::ScopedMutex guard(mutex_);
  allocations_.clear();
}

adreno_cs::VaRange AdrenoA7xxGpuMemory::process_range() const {
  return adreno_cs::va_range(adreno_cs::SpaceKind::Process, config_.ias, !config_.split);
}

MemoryStatus AdrenoA7xxGpuMemory::initialize() {
  if (ready_) return MemoryStatus::Ok;
  if (!adreno_cs::ias_supported(config_.ias)) [[unlikely]] return MemoryStatus::BadConfig;
  // The trap base must never be mapped (9.1): it may lie in neither space.
  if (contains(kernel_.range(), kUcheTrapBase) || contains(process_range(), kUcheTrapBase) || process_range().bytes == 0) [[unlikely]] {
    return MemoryStatus::BadConfig;
  }
  if (!kernel_.initialize()) [[unlikely]] return MemoryStatus::NoMemory;
  ready_ = true;
  return MemoryStatus::Ok;
}

MemoryStatus AdrenoA7xxGpuMemory::attach(adreno_cs::AdrenoCsContextBank& bank, adreno_cs::FaultMode mode) {
  if (!ready_) [[unlikely]] return MemoryStatus::NotReady;
  kernel::ScopedMutex guard(mutex_);
  const adreno_cs::BankStatus status = bank.attach_kernel(kernel_, config_.ias, config_.coherent_walk, mode);
  if (status == adreno_cs::BankStatus::Timeout) [[unlikely]] return MemoryStatus::BankTimeout;
  if (status != adreno_cs::BankStatus::Ok) [[unlikely]] return MemoryStatus::BadConfig;
  kernel_.set_tlb(&bank);
  bank_ = &bank;
  return MemoryStatus::Ok;
}

void AdrenoA7xxGpuMemory::detach() {
  kernel::ScopedMutex guard(mutex_);
  kernel_.set_tlb(nullptr);
  bank_ = nullptr;
}

MemoryStatus AdrenoA7xxGpuMemory::create_process_space(bool user_managed, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out) {
  if (!ready_) [[unlikely]] return MemoryStatus::NotReady;
  kernel::ScopedMutex guard(mutex_);
  if (!bank_) [[unlikely]] return MemoryStatus::NotAttached;
  UniquePointer<adreno_cs::AdrenoCsAddressSpace> space = UniquePointer<adreno_cs::AdrenoCsAddressSpace>::make(
      allocator_, allocator_, adreno_cs::SpaceKind::Process, config_.ias, config_.coherent_walk, !config_.split, user_managed);
  if (!space) [[unlikely]] return MemoryStatus::NoMemory;
  if (!space->initialize()) [[unlikely]] return MemoryStatus::NoMemory;
  if (prr_page_ != 0) space->set_prr_page(prr_page_);
  if (!bank_->split_mode()) {
    // The first process table goes into TTBR0 by hand (9.1); the CP switches later ones itself.
    const adreno_cs::BankStatus status = bank_->enter_split_mode(*space, config_.ias, config_.coherent_walk);
    if (status == adreno_cs::BankStatus::Timeout) [[unlikely]] return MemoryStatus::BankTimeout;
    if (status != adreno_cs::BankStatus::Ok) [[unlikely]] return MemoryStatus::BadConfig;
  }
  space->set_tlb(bank_);
  *out = static_cast<UniquePointer<adreno_cs::AdrenoCsAddressSpace>&&>(space);
  return MemoryStatus::Ok;
}

uint32_t AdrenoA7xxGpuMemory::live_buffers() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(allocations_.count());
}

bool AdrenoA7xxGpuMemory::allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) {
  return allocate(bytes, adreno_cs::kMapReadOnly, out);
}

bool AdrenoA7xxGpuMemory::allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) {
  return allocate(bytes, privileged ? adreno_cs::kMapPrivileged : 0u, out);
}

bool AdrenoA7xxGpuMemory::allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out) {
  uint64_t rounded = 0;
  if (!ready_ || (flags & ~adreno_cs::kMapFlagsMask) != 0 || !page_round(bytes, &rounded)) [[unlikely]] return false;
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, rounded, kGpuPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  memory.clean();   // zeroed by the allocator; the GPU does not see the CPU's caches
  kernel::ScopedMutex guard(mutex_);
  uint64_t address = 0;
  if (kernel_.map(memory.bus(), rounded, flags, &address) != adreno_cs::VmStatus::Ok) [[unlikely]] return false;
  const ByteView host = memory.view().first(bytes);
  Allocation* entry = allocations_.emplace();
  if (!entry) [[unlikely]] {
    (void)kernel_.unmap(address);   // the buffer is freed below; a TLB timeout leaves no stale entry the CP could use: it never had the address
    return false;
  }
  entry->memory = static_cast<driver::DmaBuffer&&>(memory);
  entry->gpu_address = address;
  out->host = host;
  out->gpu_address = address;
  return true;
}

void AdrenoA7xxGpuMemory::release(const adreno_gmu::GpuBuffer& buffer) {
  if (buffer.gpu_address == 0) return;
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = allocations_.first(&cursor); more; more = allocations_.next(&cursor)) {
    Allocation* entry = allocations_.element(cursor);
    if (entry->gpu_address != buffer.gpu_address) continue;
    // The mapping goes first (with the TLB flush), then the memory.
    (void)kernel_.unmap(entry->gpu_address);
    (void)allocations_.erase(&cursor);
    return;
  }
}

// ------------------------------------------------------------------------------------------------------------------- GMU (9.3)

AdrenoA7xxGmuMemory::AdrenoA7xxGmuMemory(allocators::IAllocator& allocator, bool coherent_walk)
    : allocator_(allocator), coherent_walk_(coherent_walk), format_(adreno_cs::lpae_shape(kIas).levels, coherent_walk),
      builder_(allocator, format_), regions_(allocator) {}

AdrenoA7xxGmuMemory::~AdrenoA7xxGmuMemory() {
  kernel::ScopedMutex guard(mutex_);
  regions_.clear();
  bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>();
}

MemoryStatus AdrenoA7xxGmuMemory::initialize() {
  if (builder_.ready()) return MemoryStatus::Ok;
  // The tables must lie below 4 GiB only if the SMMU's output size says so; device memory anywhere is what the GPU tables use too.
  if (!builder_.initialize(adreno_cs::lpae_shape(kIas), false)) [[unlikely]] return MemoryStatus::NoMemory;
  return MemoryStatus::Ok;
}

MemoryStatus AdrenoA7xxGmuMemory::attach(driver::IRegisterSpace& bank, driver::ITimeSource& time) {
  if (!builder_.ready()) [[unlikely]] return MemoryStatus::NotReady;
  if (bank.length() < adreno_cs::cb::kBankBytes) [[unlikely]] return MemoryStatus::BadConfig;
  kernel::ScopedMutex guard(mutex_);
  UniquePointer<adreno_cs::AdrenoCsContextBank> flusher = UniquePointer<adreno_cs::AdrenoCsContextBank>::make(allocator_, bank, time);
  if (!flusher) [[unlikely]] return MemoryStatus::NoMemory;
  namespace cb = adreno_cs::cb;
  bank.write32(cb::kSctlr, 0);   // translation off while the bank is rewritten
  bank.write32(cb::kMair0, static_cast<uint32_t>(adreno_cs::kMairValue));
  bank.write32(cb::kMair1, static_cast<uint32_t>(adreno_cs::kMairValue >> 32));
  bank.write64_split(cb::kTtbr0, builder_.root());
  bank.write64_split(cb::kTtbr1, 0);
  bank.write32(cb::kTcr, adreno_cs::tcr_value(kIas, coherent_walk_, false) | cb::kTcrEpd1);
  bank.write32(cb::kContextIdr, 0);
  bank.write32(cb::kFsr, adreno_cs::fsr::kFaultBits | adreno_cs::fsr::kSs);   // stale faults of an earlier owner cleared (write 1s)
  bank.write32(cb::kSctlr, cb::kSctlrM | cb::kSctlrCfie);
  if (!flusher->flush_tlb()) [[unlikely]] {
    bank.write32(cb::kSctlr, 0);
    return MemoryStatus::BankTimeout;
  }
  bank_ = static_cast<UniquePointer<adreno_cs::AdrenoCsContextBank>&&>(flusher);
  return MemoryStatus::Ok;
}

void AdrenoA7xxGmuMemory::detach() {
  kernel::ScopedMutex guard(mutex_);
  bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>();
}

uint32_t AdrenoA7xxGmuMemory::live_mappings() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(regions_.count());
}

Optional<uint64_t> AdrenoA7xxGmuMemory::translate(uint32_t gmu_address) const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.translate(gmu_address);
}

bool AdrenoA7xxGmuMemory::entry_for(uint32_t gmu_address, uint64_t* entry) const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t level = 0;
  return builder_.entry_for(gmu_address, entry, &level);
}

bool AdrenoA7xxGmuMemory::overlaps_locked(uint64_t start, uint64_t bytes) const {
  ObjectCursor cursor;
  for (bool more = regions_.first(&cursor); more; more = regions_.next(&cursor)) {
    const Region* region = regions_.element(cursor);
    const uint64_t other = region->gmu_address;
    if (start < other + region->bytes && other < start + bytes) return true;
  }
  return false;
}

bool AdrenoA7xxGmuMemory::map(uint32_t gmu_address, uint32_t bytes, Access access, Mapping* out) {
  const uint64_t start = gmu_address;
  // Whole pages inside the GMU's space (9.3), not wrapping.
  if (!builder_.ready() || bytes == 0 || ((start | bytes) & (kGpuPage - 1)) != 0 || start >= kSpaceEnd || bytes > kSpaceEnd - start) [[unlikely]] {
    return false;
  }
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, bytes, kGpuPage, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  memory.clean();
  kernel::ScopedMutex guard(mutex_);
  if (overlaps_locked(start, bytes)) [[unlikely]] return false;
  // Write-combined on the CPU side means non-cacheable for the GMU (MAIR index 0); the fixed-address buffers are privileged.
  const uint32_t flags = access == Access::Privileged ? adreno_cs::kMapPrivileged : 0u;
  if (builder_.map(start, memory.bus(), bytes, flags) != driver::PageTableBuilder::Result::Done) [[unlikely]] return false;
  Region* region = regions_.emplace();
  if (!region) [[unlikely]] {
    (void)builder_.unmap(start, bytes);
    if (bank_) (void)bank_->flush_tlb();
    return false;
  }
  out->host = memory.view();
  out->gmu_address = gmu_address;
  out->bytes = bytes;
  region->memory = static_cast<driver::DmaBuffer&&>(memory);
  region->gmu_address = gmu_address;
  region->bytes = bytes;
  return true;
}

void AdrenoA7xxGmuMemory::unmap(const Mapping& mapping) {
  kernel::ScopedMutex guard(mutex_);
  ObjectCursor cursor;
  for (bool more = regions_.first(&cursor); more; more = regions_.next(&cursor)) {
    Region* region = regions_.element(cursor);
    if (region->gmu_address != mapping.gmu_address || region->bytes != mapping.bytes) continue;
    (void)builder_.unmap(region->gmu_address, region->bytes);
    // A flush that times out leaves the GMU able to reach the page until the bank is reset; the memory is freed all the same, as the GMU is
    // stopped whenever its buffers are unmapped (AdrenoGmuBuffers::release runs after the GMU stop).
    if (bank_) (void)bank_->flush_tlb();
    (void)regions_.erase(&cursor);
    return;
  }
}

}  // namespace hardware::adreno_a7xx
