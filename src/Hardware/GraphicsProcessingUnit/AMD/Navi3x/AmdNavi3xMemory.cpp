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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMemory.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint32_t kBindChunk = 64;   // page addresses gathered per AmdCoreGart::bind() call

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

}  // namespace

const char* memory_status_name(MemoryStatus status) {
  switch (status) {
    case MemoryStatus::kOk: return "ok";
    case MemoryStatus::kBadConfig: return "bad configuration";
    case MemoryStatus::kNoRoom: return "no room";
    case MemoryStatus::kNoMemory: return "out of memory";
    case MemoryStatus::kGart: return "GART entry refused";
    case MemoryStatus::kTlb: return "GART TLB flush failed";
    case MemoryStatus::kNotReady: return "not initialised";
    case MemoryStatus::kUnknown: return "unknown buffer";
  }
  return "?";
}

MemoryStatus AmdNavi3xMemory::init(const KernelMemoryConfig& config) {
  if (gart_.has_value()) [[unlikely]] return MemoryStatus::kBadConfig;
  const amd_core::McLayout& l = config.layout;
  if (l.vram_end < l.vram_start || l.gart_bytes == 0 || l.gart_end < l.gart_start || (l.gart_start & (kGpuPageBytes - 1)) != 0 ||
      (l.gart_bytes & (kGpuPageBytes - 1)) != 0 || l.gart_end - l.gart_start + 1 != l.gart_bytes) [[unlikely]] {
    return MemoryStatus::kBadConfig;
  }
  const uint64_t vram_bytes = l.vram_end - l.vram_start + 1;
  if (config.vram_cpu.empty() || config.vram_cpu.size() > vram_bytes) [[unlikely]] return MemoryStatus::kBadConfig;
  if (!amd_core::addressing_profile(amd_core::GmcGeneration::kGc11, amd_core::IpVersion{11, 0, 0}, &profile_)) [[unlikely]] {
    return MemoryStatus::kBadConfig;
  }
  if (!amd_core::kernel_pte_flags(amd_core::GmcGeneration::kGc11, true, true, true, &flags_)) [[unlikely]] {
    return MemoryStatus::kBadConfig;
  }

  // 9.1: 8 bytes per 4 KiB page; then the scratch page. Both inside the CPU-visible part, after the reservation.
  const uint64_t table_bytes = l.gart_bytes / kGpuPageBytes * 8;
  const uint64_t visible = config.vram_cpu.size();
  if (config.reserved_bytes > visible - 1) [[unlikely]] return MemoryStatus::kNoRoom;
  const uint64_t table_at = align_up(config.reserved_bytes, kGartTableAlignment);
  if (table_at > visible || table_bytes > visible - table_at || kGpuPageBytes > visible - table_at - table_bytes) [[unlikely]] {
    return MemoryStatus::kNoRoom;
  }
  const uint64_t scratch_at = table_at + table_bytes;   // table_bytes is a multiple of 8 KiB (gart_bytes is 4 KiB aligned): page aligned
  if (!dummy_.allocate(allocator_, kGpuPageBytes, kGpuPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return MemoryStatus::kNoMemory;
  if ((dummy_.bus() & ~profile_.pte_address_mask & ~(kGpuPageBytes - 1)) != 0) [[unlikely]] {
    dummy_.release();
    return MemoryStatus::kGart;
  }
  if (!space_.reset(0, l.gart_bytes / kGpuPageBytes)) [[unlikely]] {
    dummy_.release();
    return MemoryStatus::kBadConfig;
  }

  // The rest of the visible VRAM after the scratch page is for kernel VRAM buffers (empty when the scratch page ends it).
  const uint64_t vram_free = scratch_at + kGpuPageBytes;
  if (vram_free < visible) {
    if (!vram_space_.reset(vram_free, visible - vram_free)) [[unlikely]] {
      dummy_.release();
      return MemoryStatus::kBadConfig;
    }
  } else {
    (void)vram_space_.reset(0, 0);   // refused (0 bytes): the allocator is left with no free range
  }
  vram_cpu_ = config.vram_cpu;
  vram_used_ = 0;
  vram_bytes_ = 0;

  ByteView table = config.vram_cpu.subview(table_at, table_bytes);
  table.fill(0);
  config.vram_cpu.subview(scratch_at, kGpuPageBytes).fill(0);
  layout_ = l;
  table_offset_ = table_at;
  table_mc_ = l.vram_start + table_at;
  scratch_offset_ = scratch_at;
  scratch_physical_ = config.vram.fb_offset + scratch_at;
  gart_.emplace(profile_, table, table_mc_, l.gart_start);
  return MemoryStatus::kOk;
}

void AmdNavi3xMemory::fini() {
  {
    kernel::ScopedMutex guard(lock_);
    for (Slot& slot : slots_) {
      if (slot.used) release_locked(slot);
    }
    tlb_ = nullptr;
  }
  gart_.reset();
  dummy_.release();
  (void)vram_space_.reset(0, 0);
  vram_cpu_ = ByteView();
  vram_used_ = 0;
  vram_bytes_ = 0;
  table_offset_ = table_mc_ = scratch_offset_ = scratch_physical_ = 0;
}

bool AmdNavi3xMemory::hub_config(const amd_core::PageTableGeometry& geometry, bool sriov, HubEnableConfig* out) const {
  if (!gart_.has_value()) [[unlikely]] return false;
  HubEnableConfig c;
  c.sriov = sriov;
  c.fb_start = layout_.vram_start;
  c.fb_end = layout_.vram_end;
  c.gart_pde = gart_->base_pde();
  c.gart_start = layout_.gart_start;
  c.gart_end = layout_.gart_end;
  c.agp_start = layout_.agp_start;
  c.agp_end = layout_.agp_end;
  c.scratch_page = scratch_physical_;
  c.dummy_page_bus = dummy_.bus();
  c.geometry = geometry;
  c.no_retry = true;   // 9.1
  *out = c;
  return true;
}

void AmdNavi3xMemory::set_tlb(IGartTlbFlush* tlb) {
  kernel::ScopedMutex guard(lock_);
  tlb_ = tlb;
}

MemoryStatus AmdNavi3xMemory::flush() {
  if (tlb_ && !tlb_->flush_gart_tlb()) [[unlikely]] return MemoryStatus::kTlb;
  return MemoryStatus::kOk;
}

bool AmdNavi3xMemory::bind_slot(const Slot& slot) {
  uint64_t pages[kBindChunk];
  const uint64_t bus = slot.memory.bus();
  for (uint64_t done = 0; done < slot.pages;) {
    const uint64_t left = slot.pages - done;
    const uint32_t n = left < kBindChunk ? static_cast<uint32_t>(left) : kBindChunk;
    for (uint32_t i = 0; i < n; ++i) pages[i] = bus + (done + i) * kGpuPageBytes;   // DMA memory is contiguous on the bus
    if (!gart_->bind(slot.first + done, ArrayView<const uint64_t>(pages, n), flags_)) [[unlikely]] return false;
    done += n;
  }
  return true;
}

void AmdNavi3xMemory::release_locked(Slot& slot) {
  if (gart_.has_value()) {
    (void)gart_->unbind(slot.first, slot.pages);   // the range was bound by allocate(): it lies inside the table
    (void)space_.release(slot.first);
  }
  slot.memory.release();
  slot.first = slot.pages = 0;
  slot.used = false;
}

MemoryStatus AmdNavi3xMemory::allocate(uint64_t bytes, GttBuffer* out, uint64_t alignment) {
  if (bytes == 0 || bytes > UINT64_MAX - (kGpuPageBytes - 1)) [[unlikely]] return MemoryStatus::kBadConfig;
  if (alignment < kGpuPageBytes || (alignment & (alignment - 1)) != 0) [[unlikely]] return MemoryStatus::kBadConfig;
  kernel::ScopedMutex guard(lock_);
  if (!gart_.has_value()) [[unlikely]] return MemoryStatus::kNotReady;
  uint32_t index = kMaxBuffers;
  for (uint32_t i = 0; i < kMaxBuffers; ++i) {
    if (!slots_[i].used) {
      index = i;
      break;
    }
  }
  if (index == kMaxBuffers) [[unlikely]] return MemoryStatus::kNoMemory;
  Slot& slot = slots_[index];
  const uint64_t pages = align_up(bytes, kGpuPageBytes) / kGpuPageBytes;
  // The GART window starts page aligned; page index alignment gives the GPU address alignment when the window start has it too.
  const uint64_t align_pages = alignment / kGpuPageBytes;
  const uint64_t window_misalign = (layout_.gart_start / kGpuPageBytes) & (align_pages - 1);
  Optional<uint64_t> first = space_.allocate(pages, align_pages);
  if (first.has_value() && window_misalign != 0) [[unlikely]] {
    // A window start that is not aligned to `alignment` cannot give aligned addresses by index alone: refuse rather than misalign.
    (void)space_.release(first.value());
    return MemoryStatus::kBadConfig;
  }
  if (!first.has_value()) [[unlikely]] return MemoryStatus::kNoRoom;
  if (!slot.memory.allocate(allocator_, pages * kGpuPageBytes, kGpuPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] {
    (void)space_.release(first.value());
    return MemoryStatus::kNoMemory;
  }
  slot.first = first.value();
  slot.pages = pages;
  slot.used = true;
  if (!bind_slot(slot)) [[unlikely]] {
    release_locked(slot);
    return MemoryStatus::kGart;
  }
  GttBuffer b;
  b.cpu = slot.memory.view();
  b.gpu = gart_->address_of(slot.first);
  b.bus = slot.memory.bus();
  b.id = index;
  *out = b;
  return flush();
}

MemoryStatus AmdNavi3xMemory::release(const GttBuffer& buffer) {
  kernel::ScopedMutex guard(lock_);
  if (!gart_.has_value()) [[unlikely]] return MemoryStatus::kNotReady;
  if (buffer.id >= kMaxBuffers) [[unlikely]] return MemoryStatus::kUnknown;
  Slot& slot = slots_[buffer.id];
  if (!slot.used || gart_->address_of(slot.first) != buffer.gpu || slot.memory.view().data() != buffer.cpu.data()) [[unlikely]] {
    return MemoryStatus::kUnknown;
  }
  release_locked(slot);
  return flush();
}

MemoryStatus AmdNavi3xMemory::allocate_vram(uint64_t bytes, uint64_t alignment, VramBuffer* out) {
  if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return MemoryStatus::kBadConfig;
  kernel::ScopedMutex guard(lock_);
  if (!gart_.has_value()) [[unlikely]] return MemoryStatus::kNotReady;
  const Optional<uint64_t> at = vram_space_.allocate(bytes, alignment);
  if (!at.has_value()) [[unlikely]] return MemoryStatus::kNoRoom;
  // The range lies inside [scratch end, visible): the allocator was reset to it.
  VramBuffer b;
  b.cpu = vram_cpu_.subview(at.value(), bytes);
  b.cpu.fill(0);
  b.offset = at.value();
  b.mc = layout_.vram_start + at.value();
  ++vram_used_;
  vram_bytes_ += bytes;
  *out = b;
  return MemoryStatus::kOk;
}

MemoryStatus AmdNavi3xMemory::release_vram(const VramBuffer& buffer) {
  kernel::ScopedMutex guard(lock_);
  if (!gart_.has_value()) [[unlikely]] return MemoryStatus::kNotReady;
  if (!buffer.valid() || buffer.offset >= vram_cpu_.size() || vram_cpu_.subview(buffer.offset, 1).data() != buffer.cpu.data()) [[unlikely]] {
    return MemoryStatus::kUnknown;
  }
  uint64_t bytes = 0;
  if (!vram_space_.release(buffer.offset, &bytes)) [[unlikely]] return MemoryStatus::kUnknown;
  --vram_used_;
  vram_bytes_ -= bytes;
  return MemoryStatus::kOk;
}

uint32_t AmdNavi3xMemory::vram_buffers() const {
  kernel::ScopedMutex guard(lock_);
  return vram_used_;
}

MemoryStatus AmdNavi3xMemory::rebind() {
  kernel::ScopedMutex guard(lock_);
  if (!gart_.has_value()) [[unlikely]] return MemoryStatus::kNotReady;
  for (const Slot& slot : slots_) {
    if (slot.used && !bind_slot(slot)) [[unlikely]] return MemoryStatus::kGart;
  }
  return flush();
}

uint64_t AmdNavi3xMemory::vram_bytes_held() const {
  kernel::ScopedMutex guard(lock_);
  if (!gart_.has_value()) return 0;
  // Everything below the end of the scratch page (the firmware's reservation, the GART table, the scratch page) and the VRAM buffers.
  return scratch_offset_ + kGpuPageBytes + vram_bytes_;
}

uint32_t AmdNavi3xMemory::buffers() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Slot& slot : slots_) n += slot.used;
  return n;
}

uint64_t AmdNavi3xMemory::gart_pages_used() const {
  kernel::ScopedMutex guard(lock_);
  uint64_t n = 0;
  for (const Slot& slot : slots_) n += slot.used ? slot.pages : 0;
  return n;
}

}  // namespace hardware::amd_navi3x
