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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ggtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint64_t kPageMask = kGgttPageBytes - 1;
constexpr uint32_t kMaxVf = 1023;   // bits 11:2

}  // namespace

bool ggtt_entry(uint64_t address, bool device_memory, uint32_t pat_index, uint32_t vf, uint64_t* out) {
  if ((address & ~kGgttAddressMask) != 0 || pat_index > kGgttMaxPatIndex || vf > kMaxVf) [[unlikely]] return false;
  uint64_t entry = kGgttPresent | address | (uint64_t{vf} << kGgttVfShift);
  entry |= device_memory ? kGgttDeviceMemory : 0;
  entry |= (pat_index & 1u) ? kGgttPat0 : 0;
  entry |= (pat_index & 2u) ? kGgttPat1 : 0;
  *out = entry;
  return true;
}

Xe2GgttFlushWa ggtt_flush_workaround(const Xe2Identity& identity) {
  Xe2GgttFlushWa wa;
  const uint16_t media = identity.media_version();
  const bool primary = identity.graphics_version() == 2001;
  const bool media_gt = media == 2000 || (media == 3000 && stepping_in(identity.media_step.revision, kStepA0, kStepB0));
  if (primary) {
    wa = {true, Gt::Primary, 1100};
  } else if (media_gt) {
    wa = {true, Gt::Media, 63};
  }
  return wa;
}

const char* ggtt_status_name(GgttStatus status) {
  switch (status) {
    case GgttStatus::Ok: return "ok";
    case GgttStatus::BadArgument: return "bad argument";
    case GgttStatus::NotInitialised: return "GGTT not initialised";
    case GgttStatus::NoCopy: return "no copy of the entries";
  }
  return "?";
}

IntelXe2Ggtt::IntelXe2Ggtt(IntelXe2Mmio& mmio, const Xe2GgttConfig& config) : mmio_(mmio), config_(config) {
  if (config_.shadow_allocator != nullptr) shadows_.emplace(*config_.shadow_allocator);
}

bool IntelXe2Ggtt::add_shadow_locked(uint64_t start, uint64_t bytes) {
  if (!shadows_.has_value()) return true;
  SharedPointer<Shadow> shadow = SharedPointer<Shadow>::make(*config_.shadow_allocator, *config_.shadow_allocator);
  if (!shadow || !shadow->entries.resize(bytes / kGgttPageBytes)) [[unlikely]] return false;
  for (uint64_t& e : shadow->entries) e = scratch_entry_;
  return shadows_->put(start, shadow);
}

List<uint64_t>* IntelXe2Ggtt::shadow_locked(uint64_t address, uint64_t* index) {
  if (!shadows_.has_value()) return nullptr;
  uint64_t start = 0;
  const Optional<RangeAllocator<kAllocations>::Range> range = space_.allocation_containing(address);
  if (range.has_value()) {
    start = range.value().start;
  } else {
    bool found = false;
    for (uint32_t i = 0; i < reserved_count_ && !found; ++i) {
      const Reserved& r = reserved_[i];
      if (address >= r.start && address - r.start < r.bytes) {
        start = r.start;
        found = true;
      }
    }
    if (!found) return nullptr;
  }
  SharedPointer<Shadow>* shadow = shadows_->find(start);
  if (!shadow) [[unlikely]] return nullptr;
  *index = (address - start) / kGgttPageBytes;
  return &(*shadow)->entries;
}

uint64_t IntelXe2Ggtt::copied_entry(uint64_t address) {
  kernel::ScopedMutex lock(mutex_);
  if (!shadows_.has_value()) return 0;
  uint64_t index = 0;
  List<uint64_t>* entries = shadow_locked(address & ~kPageMask, &index);
  const uint64_t* e = entries ? entries->get(index) : nullptr;
  return e ? *e : scratch_entry_;
}

GgttStatus IntelXe2Ggtt::restore() {
  kernel::ScopedMutex lock(mutex_);
  if (usable_end_ == 0) [[unlikely]] return GgttStatus::NotInitialised;
  if (!shadows_.has_value()) [[unlikely]] return GgttStatus::NoCopy;
  // 9.2: no entry is left non-present; then what each range held.
  scratch_fill_locked(0, config_.size_bytes / kGgttPageBytes);
  ObjectCursor cursor;
  for (bool more = shadows_->first(&cursor); more; more = shadows_->next(&cursor)) {
    const auto* element = shadows_->element(cursor);
    const uint64_t start = element->key;
    uint64_t at = start;
    for (const uint64_t entry : element->value->entries) {
      if (entry != scratch_entry_) write_entry_locked(at, entry);
      at += kGgttPageBytes;
    }
  }
  return GgttStatus::Ok;
}

GgttStatus IntelXe2Ggtt::init() {
  kernel::ScopedMutex lock(mutex_);
  usable_end_ = 0;
  reserved_count_ = 0;
  if (shadows_.has_value()) shadows_->clear();
  const uint64_t size = config_.size_bytes;
  const uint64_t end = size < kGgttTop ? size : kGgttTop;
  const bool bad_size = size == 0 || size > kGgttMaxBytes || (size & kPageMask) != 0;
  if (bad_size || (config_.wopcm_bytes & kPageMask) != 0 || config_.wopcm_bytes >= end) [[unlikely]] return GgttStatus::BadArgument;
  if (!ggtt_entry(config_.scratch_address, config_.scratch_device_memory, config_.write_back_pat, 0, &scratch_entry_)) [[unlikely]] {
    return GgttStatus::BadArgument;
  }
  if (!space_.reset(config_.wopcm_bytes, end - config_.wopcm_bytes)) [[unlikely]] return GgttStatus::BadArgument;
  scratch_fill_locked(0, size / kGgttPageBytes);   // 9.2: no entry is left non-present, below the WOPCM and above the top included
  usable_end_ = end;
  return GgttStatus::Ok;
}

Optional<uint64_t> IntelXe2Ggtt::allocate(uint64_t bytes, uint64_t alignment) {
  kernel::ScopedMutex lock(mutex_);
  if (usable_end_ == 0 || bytes == 0 || bytes > kGgttMaxBytes || alignment < kGgttPageBytes) [[unlikely]] return {};
  const uint64_t rounded = (bytes + kPageMask) & ~kPageMask;
  const Optional<uint64_t> address = space_.allocate(rounded, alignment);
  if (!address.has_value()) return address;
  if (!add_shadow_locked(address.value(), rounded)) [[unlikely]] {
    (void)space_.release(address.value());
    return {};
  }
  return address;
}

bool IntelXe2Ggtt::reserve(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (usable_end_ == 0 || bytes == 0 || ((address | bytes) & kPageMask) != 0) [[unlikely]] return false;
  if (reserved_count_ >= kReservations) [[unlikely]] return false;
  // The copy first: a reservation cannot be undone.
  if (shadows_.has_value() && shadows_->contains(address)) [[unlikely]] return false;
  if (!add_shadow_locked(address, bytes)) [[unlikely]] return false;
  if (!space_.reserve(address, bytes)) [[unlikely]] {
    if (shadows_.has_value()) (void)shadows_->remove(address);
    return false;
  }
  reserved_[reserved_count_++] = {address, bytes};
  return true;
}

bool IntelXe2Ggtt::release(uint64_t address) {
  kernel::ScopedMutex lock(mutex_);
  const Optional<RangeAllocator<kAllocations>::Range> range = space_.allocation_containing(address);
  if (!range.has_value() || range.value().start != address) [[unlikely]] return false;
  // Pointed at the scratch page before the range can be handed out again.
  scratch_fill_locked(address, range.value().bytes / kGgttPageBytes);
  if (shadows_.has_value()) (void)shadows_->remove(address);
  return space_.release(address);
}

bool IntelXe2Ggtt::inside_allocation_locked(uint64_t address, uint64_t bytes) const {
  if (address < config_.wopcm_bytes || address >= usable_end_ || bytes > usable_end_ - address) return false;
  const Optional<RangeAllocator<kAllocations>::Range> range = space_.allocation_containing(address);
  if (range.has_value()) return bytes <= range.value().end() - address;
  for (uint32_t i = 0; i < reserved_count_; ++i) {
    const Reserved& r = reserved_[i];
    if (address >= r.start && address - r.start < r.bytes) return bytes <= r.bytes - (address - r.start);
  }
  return false;
}

void IntelXe2Ggtt::write_entry_locked(uint64_t address, uint64_t entry) {
  mmio_.write64(ggtt_entry_offset(address), entry);
  ++entry_writes_;
  if (!config_.flush_wa.active) return;
  // Workaround 22019338487: entry writes can be lost while the GT is busy; a write to GMD_ID of the affected GT flushes them.
  if (++since_flush_ >= config_.flush_wa.every) {
    since_flush_ = 0;
    mmio_.write_gt(config_.flush_wa.gt, reg::kGmdId, 0);
  }
}

void IntelXe2Ggtt::scratch_fill_locked(uint64_t address, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i) write_entry_locked(address + i * kGgttPageBytes, scratch_entry_);
}

GgttStatus IntelXe2Ggtt::map(uint64_t address, ArrayView<const uint64_t> pages, bool device_memory, uint32_t pat_index) {
  kernel::ScopedMutex lock(mutex_);
  if (usable_end_ == 0) [[unlikely]] return GgttStatus::NotInitialised;
  if (pages.size() == 0 || (address & kPageMask) != 0 || pages.size() > kGgttMaxBytes / kGgttPageBytes) [[unlikely]] {
    return GgttStatus::BadArgument;
  }
  if (!inside_allocation_locked(address, pages.size() * kGgttPageBytes)) [[unlikely]] return GgttStatus::BadArgument;
  // Every entry is checked before the first one is written: a bad page changes nothing.
  uint64_t entry = 0;
  for (const uint64_t page : pages) {
    if (!ggtt_entry(page, device_memory, pat_index, 0, &entry)) [[unlikely]] return GgttStatus::BadArgument;
  }
  uint64_t index = 0;
  List<uint64_t>* copy = shadow_locked(address, &index);   // the whole run lies in this one range (checked above)
  uint64_t at = address;
  for (const uint64_t page : pages) {
    (void)ggtt_entry(page, device_memory, pat_index, 0, &entry);
    write_entry_locked(at, entry);
    if (copy) (*copy)[index++] = entry;
    at += kGgttPageBytes;
  }
  return GgttStatus::Ok;
}

GgttStatus IntelXe2Ggtt::map_contiguous(uint64_t address, uint64_t physical, uint64_t count, bool device_memory, uint32_t pat_index) {
  kernel::ScopedMutex lock(mutex_);
  if (usable_end_ == 0) [[unlikely]] return GgttStatus::NotInitialised;
  if (count == 0 || count > kGgttMaxBytes / kGgttPageBytes || ((address | physical) & kPageMask) != 0) [[unlikely]] {
    return GgttStatus::BadArgument;
  }
  if (!inside_allocation_locked(address, count * kGgttPageBytes)) [[unlikely]] return GgttStatus::BadArgument;
  const uint64_t last = physical + (count - 1) * kGgttPageBytes;
  uint64_t entry = 0;
  if (last < physical || !ggtt_entry(last, device_memory, pat_index, 0, &entry) || !ggtt_entry(physical, device_memory, pat_index, 0, &entry))
      [[unlikely]] {
    return GgttStatus::BadArgument;
  }
  uint64_t index = 0;
  List<uint64_t>* copy = shadow_locked(address, &index);
  for (uint64_t i = 0; i < count; ++i) {
    (void)ggtt_entry(physical + i * kGgttPageBytes, device_memory, pat_index, 0, &entry);
    write_entry_locked(address + i * kGgttPageBytes, entry);
    if (copy) (*copy)[index + i] = entry;
  }
  return GgttStatus::Ok;
}

GgttStatus IntelXe2Ggtt::unmap(uint64_t address, uint64_t count) {
  kernel::ScopedMutex lock(mutex_);
  if (usable_end_ == 0) [[unlikely]] return GgttStatus::NotInitialised;
  if (count == 0 || count > kGgttMaxBytes / kGgttPageBytes || (address & kPageMask) != 0) [[unlikely]] return GgttStatus::BadArgument;
  if (!inside_allocation_locked(address, count * kGgttPageBytes)) [[unlikely]] return GgttStatus::BadArgument;
  scratch_fill_locked(address, count);
  uint64_t index = 0;
  if (List<uint64_t>* copy = shadow_locked(address, &index)) {
    for (uint64_t i = 0; i < count; ++i) (*copy)[index + i] = scratch_entry_;
  }
  return GgttStatus::Ok;
}

void IntelXe2Ggtt::invalidate(IXe2GucTlb* guc, bool wedged) {
  (void)mmio_.read32(reg::kVfCapReg);   // forces the entry writes through the bridge
  const Gt gts[2] = {Gt::Primary, Gt::Media};
  const uint32_t count = config_.has_media_gt ? 2u : 1u;
  for (uint32_t i = 0; i < count; ++i) {
    const Gt gt = gts[i];
    if (guc && guc->invalidate_guc_tlb(gt)) continue;
    if (wedged) continue;   // a wedged device's GuC is left alone
    mmio_.write_gt(gt, reg::kPvcGucTlbInvDesc1, reg::kPvcGucTlbInvDesc1Invalidate);
    mmio_.write_gt(gt, reg::kPvcGucTlbInvDesc0, reg::kPvcGucTlbInvDesc0Valid);
  }
}

uint64_t IntelXe2Ggtt::read_entry(uint64_t address) { return mmio_.read64(ggtt_entry_offset(address)); }

}  // namespace hardware::intel_xe2
