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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;
namespace mf = nv_memfifo;

constexpr uint32_t kMinAlign = 4096;
constexpr uint64_t kFlushPageBytes = 4096;    // 9.4 / MemoryAndFifo.md 5.2: one page, 256-byte aligned
constexpr uint64_t kDebugBufferBytes = 0x1000;
constexpr uint64_t kInstanceBlockMin = 4096;  // GF100+ instance blocks are 4 KiB

bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }
bool writes(NvTegraGpuAccess access) { return access != NvTegraGpuAccess::Read; }

// A page table's handle is the address of its object. The table memory interface carries a 64-bit handle and gives it back unchanged; the value is
// only turned back into a pointer after objects_.contains() has confirmed that it names a live object of this memory, so a stale or foreign handle is
// refused instead of being followed.
uint64_t handle_of(const NvTegraGpuObject* object) { return reinterpret_cast<uint64_t>(object); }
NvTegraGpuObject* object_of(uint64_t handle) { return reinterpret_cast<NvTegraGpuObject*>(handle); }

}  // namespace

bool NvTegraGpuMemory::initialize(const Config& config) {
  kernel::ScopedMutex guard(mutex_);
  if (ready_) [[unlikely]] return false;
  if (config.chip != NvTegraGpuChip::Gk20a && config.chip != NvTegraGpuChip::Gm20b && config.chip != NvTegraGpuChip::Gp10b) [[unlikely]] return false;
  const NvTegraGpuChipInfo& info = gpu_chip(config.chip);
  if (!mf::nvmf_describe_chip(info.chip_id, &memfifo_) || !memfifo_.tegra) [[unlikely]] return false;
  if (config.iommu) {
    const uint32_t page = config.iommu->page_bytes();
    if (!power_of_two(page) || page < kMinAlign || page > kGpuImemMaxAlign) [[unlikely]] return false;
    page_bytes_ = page;
    // 7.7 step 4: the allocator manages (1 << iommu_bit) >> pgshift pages, that is the IOVA range [0, 1 << iommu_bit).
    if (!iova_.reset(0, uint64_t{1} << info.dma_bits)) [[unlikely]] return false;
  }
  config_ = config;
  dma_bits_ = info.dma_bits;
  mapped_bytes_ = clock_ = recycled_ = leaked_ = table_l2_failures_ = 0;
  ready_ = true;
  return true;
}

void NvTegraGpuMemory::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) return;
  NvTegraGpuObject* const own[] = {flush_page_, debug_write_, debug_read_};
  for (NvTegraGpuObject* object : own) {
    if (object) destroy(object);
  }
  flush_page_ = debug_write_ = debug_read_ = nullptr;
  // Whatever is left was not freed by its owner (an address space not shut down, an object forgotten).
  while (objects_.count() != 0) {
    NvTegraGpuObject* left = nullptr;
    for (NvTegraGpuObject& object : objects_) {
      left = &object;
      break;
    }
    ++leaked_;
    left->users = 0;
    destroy(left);
  }
  ready_ = false;
}

// ---- Objects ----

int NvTegraGpuMemory::allocate(uint64_t bytes, uint32_t align, NvTegraGpuObject** out) {
  kernel::ScopedMutex guard(mutex_);
  return allocate_locked(bytes, align, out);
}

int NvTegraGpuMemory::allocate_locked(uint64_t bytes, uint32_t align, NvTegraGpuObject** out) {
  if (!ready_) [[unlikely]] return E::kEperm;
  if (!out || bytes == 0 || !power_of_two(align) || align > kGpuImemMaxAlign) [[unlikely]] return E::kEinval;
  const uint64_t alignment = align < kMinAlign ? kMinAlign : align;
  const uint64_t limit = uint64_t{1} << dma_bits_;
  if (bytes > limit) [[unlikely]] return E::kEnomem;

  NvTegraGpuObject* object = objects_.emplace(allocator_);
  if (!object) [[unlikely]] return E::kEnomem;

  if (!config_.iommu) {
    // 9.4: DMA memory, contiguous; the GPU is given the bus address, which the DMA mask bounds.
    if (!object->contiguous.allocate(allocator_, bytes, alignment)) [[unlikely]] {
      destroy(object);
      return E::kEnomem;
    }
    const uint64_t bus = object->contiguous.bus();
    if (bus >= limit || object->contiguous.size() > limit - bus) [[unlikely]] {
      destroy(object);
      return E::kEnomem;
    }
    object->contiguous.clean();   // the zeroes reach memory before the GPU can look
    object->bytes = object->contiguous.size();
    object->gpu_address = bus;
    object->view = object->contiguous.view();
    *out = object;
    return 0;
  }

  // 9.4: individual pages mapped contiguously into the GPU's IOMMU address space.
  const uint64_t page = page_bytes_;
  const uint64_t rounded = (bytes + page - 1) & ~(page - 1);
  const uint64_t count = rounded / page;
  const Optional<uint64_t> iova = iova_.allocate(rounded, alignment < page ? page : alignment);
  if (!iova.has_value()) [[unlikely]] {
    destroy(object);
    return E::kEnomem;
  }
  object->iova = *iova;
  object->bytes = rounded;
  if (!object->addresses.reserve(count)) [[unlikely]] {
    destroy(object);
    return E::kEnomem;
  }
  if (config_.cpu) {
    if (!object->pages.reserve(count)) [[unlikely]] {
      destroy(object);
      return E::kEnomem;
    }
    for (uint64_t i = 0; i < count; ++i) {
      driver::DmaBuffer* block = object->pages.emplace_back();
      if (!block || !block->allocate(allocator_, page, page)) [[unlikely]] {
        destroy(object);
        return E::kEnomem;
      }
      block->clean();
      if (!object->addresses.push_back(block->bus())) [[unlikely]] {
        destroy(object);
        return E::kEnomem;
      }
    }
  } else {
    if (!object->contiguous.allocate(allocator_, rounded, page)) [[unlikely]] {
      destroy(object);
      return E::kEnomem;
    }
    object->contiguous.clean();
    for (uint64_t i = 0; i < count; ++i) {
      if (!object->addresses.push_back(object->contiguous.bus() + i * page)) [[unlikely]] {
        destroy(object);
        return E::kEnomem;
      }
    }
    object->view = object->contiguous.view();
  }
  for (const uint64_t physical : object->addresses) {
    if (!config_.iommu->map(object->iova + uint64_t{object->iommu_pages} * page, physical, page)) [[unlikely]] {
      destroy(object);
      return E::kEnomem;
    }
    ++object->iommu_pages;
  }
  object->gpu_address = object->iova | limit;
  *out = object;
  return 0;
}

int NvTegraGpuMemory::free(NvTegraGpuObject* object) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_ || !owns(object) || object->table) [[unlikely]] return E::kEinval;
  if (object == flush_page_ || object == debug_write_ || object == debug_read_) [[unlikely]] return E::kEinval;
  if (object->users != 0) [[unlikely]] return E::kEbusy;
  destroy(object);
  return 0;
}

void NvTegraGpuMemory::destroy(NvTegraGpuObject* object) {
  unmap_cpu(object);
  if (config_.iommu) {
    if (object->iommu_pages != 0) config_.iommu->unmap(object->iova, uint64_t{object->iommu_pages} * page_bytes_);
    if (object->bytes != 0) (void)iova_.release(object->iova);
  }
  objects_.erase(object);   // the DmaBuffers give their memory back
}

// ---- CPU access ----

int NvTegraGpuMemory::map_cpu(NvTegraGpuObject* object) {
  if (!object->view.empty()) return 0;
  recycle(object->bytes);
  ByteView view;
  bool mapped = config_.cpu->map(object->addresses.view(), page_bytes_, &view);
  if (!mapped) {
    // Out of CPU address space: give back every unused mapping and try once more.
    recycle(UINT64_MAX);
    mapped = config_.cpu->map(object->addresses.view(), page_bytes_, &view);
  }
  if (!mapped || view.size() < object->bytes) [[unlikely]] {
    if (mapped) config_.cpu->unmap(view);
    return E::kEnomem;
  }
  object->view = view;
  object->mapper_view = true;
  mapped_bytes_ += object->bytes;
  return 0;
}

void NvTegraGpuMemory::unmap_cpu(NvTegraGpuObject* object) {
  if (!object->mapper_view) return;
  config_.cpu->unmap(object->view);
  mapped_bytes_ -= object->bytes;
  object->view = ByteView();
  object->mapper_view = false;
}

void NvTegraGpuMemory::recycle(uint64_t needed) {
  const uint64_t limit = config_.mapped_limit;
  for (;;) {
    const bool fits = needed == UINT64_MAX ? false : (mapped_bytes_ <= limit && needed <= limit - mapped_bytes_);
    if (fits) return;
    NvTegraGpuObject* oldest = nullptr;
    for (NvTegraGpuObject& object : objects_) {
      if (!object.mapper_view || object.users != 0 || object.table) continue;
      if (!oldest || object.last_use < oldest->last_use) oldest = &object;
    }
    if (!oldest) return;
    unmap_cpu(oldest);
    ++recycled_;
  }
}

int NvTegraGpuMemory::acquire(NvTegraGpuObject* object, NvTegraGpuAccess access, ByteView* out) {
  (void)access;   // every access drops the CPU's lines: a write to part of a line must not write back a stale rest of it
  kernel::ScopedMutex guard(mutex_);
  if (!ready_ || !owns(object) || !out) [[unlikely]] return E::kEinval;
  // What the GPU wrote and still holds in its L2 goes to memory first.
  if (config_.l2) {
    const int flushed = config_.l2->l2_flush();
    if (flushed != 0) [[unlikely]] return flushed;
  }
  if (object->view.empty()) {
    const int mapped = map_cpu(object);
    if (mapped != 0) [[unlikely]] return mapped;
  }
  ++object->users;
  driver::dma_invalidate(object->view);
  *out = object->view;
  return 0;
}

int NvTegraGpuMemory::release(NvTegraGpuObject* object, NvTegraGpuAccess access) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_ || !owns(object) || object->users == 0) [[unlikely]] return E::kEinval;
  int status = 0;
  if (writes(access)) {
    // The write barrier: the CPU's lines reach memory before the GPU is told to look, and the L2 drops what it held of the object.
    driver::dma_clean(object->view);
    if (config_.l2) status = config_.l2->l2_invalidate();
  }
  --object->users;
  object->last_use = ++clock_;
  if (object->users == 0) recycle(0);
  return status;
}

// ---- MMU ----

mf::NvMemFifoSpaceConfig NvTegraGpuMemory::space_config(uint64_t start, uint64_t bytes) const {
  mf::NvMemFifoSpaceConfig config;
  config.start = start;
  config.bytes = bytes;
  // 9.4: GK20A 128 KiB big pages (fb big page shift 17); GM20B the GM200 VMM with 64 KiB, chosen per instance by fb_init; GP10B: the GP100 layout,
  // whose big pages are 64 KiB (the field is ignored there).
  switch (config_.chip) {
    case NvTegraGpuChip::Gk20a: config.big_page_bytes = 128 * 1024; break;
    case NvTegraGpuChip::Gm20b: config.big_page_bytes = 64 * 1024; break;
    default: config.big_page_bytes = 0; break;
  }
  return config;
}

int NvTegraGpuMemory::fb_init(driver::IRegisterSpace& bar0) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return E::kEperm;
  if (flush_page_ || debug_write_) [[unlikely]] return E::kEbusy;

  mf::NvMemFifoMmuSetup setup;
  if (config_.chip == NvTegraGpuChip::Gk20a) {
    setup.big_page = mf::NvMemFifoBigPage::Size128K;
    return mf::nvmf_mmu_setup(memfifo_, bar0, setup) == mf::NvMemFifoWait::Ok ? 0 : E::kEio;
  }

  // GM20B, GP10B: the GM200 sequence with the flush page (kept until shutdown: the FB reads it) and the debug buffers in system memory.
  NvTegraGpuObject* flush = nullptr;
  NvTegraGpuObject* write_buffer = nullptr;
  NvTegraGpuObject* read_buffer = nullptr;
  int status = allocate_locked(kFlushPageBytes, kMinAlign, &flush);
  if (status == 0) status = allocate_locked(kDebugBufferBytes, kMinAlign, &write_buffer);
  if (status == 0) status = allocate_locked(kDebugBufferBytes, kMinAlign, &read_buffer);
  if (status != 0) [[unlikely]] {
    NvTegraGpuObject* const made[] = {flush, write_buffer, read_buffer};
    for (NvTegraGpuObject* object : made) {
      if (object) destroy(object);
    }
    return status;
  }

  setup.big_page = mf::NvMemFifoBigPage::PerInstance;
  setup.debug_write = {mf::NvMemFifoAperture::SystemNonCoherent, write_buffer->gpu_address, false};
  setup.debug_read = {mf::NvMemFifoAperture::SystemNonCoherent, read_buffer->gpu_address, false};
  setup.debug_bytes = kDebugBufferBytes;
  mf::NvMemFifoWait wait = mf::nvmf_set_flush_page(memfifo_, bar0, flush->gpu_address);
  if (wait == mf::NvMemFifoWait::Ok) wait = mf::nvmf_mmu_setup(memfifo_, bar0, setup);
  if (wait != mf::NvMemFifoWait::Ok) [[unlikely]] {
    destroy(flush);
    destroy(write_buffer);
    destroy(read_buffer);
    return E::kEio;
  }
  flush_page_ = flush;
  debug_write_ = write_buffer;
  debug_read_ = read_buffer;
  return 0;
}

int NvTegraGpuMemory::bind_instance(NvTegraGpuObject* block, const mf::NvMemFifoAddressSpace& space) {
  const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
  if (!pdb.has_value()) [[unlikely]] return E::kEinval;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!ready_ || !owns(block) || block->bytes < kInstanceBlockMin) [[unlikely]] return E::kEinval;
  }
  ByteView view;
  const int acquired = acquire(block, NvTegraGpuAccess::ReadWrite, &view);
  if (acquired != 0) [[unlikely]] return acquired;
  const bool bound = mf::nvmf_bind_instance_pdb(memfifo_, view, *pdb);
  const int released = release(block, NvTegraGpuAccess::ReadWrite);
  if (!bound) [[unlikely]] return E::kEinval;
  return released;
}

// ---- Page-table memory ----

bool NvTegraGpuMemory::allocate_table(uint64_t bytes, uint32_t align, mf::NvMemFifoTable* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!out) [[unlikely]] return false;
  NvTegraGpuObject* object = nullptr;
  if (allocate_locked(bytes, align, &object) != 0) [[unlikely]] return false;
  // The walker keeps the view for the table's life: the table stays mapped (pinned) and is never recycled.
  if (object->view.empty() && map_cpu(object) != 0) [[unlikely]] {
    destroy(object);
    return false;
  }
  object->table = true;
  out->address = object->gpu_address;
  out->aperture = mf::NvMemFifoAperture::SystemNonCoherent;   // 9.4: the GPU's tables are non-coherent system memory
  out->view = object->view;
  out->handle = handle_of(object);
  return true;
}

void NvTegraGpuMemory::free_table(const mf::NvMemFifoTable& table) {
  kernel::ScopedMutex guard(mutex_);
  NvTegraGpuObject* object = object_of(table.handle);
  if (!ready_ || !owns(object) || !object->table) [[unlikely]] return;
  destroy(object);
}

void NvTegraGpuMemory::tables_written() {
  kernel::ScopedMutex guard(mutex_);
  if (!ready_) [[unlikely]] return;
  for (NvTegraGpuObject& object : objects_) {
    if (object.table) driver::dma_clean(object.view);
  }
  if (config_.l2 && config_.l2->l2_invalidate() != 0) [[unlikely]] ++table_l2_failures_;
}

}  // namespace hardware::nv_tegra
