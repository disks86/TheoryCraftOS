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
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware {

// The bus (DMA) address of memory from the kernel's allocator: it maps RAM 1:1, so a pointer's value is the physical address. This is the one place where the
// NPU code turns a pointer into an address; only for memory from
// IAllocator::allocate_dma() (below 4 GiB, for devices that need that) or allocate_device(): the device reaches nothing else where there is an IOMMU.
inline uint64_t npu_bus_address(const void* memory) { return reinterpret_cast<uint64_t>(memory); }

// Writes the cache lines of `bytes` back to memory and drops them, for memory shared with a device that does not look into the CPU's caches: after the CPU
// wrote what the device will read, and before the CPU reads what the device wrote.
inline void npu_flush_cache(ConstByteView bytes) {
  if (bytes.empty()) return;
#if defined(__x86_64__)
  constexpr uint64_t kLine = kCacheLineBytes;  // (CLFLUSH works on 64-byte lines on every x86-64 part)
  const uint64_t start = npu_bus_address(bytes.data()), end = start + bytes.size();
  for (uint64_t at = start & ~(kLine - 1); at < end; at += kLine) __builtin_ia32_clflush(bytes.data() + (at < start ? 0 : at - start));
  __builtin_ia32_sfence();
#endif
}

}  // namespace hardware
