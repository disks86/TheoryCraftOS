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

// A GPU for AmdEvergreenGraphicsDevice's tests: GTT memory as host vectors at made-up GPU addresses (4 KiB aligned, a guard page
// apart), indirect buffers kept as the words the device sent, the CP_DMA fills of those IBs carried out on that memory (the only
// packet whose effect the tests read back through the CPU), switches to make the GPU stop, fail or run out of memory, and a display
// that records what present() blits.
#pragma once
#include <stdint.h>
#include <list>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGraphicsDevice.hpp"

namespace drivertest {

class FakeEvergreenDisplay final : public hardware::IGraphicsProcessingUnit {
 public:
  FakeEvergreenDisplay(uint32_t w, uint32_t h) : width_(w), height_(h), pixels(uint64_t{w} * h, 0) {}
  const char* name() const override { return "fake Evergreen display"; }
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
    for (uint32_t j = 0; j < h; ++j)
      for (uint32_t i = 0; i < w; ++i) put_pixel(x + i, y + j, source[uint64_t{j} * pitch + i]);
  }
  void present() override { ++presents; }
  uint32_t glyph_width() const override { return 8; }
  uint32_t glyph_height() const override { return 16; }
  void draw_char(uint32_t, uint32_t, char, uint32_t, uint32_t) override {}
  void draw_text(uint32_t, uint32_t, const char*, uint32_t, uint32_t) override {}

  uint32_t width_, height_;
  std::vector<uint32_t> pixels;
  uint32_t blits = 0, presents = 0;
};

class FakeEvergreenGdBackend final : public hardware::amd_evergreen::AmdEvergreenGdBackend {
 public:
  FakeEvergreenGdBackend(const hardware::amd_evergreen::AmdEvergreenChip& chip, uint32_t tile_config) : chip_(chip), tile_config_(tile_config) {}

  const hardware::amd_evergreen::AmdEvergreenChip& chip() const override { return chip_; }
  uint32_t tile_config() const override { return tile_config_; }
  bool running() override { return run; }
  hardware::amd_evergreen::AmdEvergreenGdMemory* allocate(uint64_t bytes) override {
    if (fail_allocations > 0) {
      --fail_allocations;
      return nullptr;
    }
    if (allow_allocations == 0) return nullptr;
    if (allow_allocations > 0) --allow_allocations;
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
  void release(hardware::amd_evergreen::AmdEvergreenGdMemory* memory) override {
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
    if (!execute_ok) return false;
    run_fills(words);
    return true;
  }
  hardware::IGraphicsProcessingUnit* display() override { return display_; }

  // A word of GPU memory (0xDEADBEEF outside every buffer).
  uint32_t read32(uint64_t gpu) const {
    const Block* b = find(gpu, 4);
    if (!b) return 0xDEADBEEF;
    const uint64_t at = gpu - b->gpu_address;
    return uint32_t{b->storage[at]} | uint32_t{b->storage[at + 1]} << 8 | uint32_t{b->storage[at + 2]} << 16 | uint32_t{b->storage[at + 3]} << 24;
  }
  bool write32(uint64_t gpu, uint32_t value) {
    Block* b = find_mut(gpu, 4);
    if (!b) return false;
    const uint64_t at = gpu - b->gpu_address;
    for (uint32_t k = 0; k < 4; ++k) b->storage[at + k] = static_cast<uint8_t>(value >> (8 * k));
    return true;
  }
  float readf(uint64_t gpu) const { return __builtin_bit_cast(float, read32(gpu)); }

  bool run = true, execute_ok = true;
  int fail_allocations = 0;     // the next n allocations fail
  int allow_allocations = -1;   // >= 0: only that many more succeed
  int live = 0, bad_releases = 0;
  uint32_t fills = 0, bad_fills = 0;
  std::vector<std::vector<uint32_t>> ibs;
  hardware::IGraphicsProcessingUnit* display_ = nullptr;

 private:
  struct Block : hardware::amd_evergreen::AmdEvergreenGdMemory {
    std::vector<uint8_t> storage;
  };
  const Block* find(uint64_t gpu, uint64_t bytes) const {
    for (const Block& b : blocks_)
      if (gpu >= b.gpu_address && gpu + bytes <= b.gpu_address + b.bytes) return &b;
    return nullptr;
  }
  Block* find_mut(uint64_t gpu, uint64_t bytes) {
    for (Block& b : blocks_)
      if (gpu >= b.gpu_address && gpu + bytes <= b.gpu_address + b.bytes) return &b;
    return nullptr;
  }
  // CP_DMA with SRC_SEL = DATA (10.2 item 2): body value, control, dst lo, dst hi, byte count.
  void run_fills(const std::vector<uint32_t>& words) {
    for (size_t i = 0; i < words.size();) {
      const uint32_t h = words[i];
      if ((h >> 30) != 3) {
        ++i;
        continue;
      }
      const uint32_t body = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0xFF;
      if (op == 0x41 && body == 5 && i + 5 < words.size() && (words[i + 2] >> 29 & 3) == 2) {
        const uint32_t value = words[i + 1];
        const uint64_t dst = words[i + 3] | uint64_t{words[i + 4] & 0xFF} << 32;
        const uint32_t bytes = words[i + 5] & 0x1FFFFF;
        if (!find(dst, bytes)) {
          ++bad_fills;
        } else {
          for (uint32_t k = 0; k < bytes; k += 4) (void)write32(dst + k, value);
          ++fills;
        }
      }
      i += 1 + body;
    }
  }
  hardware::amd_evergreen::AmdEvergreenChip chip_;
  uint32_t tile_config_;
  std::list<Block> blocks_;
  uint64_t next_ = 0x00100000;
};

}  // namespace drivertest
