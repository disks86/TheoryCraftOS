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

// How the A5xx unit puts its own buffers into the GPU address space (docs/Hardware/Qualcomm/AdrenoA5xx.md 9).
//
// A5xx uses one address space for everything (no per-process tables). The kernel's buffers are mapped with the attributes section 9 lists for
// them: microcode and the GPMU load IB read-only, preemption records privileged, the counter areas unprivileged, the rest read-write. The
// mapping itself is the address space's (AdrenoA5xxAddressSpace over adreno_cs::AdrenoCsAddressSpace); the parts that only need an address
// take it through this interface, so that a host test can hand out addresses without page tables.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"

namespace hardware::adreno_a5xx {

// The mapping flags (adreno_cs::kMap*).
inline constexpr uint32_t kMapReadWrite = 0;
inline constexpr uint32_t kMapReadOnly = adreno_cs::kMapReadOnly;
inline constexpr uint32_t kMapPrivileged = adreno_cs::kMapPrivileged;

class IAdrenoA5xxGpuMap {
 public:
  // Maps the whole of `buffer` with `flags`; the GPU address in `iova`. False: no space or no memory for page tables.
  [[nodiscard]] virtual bool map(const driver::DmaBuffer& buffer, uint32_t flags, uint64_t* iova) = 0;
  // Takes out a mapping map() made. False when nothing is mapped there or the TLB flush did not complete.
  [[nodiscard]] virtual bool unmap(uint64_t iova) = 0;

 protected:
  ~IAdrenoA5xxGpuMap() = default;
};

// A buffer of the kernel's together with its GPU address: allocated, mapped, and unmapped and freed again in release().
class AdrenoA5xxGpuBuffer {
 public:
  AdrenoA5xxGpuBuffer() = default;
  ~AdrenoA5xxGpuBuffer() = default;   // release() must have run: the mapping needs the map to undo it
  AdrenoA5xxGpuBuffer(const AdrenoA5xxGpuBuffer&) = delete;
  AdrenoA5xxGpuBuffer& operator=(const AdrenoA5xxGpuBuffer&) = delete;

  // Allocates `bytes` (zeroed, `alignment`) and maps them with `flags`. On failure nothing is kept.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, uint64_t bytes, uint32_t flags, uint64_t alignment = 4096);
  // Unmaps and frees. False when the unmap failed (the memory is then kept, since the GPU may still reach it).
  [[nodiscard]] bool release(IAdrenoA5xxGpuMap& map);

  bool ready() const { return mapped_; }
  ByteView view() const { return buffer_.view(); }
  uint64_t size() const { return buffer_.size(); }
  uint64_t gpu_address() const { return iova_; }
  const driver::DmaBuffer& buffer() const { return buffer_; }
  void clean() const { buffer_.clean(); }
  void invalidate() const { buffer_.invalidate(); }

 private:
  driver::DmaBuffer buffer_;
  uint64_t iova_ = 0;
  bool mapped_ = false;
};

}  // namespace hardware::adreno_a5xx
