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

// Images in an APU's video memory: part of the carve-out, mapped write-back for the CPU, that the CPU renderer allocates its images from, so
// the graphics engine draws into them and samples them where they are, with no copy either way (Gfx11DrawOffload, AmdGfx11Rings::draw).
//
// The engine reaches the carve-out behind the CPU's caches, so the two are kept coherent by hand: before a draw the CPU writes back its lines
// of what the engine reads (write_back_lines), and after the draw it drops its lines of what the engine wrote (the same call: a line the CPU
// fetched while the engine was writing would hide the result). Every allocation is whole 4 KiB pages, so no cache line holds two images: a
// line written back for one never carries stale bytes of another.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware {

class AmdImageHeap final : public allocators::IAllocator {
 public:
  static constexpr uint64_t kGrain = 4096;          // every allocation is whole pages of this size, aligned to it
  static constexpr uint32_t kMostAllocations = 4096;

  // `cpu_address`: where the CPU sees the heap's `bytes` (1:1, write-back); `gpu_address`: where the engine sees them (the memory
  // controller's address of the same carve-out bytes). Both multiples of kGrain; an empty heap if not.
  AmdImageHeap(uint64_t cpu_address, uint64_t gpu_address, uint64_t bytes);
  AmdImageHeap(const AmdImageHeap&) = delete;
  AmdImageHeap& operator=(const AmdImageHeap&) = delete;

  bool valid() const { return bytes_ != 0; }
  uint64_t bytes() const { return bytes_; }
  uint64_t used() const;
  uint64_t gpu_base() const { return gpu_base_; }

  // IAllocator: whole pages, zero-filled is not promised (the CPU renderer clears its images). Alignment up to kGrain is given; more is
  // refused (nullptr). nullptr when the heap is full: the caller then takes ordinary memory.
  void* allocate(uint64_t size) override { return allocate_aligned(size, kGrain); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override;
  void deallocate(void* ptr) override;

  // The engine's address of `bytes` if they lie inside one allocation of this heap; empty otherwise (ordinary memory, or a range that
  // leaves its allocation).
  [[nodiscard]] Optional<uint64_t> gpu_address(ConstByteView bytes) const;

 private:
  uint64_t cpu_base_ = 0, gpu_base_ = 0, bytes_ = 0;
  mutable kernel::Mutex lock_;
  RangeAllocator<kMostAllocations> ranges_;   // (offsets from the start of the heap)
  uint64_t used_ = 0;
};

// Writes back and drops the CPU's cache lines of `bytes` (x86: CLFLUSHOPT where the CPU has it, else CLFLUSH, then a fence, so the lines are
// in memory before the next store - the doorbell that starts the engine). Elsewhere nothing: the APUs this serves are x86.
void write_back_lines(ConstByteView bytes);

}  // namespace hardware
