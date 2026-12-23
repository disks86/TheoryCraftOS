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

// Memory for NvMemFifo host tests: a malloc-backed IAllocator that counts live blocks and can be told to fail, and a GPU memory arena
// (one aperture, a base address) that hands out page tables with a first-fit allocator, fills fresh tables with garbage so that an
// unfilled entry shows up, counts the flush calls, and lets a test read any 64-bit word by GPU address, as the GPU's walker would.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"

namespace nvmftest {

struct HostAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t fail_after = -1;
  void* allocate(uint64_t size) override {
    if (size == 0 || fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return aligned_alloc(64, (size + 63) / 64 * 64);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

class FakeGpuMemory final : public hardware::nv_memfifo::INvMemFifoTableMemory {
 public:
  FakeGpuMemory(uint64_t base, uint64_t bytes, hardware::nv_memfifo::NvMemFifoAperture aperture)
      : base_(base), aperture_(aperture), bytes_(bytes, 0xa5) {}

  bool allocate_table(uint64_t bytes, uint32_t align, hardware::nv_memfifo::NvMemFifoTable* out) override {
    ++allocations;
    if (fail_after == 0) return false;
    if (fail_after > 0) --fail_after;
    uint64_t at = 0;
    for (const auto& [offset, size] : live_) {
      const uint64_t aligned = (at + align - 1) & ~uint64_t(align - 1);
      if (aligned + bytes <= offset) break;
      at = offset + size;
    }
    at = (at + align - 1) & ~uint64_t(align - 1);
    if (at + bytes > bytes_.size()) return false;
    live_[at] = bytes;
    memset(bytes_.data() + at, 0x5a, bytes);   // garbage: the space must write every entry
    out->address = base_ + at;
    out->aperture = aperture_;
    out->view = ByteView(bytes_.data() + at, bytes);
    out->handle = at;
    return true;
  }
  void free_table(const hardware::nv_memfifo::NvMemFifoTable& table) override {
    ++frees;
    if (live_.erase(table.handle) == 0) ++bad_frees;
  }
  void tables_written() override { ++flushes; }

  uint64_t read64(uint64_t address) const {
    const uint64_t at = address - base_;
    if (address < base_ || at + 8 > bytes_.size()) return 0xbadbadbadbadbadull;
    uint64_t v = 0;
    memcpy(&v, bytes_.data() + at, 8);
    return v;
  }
  uint64_t live() const { return live_.size(); }
  uint64_t base() const { return base_; }

  int64_t fail_after = -1;
  uint64_t allocations = 0;
  uint64_t frees = 0;
  uint64_t bad_frees = 0;
  uint64_t flushes = 0;

 private:
  uint64_t base_;
  hardware::nv_memfifo::NvMemFifoAperture aperture_;
  std::vector<uint8_t> bytes_;
  std::map<uint64_t, uint64_t> live_;
};

}  // namespace nvmftest
