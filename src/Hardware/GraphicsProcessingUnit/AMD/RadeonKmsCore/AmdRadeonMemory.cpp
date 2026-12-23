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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"

namespace hardware::amd_radeon {

void place_vram(uint64_t base, uint64_t real_size, uint64_t visible_aperture, uint64_t mask, const AgpAperture* agp, AddressLayout* layout) {
  uint64_t size = real_size;
  bool limited = false;
  // "base + size would exceed the GPU address mask": more bytes than the space from base to the mask holds.
  if (base > mask || (size != 0 && size - 1 > mask - base)) {
    size = visible_aperture;
    limited = true;
  }
  if (agp && agp->size != 0 && size != 0) {
    const uint64_t end = base + size - 1;
    const uint64_t agp_end = agp->base + agp->size - 1;
    if (base <= agp_end && end >= agp->base) {
      size = visible_aperture;
      limited = true;
    }
  }
  layout->vram_start = base;
  layout->vram_size = size;
  layout->vram_end = size ? base + size - 1 : base;
  layout->vram_limited = limited;
}

bool place_gtt(uint64_t requested_size, uint64_t gtt_alignment, uint64_t mask, const AgpAperture* agp, AddressLayout* layout) {
  if (agp && agp->size != 0) {
    layout->gtt_start = agp->base;
    layout->gtt_size = agp->size;
    layout->gtt_end = agp->base + agp->size - 1;
    layout->gtt_shrunk = false;
    return true;
  }
  if (gtt_alignment == 0 || (gtt_alignment & (gtt_alignment - 1)) != 0 || requested_size == 0) [[unlikely]] return false;
  const uint64_t align = gtt_alignment - 1;
  const uint64_t before = layout->vram_start & ~align;
  const uint64_t after = layout->vram_end >= mask ? 0 : (mask - layout->vram_end + align) & ~align;
  uint64_t size = requested_size;
  uint64_t start = 0;
  if (before > after) {
    if (size > before) size = before;
    start = before - size;
  } else {
    if (size > after) size = after;
    start = (layout->vram_end + 1 + align) & ~align;
  }
  if (size == 0) [[unlikely]] return false;
  layout->gtt_shrunk = size != requested_size;
  layout->gtt_start = start;
  layout->gtt_size = size;
  layout->gtt_end = start + size - 1;
  return true;
}

uint64_t r600_pte(uint64_t address, uint32_t flags, bool system, uint32_t fragment) {
  uint64_t entry = address & pte::kAddressMask;
  entry |= (flags & gart_flag::kValid) ? pte::kValid : 0;
  entry |= system ? pte::kSystem : 0;
  entry |= (flags & gart_flag::kSnooped) ? pte::kSnooped : 0;
  entry |= (flags & gart_flag::kReadable) ? pte::kReadable : 0;
  entry |= (flags & gart_flag::kWritable) ? pte::kWritable : 0;
  entry |= (uint64_t{fragment} << pte::kFragmentShift) & pte::kFragmentMask;
  return entry;
}

GartStatus AmdRadeonGart::init(uint64_t gtt_bytes, uint64_t dummy_page_bus) {
  kernel::ScopedMutex guard(lock_);
  if (gtt_bytes == 0 || (gtt_bytes % kGpuPageBytes) != 0 || gtt_bytes / kGpuPageBytes > UINT32_MAX || (dummy_page_bus % kGpuPageBytes) != 0)
      [[unlikely]] {
    return GartStatus::OutOfRange;
  }
  const uint64_t count = gtt_bytes / kGpuPageBytes;
  if (!shadow_.resize(count)) [[unlikely]] return GartStatus::OutOfMemory;
  entries_ = static_cast<uint32_t>(count);
  dummy_entry_ = hardware_.encode(dummy_page_bus, gart_flag::kValid | gart_flag::kReadable | gart_flag::kWritable);
  for (uint64_t& entry : shadow_.view()) entry = dummy_entry_;
  return GartStatus::Ok;
}

GartStatus AmdRadeonGart::range(uint64_t gtt_offset, uint64_t cpu_page_count, uint32_t cpu_page_bytes, uint32_t* first, uint32_t* per_cpu_page) const {
  if (entries_ == 0) [[unlikely]] return GartStatus::NotReady;
  if (cpu_page_bytes < kGpuPageBytes || (cpu_page_bytes % kGpuPageBytes) != 0 || (gtt_offset % kGpuPageBytes) != 0) [[unlikely]] {
    return GartStatus::BadPageSize;
  }
  const uint64_t per = cpu_page_bytes / kGpuPageBytes;
  const uint64_t start = gtt_offset / kGpuPageBytes;
  if (start > entries_ || cpu_page_count > (entries_ - start) / per) [[unlikely]] return GartStatus::OutOfRange;
  *first = static_cast<uint32_t>(start);
  *per_cpu_page = static_cast<uint32_t>(per);
  return GartStatus::Ok;
}

GartStatus AmdRadeonGart::bind(uint64_t gtt_offset, ArrayView<const uint64_t> cpu_pages_bus, uint32_t cpu_page_bytes, uint32_t flags) {
  kernel::ScopedMutex guard(lock_);
  uint32_t index = 0, per = 0;
  const GartStatus status = range(gtt_offset, cpu_pages_bus.size(), cpu_page_bytes, &index, &per);
  if (status != GartStatus::Ok) [[unlikely]] return status;
  for (uint64_t page : cpu_pages_bus) {
    if ((page % kGpuPageBytes) != 0) [[unlikely]] return GartStatus::BadPageSize;
  }
  for (uint64_t page : cpu_pages_bus) {
    for (uint32_t i = 0; i < per; ++i, ++index) {
      const uint64_t entry = hardware_.encode(page + uint64_t{i} * kGpuPageBytes, flags);
      shadow_[index] = entry;
      hardware_.write_entry(index, entry);
    }
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  hardware_.flush_tlb();
  return GartStatus::Ok;
}

GartStatus AmdRadeonGart::unbind(uint64_t gtt_offset, uint64_t cpu_page_count, uint32_t cpu_page_bytes) {
  kernel::ScopedMutex guard(lock_);
  uint32_t index = 0, per = 0;
  const GartStatus status = range(gtt_offset, cpu_page_count, cpu_page_bytes, &index, &per);
  if (status != GartStatus::Ok) [[unlikely]] return status;
  const uint64_t count = cpu_page_count * per;
  for (uint64_t i = 0; i < count; ++i, ++index) {
    shadow_[index] = dummy_entry_;
    hardware_.write_entry(index, dummy_entry_);
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  hardware_.flush_tlb();
  return GartStatus::Ok;
}

void AmdRadeonGart::restore() {
  kernel::ScopedMutex guard(lock_);
  if (entries_ == 0) return;
  uint32_t index = 0;
  for (uint64_t entry : shadow_.view()) hardware_.write_entry(index++, entry);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  hardware_.flush_tlb();
}

uint64_t AmdRadeonGart::shadow_entry(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  const uint64_t* entry = shadow_.get(index);
  return entry ? *entry : 0;
}

}  // namespace hardware::amd_radeon
