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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Stolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

static_assert(kVlvPcbrOffset == reg::kVlvPcbr && kVlvPcbrOffset == intel_mem::IntelMemRc6::kVlvPcbr);

MemStatus IntelGen7Stolen::initialize(const intel_mem::StolenLayout& layout) {
  kernel::ScopedMutex lock(mutex_);
  ready_ = false;
  base_ = end_ = 0;
  if (layout.reserved_bytes != 0 &&
      (layout.reserved_base < layout.stolen_base || layout.reserved_base > layout.stolen_end() ||
       layout.reserved_bytes > layout.stolen_end() - layout.reserved_base)) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  // Whole pages of [stolen base, reserved base) (or the end when nothing is reserved).
  const uint64_t top = layout.reserved_bytes != 0 ? layout.reserved_base : layout.stolen_end();
  const uint64_t start = (layout.stolen_base + kPage - 1) & ~(kPage - 1);
  const uint64_t end = top & ~(kPage - 1);
  ready_ = true;
  if (!layout.stolen_usable || end <= start) return MemStatus::Ok;   // nothing to hand out
  if (!space_.reset(start, end - start)) [[unlikely]] return MemStatus::BadArgument;
  base_ = start;
  end_ = end;
  return MemStatus::Ok;
}

MemStatus IntelGen7Stolen::reserve(uint64_t address, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || address > UINT64_MAX - kPage || bytes > UINT64_MAX - kPage - address) [[unlikely]] return MemStatus::BadArgument;
  uint64_t from = address & ~(kPage - 1);
  uint64_t to = (address + bytes + kPage - 1) & ~(kPage - 1);
  // The part outside the allocatable range is not this allocator's to give out anyway.
  from = from < base_ ? base_ : from;
  to = to > end_ ? end_ : to;
  if (to <= from) return MemStatus::Ok;
  if (!space_.reserve(from, to - from)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelGen7Stolen::allocate(uint64_t bytes, uint64_t alignment, uint64_t* address) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (bytes == 0 || bytes > UINT64_MAX - kPage || alignment < kPage || (alignment & (alignment - 1)) != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (end_ == base_) return MemStatus::NoSpace;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  const Optional<uint64_t> found = space_.allocate(rounded, alignment);
  if (!found.has_value()) return MemStatus::NoSpace;
  *address = found.value();
  return MemStatus::Ok;
}

MemStatus IntelGen7Stolen::release(uint64_t address) {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (!space_.release(address)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

uint64_t IntelGen7Stolen::free_bytes() const {
  kernel::ScopedMutex lock(mutex_);
  return end_ == base_ ? 0 : space_.free_bytes();
}

MemStatus IntelGen7Stolen::power_context(const Gen7Variant& variant, intel_mem::IntelMemUncore& uncore, uint64_t* address,
                                         bool* from_firmware) {
  if (!variant.byt()) [[unlikely]] return MemStatus::Unsupported;
  uint32_t pcbr = 0;
  if (!uncore.read32(kVlvPcbrOffset, &pcbr)) [[unlikely]] return MemStatus::NoWake;
  if (pcbr == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  const uint64_t firmware = pcbr & 0xFFFFF000u;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (firmware != 0) {
    // The firmware's area: in use. It must be free stolen memory we could otherwise have handed out.
    if (firmware < base_ || firmware > end_ || end_ - firmware < kVlvPowerContextBytes) [[unlikely]] return MemStatus::BadArgument;
    if (!space_.reserve(firmware, kVlvPowerContextBytes)) [[unlikely]] return MemStatus::BadArgument;
    *address = firmware;
    *from_firmware = true;
    return MemStatus::Ok;
  }
  // Ours: the top 24 KiB of the allocatable range, else the lowest place it fits. VLV_PCBR holds bits 31:12: below 4 GiB only.
  constexpr uint64_t k4G = uint64_t{1} << 32;
  if (end_ - base_ < kVlvPowerContextBytes) return MemStatus::NoSpace;
  const uint64_t top = end_ - kVlvPowerContextBytes;
  uint64_t placed = 0;
  if (end_ <= k4G && space_.reserve(top, kVlvPowerContextBytes)) {
    placed = top;
  } else {
    const Optional<uint64_t> found = space_.allocate(kVlvPowerContextBytes, kPage);
    if (!found.has_value()) return MemStatus::NoSpace;
    placed = found.value();
    if (placed > k4G - kVlvPowerContextBytes) [[unlikely]] {
      (void)space_.release(placed);
      return MemStatus::NoSpace;
    }
  }
  *address = placed;
  *from_firmware = false;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
