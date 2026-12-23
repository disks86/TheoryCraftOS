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

// GPU memory of an A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 9.1, 9.2): the 32-bit GPU address space and the kernel's range in it, the alignment
// each kind of object needs, and GPU buffers.
//
// Translation is done by the SoC IOMMU in front of the GPU (9.1), which no service of this OS programs yet (status file, R1): the unit runs with
// the IOMMU in bypass, where a GPU address is the bus address. A GPU buffer is therefore DMA memory below 4 GiB whose bus address must lie in the
// kernel range [max(16 MB, aperture start), aperture end) of an aperture that is the whole 32-bit bus space in bypass; a block that the allocator
// places below 16 MB is given back and refused, so that the space below 16 MB stays free as 9.1 requires.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint64_t kGpuAddressLimit = uint64_t{1} << 32;   // 32-bit GPU addresses (9.1)
inline constexpr uint64_t kReservedLow = 16ull << 20;             // the space below 16 MB is kept free (9.1)

// The kind of object a GPU buffer holds, for its alignment (9.2).
enum class GpuObject : uint8_t {
  Ring,               // power-of-two size; aligned to its size here (the document gives no alignment beyond the size rule)
  IndirectBuffer,     // dword
  ShaderCode,         // 32 bytes (SP_xS_OBJ_START_REG drops the low 5 bits)
  IndirectConstants,  // 4 bytes
  ColourBuffer,       // 32 bytes (RB_MRT[n].BUF_BASE, RB_COPY_DEST_BASE hold address >> 5)
  VscSizeBuffer,      // 4 KB buffer, one size word per pipe
  VscPipeData,        // 32 bytes (DATA_LENGTH = size - 32)
  PrivateMemory,      // 4 KB per SP region
  BorderColour,       // 64 bytes per entry
  Texture,            // 4 KB (layer sizes are stored >> 12, 9.3)
  VertexBuffer,       // dword
  IndexBuffer,        // dword
  QueryResult,        // 32 bytes (16 64-bit counters per sample, 11.12)
  Count,
};
// The alignment in bytes of `object` (a power of two).
uint32_t gpu_object_alignment(GpuObject object);
// Whether `address` satisfies the alignment of `object`.
bool gpu_aligned(GpuObject object, uint64_t address);

// Alignments of offsets inside GMEM (9.2): depth/stencil bases 4 KB (stored >> 12), bin colour bases 16 KB (RB_COPY_CONTROL.GMEM_BASE >> 14).
inline constexpr uint32_t kGmemDepthAlignment = 4096;
inline constexpr uint32_t kGmemBufferAlignment = 16384;

// The kernel's GPU address range (9.1): [max(16 MB, start), end) of the aperture [start, end), cut at 4 GiB. Empty when nothing is left.
struct GpuRange {
  uint64_t start = 0, end = 0;
  uint64_t bytes() const { return end > start ? end - start : 0; }
  bool contains(uint64_t address, uint64_t length) const { return address >= start && length <= end - start && address - start <= end - start - length; }
};
[[nodiscard]] Optional<GpuRange> kernel_gpu_range(uint64_t aperture_start, uint64_t aperture_end);

// The address space of a translating IOMMU domain (used once R1 exists; with the IOMMU in bypass the bus address is the GPU address and no space is
// allocated): first fit over the kernel range with the object alignments.
class AdrenoA3xxAddressSpace {
 public:
  [[nodiscard]] bool reset(uint64_t aperture_start, uint64_t aperture_end);
  [[nodiscard]] Optional<uint64_t> allocate(uint64_t bytes, GpuObject object);
  [[nodiscard]] bool release(uint64_t address);
  const GpuRange& range() const { return range_; }

 private:
  GpuRange range_;
  RangeAllocator<512> space_;
  bool ready_ = false;
};

// One GPU buffer: zeroed DMA memory below 4 GiB, aligned for its object, with its GPU address (the bus address: IOMMU bypass, R1).
class GpuBuffer {
 public:
  enum class Error : uint8_t { None, BadArgument, OutOfMemory, OutOfRange };

  GpuBuffer() = default;
  GpuBuffer(GpuBuffer&&) = default;
  GpuBuffer& operator=(GpuBuffer&&) = default;
  GpuBuffer(const GpuBuffer&) = delete;
  GpuBuffer& operator=(const GpuBuffer&) = delete;

  // `bytes` (non-zero, rounded up to whole 4 KB pages) for `object` inside `range` (the bypass range when none is given). OutOfRange when the
  // allocator placed the block outside the range (it is given back).
  [[nodiscard]] Error allocate(allocators::IAllocator& allocator, uint64_t bytes, GpuObject object, const GpuRange* range = nullptr);
  void release();

  bool valid() const { return memory_.size() != 0; }
  uint32_t gpu_address() const { return static_cast<uint32_t>(memory_.bus()); }   // (below 4 GiB by construction)
  uint64_t size() const { return memory_.size(); }
  ByteView view() { return memory_.view(); }
  ConstByteView view() const { return memory_.view(); }
  GpuObject object() const { return object_; }
  // Cache maintenance for a device that does not see the CPU's caches (DriverArchitecture 3.7).
  void clean() { memory_.clean(); }
  void invalidate() { memory_.invalidate(); }

 private:
  driver::DmaBuffer memory_;
  GpuObject object_ = GpuObject::IndirectBuffer;
};

// The range buffers live in while the IOMMU is in bypass: [16 MB, 4 GiB).
const GpuRange& bypass_gpu_range();

}  // namespace hardware::adreno_a3xx
