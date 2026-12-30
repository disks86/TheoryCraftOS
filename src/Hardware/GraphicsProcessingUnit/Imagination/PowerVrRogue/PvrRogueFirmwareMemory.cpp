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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
// The flags of every firmware page (section 9, "Firmware memory").
// Rogue: uncached objects bypass the SLC. Volcanic has no such bit (section 9); AXCACHE 0 (device non-bufferable) is the strictest attribute and is
// used for every firmware page, cached or not (the document gives no AXCACHE for the firmware heap; status file, open gaps).
constexpr uint64_t page_flags(bool cached, bool volcanic) {
  return volcanic ? (kPtePmMetaProtect | pte_axcache(0)) : (kPtePmMetaProtect | (cached ? 0 : kPteSlcBypass));
}

}  // namespace

const char* fw_memory_error_name(FwMemoryError error) {
  switch (error) {
    case FwMemoryError::None: return "none";
    case FwMemoryError::NotReady: return "firmware heap not ready";
    case FwMemoryError::BadRange: return "bad firmware heap range";
    case FwMemoryError::OutOfSpace: return "firmware heap full";
    case FwMemoryError::OutOfMemory: return "out of memory";
    case FwMemoryError::Unreachable: return "memory beyond the GPU's reach";
  }
  return "unknown";
}

// --- PvrRogueFwObject

void PvrRogueFwObject::take(PvrRogueFwObject& other) {
  heap_ = other.heap_;
  memory_ = static_cast<driver::DmaBuffer&&>(other.memory_);
  offset_ = other.offset_;
  bytes_ = other.bytes_;
  mapped_ = other.mapped_;
  fw_address_ = other.fw_address_;
  cached_ = other.cached_;
  fixed_ = other.fixed_;
  other.heap_ = nullptr;
  other.offset_ = other.bytes_ = other.mapped_ = 0;
  other.fw_address_ = 0;
}

void PvrRogueFwObject::release() {
  if (heap_ == nullptr) return;
  heap_->unplace(*this);
  memory_.release();
  heap_ = nullptr;
  offset_ = bytes_ = mapped_ = 0;
  fw_address_ = 0;
}

void PvrRogueFwObject::write8(uint32_t offset, uint8_t value) const {
  const ByteView slot = view().subview(offset, 1);
  slot[0] = value;
  driver::dma_clean(slot);
}
void PvrRogueFwObject::write32(uint32_t offset, uint32_t value) const {
  const ByteView slot = view().subview(offset, 4);
  ByteWriter(slot).le32(value);
  driver::dma_clean(slot);
}
void PvrRogueFwObject::write64(uint32_t offset, uint64_t value) const {
  const ByteView slot = view().subview(offset, 8);
  ByteWriter(slot).le64(value);
  driver::dma_clean(slot);
}
uint8_t PvrRogueFwObject::read8(uint32_t offset) const {
  const ByteView slot = view().subview(offset, 1);
  driver::dma_invalidate(slot);
  return slot[0];
}
uint32_t PvrRogueFwObject::read32(uint32_t offset) const {
  const ByteView slot = view().subview(offset, 4);
  driver::dma_invalidate(slot);
  return ByteReader(slot).le32();
}
uint64_t PvrRogueFwObject::read64(uint32_t offset) const {
  const ByteView slot = view().subview(offset, 8);
  driver::dma_invalidate(slot);
  return ByteReader(slot).le64();
}

void PvrRogueFwObject::write(fwif::Member member, uint64_t value) const {
  const uint32_t bytes = member.bytes < 8 ? member.bytes : 8;
  const ByteView slot = view().subview(member.offset, bytes);
  for (uint32_t i = 0; i < bytes; ++i) slot[i] = static_cast<uint8_t>(value >> (8 * i));
  driver::dma_clean(slot);
}

uint64_t PvrRogueFwObject::read(fwif::Member member) const {
  const uint32_t bytes = member.bytes < 8 ? member.bytes : 8;
  const ByteView slot = view().subview(member.offset, bytes);
  driver::dma_invalidate(slot);
  uint64_t value = 0;
  for (uint32_t i = 0; i < bytes; ++i) value |= uint64_t{slot[i]} << (8 * i);
  return value;
}

bool PvrRogueFwObject::copy_in(uint64_t offset, ConstByteView bytes) const {
  ByteView target;
  if (!view().try_subview(offset, bytes.size(), &target)) [[unlikely]] return false;
  if (!target.copy_from(bytes)) [[unlikely]] return false;
  driver::dma_clean(target);
  return true;
}

bool PvrRogueFwObject::copy_out(uint64_t offset, ByteView out) const {
  ByteView source;
  if (!view().try_subview(offset, out.size(), &source)) [[unlikely]] return false;
  driver::dma_invalidate(source);
  return out.copy_from(ConstByteView(source));
}

void PvrRogueFwObject::zero() const {
  view().fill(0);
  driver::dma_clean(view());
}

// --- PvrRogueFirmwareHeap

FwMemoryError PvrRogueFirmwareHeap::initialize(FirmwareProcessor processor, uint32_t phys_bus_width, bool volcanic, bool entry_parity) {
  shutdown();
  FirmwareHeapLayout layout;
  if (!firmware_heap_layout(processor, &layout, volcanic) || phys_bus_width < 32 || phys_bus_width > 64) [[unlikely]] return FwMemoryError::BadRange;
  if (!general_.reset(0, layout.general_end)) [[unlikely]] return FwMemoryError::BadRange;
  const bool below_4g = phys_bus_width <= 32;
  if (processor == FirmwareProcessor::Mips) {
    if (!mips_table_.initialize(allocator_, layout.log2_size, phys_bus_width)) [[unlikely]] return FwMemoryError::OutOfMemory;
  } else if (!kernel_vm_.initialize(below_4g, volcanic && entry_parity)) [[unlikely]] {
    return FwMemoryError::OutOfMemory;
  }
  if (volcanic) {
    // Volcanic section 8, "Firmware memory": the code, private-data and read-only-data sub-heaps hold only the image's objects. They are taken out of
    // the general part now (no memory behind them), so that no interface object lands inside one; the image's fixed placements reuse them.
    for (uint32_t i = 0; i < kVolcanicPrivateSubHeaps; ++i) {
      const VolcanicSubHeap& sub = kVolcanicPrivateSubHeap[i];
      if (!general_.reserve(sub.offset, sub.bytes)) [[unlikely]] {
        shutdown();
        return FwMemoryError::BadRange;
      }
      fixed_[i] = FixedRange{sub.offset, sub.bytes, false, true};
    }
  }
  layout_ = layout;
  phys_bus_width_ = phys_bus_width;
  return FwMemoryError::None;
}

void PvrRogueFirmwareHeap::shutdown() {
  kernel_vm_.shutdown();
  mips_table_.shutdown();
  for (FixedRange& range : fixed_) range = FixedRange{};
  (void)general_.reset(0, 1);
  layout_ = FirmwareHeapLayout{};
  phys_bus_width_ = 0;
  objects_ = 0;
  mips_changed_ = false;
}

bool PvrRogueFirmwareHeap::overlaps_fixed(uint64_t offset, uint64_t bytes) const {
  for (const FixedRange& range : fixed_) {
    if (range.live && offset < range.offset + range.bytes && range.offset < offset + bytes) return true;
  }
  return false;
}

FwMemoryError PvrRogueFirmwareHeap::allocate(uint64_t bytes, bool cached, PvrRogueFwObject& out) {
  out.release();
  kernel::ScopedMutex hold(mutex_);
  if (!ready()) [[unlikely]] return FwMemoryError::NotReady;
  if (bytes == 0 || bytes > layout_.size) [[unlikely]] return FwMemoryError::BadRange;
  const Optional<uint64_t> offset = general_.allocate(round_page(bytes), kPage);
  if (!offset.has_value()) return FwMemoryError::OutOfSpace;   // full: an ordinary outcome the caller reports
  const FwMemoryError error = place(offset.value(), bytes, cached, false, out);
  if (error != FwMemoryError::None) [[unlikely]] (void)general_.release(offset.value());
  return error;
}

FwMemoryError PvrRogueFirmwareHeap::allocate_at(uint64_t offset, uint64_t bytes, bool cached, PvrRogueFwObject& out) {
  out.release();
  kernel::ScopedMutex hold(mutex_);
  if (!ready()) [[unlikely]] return FwMemoryError::NotReady;
  const uint64_t rounded = round_page(bytes);
  if (bytes == 0 || (offset & (kPage - 1)) != 0 || offset >= layout_.size || rounded > layout_.size - offset) [[unlikely]] return FwMemoryError::BadRange;
  if (overlaps_fixed(offset, rounded)) [[unlikely]] return FwMemoryError::BadRange;
  const bool in_general = offset < layout_.general_end;
  if (in_general && rounded > layout_.general_end - offset) [[unlikely]] return FwMemoryError::BadRange;   // straddles the config area
  // A slot: a released fixed range that already covers this one (its general-part space is still taken), else a free slot.
  FixedRange* slot = nullptr;
  bool reserved = false;
  for (FixedRange& range : fixed_) {
    if (!range.live && range.bytes != 0 && range.in_general && offset >= range.offset && offset - range.offset <= range.bytes &&
        rounded <= range.bytes - (offset - range.offset)) {
      slot = &range;
      reserved = true;
      break;
    }
  }
  if (slot == nullptr) {
    for (FixedRange& range : fixed_) {
      if (range.bytes == 0) {
        slot = &range;
        break;
      }
    }
  }
  if (slot == nullptr) [[unlikely]] return FwMemoryError::OutOfSpace;
  if (in_general && !reserved && !general_.reserve(offset, rounded)) [[unlikely]] return FwMemoryError::BadRange;   // a general object is there
  const FwMemoryError error = place(offset, bytes, cached, true, out);
  if (error != FwMemoryError::None) [[unlikely]] {
    if (in_general && !reserved) *slot = FixedRange{offset, rounded, false, true};   // the reservation stays: remember it for a later placement
    return error;
  }
  if (!reserved) *slot = FixedRange{offset, rounded, true, in_general};
  else slot->live = true;
  return FwMemoryError::None;
}

FwMemoryError PvrRogueFirmwareHeap::place(uint64_t offset, uint64_t bytes, bool cached, bool fixed, PvrRogueFwObject& out) {
  const uint64_t rounded = round_page(bytes);
  driver::DmaBuffer memory;
  const driver::DmaZone zone = phys_bus_width_ <= 32 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  if (!memory.allocate(allocator_, rounded, kPage, zone)) [[unlikely]] return FwMemoryError::OutOfMemory;
  // The bus must carry the address, and on META and RISC-V the GPU MMU's 40-bit page-table entries too (MIPS reaches memory through its own TLB).
  const uint64_t bus_limit = phys_bus_width_ >= 64 ? ~uint64_t{0} : (uint64_t{1} << phys_bus_width_);
  const bool through_gpu_mmu = processor() != FirmwareProcessor::Mips;
  const uint64_t limit = through_gpu_mmu && kGpuAddressLimit < bus_limit ? kGpuAddressLimit : bus_limit;
  if (memory.bus() >= limit || rounded > limit - memory.bus()) [[unlikely]] return FwMemoryError::Unreachable;
  memory.clean();
  const uint32_t fw = firmware_address(layout_, offset, cached);
  if (processor() == FirmwareProcessor::Mips) {
    if (!mips_table_.map(fw, memory.bus(), rounded, cached)) [[unlikely]] return FwMemoryError::Unreachable;
    mips_changed_ = true;
  } else {
    switch (kernel_vm_.map(firmware_gpu_address(offset), memory.bus(), rounded, page_flags(cached, layout_.volcanic))) {
      case PvrRogueAddressSpace::Result::Done: break;
      case PvrRogueAddressSpace::Result::OutOfMemory: return FwMemoryError::OutOfMemory;
      case PvrRogueAddressSpace::Result::NotReady: return FwMemoryError::NotReady;
      case PvrRogueAddressSpace::Result::BadRange:
      case PvrRogueAddressSpace::Result::AlreadyMapped: return FwMemoryError::BadRange;
    }
  }
  out.heap_ = this;
  out.memory_ = static_cast<driver::DmaBuffer&&>(memory);
  out.offset_ = offset;
  out.bytes_ = bytes;
  out.mapped_ = rounded;
  out.fw_address_ = fw;
  out.cached_ = cached;
  out.fixed_ = fixed;
  ++objects_;
  return FwMemoryError::None;
}

void PvrRogueFirmwareHeap::unplace(PvrRogueFwObject& object) {
  kernel::ScopedMutex hold(mutex_);
  if (processor() == FirmwareProcessor::Mips) {
    if (mips_table_.unmap(object.fw_address_, object.mapped_)) mips_changed_ = true;
  } else {
    (void)kernel_vm_.unmap(object.gpu_address(), object.mapped_);
  }
  if (object.fixed_) {
    for (FixedRange& range : fixed_) {
      if (range.live && range.offset == object.offset_) {
        range.live = false;
        if (!range.in_general) range = FixedRange{};   // a config-area slot needs no memory of its reservation
        break;
      }
    }
  } else {
    (void)general_.release(object.offset_);
  }
  if (objects_ > 0) --objects_;
}

uint32_t PvrRogueFirmwareHeap::take_flush_flags() {
  kernel::ScopedMutex hold(mutex_);
  if (processor() == FirmwareProcessor::Mips) {
    const bool changed = mips_changed_;
    mips_changed_ = false;
    return changed ? (kMmuCachePt | kMmuCachePd | kMmuCachePc | kMmuCacheTlb | kMmuCacheInterrupt) : 0;
  }
  return kernel_vm_.take_flush_flags();
}

}  // namespace hardware::pvr_rogue
