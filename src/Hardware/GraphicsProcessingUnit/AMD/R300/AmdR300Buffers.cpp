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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Buffers.hpp"

namespace hardware::amd_r300 {

namespace {
constexpr uint64_t kPage = amd_radeon::kGpuPageBytes;
constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
}  // namespace

const char* buffer_status_name(BufferStatus status) {
  switch (status) {
    case BufferStatus::Ok: return "ok";
    case BufferStatus::OutOfMemory: return "out of memory";
    case BufferStatus::NoSpace: return "no room in the domain";
    case BufferStatus::BadRequest: return "bad request";
    case BufferStatus::NoGart: return "no GART (AGP)";
    case BufferStatus::NotReady: return "not set up";
  }
  return "?";
}

BufferStatus AmdR300Buffers::init_vram(const AddressLayout& layout, ByteView aperture) {
  if (layout.real_size == 0 || layout.real_size > 0x100000000ull || layout.vram_start > 0xFFFFFFFFull) [[unlikely]] {
    return BufferStatus::BadRequest;
  }
  kernel::ScopedMutex guard(lock_);
  layout_ = layout;
  aperture_ = aperture;
  if (!vram_.reset(0, layout.real_size & ~(kPage - 1))) [[unlikely]] return BufferStatus::BadRequest;
  vram_ready_ = true;
  return BufferStatus::Ok;
}

BufferStatus AmdR300Buffers::init_gart_memory(ByteView* table, uint64_t* table_address) {
  if (!vram_ready_) [[unlikely]] return BufferStatus::NotReady;
  const GartKind kind = chip_.gart_kind();
  if (kind == GartKind::Agp) [[unlikely]] return BufferStatus::NoGart;
  // The dummy page: PCI GART entries are 32-bit bus addresses, and the others take it as well, so it lies below 4 GiB.
  if (!dummy_.allocate(allocator_, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return BufferStatus::OutOfMemory;
  const uint64_t bytes = round_page(gart_table_bytes(kind, layout_.gtt_size));
  if (bytes == 0) [[unlikely]] {
    dummy_.release();
    return BufferStatus::BadRequest;
  }
  if (gart_table_in_vram(kind)) {
    Optional<uint64_t> offset;
    {
      kernel::ScopedMutex guard(lock_);
      offset = vram_.allocate(bytes, kPage);
    }
    // It is written by the CPU: it must lie inside the visible aperture.
    if (!offset.has_value() || offset.value() > aperture_.size() || bytes > aperture_.size() - offset.value()) [[unlikely]] {
      if (offset.has_value()) {
        kernel::ScopedMutex guard(lock_);
        (void)vram_.release(offset.value());
      }
      dummy_.release();
      return BufferStatus::NoSpace;
    }
    table_vram_offset_ = offset.value(), table_vram_bytes_ = bytes;
    *table = aperture_.subview(offset.value(), bytes);
    table->fill(0);
    *table_address = layout_.vram_start + offset.value();
    return BufferStatus::Ok;
  }
  // PCI GART: 32-bit table address (AIC_PT_BASE). Chipset GART: bits 39:32 go into GART_BASE, so a 40-bit part may place it anywhere.
  const driver::DmaZone zone = kind == GartKind::Pci ? driver::DmaZone::Below4G : system_zone();
  if (!table_dma_.allocate(allocator_, bytes, kPage, zone)) [[unlikely]] {
    dummy_.release();
    return BufferStatus::OutOfMemory;
  }
  *table = table_dma_.view();
  *table_address = table_dma_.bus();
  return BufferStatus::Ok;
}

BufferStatus AmdR300Buffers::init_gtt(amd_radeon::AmdRadeonGart& gart) {
  if (layout_.gtt_size == 0 || layout_.gtt_start > 0xFFFFFFFFull || layout_.gtt_size > 0x100000000ull - layout_.gtt_start) [[unlikely]] {
    return BufferStatus::BadRequest;
  }
  if (gart.entry_count() == 0 || uint64_t{gart.entry_count()} * kPage < layout_.gtt_size) [[unlikely]] return BufferStatus::NotReady;
  // Every entry of the table the chip reads points at the dummy page before anything is bound (the shadow already does).
  gart.restore();
  kernel::ScopedMutex guard(lock_);
  if (!gtt_.reset(0, layout_.gtt_size)) [[unlikely]] return BufferStatus::BadRequest;
  gart_ = &gart;
  gtt_ready_ = true;
  return BufferStatus::Ok;
}

void AmdR300Buffers::shutdown() {
  {
    kernel::ScopedMutex guard(lock_);
    if (table_vram_bytes_ != 0) (void)vram_.release(table_vram_offset_);
    table_vram_offset_ = table_vram_bytes_ = 0;
    gart_ = nullptr;
    gtt_ready_ = vram_ready_ = false;
  }
  table_dma_.release();
  dummy_.release();
}

BufferStatus AmdR300Buffers::create(Domain domain, uint64_t bytes, uint64_t alignment, GpuBuffer* out) {
  if (bytes == 0 || bytes > 0x100000000ull || alignment == 0 || (alignment & (alignment - 1)) != 0 || out->live()) [[unlikely]] {
    return BufferStatus::BadRequest;
  }
  const uint64_t size = round_page(bytes);
  const uint64_t align = alignment < kPage ? kPage : alignment;
  if (domain == Domain::Gtt) return create_gtt(size, align, out);
  Optional<uint64_t> offset;
  {
    kernel::ScopedMutex guard(lock_);
    if (!vram_ready_) [[unlikely]] return BufferStatus::NotReady;
    offset = vram_.allocate(size, align);
  }
  if (!offset.has_value()) return BufferStatus::NoSpace;   // full: an ordinary outcome
  out->domain = Domain::Vram;
  out->offset = offset.value();
  out->gpu_address = layout_.vram_start + offset.value();
  out->bytes = size;
  const bool visible = offset.value() <= aperture_.size() && size <= aperture_.size() - offset.value();
  out->cpu = visible ? aperture_.subview(offset.value(), size) : ByteView();
  return BufferStatus::Ok;
}

bool AmdR300Buffers::bind_pages(uint64_t gtt_offset, uint64_t bus, uint64_t pages) {
  uint64_t chunk[kBindChunk];
  for (uint64_t done = 0; done < pages;) {
    const uint64_t count = pages - done < kBindChunk ? pages - done : kBindChunk;
    for (uint64_t i = 0; i < count; ++i) chunk[i] = bus + (done + i) * kPage;
    const amd_radeon::GartStatus status =
        gart_->bind(gtt_offset + done * kPage, ArrayView<const uint64_t>(chunk, count), static_cast<uint32_t>(kPage), kGartFlags);
    if (status != amd_radeon::GartStatus::Ok) [[unlikely]] {
      if (done != 0) (void)gart_->unbind(gtt_offset, done, static_cast<uint32_t>(kPage));
      return false;
    }
    done += count;
  }
  return true;
}

BufferStatus AmdR300Buffers::create_gtt(uint64_t size, uint64_t alignment, GpuBuffer* out) {
  if (chip_.gart_kind() == GartKind::Agp) [[unlikely]] return BufferStatus::NoGart;
  Optional<uint64_t> offset;
  {
    kernel::ScopedMutex guard(lock_);
    if (!gtt_ready_) [[unlikely]] return BufferStatus::NotReady;
    offset = gtt_.allocate(size, alignment);
  }
  if (!offset.has_value()) return BufferStatus::NoSpace;
  driver::DmaBuffer pages;
  if (!pages.allocate(allocator_, size, kPage, system_zone())) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    (void)gtt_.release(offset.value());
    return BufferStatus::OutOfMemory;
  }
  if (!bind_pages(offset.value(), pages.bus(), size / kPage)) [[unlikely]] {
    kernel::ScopedMutex guard(lock_);
    (void)gtt_.release(offset.value());
    return BufferStatus::OutOfMemory;
  }
  out->domain = Domain::Gtt;
  out->offset = offset.value();
  out->gpu_address = layout_.gtt_start + offset.value();
  out->bytes = size;
  out->cpu = pages.view();
  out->system = static_cast<driver::DmaBuffer&&>(pages);
  return BufferStatus::Ok;
}

void AmdR300Buffers::destroy(GpuBuffer& buffer) {
  if (!buffer.live()) return;
  if (buffer.domain == Domain::Gtt) {
    if (gart_) (void)gart_->unbind(buffer.offset, buffer.bytes / kPage, static_cast<uint32_t>(kPage));
    kernel::ScopedMutex guard(lock_);
    (void)gtt_.release(buffer.offset);
  } else {
    kernel::ScopedMutex guard(lock_);
    (void)vram_.release(buffer.offset);
  }
  buffer.system.release();   // after the unbind: the GPU no longer reaches the pages
  buffer = GpuBuffer();
}

uint64_t AmdR300Buffers::vram_free_bytes() const {
  kernel::ScopedMutex guard(lock_);
  return vram_ready_ ? vram_.free_bytes() : 0;
}

}  // namespace hardware::amd_r300
