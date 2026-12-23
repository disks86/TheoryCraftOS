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

// The binner's memory pool (docs/Hardware/Broadcom/VideoCoreIV.md section 9, "Binner memory pool"): one 16 MiB buffer whose first and last byte share
// address bits 31:28 (the binner keeps 28-bit pointers and takes the top four bits from the TSDA address), cut into 32 slots of 512 KiB. Each binning
// job takes a slot for its tile state and initial tile lists; the out-of-memory interrupt hands the binner further slots (section 14).
//
// The slot bitmap is lock-free (one atomic word): slots are taken by the submission path and the out-of-memory worker and given back by the
// completion path, which may run in an interrupt's thread half. allocate() and release() are not: the owner calls them when no job uses the pool.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dChip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vc4_v3d {

class Vc4V3dBinnerPool {
 public:
  static constexpr uint32_t kBytes = 16u << 20;
  static constexpr uint32_t kSlotBytes = 512u << 10;
  static constexpr uint32_t kSlots = kBytes / kSlotBytes;
  static_assert(kSlots == 32);
  static constexpr uint32_t kWindowMask = 0xf0000000;   // the 256 MiB window the whole pool must lie in
  static constexpr uint32_t kMaxTries = 16;             // allocations kept aside while looking for one that fits a window

  enum class Error : uint8_t { None, OutOfMemory, NoFit };

  Vc4V3dBinnerPool() = default;
  Vc4V3dBinnerPool(const Vc4V3dBinnerPool&) = delete;
  Vc4V3dBinnerPool& operator=(const Vc4V3dBinnerPool&) = delete;

  // Allocates the pool below 4 GiB, inside the DMA window, within one 256 MiB window of bus addresses. An allocation that crosses a boundary (or lies
  // outside the DMA window) is kept so that the allocator hands out another range, and all of those are freed once one fits. Every slot starts free.
  [[nodiscard]] Error allocate(allocators::IAllocator& allocator, const DmaWindow& window);
  void release();
  bool valid() const { return buffer_.valid(); }

  uint32_t bus_base() const { return bus_; }
  // Takes the lowest free slot; empty when all 32 are in use (an ordinary outcome: the caller waits for a render to finish).
  [[nodiscard]] Optional<uint32_t> take();
  // Gives back the slots of `mask` (bit n = slot n); slots that were not taken are ignored.
  void give_back(uint32_t mask);
  uint32_t used_mask() const { return __atomic_load_n(&used_, __ATOMIC_ACQUIRE); }
  uint32_t free_count() const { return kSlots - static_cast<uint32_t>(__builtin_popcount(used_mask())); }

  uint32_t slot_bus(uint32_t slot) const { return bus_ + (slot % kSlots) * kSlotBytes; }
  ByteView slot_view(uint32_t slot) const { return buffer_.view().subview(uint64_t{slot % kSlots} * kSlotBytes, kSlotBytes); }
  // CPU-side maintenance of the pool memory (the TSDA is zeroed by the CPU before a job; the binner writes the lists).
  void clean_slot(uint32_t slot) const { driver::dma_clean(slot_view(slot)); }

 private:
  driver::DmaBuffer buffer_;
  uint32_t bus_ = 0;
  uint32_t used_ = 0;
};

}  // namespace hardware::vc4_v3d
