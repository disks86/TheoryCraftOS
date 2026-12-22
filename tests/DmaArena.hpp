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

// Host test stand-in for the kernel allocator as driver units use it: ordinary memory from the host heap, device memory (allocate_dma / allocate_device)
// from one region mapped below 4 GiB, so that a "bus address" fits the 32-bit registers and page-table entries of the devices under test, exactly as
// identity-mapped RAM does on the real machine. Device memory is poisoned for AddressSanitizer while it is not allocated, so a device model or a driver
// that touches freed or never-allocated DMA memory is reported; allocations can be made to fail (fail_after) to walk the out-of-memory paths; live
// allocations are counted so a test can assert that a driver gave everything back.
//
// Thread-safe. Use one arena per test case.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <map>
#include <mutex>
#include "Allocators/IAllocator.hpp"

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#define DRIVERTEST_POISON(p, n) ASAN_POISON_MEMORY_REGION(p, n)
#define DRIVERTEST_UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION(p, n)
#else
#define DRIVERTEST_POISON(p, n) ((void)(p), (void)(n))
#define DRIVERTEST_UNPOISON(p, n) ((void)(p), (void)(n))
#endif

namespace drivertest {

class DmaArena final : public allocators::IAllocator {
 public:
  explicit DmaArena(uint64_t bytes = 64ull << 20) : bytes_(bytes) {
    void* region = mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT | MAP_NORESERVE, -1, 0);
    if (region == MAP_FAILED) abort();
    base_ = static_cast<uint8_t*>(region);
    DRIVERTEST_POISON(base_, bytes_);
  }
  ~DmaArena() {
    DRIVERTEST_UNPOISON(base_, bytes_);
    munmap(base_, bytes_);
    for (auto& [pointer, size] : heap_) free(pointer);
  }
  DmaArena(const DmaArena&) = delete;
  DmaArena& operator=(const DmaArena&) = delete;

  void* allocate(uint64_t size) override { return heap_allocate(size, 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return heap_allocate(size, alignment); }
  void* allocate_dma(uint64_t size, uint64_t alignment) override { return device_allocate(size, alignment); }
  void* allocate_device(uint64_t size, uint64_t alignment) override { return device_allocate(size, alignment); }
  void deallocate(void* pointer) override {
    if (!pointer) return;
    std::lock_guard<std::mutex> guard(mutex_);
    if (auto found = device_.find(static_cast<uint8_t*>(pointer)); found != device_.end()) {
      DRIVERTEST_POISON(found->first, found->second);
      free_.emplace(found->first, found->second);
      device_.erase(found);
      return;
    }
    auto found = heap_.find(pointer);
    if (found == heap_.end()) abort();   // not from this arena, or freed twice
    heap_.erase(found);
    free(pointer);
  }

  // The n-th allocation from now (0: the next) and all after it fail, of device memory only or of everything. clear_failures() ends it.
  void fail_after(uint32_t allocations, bool device_only = false) {
    std::lock_guard<std::mutex> guard(mutex_);
    fail_in_ = allocations;
    failing_ = true;
    fail_device_only_ = device_only;
  }
  void clear_failures() {
    std::lock_guard<std::mutex> guard(mutex_);
    failing_ = false;
  }
  uint64_t live_device_allocations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return device_.size();
  }
  uint64_t live_heap_allocations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return heap_.size();
  }
  uint64_t live_device_bytes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t total = 0;
    for (const auto& [pointer, size] : device_) total += size;
    return total;
  }
  // Whether [address, address + size) lies inside one live device allocation: what a device model checks before it reads or writes "physical" memory.
  bool device_range_ok(uint64_t address, uint64_t size) const {
    std::lock_guard<std::mutex> guard(mutex_);
    auto after = device_.upper_bound(reinterpret_cast<uint8_t*>(address));
    if (after == device_.begin()) return false;
    --after;
    const uint64_t start = reinterpret_cast<uint64_t>(after->first);
    return address >= start && size <= after->second && address - start <= after->second - size;
  }
  bool is_device_memory(const void* pointer) const { return pointer >= base_ && pointer < base_ + bytes_; }

 private:
  bool should_fail(bool device) {   // (mutex_ held)
    if (!failing_ || (fail_device_only_ && !device)) return false;
    if (fail_in_ == 0) return true;
    --fail_in_;
    return false;
  }
  void* heap_allocate(uint64_t size, uint64_t alignment) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (size == 0 || should_fail(false)) return nullptr;
    if (alignment < 16) alignment = 16;
    void* pointer = aligned_alloc(alignment, (size + alignment - 1) & ~(alignment - 1));
    if (!pointer) return nullptr;
    heap_[pointer] = size;
    return pointer;
  }
  void* device_allocate(uint64_t size, uint64_t alignment) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (size == 0 || should_fail(true)) return nullptr;
    if (alignment < 64) alignment = 64;
    // First fit among the freed blocks (exact reuse keeps addresses stable for tests that compare them), then fresh memory.
    for (auto it = free_.begin(); it != free_.end(); ++it) {
      if (it->second == size && (reinterpret_cast<uint64_t>(it->first) & (alignment - 1)) == 0) {
        uint8_t* pointer = it->first;
        free_.erase(it);
        DRIVERTEST_UNPOISON(pointer, size);
        device_[pointer] = size;
        return pointer;
      }
    }
    // A red zone of one alignment unit (at least a page) is left between blocks, so that an overrun lands in poisoned memory.
    const uint64_t gap = alignment < 4096 ? 4096 : alignment;
    uint64_t start = (reinterpret_cast<uint64_t>(base_) + next_ + gap + alignment - 1) & ~(alignment - 1);
    const uint64_t offset = start - reinterpret_cast<uint64_t>(base_);
    if (offset > bytes_ || size > bytes_ - offset) return nullptr;
    next_ = offset + size;
    uint8_t* pointer = base_ + offset;
    DRIVERTEST_UNPOISON(pointer, size);
    device_[pointer] = size;
    return pointer;
  }

  mutable std::mutex mutex_;
  uint8_t* base_ = nullptr;
  uint64_t bytes_;
  uint64_t next_ = 0;
  std::map<uint8_t*, uint64_t> device_;
  std::multimap<uint8_t*, uint64_t> free_;
  std::map<void*, uint64_t> heap_;
  uint32_t fail_in_ = 0;
  bool failing_ = false;
  bool fail_device_only_ = false;
};

}  // namespace drivertest
