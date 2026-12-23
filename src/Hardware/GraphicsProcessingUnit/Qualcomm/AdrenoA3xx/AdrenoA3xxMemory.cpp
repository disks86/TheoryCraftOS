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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxMemory.hpp"

namespace hardware::adreno_a3xx {

namespace {

constexpr uint64_t kPageBytes = 4096;
constexpr uint64_t kRingAlignment = 32 * 1024;   // the kernel's 32 KB ring, aligned to its size

// 9.2, indexed by GpuObject.
constexpr uint32_t kAlignment[] = {
    static_cast<uint32_t>(kRingAlignment),   // Ring
    4,                                       // IndirectBuffer
    32,                                      // ShaderCode
    4,                                       // IndirectConstants
    32,                                      // ColourBuffer
    4096,                                    // VscSizeBuffer
    32,                                      // VscPipeData
    4096,                                    // PrivateMemory
    64,                                      // BorderColour
    4096,                                    // Texture
    4,                                       // VertexBuffer
    4,                                       // IndexBuffer
    32,                                      // QueryResult
};
static_assert(sizeof(kAlignment) / sizeof(kAlignment[0]) == static_cast<uint32_t>(GpuObject::Count));

constexpr GpuRange kBypass{kReservedLow, kGpuAddressLimit};

}  // namespace

uint32_t gpu_object_alignment(GpuObject object) {
  const uint32_t index = static_cast<uint32_t>(object);
  return index < static_cast<uint32_t>(GpuObject::Count) ? kAlignment[index] : static_cast<uint32_t>(kPageBytes);
}

bool gpu_aligned(GpuObject object, uint64_t address) { return (address & (gpu_object_alignment(object) - 1u)) == 0; }

Optional<GpuRange> kernel_gpu_range(uint64_t aperture_start, uint64_t aperture_end) {
  GpuRange range;
  range.start = aperture_start > kReservedLow ? aperture_start : kReservedLow;
  range.end = aperture_end < kGpuAddressLimit ? aperture_end : kGpuAddressLimit;
  if (range.end <= range.start) [[unlikely]] return {};
  return range;
}

const GpuRange& bypass_gpu_range() { return kBypass; }

bool AdrenoA3xxAddressSpace::reset(uint64_t aperture_start, uint64_t aperture_end) {
  ready_ = false;
  const Optional<GpuRange> range = kernel_gpu_range(aperture_start, aperture_end);
  if (!range.has_value()) [[unlikely]] return false;
  range_ = range.value();
  if (!space_.reset(range_.start, range_.bytes())) [[unlikely]] return false;
  ready_ = true;
  return true;
}

Optional<uint64_t> AdrenoA3xxAddressSpace::allocate(uint64_t bytes, GpuObject object) {
  if (!ready_ || bytes == 0 || bytes > kGpuAddressLimit) [[unlikely]] return {};
  const uint64_t pages = (bytes + kPageBytes - 1) & ~(kPageBytes - 1);   // mapped in whole pages
  const uint64_t alignment = gpu_object_alignment(object) > kPageBytes ? gpu_object_alignment(object) : kPageBytes;
  return space_.allocate(pages, alignment);
}

bool AdrenoA3xxAddressSpace::release(uint64_t address) { return ready_ && space_.release(address); }

GpuBuffer::Error GpuBuffer::allocate(allocators::IAllocator& allocator, uint64_t bytes, GpuObject object, const GpuRange* range) {
  release();
  if (bytes == 0 || bytes > kGpuAddressLimit || static_cast<uint32_t>(object) >= static_cast<uint32_t>(GpuObject::Count)) [[unlikely]]
    return Error::BadArgument;
  const uint64_t pages = (bytes + kPageBytes - 1) & ~(kPageBytes - 1);
  const uint64_t alignment = gpu_object_alignment(object) > kPageBytes ? gpu_object_alignment(object) : kPageBytes;
  if (!memory_.allocate(allocator, pages, alignment, driver::DmaZone::Below4G)) [[unlikely]] return Error::OutOfMemory;
  const GpuRange& allowed = range ? *range : kBypass;
  if (!allowed.contains(memory_.bus(), memory_.size())) [[unlikely]] {
    memory_.release();
    return Error::OutOfRange;
  }
  object_ = object;
  return Error::None;
}

void GpuBuffer::release() { memory_.release(); }

}  // namespace hardware::adreno_a3xx
