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

// The GPU side of AmdR600GraphicsDevice for the host tests: GTT blocks of host memory at made-up GPU addresses (4 KiB aligned,
// below 40 bits), IBs that are copied out when executed (the GPU itself is not modelled: the tests read the patched words), and the
// failures a test asks for: no memory after a number of blocks, an IB that does not finish, a GPU that is not running. A screen of
// host memory stands in for the display.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/FramebufferGpu.hpp"

namespace amd_r600_test {

class FakeAmdR600Gd final : public hardware::amd_r600::AmdR600GdBackend {
 public:
  static constexpr uint64_t kGttBase = 0x2000000000ull;   // 128 GiB: above 32 bits, below 40

  FakeAmdR600Gd(const hardware::amd_r600::AmdR600Chip& chip, hardware::amd_r600::AmdR600Tiling tiling) : chip_(chip), tiling_(tiling) {}
  ~FakeAmdR600Gd() {
    for (Block* b : blocks_) {
      free(b->cpu.data());
      delete b;
    }
  }

  const hardware::amd_r600::AmdR600Chip& chip() const override { return chip_; }
  hardware::amd_r600::AmdR600Tiling tiling() const override { return tiling_; }
  bool running() override { return running_; }
  hardware::amd_r600::AmdR600GdMemory* allocate(uint64_t bytes) override {
    if (bytes == 0) return nullptr;
    if (fail_after_ >= 0) {
      if (fail_after_ == 0) return nullptr;
      --fail_after_;
    }
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    void* p = aligned_alloc(4096, rounded);
    if (!p) return nullptr;
    memset(p, 0, rounded);
    Block* b = new Block;
    b->gpu_address = next_;
    b->bytes = rounded;
    b->cpu = ByteView(static_cast<uint8_t*>(p), rounded);
    next_ += rounded + 4096;   // a gap, so that an access past a block lands nowhere
    blocks_.push_back(b);
    ++allocations_;
    return b;
  }
  void release(hardware::amd_r600::AmdR600GdMemory* memory) override {
    for (size_t i = 0; i < blocks_.size(); ++i) {
      if (blocks_[i] == memory) {
        free(blocks_[i]->cpu.data());
        delete blocks_[i];
        blocks_.erase(blocks_.begin() + static_cast<long>(i));
        return;
      }
    }
    ++bad_releases_;
  }
  bool execute(uint64_t gpu_address, uint32_t dwords) override {
    const hardware::amd_r600::AmdR600GdMemory* m = find(gpu_address);
    if (!m || uint64_t{dwords} * 4 > m->bytes - (gpu_address - m->gpu_address)) {
      ++bad_ibs_;
      return false;
    }
    std::vector<uint32_t> words(dwords);
    memcpy(words.data(), m->cpu.data() + (gpu_address - m->gpu_address), uint64_t{dwords} * 4);
    ibs.push_back(words);
    if (fail_execute_) return false;
    return true;
  }
  hardware::IGraphicsProcessingUnit* display() override { return display_; }

  // The block an address lies in (null: none).
  const hardware::amd_r600::AmdR600GdMemory* find(uint64_t address) const {
    for (const Block* b : blocks_) {
      if (address >= b->gpu_address && address < b->gpu_address + b->bytes) return b;
    }
    return nullptr;
  }
  void set_running(bool on) { running_ = on; }
  void fail_after(int64_t blocks) { fail_after_ = blocks; }
  void fail_execute(bool on) { fail_execute_ = on; }
  void set_display(hardware::IGraphicsProcessingUnit* display) { display_ = display; }
  size_t live() const { return blocks_.size(); }
  uint64_t allocations() const { return allocations_; }
  uint32_t bad_releases() const { return bad_releases_; }
  uint32_t bad_ibs() const { return bad_ibs_; }

  std::vector<std::vector<uint32_t>> ibs;   // every IB executed, as the GPU would have read it

 private:
  struct Block : hardware::amd_r600::AmdR600GdMemory {};
  const hardware::amd_r600::AmdR600Chip& chip_;
  hardware::amd_r600::AmdR600Tiling tiling_;
  std::vector<Block*> blocks_;
  uint64_t next_ = kGttBase;
  uint64_t allocations_ = 0;
  int64_t fail_after_ = -1;
  bool running_ = true, fail_execute_ = false;
  uint32_t bad_releases_ = 0, bad_ibs_ = 0;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;
};

// A screen of host memory (B, G, R, x).
class FakeAmdR600Screen final : public hardware::FramebufferGpu {
 public:
  FakeAmdR600Screen(uint32_t width, uint32_t height) : pixels_(uint64_t{width} * height * 4) {
    set_framebuffer(ByteView(pixels_.data(), pixels_.size()), width, height, width * 4, true);
  }
  const char* name() const override { return "fake R600 screen"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t index, hardware::DisplayMode* out) const override {
    if (index != 0) return false;
    out->width = width();
    out->height = height();
    return true;
  }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t index) override { return index == 0; }
  void present() override { ++presents; }
  uint32_t at(uint32_t x, uint32_t y) const {
    const uint64_t i = (uint64_t{y} * width() + x) * 4;
    return uint32_t{pixels_[i]} | uint32_t{pixels_[i + 1]} << 8 | uint32_t{pixels_[i + 2]} << 16 | uint32_t{pixels_[i + 3]} << 24;
  }
  uint32_t presents = 0;

 private:
  std::vector<uint8_t> pixels_;
};

}  // namespace amd_r600_test
