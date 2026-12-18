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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdImageHeap.hpp"
#include "Utility/CacheLine.hpp"
#if defined(__x86_64__)
#include "Hardware/CentralProcessingUnit/Cpuid.hpp"
#endif

namespace hardware {

namespace {

// The heap's memory is a range of addresses the CPU reaches 1:1; an allocation is handed out as a pointer into it. The one place where an
// address becomes a pointer and back: the range was mapped by the caller and stays mapped while the heap lives.
void* pointer_at(uint64_t address) { return reinterpret_cast<void*>(static_cast<uintptr_t>(address)); }
uint64_t address_of(const void* pointer) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pointer)); }

#if defined(__x86_64__)
bool has_clflushopt() {
  static const bool has = [] {
    if (cpuid(0).eax < 7) return false;
    return (cpuid(7, 0).ebx >> 23 & 1u) != 0;   // CPUID.(7,0):EBX[23] CLFLUSHOPT
  }();
  return has;
}
// (the line's address only: nothing is read or written through it; the instruction takes a memory operand)
inline void clflushopt_line(uint64_t address) { asm volatile("clflushopt %0" : "+m"(*static_cast<volatile char*>(pointer_at(address)))); }
inline void clflush_line(uint64_t address) { asm volatile("clflush %0" : "+m"(*static_cast<volatile char*>(pointer_at(address)))); }
#endif

}  // namespace

AmdImageHeap::AmdImageHeap(uint64_t cpu_address, uint64_t gpu_address, uint64_t bytes) {
  if (bytes == 0 || cpu_address % kGrain != 0 || gpu_address % kGrain != 0 || bytes % kGrain != 0) [[unlikely]] return;
  if (!ranges_.reset(0, bytes)) [[unlikely]] return;
  cpu_base_ = cpu_address;
  gpu_base_ = gpu_address;
  bytes_ = bytes;
}

uint64_t AmdImageHeap::used() const {
  kernel::ScopedMutex g(lock_);
  return used_;
}

void* AmdImageHeap::allocate_aligned(uint64_t size, uint64_t alignment) {
  if (!valid() || size == 0 || size > bytes_ || alignment > kGrain || (alignment & (alignment - 1)) != 0) [[unlikely]] return nullptr;
  const uint64_t whole = (size + kGrain - 1) & ~(kGrain - 1);   // (size <= bytes_, a multiple of kGrain: no wrap)
  kernel::ScopedMutex g(lock_);
  const Optional<uint64_t> at = ranges_.allocate(whole, kGrain);
  if (!at) return nullptr;   // (full: the caller takes ordinary memory)
  used_ += whole;
  return pointer_at(cpu_base_ + *at);
}

void AmdImageHeap::deallocate(void* ptr) {
  if (!ptr) return;
  const uint64_t address = address_of(ptr);
  if (address < cpu_base_ || address - cpu_base_ >= bytes_) [[unlikely]] return;   // (not the heap's: nothing to give back)
  kernel::ScopedMutex g(lock_);
  uint64_t freed = 0;
  if (ranges_.release(address - cpu_base_, &freed)) used_ -= freed;
}

Optional<uint64_t> AmdImageHeap::gpu_address(ConstByteView bytes) const {
  if (!valid() || bytes.empty()) return {};
  const uint64_t address = address_of(bytes.data());
  if (address < cpu_base_ || address - cpu_base_ >= bytes_) return {};
  const uint64_t offset = address - cpu_base_;
  kernel::ScopedMutex g(lock_);
  const auto range = ranges_.allocation_containing(offset);
  if (!range || bytes.size() > range->end() - offset) return {};
  return gpu_base_ + offset;
}

void write_back_lines(ConstByteView bytes) {
#if defined(__x86_64__)
  if (bytes.empty()) return;
  const uint64_t start = address_of(bytes.data()) & ~(kCacheLineBytes - 1), end = address_of(bytes.data()) + bytes.size();
  if (has_clflushopt()) {
    for (uint64_t at = start; at < end; at += kCacheLineBytes) clflushopt_line(at);
  } else {
    for (uint64_t at = start; at < end; at += kCacheLineBytes) clflush_line(at);
  }
  __builtin_ia32_mfence();   // (CLFLUSHOPT is ordered only by fences: every line is in memory before the next store)
#else
  (void)bytes;
#endif
}

}  // namespace hardware
