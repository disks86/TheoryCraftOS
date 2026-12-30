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

// A host model of the GFX12 3D device's queue (IAmdNavi4xGdQueue, H7c-2) for the graphics device test: blocks of host memory at
// made-up GPU addresses inside one 4 GiB shader window, GPU-only blocks without a CPU view, and run() checking the IB as the real
// queue does (32-byte aligned, a multiple of 256 dwords, inside a CPU-visible block) and keeping a copy of its words. Released blocks
// stay readable until the fake is destroyed, so a test can look at a submit's descriptor table and constants after the device gave
// them back. Failure injection: the n-th allocation from now fails, run() fails.
#pragma once
#include <stdint.h>
#include <deque>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdQueue.hpp"

namespace navi4xtest {

class FakeGdQueue final : public hardware::amd_navi4x::IAmdNavi4xGdQueue {
 public:
  static constexpr uint64_t kWindow = 0x0000001200000000ull;   // a 4 GiB aligned window below 2^48

  struct Block {
    std::vector<uint8_t> storage;
    uint8_t* cpu = nullptr;
    uint64_t gpu = 0, bytes = 0, alignment = 0;
    bool device = false, live = true;
  };

  bool allocate(uint64_t bytes, uint64_t alignment, hardware::amd_navi4x::GdMemory* out) override { return take(bytes, alignment, false, out); }
  bool allocate_device(uint64_t bytes, uint64_t alignment, hardware::amd_navi4x::GdMemory* out) override { return take(bytes, alignment, true, out); }
  void release(hardware::amd_navi4x::GdMemory& memory) override {
    Block* b = find(memory.gpu, 1, false);
    if (b == nullptr || !b->live || b->gpu != memory.gpu) {
      ++bad_releases;
    } else {
      b->live = false;
      ++releases;
    }
    memory = hardware::amd_navi4x::GdMemory();
  }
  bool run(uint64_t address, uint32_t dwords) override {
    ++runs;
    if ((address & 31) != 0 || dwords == 0 || dwords % 256 != 0) {
      ++bad_runs;
      return false;
    }
    Block* b = find(address, uint64_t{dwords} * 4, true);
    if (b == nullptr || b->device || !b->live) {
      ++bad_runs;
      return false;
    }
    const uint8_t* p = b->cpu + (address - b->gpu);
    last_ib.assign(dwords, 0);
    for (uint32_t i = 0; i < dwords; ++i) {
      last_ib[i] = uint32_t{p[4 * i]} | uint32_t{p[4 * i + 1]} << 8 | uint32_t{p[4 * i + 2]} << 16 | uint32_t{p[4 * i + 3]} << 24;
    }
    return !fail_run;
  }
  uint64_t shader_window() const override { return kWindow; }

  // The n-th allocation from now (0: the next) fails; -1: none.
  void fail_allocation_after(int64_t n) { fail_in_ = n; }
  uint32_t live_blocks() const {
    uint32_t n = 0;
    for (const Block& b : blocks_) n += b.live;
    return n;
  }
  uint32_t live_device_blocks() const {
    uint32_t n = 0;
    for (const Block& b : blocks_) n += b.live && b.device;
    return n;
  }
  const Block* block_at(uint64_t gpu) const {
    for (const Block& b : blocks_) {
      if (b.gpu == gpu) return &b;
    }
    return nullptr;
  }
  // The word at a GPU address of a CPU-visible block (released or not); 0xDEADBEEF outside them.
  uint32_t read32(uint64_t gpu) const {
    for (const Block& b : blocks_) {
      if (!b.device && gpu >= b.gpu && gpu + 4 <= b.gpu + b.bytes) {
        const uint8_t* p = b.cpu + (gpu - b.gpu);
        return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
      }
    }
    return 0xDEADBEEFu;
  }

  std::vector<uint32_t> last_ib;
  bool fail_run = false;
  uint32_t runs = 0, bad_runs = 0, releases = 0, bad_releases = 0, allocations = 0;

 private:
  bool take(uint64_t bytes, uint64_t alignment, bool device, hardware::amd_navi4x::GdMemory* out) {
    *out = hardware::amd_navi4x::GdMemory();
    if (fail_in_ == 0) {
      fail_in_ = -1;
      return false;
    }
    if (fail_in_ > 0) --fail_in_;
    if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment > hardware::amd_navi4x::kGdMaxAlignment) return false;
    ++allocations;
    next_ = (next_ + alignment - 1) & ~(alignment - 1);
    Block& b = blocks_.emplace_back();
    b.gpu = next_;
    b.bytes = bytes;
    b.alignment = alignment;
    b.device = device;
    next_ += (bytes + 4095) & ~uint64_t{4095};
    if (!device) {
      b.storage.assign(bytes + alignment, 0xA5);   // (not zeroed: the device must clear what it relies on)
      const uintptr_t raw = reinterpret_cast<uintptr_t>(b.storage.data());
      b.cpu = b.storage.data() + (((raw + alignment - 1) & ~uintptr_t(alignment - 1)) - raw);
      out->cpu = ByteView(b.cpu, bytes);
    }
    out->gpu = b.gpu;
    out->bytes = bytes;
    return true;
  }
  Block* find(uint64_t gpu, uint64_t bytes, bool whole) {
    for (Block& b : blocks_) {
      if (gpu >= b.gpu && gpu < b.gpu + b.bytes && (!whole || bytes <= b.gpu + b.bytes - gpu)) return &b;
    }
    return nullptr;
  }

  std::deque<Block> blocks_;
  uint64_t next_ = kWindow + 0x10000;
  int64_t fail_in_ = -1;
};

}  // namespace navi4xtest
