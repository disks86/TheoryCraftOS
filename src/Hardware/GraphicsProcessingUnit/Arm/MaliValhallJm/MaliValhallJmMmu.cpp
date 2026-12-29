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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Move.hpp"

namespace hardware::mali_valhall_jm {

namespace {

using Result = driver::PageTableBuilder::Result;

// GPU_STATUS bits 7 (protected mode active) and 8 (debug enabled), 5.1 (also in MaliValhallJmGpuControl.hpp, which this file does not include).
constexpr uint32_t kGpuStatusBitProtected = 1u << 7, kGpuStatusBitDebug = 1u << 8;

// PTE bits of both formats (9.2; MaliValhallCsf.md 9.1 for AArch64).
constexpr uint64_t kTypeMask = 3, kTypeTable = 3, kTypeLeafLpae = 1, kTypeBlock = 1, kTypePage = 3;
constexpr uint64_t kAddressMask = 0x0000FFFFFFFFF000ULL;   // [47:12]
constexpr uint32_t kAttrIndexShift = 2;
constexpr uint64_t kLpaeReadable = 1u << 6, kLpaeWritable = 1u << 7;
constexpr uint64_t kAp1Unprivileged = 1u << 6, kAp2ReadOnly = 1u << 7, kAccessFlag = 1u << 10, kNotGlobal = 1u << 11;
constexpr uint32_t kShareShift = 8;
constexpr uint64_t kShareOuter = 2, kShareInner = 3;
constexpr uint64_t kExecuteNever = (uint64_t{1} << 53) | (uint64_t{1} << 54);
constexpr uint32_t kLastLevel = 3, kBlockLevel = 2;

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint32_t fls64(uint64_t value) { return value ? 64u - static_cast<uint32_t>(__builtin_clzll(value)) : 0u; }
constexpr uint64_t next_power_of_two(uint64_t value) { return value <= 1 ? 1 : uint64_t{1} << fls64(value - 1); }

constexpr uint64_t kCodeStart = kVaStart, kCodeEnd = kFourGiB - kExecutableWindow;

}  // namespace

uint64_t aarch64_memattr(uint64_t mair, bool coherent) {
  uint64_t memattr = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t byte = static_cast<uint32_t>(mair >> (8 * i)) & 0xFF;
    const uint32_t outer = byte >> 4, inner = byte & 0xF;
    uint32_t value;
    if ((outer & 3) == 0 || (outer & 4) == 0 || (inner & 4) == 0) {
      value = (1u << 6) | (0u << 4) | (3u << 2);   // non-cacheable, GPU inner, explicit allocation with neither bit: 0x4C
    } else {
      value = (2u << 6) | (3u << 2) | (inner & 1u) | (((inner >> 1) & 1u) << 1) | (coherent ? 1u << 4 : 0u);
    }
    memattr |= uint64_t{value} << (8 * i);
  }
  return memattr;
}

uint64_t lock_region(uint64_t start, uint64_t end) {
  const uint32_t span = fls64(start ^ (end - 1));
  const uint32_t size_log2 = span > 15 ? span : 15;   // the region is 2^size_log2 bytes, 32 KiB at least
  const uint32_t width = size_log2 - 1;                 // the field holds log2(bytes) - 1
  // The base is aligned to the whole region (9.3): with a span below the minimum, bit 14 of the start may be set.
  return (start & ~((uint64_t{1} << size_log2) - 1)) | width;
}

const char* map_error_name(MapError error) {
  static constexpr const char* kNames[] = {"none", "bad arguments", "no address space left", "out of memory", "not ready"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? ArrayView<const char* const>(kNames)[index] : "unknown";
}

// --- MaliValhallJmPageFormat

driver::PageTableShape MaliValhallJmPageFormat::shape() {
  driver::PageTableShape s;
  s.levels = 4;
  for (uint32_t i = 0; i < 4; ++i) s.index_bits[i] = 9;
  s.page_shift = 12;
  s.entry_bytes = 8;
  return s;
}

uint64_t MaliValhallJmPageFormat::table_entry(uint64_t table_bus_address, uint32_t) const { return (table_bus_address & kAddressMask) | kTypeTable; }

uint64_t MaliValhallJmPageFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const {
  const bool uncached = (flags & kMapUncached) != 0;
  uint64_t entry = physical & kAddressMask;
  if ((flags & kMapExecute) == 0) entry |= kExecuteNever;
  if (kind_ == PageTableKind::MaliLpae) {
    // Type 1 at every level; no access flag; outer shareable only on a coherent system.
    entry |= kTypeLeafLpae | (uint64_t{uncached ? kLpaeAttrUncached : kLpaeAttrCached} << kAttrIndexShift);
    if (flags & kMapRead) entry |= kLpaeReadable;
    if (flags & kMapWrite) entry |= kLpaeWritable;
    if (coherent_) entry |= kShareOuter << kShareShift;
    return entry;
  }
  entry |= level == kLastLevel ? kTypePage : kTypeBlock;
  entry |= uint64_t{uncached ? kAarch64AttrUncached : kAarch64AttrCached} << kAttrIndexShift;
  entry |= kAp1Unprivileged | kAccessFlag | kNotGlobal;
  if ((flags & kMapWrite) == 0) entry |= kAp2ReadOnly;
  entry |= (uncached ? kShareOuter : kShareInner) << kShareShift;
  return entry;
}

bool MaliValhallJmPageFormat::present(uint64_t entry, uint32_t) const {
  return kind_ == PageTableKind::MaliLpae ? (entry & kTypeMask) != 0 : (entry & 1u) != 0;
}

bool MaliValhallJmPageFormat::is_block(uint64_t entry, uint32_t) const { return (entry & kTypeMask) == kTypeBlock; }

uint64_t MaliValhallJmPageFormat::table_address(uint64_t entry, uint32_t) const { return entry & kAddressMask; }
uint64_t MaliValhallJmPageFormat::leaf_address(uint64_t entry, uint32_t) const { return entry & kAddressMask; }

void MaliValhallJmPageFormat::entries_written(ConstByteView entries, bool) const { driver::dma_clean(entries); }

// --- MaliValhallJmVm

MaliValhallJmVm::MaliValhallJmVm(allocators::IAllocator& allocator, MaliValhallJmMmu& mmu)
    : allocator_(allocator),
      mmu_(mmu),
      format_(mmu.settings().kind, mmu.settings().coherent),
      builder_(allocator, format_),
      mappings_(allocator),
      chunks_(allocator) {}

MaliValhallJmVm::~MaliValhallJmVm() {
  mmu_.detach(*this);
  // (The tables go with the builder and the heap memory with chunks_, after the GPU can no longer walk them.)
}

bool MaliValhallJmVm::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (builder_.ready()) return true;
  const uint32_t va_bits = mmu_.settings().va_bits < 48 ? mmu_.settings().va_bits : 48;
  if (va_bits < 33) [[unlikely]] return false;
  va_end_ = uint64_t{1} << va_bits;
  pa_bits_ = mmu_.settings().pa_bits;
  if (!builder_.initialize(MaliValhallJmPageFormat::shape())) [[unlikely]] return false;
  if (!code_ranges_.reset(kCodeStart, kCodeEnd - kCodeStart) || !data_ranges_.reset(kFourGiB, va_end_ - kFourGiB)) [[unlikely]] {
    builder_.shutdown();
    return false;
  }
  return true;
}

bool MaliValhallJmVm::ready() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.ready();
}

AsSettings MaliValhallJmVm::settings() const {
  // (No lock: the root is set once by initialize(), before the VM is given to a job; the MMU calls this with its own mutex held.)
  const uint64_t root = builder_.root();
  const MmuSettings& s = mmu_.settings();
  AsSettings settings;
  if (format_.kind() == PageTableKind::MaliLpae) {
    settings.transtab = root | kLpaeTranstabTableMode | kLpaeTranstabReadInner | (s.coherent ? kLpaeTranstabShareOuter : 0);
    settings.memattr = kLpaeMemattr;
    settings.transcfg = kAdrmodeLegacy;
    return settings;
  }
  const uint32_t va_bits = s.va_bits < 48 ? s.va_bits : 48;
  settings.transtab = root;
  settings.memattr = aarch64_memattr(kHostMair, s.coherent);
  settings.transcfg = kAdrmodeAarch64_4k | (uint64_t{55 - va_bits} << reg::kTranscfgInaBitsShift) | (uint64_t{2} << reg::kTranscfgPtwMemattrShift) |
                      reg::kTranscfgPtwRaMask | (s.coherent ? uint64_t{2} << reg::kTranscfgPtwShShift : 0);
  return settings;
}

Result MaliValhallJmVm::map_pages(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags) {
  // 4 KiB pages up to the first 2 MiB boundary, 2 MiB blocks while whole blocks remain, pages for the rest; blocks only when the virtual and the
  // physical address agree modulo 2 MiB.
  uint64_t head = bytes, middle = 0;
  if (((va ^ physical) & (kBlockBytes - 1)) == 0) {
    const uint64_t to_boundary = round_up(va, kBlockBytes) - va;
    if (to_boundary < bytes && bytes - to_boundary >= kBlockBytes) {
      head = to_boundary;
      middle = (bytes - to_boundary) & ~(kBlockBytes - 1);
    }
  }
  const uint64_t tail = bytes - head - middle;
  const uint64_t parts[3][2] = {{0, head}, {head, middle}, {head + middle, tail}};
  for (uint32_t i = 0; i < 3; ++i) {
    const uint64_t offset = parts[i][0], length = parts[i][1];
    if (length == 0) continue;
    const Result result = builder_.map(va + offset, physical + offset, length, flags, i == 1 ? kBlockLevel : kLastLevel);
    if (result != Result::Done) [[unlikely]] {
      if (offset != 0) (void)builder_.unmap(va, offset);
      return result;
    }
  }
  return Result::Done;
}

MapError MaliValhallJmVm::map(uint64_t physical, uint64_t bytes, uint64_t flags, uint64_t* va) {
  *va = 0;
  if (bytes == 0 || (physical & (kPageBytes - 1)) != 0 || bytes > ~uint64_t{0} - kPageBytes) [[unlikely]] return MapError::BadArguments;
  const uint64_t rounded = round_up(bytes, kPageBytes);
  const bool executable = (flags & kMapExecute) != 0;
  if (executable && rounded > kExecutableWindow) [[unlikely]] return MapError::BadArguments;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return MapError::NotReady;
  if (pa_bits_ < 64) {
    const uint64_t limit = uint64_t{1} << pa_bits_;
    if (physical >= limit || rounded > limit - physical) [[unlikely]] return MapError::BadArguments;
  }
  RangeAllocator<kMaxMappings>& ranges = executable ? code_ranges_ : data_ranges_;
  const uint64_t alignment = executable ? next_power_of_two(rounded) : rounded >= kBlockBytes ? kBlockBytes : kPageBytes;
  const Optional<uint64_t> at = ranges.allocate(rounded, alignment);
  if (!at.has_value()) return MapError::NoAddressSpace;   // full: an ordinary outcome
  Mapping record;
  record.va = *at;
  record.bytes = rounded;
  record.flags = flags;
  if (!mappings_.push_back(record)) [[unlikely]] {
    (void)ranges.release(*at);
    return MapError::OutOfMemory;
  }
  const Result result = map_pages(*at, physical, rounded, flags);
  if (result != Result::Done) [[unlikely]] {
    (void)mappings_.remove_at(mappings_.count() - 1);
    (void)ranges.release(*at);
    return result == Result::OutOfMemory ? MapError::OutOfMemory : MapError::BadArguments;
  }
  mmu_.flush_range(*this, *at, rounded, false);
  *va = *at;
  return MapError::None;
}

MapError MaliValhallJmVm::map_fixed(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags) {
  if (bytes == 0 || va == 0 || ((va | physical) & (kPageBytes - 1)) != 0 || bytes > ~uint64_t{0} - kPageBytes) [[unlikely]] return MapError::BadArguments;
  const uint64_t rounded = round_up(bytes, kPageBytes);
  if (va > ~uint64_t{0} - rounded) [[unlikely]] return MapError::BadArguments;
  const uint64_t end = va + rounded;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return MapError::NotReady;
  if (end > va_end_) [[unlikely]] return MapError::BadArguments;
  if (pa_bits_ < 64) {
    const uint64_t limit = uint64_t{1} << pa_bits_;
    if (physical >= limit || rounded > limit - physical) [[unlikely]] return MapError::BadArguments;
  }
  for (const Mapping& mapping : mappings_) {
    if (va < mapping.va + mapping.bytes && mapping.va < end) [[unlikely]] return MapError::BadArguments;
  }
  RangeAllocator<kMaxMappings>* ranges = nullptr;
  if (end <= kVaStart) {
    ranges = nullptr;   // below the first address this VM hands out: nothing to reserve
  } else if (va >= kCodeStart && end <= kCodeEnd) {
    ranges = &code_ranges_;
  } else if (va >= kFourGiB) {
    ranges = &data_ranges_;
  } else [[unlikely]] {
    return MapError::BadArguments;   // across two windows, or in the gap below 4 GiB
  }
  if (ranges && !ranges->reserve(va, rounded)) [[unlikely]] return MapError::BadArguments;   // (taken by a mapping that was unmapped)
  Mapping record;
  record.va = va;
  record.bytes = rounded;
  record.flags = flags;
  record.fixed = true;
  if (!mappings_.push_back(record)) [[unlikely]] return MapError::OutOfMemory;   // (the reservation stays: the VA is simply not used)
  const Result result = map_pages(va, physical, rounded, flags);
  if (result != Result::Done) [[unlikely]] {
    (void)mappings_.remove_at(mappings_.count() - 1);
    return result == Result::OutOfMemory ? MapError::OutOfMemory : MapError::BadArguments;
  }
  mmu_.flush_range(*this, va, rounded, false);
  return MapError::None;
}

MapError MaliValhallJmVm::map_heap(uint64_t bytes, uint64_t* va) {
  *va = 0;
  if (bytes == 0 || bytes > ~uint64_t{0} - kBlockBytes) [[unlikely]] return MapError::BadArguments;
  const uint64_t rounded = round_up(bytes, kBlockBytes);
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return MapError::NotReady;
  const Optional<uint64_t> at = data_ranges_.allocate(rounded, kBlockBytes);
  if (!at.has_value()) return MapError::NoAddressSpace;
  Mapping record;
  record.va = *at;
  record.bytes = rounded;
  record.flags = kMapRead | kMapWrite;
  record.heap = true;
  if (!mappings_.push_back(record)) [[unlikely]] {
    (void)data_ranges_.release(*at);
    return MapError::OutOfMemory;
  }
  *va = *at;
  return MapError::None;
}

const MaliValhallJmVm::Mapping* MaliValhallJmVm::find(uint64_t va) const {
  for (const Mapping& mapping : mappings_) {
    if (va - mapping.va < mapping.bytes) return &mapping;
  }
  return nullptr;
}

bool MaliValhallJmVm::unmap(uint64_t va) {
  kernel::ScopedMutex guard(mutex_);
  uint64_t index = 0;
  for (; index < mappings_.count(); ++index) {
    if (mappings_[index].va == va) break;
  }
  if (index == mappings_.count()) [[unlikely]] return false;
  const Mapping mapping = mappings_[index];
  // Whole mappings only: the blocks of a heap and of a large buffer lie inside, so the unmap never cuts one.
  if (!builder_.unmap(mapping.va, mapping.bytes)) [[unlikely]] return false;
  mmu_.flush_range(*this, mapping.va, mapping.bytes, true);
  // The memory goes only after the GPU's TLB has forgotten it.
  if (mapping.heap) {
    for (uint64_t i = chunks_.count(); i-- > 0;) {
      if (chunks_[i].va - mapping.va < mapping.bytes) (void)chunks_.remove_at(i);
    }
  }
  if (!mapping.fixed) {
    RangeAllocator<kMaxMappings>& ranges = (mapping.flags & kMapExecute) ? code_ranges_ : data_ranges_;
    (void)ranges.release(mapping.va);
  }
  (void)mappings_.remove_at(index);
  return true;
}

Optional<uint64_t> MaliValhallJmVm::translate(uint64_t va) const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.translate(va);
}

uint32_t MaliValhallJmVm::mapping_count() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(mappings_.count());
}

uint64_t MaliValhallJmVm::heap_bytes_backed() const {
  kernel::ScopedMutex guard(mutex_);
  return chunks_.count() * kBlockBytes;
}

MaliValhallJmVm::Grow MaliValhallJmVm::grow_heap(uint64_t address) {
  kernel::ScopedMutex guard(mutex_);
  const Mapping* mapping = find(address);
  if (!mapping || !mapping->heap) return Grow::NotHeap;
  const uint64_t chunk_va = address & ~(kBlockBytes - 1);
  if (builder_.translate(chunk_va).has_value()) return Grow::AlreadyMapped;
  HeapChunk chunk;
  chunk.va = chunk_va;
  if (!chunk.memory.allocate(allocator_, kBlockBytes, kBlockBytes, driver::DmaZone::Anywhere)) [[unlikely]] return Grow::OutOfMemory;
  const uint64_t physical = chunk.memory.bus();
  if (pa_bits_ < 64 && (physical >= (uint64_t{1} << pa_bits_) || kBlockBytes > (uint64_t{1} << pa_bits_) - physical)) [[unlikely]] return Grow::OutOfMemory;
  chunk.memory.clean();   // zeroed by the allocation; the GPU must not see stale lines
  if (!chunks_.push_back(util::move(chunk))) [[unlikely]] return Grow::OutOfMemory;
  if (builder_.map(chunk_va, physical, kBlockBytes, kMapRead | kMapWrite, kBlockLevel) != Result::Done) [[unlikely]] {
    (void)chunks_.remove_at(chunks_.count() - 1);
    return Grow::OutOfMemory;
  }
  mmu_.flush_range(*this, chunk_va, kBlockBytes, false);
  return Grow::Grown;
}

// --- MaliValhallJmMmu

MaliValhallJmMmu::MaliValhallJmMmu(driver::IRegisterSpace& registers, driver::ITimeSource& time, const MmuSettings& settings)
    : registers_(registers), time_(time), settings_(settings) {
  settings_.as_present &= (1u << kMaxAddressSpaces) - 1;
}

bool MaliValhallJmMmu::wait_ready(uint32_t as) {
  if (registers_.poll32(reg::address_space(as) + reg::kAsStatus, kAsStatusActive, 0, time_, kAsTimeoutUs, kAsPollUs)) return true;
  __atomic_store_n(&reset_needed_, true, __ATOMIC_RELEASE);   // a timeout schedules a GPU reset (9.3)
  return false;
}

bool MaliValhallJmMmu::command(uint32_t as, uint32_t value) {
  if (!wait_ready(as)) [[unlikely]] return false;
  registers_.write32(reg::address_space(as) + reg::kAsCommand, value);
  return true;
}

bool MaliValhallJmMmu::lock(uint32_t as, uint64_t start, uint64_t end) {
  if (!wait_ready(as)) [[unlikely]] return false;
  registers_.write64_split(reg::address_space(as) + reg::kAsLockaddr, lock_region(start, end));
  registers_.write32(reg::address_space(as) + reg::kAsCommand, reg::kAsCommandLock);
  return true;
}

bool MaliValhallJmMmu::flush(uint32_t as, uint64_t start, uint64_t end, bool memory) {
  // FLUSH_PT and FLUSH_MEM release the lock themselves: no UNLOCK (9.3).
  if (!lock(as, start, end)) [[unlikely]] return false;
  if (!command(as, memory ? reg::kAsCommandFlushMem : reg::kAsCommandFlushPt)) [[unlikely]] return false;
  return wait_ready(as);
}

bool MaliValhallJmMmu::program(uint32_t as, const AsSettings& settings) {
  const uint32_t va_bits = settings_.va_bits < 48 ? settings_.va_bits : 48;
  if (!flush(as, 0, uint64_t{1} << va_bits, true)) [[unlikely]] return false;
  const uint32_t base = reg::address_space(as);
  registers_.write64_split(base + reg::kAsTranstab, settings.transtab);
  registers_.write64_split(base + reg::kAsMemattr, settings.memattr);
  registers_.write64_split(base + reg::kAsTranscfg, settings.transcfg);
  if (!command(as, reg::kAsCommandUpdate)) [[unlikely]] return false;
  return wait_ready(as);
}

bool MaliValhallJmMmu::disable(uint32_t as) {
  AsSettings off;
  off.transcfg = kAdrmodeUnmapped;
  return program(as, off);
}

uint32_t MaliValhallJmMmu::faulty_mask() const {
  uint32_t mask = 0;
  for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
    if (slots_[n].faulty) mask |= (1u << n) | (1u << (16 + n));
  }
  return mask;
}

Optional<uint32_t> MaliValhallJmMmu::acquire(MaliValhallJmVm& vm) {
  kernel::ScopedMutex guard(mutex_);
  int32_t chosen = -1;
  bool bound = false;
  for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
    if (slots_[n].vm == &vm) {
      chosen = static_cast<int32_t>(n);
      bound = true;
      break;
    }
  }
  if (!bound) {
    for (uint32_t n = 0; n < kMaxAddressSpaces && chosen < 0; ++n) {
      if ((settings_.as_present & (1u << n)) && !slots_[n].vm) chosen = static_cast<int32_t>(n);
    }
  }
  if (chosen < 0) {
    // The least recently used AS that no job holds.
    uint64_t oldest = ~uint64_t{0};
    for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
      const Slot& slot = slots_[n];
      if ((settings_.as_present & (1u << n)) && slot.vm && slot.users == 0 && slot.used < oldest) {
        oldest = slot.used;
        chosen = static_cast<int32_t>(n);
      }
    }
    if (chosen < 0) return {};   // every AS is busy
    if (!disable(static_cast<uint32_t>(chosen))) [[unlikely]] return {};
    slots_[chosen].vm = nullptr;
  }
  const uint32_t as = static_cast<uint32_t>(chosen);
  Slot& slot = slots_[as];
  if (!bound || slot.faulty) {
    if (slot.faulty) {
      // Fresh state: its interrupt bits cleared, then unmasked.
      const uint32_t bits = (1u << as) | (1u << (16 + as));
      registers_.write32(reg::kMmuIrqClear, bits);
      slot.faulty = false;
      registers_.write32(reg::kMmuIrqMask, ~faulty_mask());
    }
    if (!enable(as, vm.settings())) [[unlikely]] {
      slot.vm = nullptr;
      return {};
    }
    slot.vm = &vm;
  }
  ++slot.users;
  slot.used = ++stamp_;
  return as;
}

void MaliValhallJmMmu::release(uint32_t as) {
  kernel::ScopedMutex guard(mutex_);
  if (as >= kMaxAddressSpaces || slots_[as].users == 0) [[unlikely]] return;
  --slots_[as].users;
}

Optional<uint32_t> MaliValhallJmMmu::address_space_of(const MaliValhallJmVm& vm) const {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
    if (slots_[n].vm == &vm) return n;
  }
  return {};
}

uint32_t MaliValhallJmMmu::users(uint32_t as) const {
  kernel::ScopedMutex guard(mutex_);
  return as < kMaxAddressSpaces ? slots_[as].users : 0;
}

bool MaliValhallJmMmu::faulty(uint32_t as) const {
  kernel::ScopedMutex guard(mutex_);
  return as < kMaxAddressSpaces && slots_[as].faulty;
}

void MaliValhallJmMmu::reset() {
  kernel::ScopedMutex guard(mutex_);
  for (Slot& slot : slots_) slot = Slot();
  registers_.write32(reg::kMmuIrqClear, 0xFFFFFFFFu);
  registers_.write32(reg::kMmuIrqMask, 0xFFFFFFFFu);
}

void MaliValhallJmMmu::flush_range(const MaliValhallJmVm& vm, uint64_t va, uint64_t bytes, bool removed) {
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
    if (slots_[n].vm != &vm) continue;
    if (slots_[n].faulty) return;   // disabled: it is programmed afresh on its next use
    (void)flush(n, va, va + bytes, removed);   // (a timeout has set reset_needed_)
    return;
  }
}

void MaliValhallJmMmu::detach(const MaliValhallJmVm& vm) {
  kernel::ScopedMutex faults(fault_mutex_);
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
    if (slots_[n].vm != &vm) continue;
    if (!slots_[n].faulty) (void)disable(n);
    slots_[n].vm = nullptr;
    slots_[n].users = 0;
  }
}

void MaliValhallJmMmu::quiesce() {
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  // A deferred part that is running ends before the mask is written; one that starts later sees powered_ false and returns.
  kernel::ScopedMutex faults(fault_mutex_);
  kernel::ScopedMutex guard(mutex_);
  registers_.write32(reg::kMmuIrqMask, 0);
}

bool MaliValhallJmMmu::handle_interrupt() {
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = registers_.read32(reg::kMmuIrqStatus);
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  registers_.write32(reg::kMmuIrqMask, 0);
  if (work_) work_->signal();
  return true;
}

void MaliValhallJmMmu::record_fault(const MmuFault& fault) {
  __atomic_fetch_add(&faults_, 1u, __ATOMIC_ACQ_REL);
  // Release stores: none of them becomes visible before the count turns odd (a relaxed store could, on AArch64). The reader's
  // acquire loads of the fields keep its second read of the count after them.
  __atomic_store_n(&fault_word0_, uint64_t{fault.as} | (uint64_t{fault.status} << 32), __ATOMIC_RELEASE);
  __atomic_store_n(&fault_address_, fault.address, __ATOMIC_RELEASE);
  __atomic_store_n(&fault_flags_, 1u | (fault.bus_fault ? 2u : 0u) | (fault.in_protected_mode ? 4u : 0u) | (fault.address_valid ? 0u : 8u),
                   __ATOMIC_RELEASE);
  __atomic_fetch_add(&faults_, 1u, __ATOMIC_ACQ_REL);
}

MmuFault MaliValhallJmMmu::last_fault() const {
  MmuFault fault;
  for (;;) {
    const uint32_t before = __atomic_load_n(&faults_, __ATOMIC_ACQUIRE);
    if (before & 1u) continue;
    const uint64_t word0 = __atomic_load_n(&fault_word0_, __ATOMIC_ACQUIRE);
    fault.address = __atomic_load_n(&fault_address_, __ATOMIC_ACQUIRE);
    const uint32_t flags = __atomic_load_n(&fault_flags_, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&faults_, __ATOMIC_ACQUIRE) != before) continue;
    fault.as = static_cast<uint32_t>(word0);
    fault.status = static_cast<uint32_t>(word0 >> 32);
    fault.valid = (flags & 1u) != 0;
    fault.bus_fault = (flags & 2u) != 0;
    fault.in_protected_mode = (flags & 4u) != 0;
    fault.address_valid = (flags & 8u) == 0;
    return fault;
  }
}

void MaliValhallJmMmu::process_faults() {
  kernel::ScopedMutex faults(fault_mutex_);
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return;   // runtime-suspended: the resume resets the GPU and writes the mask again
  // RAWSTAT, not STATUS: the top half has masked the line, so STATUS reads 0 here. The faulty address spaces stay out until they are reused.
  for (uint32_t round = 0; round < 4 * kMaxAddressSpaces; ++round) {
    uint32_t faulty;
    {
      kernel::ScopedMutex guard(mutex_);
      faulty = faulty_mask();
    }
    const uint32_t raw = registers_.read32(reg::kMmuIrqRawstat);
    if (raw == 0xFFFFFFFFu) [[unlikely]] break;   // the GPU lost its power or left the bus: the next resume resets it
    const uint32_t status = raw & ~faulty;
    if (status == 0) break;
    const uint32_t pending = (status | (status >> 16)) & 0xFFFFu;
    const uint32_t as = static_cast<uint32_t>(__builtin_ctz(pending));
    const uint32_t base = reg::address_space(as);
    MmuFault fault;
    fault.as = as;
    fault.status = registers_.read32(base + reg::kAsFaultstatus);
    fault.address = registers_.read64_split(base + reg::kAsFaultaddress);
    const uint32_t gpu_status = registers_.read32(reg::kGpuStatus);
    fault.in_protected_mode = (gpu_status & kGpuStatusBitProtected) != 0;
    fault.address_valid = !fault.in_protected_mode || (gpu_status & kGpuStatusBitDebug) != 0;
    registers_.write32(reg::kMmuIrqClear, (1u << as) | (1u << (16 + as)));
    const bool page = (status & (1u << as)) != 0;
    fault.bus_fault = (status & (1u << (16 + as))) != 0;
    if (page && !fault.bus_fault && fault.address_valid && exception_is_translation_fault(fault.status)) {
      MaliValhallJmVm* vm;
      {
        kernel::ScopedMutex guard(mutex_);
        vm = slots_[as].vm;
      }
      // (The VM cannot go away meanwhile: detach() waits for fault_mutex_.)
      if (vm) {
        const MaliValhallJmVm::Grow grown = vm->grow_heap(fault.address);
        if (grown == MaliValhallJmVm::Grow::Grown) __atomic_fetch_add(&growths_, 1u, __ATOMIC_ACQ_REL);
        if (grown == MaliValhallJmVm::Grow::Grown || grown == MaliValhallJmVm::Grow::AlreadyMapped) continue;   // the job retries the access
      }
    }
    // A real fault: reported, the AS marked faulty and disabled, so that every job in it fails.
    record_fault(fault);
    kernel::ScopedMutex guard(mutex_);
    slots_[as].faulty = true;
    (void)disable(as);
  }
  kernel::ScopedMutex guard(mutex_);
  registers_.write32(reg::kMmuIrqMask, ~faulty_mask());
}

}  // namespace hardware::mali_valhall_jm
