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
#include "Hardware/Mmio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// Part of a SOC21 APU's video memory (its carve-out of system RAM) that the driver has to itself, seen three ways: through the CPU's mapping,
// at its address in the GPU's memory controller (what the GPU's engines and the PSP are given), and at its system physical address (what
// SETUP_TMR also wants). Blocks are handed out in order and never given back, while the driver runs.
class AmdCarveOut {
 public:
  struct Block {
    uint64_t offset = 0;   // in the window
    uint64_t mc = 0;       // GPU (memory controller) address
    uint64_t physical = 0; // system physical address
    uint64_t bytes = 0;
    bool valid() const { return bytes != 0; }
    // `length` bytes from `start` of this block, seen the same three ways; empty if that leaves the block.
    Block sub(uint64_t start, uint64_t length) const {
      if (length == 0 || length > bytes || start > bytes - length) [[unlikely]] return Block{};
      return Block{offset + start, mc + start, physical + start, length};
    }
  };

  AmdCarveOut() = default;
  // `window`: the CPU's mapping of [physical, physical + window.length()), which is at `mc` for the GPU.
  AmdCarveOut(const MmioRegion& window, uint64_t mc, uint64_t physical) : window_(window), mc_(mc), physical_(physical) {}

  bool valid() const { return window_.valid(); }
  // `bytes` (rounded up to 4 KiB) aligned to `alignment` (a power of two, at least 4 KiB) in the GPU's addresses; empty if there is no room.
  [[nodiscard]] Block allocate(uint64_t bytes, uint64_t alignment);
  uint64_t used() const { return next_; }
  const MmioRegion& window() const { return window_; }
  // Writes back and drops every line of the window from the CPU's caches (x86 clflush; elsewhere nothing). For a window that was mapped write-back
  // before it was remapped uncached: a dirty line left from then could be written back later, over what the GPU put there.
  void flush_cpu_caches() const;

  // Access to a block's bytes (every offset is checked against the block, and the window against the mapping).
  void write32(const Block& b, uint64_t offset, uint32_t value) const;
  uint32_t read32(const Block& b, uint64_t offset) const;
  void write_bytes(const Block& b, uint64_t offset, ConstByteView data) const;
  void read_bytes(const Block& b, uint64_t offset, ByteView out) const;
  void fill(const Block& b, uint64_t offset, uint64_t bytes, uint8_t value) const;

 private:
  MmioRegion window_;
  uint64_t mc_ = 0, physical_ = 0;
  uint64_t next_ = 0;
};

}  // namespace hardware
