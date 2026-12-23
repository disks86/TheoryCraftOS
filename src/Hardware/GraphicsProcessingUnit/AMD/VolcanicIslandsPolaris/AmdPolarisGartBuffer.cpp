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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"

namespace hardware::amd_polaris {
namespace {

// The aligned 4-byte word at `offset` of `view`, or null. Safe to use as a uint32_t: the offset is a multiple of 4 inside the view, the
// view's start is checked to be 4-byte aligned (DMA blocks are page aligned), and the memory lives as long as the view's owner.
uint32_t* shared_word(ByteView view, uint64_t offset) {
  ByteView word;
  if ((offset & 3) != 0 || !view.try_subview(offset, 4, &word) || (reinterpret_cast<uintptr_t>(word.data()) & 3) != 0) [[unlikely]] {
    return nullptr;
  }
  return reinterpret_cast<uint32_t*>(word.data());
}

}  // namespace

VmResult AmdPolarisGartBuffer::allocate(allocators::IAllocator& allocator, AmdPolarisGart& gart, uint64_t bytes, driver::DmaZone zone) {
  release();
  if (bytes == 0 || bytes > UINT64_MAX - (kGpuPageBytes - 1)) [[unlikely]] return VmResult::BadRange;
  const uint64_t rounded = (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1);
  if (!block_.allocate(allocator, rounded, kGpuPageBytes, zone)) [[unlikely]] return VmResult::OutOfMemory;
  const Optional<uint64_t> slot = gart.allocate(rounded);
  if (!slot.has_value()) [[unlikely]] {
    block_.release();
    return VmResult::NoSpace;
  }
  const VmResult mapped = gart.map(slot.value(), block_.bus(), rounded, pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable);
  if (mapped != VmResult::Done) [[unlikely]] {
    (void)gart.release(slot.value());
    block_.release();
    return mapped;
  }
  gart_ = &gart;
  gpu_address_ = slot.value();
  return VmResult::Done;
}

void AmdPolarisGartBuffer::release() {
  if (gart_) {
    (void)gart_->unmap(gpu_address_, block_.size());
    (void)gart_->release(gpu_address_);
    gart_ = nullptr;
  }
  gpu_address_ = 0;
  block_.release();
}

uint32_t load_shared_dword(ByteView view, uint64_t offset) {
  const uint32_t* word = shared_word(view, offset);
  if (!word) [[unlikely]] return 0;
  // Little-endian device data on a little-endian CPU (every target of this OS).
  return __atomic_load_n(word, __ATOMIC_ACQUIRE);
}

void store_shared_dword(ByteView view, uint64_t offset, uint32_t value) {
  uint32_t* word = shared_word(view, offset);
  if (!word) [[unlikely]] return;
  __atomic_store_n(word, value, __ATOMIC_RELEASE);
}

}  // namespace hardware::amd_polaris
