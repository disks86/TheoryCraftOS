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

// The command-buffer area of GCSeries.md section 9: one 512 KiB block of 32-bit device memory that holds every command buffer the kernel
// gives a core (its ring, the copies of user streams, the PPU flop-reset buffers). It is split into 128 granules of 4 KiB and hands out
// runs of a power-of-two number of granules, each aligned to its own size (so a block never straddles a larger aligned run). A request
// that does not fit waits for space up to 10 s (allocate_waiting), calling the owner's pump between tries so that retired jobs free
// their blocks even without a completion thread.
//
// Addresses: physical() is what the FE is given while the MMU is off (the MMUv2 bootstrap); gpu_address() adds the GPU address the area is
// reached at once translation is on, which the owner sets: on MMUv1 the linear-window address (physical - memory_base), on MMUv2 the
// address below 4 MiB the area is mapped at, read-only, in every context.
//
// Not synchronized: the owner (the GPU) serializes; allocate_waiting's pump is where it may drop its lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

class VivGcCommandArea {
 public:
  static constexpr uint32_t kBytes = 512u * 1024u;
  static constexpr uint32_t kGranuleBytes = 4096;
  static constexpr uint32_t kGranules = kBytes / kGranuleBytes;   // 128
  static constexpr uint64_t kWaitTimeoutUs = 10'000'000;           // section 9: wait up to 10 s for space
  static constexpr uint64_t kWaitIntervalUs = 1'000;

  struct Block {
    uint32_t offset = 0;   // bytes from the start of the area
    uint32_t bytes = 0;    // a power-of-two number of granules
  };

  VivGcCommandArea() = default;
  VivGcCommandArea(const VivGcCommandArea&) = delete;
  VivGcCommandArea& operator=(const VivGcCommandArea&) = delete;

  // Allocates the area below 4 GiB. False: no memory (nothing kept).
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator);
  // Frees the area. The GPU must not fetch from it any more.
  void shutdown();
  bool ready() const { return memory_.valid(); }

  // A block of at least `bytes` (rounded up to a power-of-two number of granules); empty when no aligned run is free or the request is
  // larger than the area. An ordinary outcome: the caller waits or gives up.
  [[nodiscard]] Optional<Block> allocate(uint32_t bytes);
  // allocate(), retried every kWaitIntervalUs until `timeout_us` has passed; `pump` (may be null) runs before each retry.
  using Pump = void (*)(void* context);
  [[nodiscard]] Optional<Block> allocate_waiting(uint32_t bytes, driver::ITimeSource& time, uint64_t timeout_us, Pump pump, void* context);
  // Gives a block back. False (nothing changes) for a block this area did not hand out in exactly that shape.
  [[nodiscard]] bool release(Block block);

  // The CPU's view of a block (the area must be ready and the block one of its own).
  ByteView view(Block block) const { return memory_.view().subview(block.offset, block.bytes); }
  ArrayView<uint32_t> words(Block block) const { return view(block).cast<uint32_t>(); }
  uint64_t physical_base() const { return memory_.bus(); }
  uint64_t physical(Block block) const { return memory_.bus() + block.offset; }
  void set_gpu_base(uint32_t gpu_base) { gpu_base_ = gpu_base; }
  uint32_t gpu_base() const { return gpu_base_; }
  uint32_t gpu_address(Block block) const { return gpu_base_ + block.offset; }
  // Writes back what the CPU wrote to a part of a block (the GPU does not see the CPU's caches).
  void clean(Block block, uint32_t offset, uint32_t bytes) const;

  uint32_t free_granules() const;
  // A copied user stream needs ALIGN(size, 8) + 8 bytes: the extra 8 hold the LINK back to the ring. 0 for a size that overflows.
  static uint32_t user_copy_bytes(uint32_t stream_bytes);

 private:
  static constexpr uint8_t kNoBlock = 0xFF;
  bool granule_used(uint32_t granule) const { return (used_[granule >> 6] >> (granule & 63)) & 1u; }
  void set_run(uint32_t first, uint32_t count, bool used);

  driver::DmaBuffer memory_;
  uint32_t gpu_base_ = 0;
  uint64_t used_[kGranules / 64] = {};
  uint32_t used_granules_ = 0;
  uint8_t block_order_[kGranules] = {};   // at the first granule of a handed-out block: log2 of its granule count, else kNoBlock
};

}  // namespace hardware::viv_gc
