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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVmContext.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

constexpr uint64_t kPage = kGpuPage;
constexpr uint32_t kNoCatalogueBaseRegister = 0xFFFFFFFFu;   // section 9: the firmware picks one when it schedules work from the context

}  // namespace

const char* gpu_status_name(GpuStatus status) {
  switch (status) {
    case GpuStatus::Ok: return "ok";
    case GpuStatus::Invalid: return "invalid argument";
    case GpuStatus::NoMemory: return "out of memory";
    case GpuStatus::Exists: return "already mapped";
    case GpuStatus::NotFound: return "not found";
    case GpuStatus::Busy: return "busy";
    case GpuStatus::TimedOut: return "timed out";
    case GpuStatus::NoSpace: return "no space in the client CCB";
    case GpuStatus::Lost: return "device lost";
    case GpuStatus::Denied: return "not permitted";
    case GpuStatus::Faulted: return "context faulted";
  }
  return "unknown";
}

// --- PvrRogueBuffer

GpuStatus PvrRogueBuffer::create(uint64_t bytes, uint64_t flags, bool below_4g) {
  if (size_ != 0) [[unlikely]] return GpuStatus::Invalid;
  if (bytes == 0 || bytes > kGpuAddressLimit || (flags & ~kBoFlagsMask) != 0) [[unlikely]] return GpuStatus::Invalid;
  if ((flags & kBoPmFwProtect) != 0 && (flags & kBoAllowCpuUserspaceAccess) != 0) [[unlikely]] return GpuStatus::Invalid;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  const uint64_t count = (rounded + kChunkBytes - 1) / kChunkBytes;
  if (!chunks_.reserve(count)) [[unlikely]] return GpuStatus::NoMemory;
  const driver::DmaZone zone = below_4g ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  for (uint64_t done = 0; done < rounded; done += kChunkBytes) {
    const uint64_t piece = rounded - done < kChunkBytes ? rounded - done : kChunkBytes;
    driver::DmaBuffer chunk;
    if (!chunk.allocate(allocator_, piece, kPage, zone) || chunk.bus() >= kGpuAddressLimit || piece > kGpuAddressLimit - chunk.bus()) [[unlikely]] {
      chunks_.clear();
      return GpuStatus::NoMemory;
    }
    chunk.clean();
    if (!chunks_.push_back(static_cast<driver::DmaBuffer&&>(chunk))) [[unlikely]] {
      chunks_.clear();
      return GpuStatus::NoMemory;
    }
  }
  size_ = rounded;
  flags_ = flags;
  return GpuStatus::Ok;
}

uint64_t PvrRogueBuffer::pte_flags() const {
  return ((flags_ & kBoBypassDeviceCache) ? kPteSlcBypass : 0) | ((flags_ & kBoPmFwProtect) ? kPtePmMetaProtect : 0);
}

bool PvrRogueBuffer::segment(uint64_t offset, uint64_t* physical, uint64_t* run) const {
  if (offset >= size_) return false;
  const driver::DmaBuffer* chunk = chunks_.get(offset / kChunkBytes);
  if (chunk == nullptr) [[unlikely]] return false;
  const uint64_t within = offset % kChunkBytes;
  *physical = chunk->bus() + within;
  *run = chunk->size() - within;
  return true;
}

ByteView PvrRogueBuffer::piece(uint64_t offset, uint64_t bytes) const {
  if (offset >= size_) [[unlikely]] return ByteView();
  const driver::DmaBuffer* chunk = chunks_.get(offset / kChunkBytes);
  ByteView out;
  if (chunk == nullptr || !chunk->view().try_subview(offset % kChunkBytes, bytes, &out)) [[unlikely]] return ByteView();
  return out;
}

bool PvrRogueBuffer::write32(uint64_t offset, uint32_t value) const {
  if ((offset & 3) != 0) [[unlikely]] return false;
  const ByteView slot = piece(offset, 4);
  if (slot.size() != 4) [[unlikely]] return false;
  ByteWriter(slot).le32(value);
  driver::dma_clean(slot);
  return true;
}

bool PvrRogueBuffer::read32(uint64_t offset, uint32_t* value) const {
  if ((offset & 3) != 0) [[unlikely]] return false;
  const ByteView slot = piece(offset, 4);
  if (slot.size() != 4) [[unlikely]] return false;
  driver::dma_invalidate(slot);
  *value = ByteReader(slot).le32();
  return true;
}

// --- PvrRogueVmContext

PvrRogueVmContext::~PvrRogueVmContext() {
  // destroy() is the orderly way (it flushes); here only what is left is freed (an object that was never created, or a test).
  mappings_.clear();
  memory_context_.release();
  space_.shutdown();
}

GpuStatus PvrRogueVmContext::create(PvrRogueFirmwareHeap& heap) {
  kernel::ScopedMutex hold(mutex_);
  if (memory_context_.valid()) [[unlikely]] return GpuStatus::Invalid;
  if (!space_.initialize(heap.phys_bus_width() <= 32)) [[unlikely]] return GpuStatus::NoMemory;
  const FwMemoryError error = heap.allocate(fwif::RogueFwifFwmemcontext::kSize, false, memory_context_);
  if (error != FwMemoryError::None) [[unlikely]] {
    space_.shutdown();
    return error == FwMemoryError::NotReady || error == FwMemoryError::BadRange ? GpuStatus::Invalid : GpuStatus::NoMemory;
  }
  memory_context_.zero();
  memory_context_.write(fwif::RogueFwifFwmemcontext::pc_dev_paddr, space_.catalogue_physical());
  memory_context_.write(fwif::RogueFwifFwmemcontext::page_cat_base_reg_set, kNoCatalogueBaseRegister);
  (void)space_.take_flush_flags();   // nothing of this address space can be cached yet
  return GpuStatus::Ok;
}

void PvrRogueVmContext::destroy(IMmuFlusher& flusher) {
  kernel::ScopedMutex hold(mutex_);
  if (!space_.ready()) return;
  for (const Mapping& mapping : mappings_) unmap_pages(mapping.address, mapping.bytes);
  const uint32_t flags = space_.take_flush_flags();
  // The device is lost if this fails (the flusher has already tried a hard reset): nothing reads the pages any more, so they are freed either way.
  if (flags != 0) (void)flusher.flush_mmu(flags);
  mappings_.clear();
  memory_context_.release();
  space_.shutdown();
}

PvrRogueAddressSpace::Result PvrRogueVmContext::map_pages(const PvrRogueBuffer& buffer, uint64_t offset, uint64_t address, uint64_t bytes) {
  uint64_t done = 0;
  while (done < bytes) {
    uint64_t physical = 0, run = 0;
    if (!buffer.segment(offset + done, &physical, &run)) [[unlikely]] {
      unmap_pages(address, done);
      return PvrRogueAddressSpace::Result::BadRange;
    }
    const uint64_t piece = run < bytes - done ? run : bytes - done;
    const PvrRogueAddressSpace::Result result = space_.map(address + done, physical, piece, buffer.pte_flags());
    if (result != PvrRogueAddressSpace::Result::Done) [[unlikely]] {
      unmap_pages(address, done);
      return result;
    }
    done += piece;
  }
  return PvrRogueAddressSpace::Result::Done;
}

void PvrRogueVmContext::unmap_pages(uint64_t address, uint64_t bytes) {
  if (bytes != 0) (void)space_.unmap(address, bytes);
}

GpuStatus PvrRogueVmContext::map(const SharedPointer<PvrRogueBuffer>& buffer, uint64_t offset, uint64_t device_address, uint64_t bytes, uint32_t flags,
                                 const PvrRogueDeviceInfo& info, IMmuFlusher& flusher) {
  if (!buffer) [[unlikely]] return GpuStatus::Invalid;
  const PvrRogueBuffer& bo = *buffer;
  // Section 17: flags 0; device address, offset and size page-aligned; offset + size inside the BO (without wrapping); the range inside one heap.
  if (flags != 0 || bytes == 0 || ((device_address | offset | bytes) & (kPage - 1)) != 0) [[unlikely]] return GpuStatus::Invalid;
  if (offset >= bo.size() || bytes > bo.size() - offset) [[unlikely]] return GpuStatus::Invalid;
  const Optional<HeapId> heap = heap_of(device_address, bytes);
  if (!heap.has_value()) [[unlikely]] return GpuStatus::Invalid;
  if (heap.value() == HeapId::Rgnhdr && !info.has(Quirk::Brn63142)) [[unlikely]] return GpuStatus::Invalid;   // size 0 on other cores

  kernel::ScopedMutex hold(mutex_);
  if (!space_.ready()) [[unlikely]] return GpuStatus::Invalid;
  for (const Mapping& mapping : mappings_) {
    if (device_address < mapping.address + mapping.bytes && mapping.address < device_address + bytes) [[unlikely]] return GpuStatus::Exists;
  }
  if (!mappings_.reserve(mappings_.count() + 1)) [[unlikely]] return GpuStatus::NoMemory;
  switch (map_pages(bo, offset, device_address, bytes)) {
    case PvrRogueAddressSpace::Result::Done: break;
    case PvrRogueAddressSpace::Result::AlreadyMapped: return GpuStatus::Exists;
    case PvrRogueAddressSpace::Result::OutOfMemory: (void)space_.take_flush_flags(); return GpuStatus::NoMemory;
    case PvrRogueAddressSpace::Result::BadRange:
    case PvrRogueAddressSpace::Result::NotReady: return GpuStatus::Invalid;
  }
  if (flusher.flush_mmu(space_.take_flush_flags()) != FwStatus::Ok) [[unlikely]] {
    // The device is lost (a hard reset and a second flush failed): undo, so that the BO is not left referenced by tables nothing will flush.
    unmap_pages(device_address, bytes);
    (void)space_.take_flush_flags();
    return GpuStatus::Lost;
  }
  Mapping record;
  record.address = device_address;
  record.bytes = bytes;
  record.offset = offset;
  record.buffer = buffer;
  if (!mappings_.push_back(static_cast<Mapping&&>(record))) [[unlikely]] {   // (reserved above: cannot fail)
    unmap_pages(device_address, bytes);
    (void)flusher.flush_mmu(space_.take_flush_flags());
    return GpuStatus::NoMemory;
  }
  return GpuStatus::Ok;
}

GpuStatus PvrRogueVmContext::unmap(uint64_t device_address, uint64_t bytes, IMmuFlusher& flusher) {
  kernel::ScopedMutex hold(mutex_);
  for (uint64_t i = 0; i < mappings_.count(); ++i) {
    const Mapping& mapping = mappings_[i];
    if (mapping.address != device_address || mapping.bytes != bytes) continue;
    unmap_pages(device_address, bytes);
    const FwStatus flushed = flusher.flush_mmu(space_.take_flush_flags());
    // The BO reference goes only after the flush: until then the GPU may still reach its pages through a cached translation.
    (void)mappings_.remove_at(i);
    return flushed == FwStatus::Ok ? GpuStatus::Ok : GpuStatus::Lost;
  }
  return GpuStatus::NotFound;
}

bool PvrRogueVmContext::find(uint64_t device_address, uint64_t bytes, SharedPointer<PvrRogueBuffer>* buffer, uint64_t* offset) {
  kernel::ScopedMutex hold(mutex_);
  for (const Mapping& mapping : mappings_) {
    if (device_address >= mapping.address && device_address - mapping.address < mapping.bytes && bytes <= mapping.bytes - (device_address - mapping.address)) {
      *buffer = mapping.buffer;
      *offset = mapping.offset + (device_address - mapping.address);
      return true;
    }
  }
  return false;
}

uint32_t PvrRogueVmContext::mapping_count() {
  kernel::ScopedMutex hold(mutex_);
  return static_cast<uint32_t>(mappings_.count());
}

uint64_t PvrRogueVmContext::entry(uint64_t device_address) {
  kernel::ScopedMutex hold(mutex_);
  return space_.entry(device_address);
}

}  // namespace hardware::pvr_rogue
