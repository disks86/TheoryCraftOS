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

// A GPU for AmdR300GraphicsDevice's tests: GTT memory as host vectors at made-up GPU addresses (4 KiB aligned, a guard page apart),
// indirect buffers kept as the words the device sent (after its command-stream checker linked them), a switch to make the GPU
// stop or fail, and a display that records what present() blits.
#pragma once
#include <stdint.h>
#include <list>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300GraphicsDevice.hpp"

namespace drivertest {

class FakeR300Display final : public hardware::IGraphicsProcessingUnit {
 public:
  FakeR300Display(uint32_t w, uint32_t h) : width_(w), height_(h), pixels(uint64_t{w} * h, 0) {}
  const char* name() const override { return "fake R300 display"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t mode_count() const override { return 1; }
  bool mode_info(uint32_t, hardware::DisplayMode*) const override { return false; }
  uint32_t current_mode() const override { return 0; }
  bool set_mode(uint32_t) override { return false; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  void put_pixel(uint32_t x, uint32_t y, uint32_t color) override {
    if (x < width_ && y < height_) pixels[uint64_t{y} * width_ + x] = color;
  }
  void fill_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_rect(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void clear(uint32_t) override {}
  void blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* source, uint32_t pitch) override {
    ++blits;
    last_w = w, last_h = h;
    for (uint32_t j = 0; j < h; ++j)
      for (uint32_t i = 0; i < w; ++i) put_pixel(x + i, y + j, source[uint64_t{j} * pitch + i]);
  }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}

  uint32_t width_, height_;
  std::vector<uint32_t> pixels;
  uint32_t blits = 0, last_w = 0, last_h = 0;
};

class FakeR300GdBackend final : public hardware::amd_r300::AmdR300GdBackend {
 public:
  explicit FakeR300GdBackend(const hardware::amd_r300::AmdR300Chip& chip) : chip_(chip) {}

  const hardware::amd_r300::AmdR300Chip& chip() const override { return chip_; }
  bool running() override { return run; }
  hardware::amd_r300::AmdR300GdMemory* allocate(uint64_t bytes) override {
    if (fail_allocations > 0) {
      --fail_allocations;
      return nullptr;
    }
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    blocks_.emplace_back();
    Block& b = blocks_.back();
    b.storage.assign(rounded, 0);
    b.gpu_address = next_;
    b.bytes = rounded;
    b.cpu = ByteView(b.storage.data(), rounded);
    next_ += rounded + 4096;
    ++live;
    return &b;
  }
  void release(hardware::amd_r300::AmdR300GdMemory* memory) override {
    for (auto it = blocks_.begin(); it != blocks_.end(); ++it) {
      if (&*it == memory) {
        blocks_.erase(it);
        --live;
        return;
      }
    }
    ++bad_releases;
  }
  bool execute(uint64_t gpu_address, uint32_t dwords) override {
    std::vector<uint32_t> words;
    for (uint32_t i = 0; i < dwords; ++i) words.push_back(read32(gpu_address + uint64_t{i} * 4));
    ibs.push_back(words);
    return execute_ok;
  }
  hardware::IGraphicsProcessingUnit* display() override { return display_; }
  kernel::Mutex* lock() override { return nullptr; }

  // A word of GPU memory (0xDEADBEEF outside every buffer).
  uint32_t read32(uint64_t gpu) const {
    for (const Block& b : blocks_) {
      if (gpu >= b.gpu_address && gpu + 4 <= b.gpu_address + b.bytes) {
        const uint64_t at = gpu - b.gpu_address;
        return uint32_t{b.storage[at]} | uint32_t{b.storage[at + 1]} << 8 | uint32_t{b.storage[at + 2]} << 16 | uint32_t{b.storage[at + 3]} << 24;
      }
    }
    return 0xDEADBEEF;
  }
  float readf(uint64_t gpu) const { return __builtin_bit_cast(float, read32(gpu)); }

  bool run = true, execute_ok = true;
  int fail_allocations = 0;
  int live = 0, bad_releases = 0;
  std::vector<std::vector<uint32_t>> ibs;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;

 private:
  struct Block : hardware::amd_r300::AmdR300GdMemory {
    std::vector<uint8_t> storage;
  };
  hardware::amd_r300::AmdR300Chip chip_;
  std::list<Block> blocks_;
  uint64_t next_ = 0x00100000;
};

}  // namespace drivertest
