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

#include "AgxObjects.hpp"

namespace hardware::agx {

Status AgxGemObject::create(uint64_t size, uint32_t flags, uint32_t vm_id) {
  if (pages_.count() != 0 || size == 0 || size > UINT64_MAX - (uapi::kPageBytes - 1) || (flags & ~uapi::kGemKnown) != 0) [[unlikely]] {
    return Status::Invalid;
  }
  const uint64_t count = (size + uapi::kPageBytes - 1) / uapi::kPageBytes;
  if (!pages_.reserve(count) || !bus_.reserve(count)) [[unlikely]] {
    pages_.clear();
    bus_.clear();
    return Status::OutOfMemory;
  }
  for (uint64_t i = 0; i < count; ++i) {
    driver::DmaBuffer page;
    if (!page.allocate(allocator_, uapi::kPageBytes, uapi::kPageBytes) || !bus_.push_back(page.bus()) || !pages_.push_back(util::move(page))) [[unlikely]] {
      pages_.clear();   // frees every page allocated so far
      bus_.clear();
      return Status::OutOfMemory;
    }
  }
  flags_ = flags;
  vm_id_ = vm_id;
  return Status::Ok;
}

ByteView AgxGemObject::page(uint64_t index) const {
  const driver::DmaBuffer* page = pages_.get(index);
  return page != nullptr ? page->view() : ByteView();
}

AgxTimestampObject::~AgxTimestampObject() {
  if (va_ != 0) (void)space_.unmap_timestamps(va_);   // only firmware-shared memory: no cache flush is involved (9.1.5)
}

Status AgxTimestampObject::map(uint64_t offset, uint64_t range) {
  if (va_ != 0 || !gem_ || range == 0 || ((offset | range) & (uapi::kPageBytes - 1)) != 0 || offset > gem_->size() || range > gem_->size() - offset) [[unlikely]] {
    return Status::Invalid;
  }
  const ArrayView<const uint64_t> pages = gem_->pages().subview(offset / uapi::kPageBytes, range / uapi::kPageBytes);
  uint64_t va = 0;
  const Status status = space_.map_timestamps(pages, &va);
  if (status != Status::Ok) [[unlikely]] return status;
  va_ = va;
  bytes_ = range;
  return Status::Ok;
}

Status AgxTimestampObject::address_of(uint64_t offset, uint64_t* out) const {
  *out = 0;
  if (offset > bytes_ || bytes_ - offset < uapi::kTimestampBytes) [[unlikely]] return Status::Range;
  *out = va_ + offset;
  return Status::Ok;
}

}  // namespace hardware::agx
