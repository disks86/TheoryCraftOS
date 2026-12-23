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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgLocalMemory.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint64_t round_down(uint64_t v) { return v & ~(XeHpgLocalMemory::kPage - 1); }

}  // namespace

XeHpgStatus XeHpgLocalMemory::initialize(const LocalMemoryLayout& layout, uint64_t reserved_low) {
  kernel::ScopedMutex lock(mutex_);
  ready_ = false;
  const uint64_t usable = round_down(layout.usable_bytes);
  if (usable == 0 || reserved_low > usable - kPage) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t low = (reserved_low + kPage - 1) & ~(kPage - 1);
  uint64_t visible = round_down(layout.cpu_visible_bytes < usable ? layout.cpu_visible_bytes : usable);
  if (visible < low) visible = low;   // the reserve covers all of the visible part
  usable_ = usable;
  visible_ = visible;
  retired_count_ = 0;
  visible_region_.start = low;
  visible_region_.end = visible;
  visible_region_.free = visible - low;
  hidden_region_.start = visible;
  hidden_region_.end = usable;
  hidden_region_.free = usable - visible;
  if (visible_region_.free != 0 && !visible_region_.space.reset(low, visible - low)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (hidden_region_.free != 0 && !hidden_region_.space.reset(visible, usable - visible)) [[unlikely]] return XeHpgStatus::BadArgument;
  ready_ = true;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgLocalMemory::allocate(uint64_t bytes, uint64_t alignment, bool cpu_access, LocalAllocation* out) {
  if (bytes == 0 || bytes > (~uint64_t{0} - kPage) || alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint64_t size = (bytes + kPage - 1) & ~(kPage - 1);
  const uint64_t align = alignment < kPage ? kPage : alignment;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return XeHpgStatus::NotReady;
  Region* order[2] = {&hidden_region_, &visible_region_};
  const uint32_t first = cpu_access ? 1u : 0u;
  for (uint32_t i = first; i < 2; ++i) {
    Region& r = *order[i];
    if (r.free < size) continue;   // fails early without walking the region
    const Optional<uint64_t> at = r.space.allocate(size, align);
    if (!at.has_value()) continue;
    r.free -= size;
    *out = {at.value(), size, &r == &visible_region_};
    return XeHpgStatus::Ok;
  }
  return XeHpgStatus::NoSpace;
}

XeHpgStatus XeHpgLocalMemory::release(uint64_t offset) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return XeHpgStatus::NotReady;
  Region* r = region_of(offset);
  uint64_t bytes = 0;
  if (!r || !r->space.release(offset, &bytes)) [[unlikely]] return XeHpgStatus::BadArgument;
  r->free += bytes;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgLocalMemory::retire(uint64_t offset) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return XeHpgStatus::NotReady;
  if (offset >= usable_) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint64_t page = round_down(offset);
  if (is_retired(page)) return XeHpgStatus::Ok;
  Region* r = region_of(page);
  if (!r) return XeHpgStatus::Ok;   // inside the low reserve: never handed out
  if (r->space.allocation_containing(page).has_value()) [[unlikely]] return XeHpgStatus::Busy;
  if (retired_count_ == kMaxRetired) [[unlikely]] return XeHpgStatus::NoSpace;
  if (!r->space.reserve(page, kPage)) [[unlikely]] return XeHpgStatus::NoSpace;   // the free table is full
  r->free -= kPage;
  retired_[retired_count_++] = page;
  return XeHpgStatus::Ok;
}

uint64_t XeHpgLocalMemory::free_bytes() const {
  kernel::ScopedMutex lock(mutex_);
  return ready_ ? visible_region_.free + hidden_region_.free : 0;
}

uint64_t XeHpgLocalMemory::free_visible_bytes() const {
  kernel::ScopedMutex lock(mutex_);
  return ready_ ? visible_region_.free : 0;
}

uint32_t XeHpgLocalMemory::retired_pages() const {
  kernel::ScopedMutex lock(mutex_);
  return retired_count_;
}

XeHpgLocalMemory::Region* XeHpgLocalMemory::region_of(uint64_t offset) {
  if (offset >= visible_region_.start && offset < visible_region_.end) return &visible_region_;
  if (offset >= hidden_region_.start && offset < hidden_region_.end) return &hidden_region_;
  return nullptr;
}

bool XeHpgLocalMemory::is_retired(uint64_t page) const {
  for (uint32_t i = 0; i < retired_count_; ++i)
    if (retired_[i] == page) return true;
  return false;
}

}  // namespace hardware::intel_xehpg
