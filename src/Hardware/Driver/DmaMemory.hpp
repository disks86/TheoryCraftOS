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

// Memory a device reads and writes by itself (DMA): where it comes from, what address the device is given, and keeping the CPU's caches and the device's
// view of it the same. Built on what the kernel has: IAllocator::allocate_dma() (below 4 GiB) and allocate_device() (anywhere a device may reach) are the only
// memory a device our drivers run can reach once the IOMMU is on (docs/Iommu.md), and RAM is mapped 1:1, so a pointer's value is the bus address.
//
//   driver::DmaBuffer list;
//   if (!list.allocate(allocator, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return Error::NoMemory;
//   fill(list.view());
//   list.clean();                                   // the CPU wrote, the device will read
//   registers.write32(kBase, low32(list.bus()));
//   ... the device runs ...
//   results.invalidate();                           // the device wrote, the CPU will read
//
// GPU virtual address ranges are allocated with RangeAllocator (Utility/RangeAllocator.hpp); page tables of any shape are built with PageTableBuilder.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::driver {

// The bus (DMA) address of memory from allocate_dma()/allocate_device(), and back. The two places where driver code turns a pointer into an address and an
// address into a pointer: valid because the kernel maps RAM 1:1 (host tests keep that true with tests/DmaArena.hpp, whose device memory lies below 4 GiB).
inline uint64_t dma_bus_address(const void* memory) { return reinterpret_cast<uint64_t>(memory); }
inline uint8_t* dma_pointer(uint64_t bus_address) { return reinterpret_cast<uint8_t*>(bus_address); }

#if defined(__riscv)
// The cache block size of the Zicbom extension, set by the platform code once it knows the CPU has it; 0 (the default): the CPU has no cache-block
// operations, and devices are taken to see memory as the CPU does.
inline uint32_t g_riscv_cache_block_bytes = 0;
#endif

namespace detail {
// One line written back to memory and dropped from the cache.
inline void cache_flush_lines(uint64_t start, uint64_t bytes) {
  if (bytes == 0) return;
#if defined(__x86_64__)
  const uint64_t end = start + bytes;
  for (uint64_t line = cache_line_round_down(start); line < end; line += kCacheLineBytes) __builtin_ia32_clflush(reinterpret_cast<const void*>(line));
  __builtin_ia32_sfence();
#elif defined(__aarch64__)
  const uint64_t end = start + bytes;
  for (uint64_t line = cache_line_round_down(start); line < end; line += kCacheLineBytes) __asm__ volatile("dc civac, %0" ::"r"(line) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__riscv)
  const uint64_t block = __atomic_load_n(&g_riscv_cache_block_bytes, __ATOMIC_RELAXED);
  if (block == 0) return;
  const uint64_t end = start + bytes;
  for (uint64_t line = start & ~(block - 1); line < end; line += block) {
    register uint64_t a0 __asm__("a0") = line;
    __asm__ volatile(".insn i 0x0F, 2, x0, a0, 2" ::"r"(a0) : "memory");   // cbo.flush (a0)
  }
  __asm__ volatile("fence rw, rw" ::: "memory");
#else
  (void)start;   // LoongArch: devices are coherent with the CPU's caches
#endif
}
}  // namespace detail

// After the CPU wrote what the device will read (the device does not look into the CPU's caches).
inline void dma_clean(ConstByteView bytes) { detail::cache_flush_lines(dma_bus_address(bytes.data()), bytes.size()); }
// Before the CPU reads what the device wrote. (The same operation on every architecture here: the line is written back if dirty and dropped.)
inline void dma_invalidate(ConstByteView bytes) { detail::cache_flush_lines(dma_bus_address(bytes.data()), bytes.size()); }

enum class DmaZone : uint8_t {
  Below4G,    // allocate_dma: for devices with 32-bit address registers and no IOMMU of their own
  Anywhere,   // allocate_device
};

// One block of device-reachable memory, zeroed, given back when the object goes away.
class DmaBuffer {
 public:
  constexpr DmaBuffer() = default;
  ~DmaBuffer() { release(); }
  DmaBuffer(const DmaBuffer&) = delete;
  DmaBuffer& operator=(const DmaBuffer&) = delete;
  DmaBuffer(DmaBuffer&& other) { take(other); }
  DmaBuffer& operator=(DmaBuffer&& other) {
    if (this != &other) {
      release();
      take(other);
    }
    return *this;
  }

  // `alignment` is a power of two, at least the cache line (so cache maintenance on this block never touches a neighbour). The size is rounded up to it.
  [[nodiscard]] bool allocate(allocators::IAllocator& allocator, uint64_t bytes, uint64_t alignment = 4096, DmaZone zone = DmaZone::Anywhere) {
    release();
    if (alignment < kCacheLineBytes) alignment = kCacheLineBytes;
    if (bytes == 0 || (alignment & (alignment - 1)) != 0 || bytes > UINT64_MAX - (alignment - 1)) [[unlikely]] return false;
    const uint64_t rounded = (bytes + alignment - 1) & ~(alignment - 1);
    void* memory = zone == DmaZone::Below4G ? allocator.allocate_dma(rounded, alignment) : allocator.allocate_device(rounded, alignment);
    if (!memory) [[unlikely]] return false;
    allocator_ = &allocator;
    view_ = ByteView(static_cast<uint8_t*>(memory), rounded);
    view_.fill(0);
    return true;
  }
  void release() {
    if (allocator_ && view_.data()) allocator_->deallocate(view_.data());
    allocator_ = nullptr;
    view_ = ByteView();
  }

  bool valid() const { return !view_.empty(); }
  ByteView view() const { return view_; }
  uint64_t size() const { return view_.size(); }
  // The address the device is given.
  uint64_t bus() const { return dma_bus_address(view_.data()); }
  void clean() const { dma_clean(view_); }
  void invalidate() const { dma_invalidate(view_); }

 private:
  void take(DmaBuffer& other) {
    allocator_ = other.allocator_;
    view_ = other.view_;
    other.allocator_ = nullptr;
    other.view_ = ByteView();
  }
  allocators::IAllocator* allocator_ = nullptr;
  ByteView view_;
};

}  // namespace hardware::driver
