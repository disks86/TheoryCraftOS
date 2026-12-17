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

#pragma once
#include <stdint.h>

namespace allocators {

// Hands out raw memory. Contents are returned as found (never initialized).
class IAllocator {
 public:
  // Returns nullptr when size is 0 or the request cannot be satisfied.
  virtual void* allocate(uint64_t size) = 0;
  // Like allocate(), but the result is a multiple of `alignment` (a power of
  // two). Memory from allocate() and allocate_aligned() is ordinary memory for
  // the CPU: it may lie anywhere in the address space, above 4 GiB included.
  virtual void* allocate_aligned(uint64_t size, uint64_t alignment) = 0;
  // Memory a device will read or write by itself (DMA rings, descriptors, data
  // buffers): aligned like allocate_aligned(), and in the first 4 GiB, where
  // every controller can reach it (some can do nothing above that: RTL8139,
  // UHCI, OHCI). Anything whose address is handed to hardware must come from
  // here. Allocators with a single region need not tell the two apart, which
  // is what the default does.
  virtual void* allocate_dma(uint64_t size, uint64_t alignment) { return allocate_aligned(size, alignment); }
  // The same for a device that takes 64-bit addresses: memory from anywhere, so that big buffers (textures, matrices) leave the first 4 GiB
  // alone. A device may reach nothing but memory from allocate_dma() and allocate_device(): where the machine has an IOMMU it stops the rest
  // (Hardware/Iommu/DmaProtection.hpp).
  virtual void* allocate_device(uint64_t size, uint64_t alignment) { return allocate_aligned(size, alignment); }
  // Releases a pointer from any of the calls above; nullptr is ignored.
  virtual void deallocate(void* ptr) = 0;

 protected:
  constexpr IAllocator() = default;
  ~IAllocator() = default;
};

// Told which page frames devices may reach: each range when it becomes device memory, and again before it is used for anything else. Called from
// every context the allocator is called from (threads, interrupt handlers), so it must not block, and it must not ask for device memory itself.
class IDeviceMemoryObserver {
 public:
  // False: the range cannot be given to devices (the allocation fails).
  [[nodiscard]] virtual bool grant(uint64_t base, uint64_t bytes) = 0;
  // After it returned true no device reaches the range any more. False: one still might, so the frames are never used again.
  [[nodiscard]] virtual bool revoke(uint64_t base, uint64_t bytes) = 0;

 protected:
  constexpr IDeviceMemoryObserver() = default;
  ~IDeviceMemoryObserver() = default;
};

// allocate() aligns an object to its size: a size that is a multiple of 2^k gets an address that is a multiple of min(2^k, 64).
// sizeof(T) is always a multiple of alignof(T), so allocate() is enough for an object of any type aligned to 64 or less; a type aligned
// to more (kCacheLineSeparation slots, page-aligned tables) needs allocate_aligned().
inline constexpr uint64_t kPlainAllocationAlignment = 64;
// The largest alignment the containers and smart pointers ask for (allocate_aligned() itself takes any power of two).
inline constexpr uint64_t kMaxObjectAlignment = 4096;

// `bytes` bytes aligned for `alignment` (a power of two), through allocate() when that is enough, or nullptr.
[[nodiscard]] inline void* allocate_bytes(IAllocator& allocator, uint64_t bytes, uint64_t alignment) {
  return alignment <= kPlainAllocationAlignment && (bytes & (alignment - 1)) == 0 ? allocator.allocate(bytes)
                                                                                    : allocator.allocate_aligned(bytes, alignment);
}

// Room for one T, aligned for it, or nullptr.
template <class T>
[[nodiscard]] void* allocate_object(IAllocator& allocator) {
  static_assert(alignof(T) <= kMaxObjectAlignment, "type is over-aligned for the allocator");
  return allocate_bytes(allocator, sizeof(T), alignof(T));
}

}  // namespace allocators
