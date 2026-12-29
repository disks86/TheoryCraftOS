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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xMemory.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint64_t kPage = AmdNavi1xMemory::kPage;
constexpr bool page_aligned(uint64_t value) { return (value & (kPage - 1)) == 0; }
constexpr uint64_t page_round(uint64_t bytes) { return (bytes + (kPage - 1)) & ~(kPage - 1); }

}  // namespace

MemoryStatus AmdNavi1xMemory::init(const MemorySetup& setup) {
  shutdown();
  const amd_core::McLayout& w = setup.windows;
  if (w.vram_end < w.vram_start || w.gart_bytes == 0 || w.gart_end < w.gart_start || !page_aligned(w.gart_start) ||
      !page_aligned(w.gart_bytes) || !page_aligned(setup.reserved_low)) [[unlikely]] {
    return MemoryStatus::kBadArgument;
  }
  if (!addressing(&profile_) || !gart_pte_flags(true, true, &gart_flags_)) [[unlikely]] return MemoryStatus::kBadArgument;
  const uint64_t vram_bytes = w.vram_end - w.vram_start + 1;
  uint64_t visible = setup.vram_cpu.size() < vram_bytes ? setup.vram_cpu.size() : vram_bytes;
  visible &= ~(kPage - 1);
  const uint64_t table_bytes = page_round(w.gart_bytes / kPage * 8);
  if (visible <= setup.reserved_low || visible - setup.reserved_low < table_bytes + kPage) [[unlikely]] return MemoryStatus::kBadArgument;
  if (!vram_.reset(setup.reserved_low, visible - setup.reserved_low)) [[unlikely]] return MemoryStatus::kBadArgument;
  if (!gart_space_.reset(0, w.gart_bytes / kPage)) [[unlikely]] return MemoryStatus::kBadArgument;

  windows_ = w;
  fb_offset_ = setup.fb_offset;
  vram_cpu_ = setup.vram_cpu.first(visible);

  // The GART table and the scratch page (VRAM), then the dummy page (system memory).
  const Optional<uint64_t> table = vram_.allocate(table_bytes, kPage);
  const Optional<uint64_t> scratch = table.has_value() ? vram_.allocate(kPage, kPage) : Optional<uint64_t>();
  if (!table.has_value() || !scratch.has_value()) [[unlikely]] {
    (void)vram_.reset(setup.reserved_low, visible - setup.reserved_low);
    return MemoryStatus::kNoMemory;
  }
  if (!dummy_.allocate(allocator_, kPage, kPage)) [[unlikely]] {
    (void)vram_.reset(setup.reserved_low, visible - setup.reserved_low);
    return MemoryStatus::kNoMemory;
  }
  gart_table_offset_ = table.value();
  gart_table_mc_ = vram_mc(gart_table_offset_);
  scratch_offset_ = scratch.value();
  scratch_mc_ = vram_mc(scratch_offset_);
  ByteView table_view = vram_cpu_.subview(gart_table_offset_, table_bytes);
  table_view.fill(0);                                   // every entry invalid: an access faults to the dummy page (9.6)
  vram_cpu_.subview(scratch_offset_, kPage).fill(0);
  dummy_.clean();
  gart_.emplace(profile_, table_view.first(w.gart_bytes / kPage * 8), gart_table_mc_, w.gart_start);
  ready_ = true;
  return MemoryStatus::kOk;
}

void AmdNavi1xMemory::shutdown() {
  {
    kernel::ScopedMutex hold(lock_);
    for (Record& record : records_) {
      if (record.used) free_record(record);
    }
  }
  gart_.reset();
  dummy_.release();
  windows_ = amd_core::McLayout{};
  vram_cpu_ = ByteView();
  gart_table_offset_ = gart_table_mc_ = scratch_offset_ = scratch_mc_ = 0;
  ready_ = false;
}

HubSetup AmdNavi1xMemory::hub_setup(bool virtual_function, uint64_t max_pfn) const {
  HubSetup setup;
  setup.virtual_function = virtual_function;
  setup.fb_start = windows_.vram_start;
  setup.fb_end = windows_.vram_end;
  setup.agp_start = windows_.agp_start;
  setup.agp_end = windows_.agp_end;
  setup.gart_table = gart_table_mc_;
  setup.gart_start = windows_.gart_start;
  setup.gart_end = windows_.gart_end;
  setup.scratch_page = scratch_mc_;
  setup.dummy_page = dummy_.bus();
  setup.max_pfn = max_pfn;
  return setup;
}

uint32_t AmdNavi1xMemory::live_buffers() const {
  kernel::ScopedMutex hold(lock_);
  uint32_t count = 0;
  for (const Record& record : records_) count += record.used;
  return count;
}

uint64_t AmdNavi1xMemory::gart_pages_used() const {
  kernel::ScopedMutex hold(lock_);
  uint64_t pages = 0;
  for (const Record& record : records_) pages += record.used ? record.gart_pages : 0;
  return pages;
}

bool AmdNavi1xMemory::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  *out = amd_fw::GpuBuffer{};
  if (!ready_ || bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || bytes > (uint64_t{1} << 40)) [[unlikely]] return false;
  if (alignment < kPage) alignment = kPage;
  kernel::ScopedMutex hold(lock_);
  uint32_t slot = kMaxBuffers;
  for (uint32_t i = 0; i < kMaxBuffers; ++i) {
    if (!records_[i].used) {
      slot = i;
      break;
    }
  }
  if (slot == kMaxBuffers) [[unlikely]] return false;
  Record& record = records_[slot];
  const bool ok = placement == amd_fw::Placement::Vram ? allocate_vram(bytes, alignment, record, out)
                                                       : allocate_gtt(bytes, alignment, record, out);
  if (!ok) [[unlikely]] {
    *out = amd_fw::GpuBuffer{};
    return false;
  }
  record.used = true;
  out->cookie = slot + 1;
  return true;
}

bool AmdNavi1xMemory::allocate_vram(uint64_t bytes, uint64_t alignment, Record& record, amd_fw::GpuBuffer* out) {
  const uint64_t rounded = page_round(bytes);
  const Optional<uint64_t> offset = vram_.allocate(rounded, alignment);
  if (!offset.has_value()) return false;   // full: an ordinary outcome for the caller
  ByteView cpu = vram_cpu_.subview(offset.value(), rounded);
  cpu.fill(0);
  record.in_vram = true;
  record.vram_offset = offset.value();
  record.gart_first = record.gart_pages = 0;
  out->cpu = cpu.first(bytes);
  out->gpu_address = vram_mc(offset.value());
  out->vram_physical = offset.value();
  out->in_vram = true;
  return true;
}

bool AmdNavi1xMemory::allocate_gtt(uint64_t bytes, uint64_t alignment, Record& record, amd_fw::GpuBuffer* out) {
  const uint64_t pages = page_round(bytes) / kPage;
  // The GART address keeps the alignment the caller asked for: the first page index is aligned to alignment / 4 KiB (the GART start is at
  // least 4 KiB aligned; place_mc aligns it far more).
  const Optional<uint64_t> first = gart_space_.allocate(pages, alignment / kPage);
  if (!first.has_value()) return false;
  if (!record.system.allocate(allocator_, pages * kPage, alignment)) [[unlikely]] {
    (void)gart_space_.release(first.value());
    return false;
  }
  if (!bind(first.value(), record.system.bus(), pages)) [[unlikely]] {
    record.system.release();
    (void)gart_space_.release(first.value());
    return false;
  }
  record.in_vram = false;
  record.gart_first = first.value();
  record.gart_pages = pages;
  out->cpu = record.system.view().first(bytes);
  out->gpu_address = gart_.value().address_of(first.value());
  out->in_vram = false;
  return true;
}

bool AmdNavi1xMemory::bind(uint64_t first, uint64_t bus, uint64_t pages) {
  // amd_core's bind takes a list of page addresses: hand it 32 at a time from a stack array (no allocation).
  uint64_t chunk[32];
  for (uint64_t done = 0; done < pages;) {
    const uint64_t n = pages - done < 32 ? pages - done : 32;
    for (uint64_t i = 0; i < n; ++i) chunk[i] = bus + (done + i) * kPage;
    if (!gart_.value().bind(first + done, ArrayView<const uint64_t>(chunk, n), gart_flags_)) [[unlikely]] {
      if (done != 0) (void)gart_.value().unbind(first, done);
      return false;
    }
    done += n;
  }
  if (tlb_ != nullptr && !tlb_->flush_gart_tlb()) [[unlikely]] {
    (void)gart_.value().unbind(first, pages);
    (void)tlb_->flush_gart_tlb();
    return false;
  }
  return true;
}

void AmdNavi1xMemory::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid() || buffer.cookie == 0 || buffer.cookie > kMaxBuffers) {
    buffer = amd_fw::GpuBuffer{};
    return;
  }
  kernel::ScopedMutex hold(lock_);
  Record& record = records_[buffer.cookie - 1];
  if (record.used) free_record(record);
  buffer = amd_fw::GpuBuffer{};
}

void AmdNavi1xMemory::free_record(Record& record) {
  if (record.in_vram) {
    (void)vram_.release(record.vram_offset);
  } else if (record.gart_pages != 0 && gart_.has_value()) {
    (void)gart_.value().unbind(record.gart_first, record.gart_pages);
    if (tlb_ != nullptr) (void)tlb_->flush_gart_tlb();   // the pages go back to the system: no stale translation may stay
    (void)gart_space_.release(record.gart_first);
  }
  record.system.release();
  record.used = false;
  record.in_vram = false;
  record.vram_offset = record.gart_first = record.gart_pages = 0;
}

}  // namespace hardware::amd_navi1x
