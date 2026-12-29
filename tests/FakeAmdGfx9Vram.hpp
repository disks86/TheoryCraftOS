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

// Host tests only: a sparse model of VRAM (docs/Hardware/AMD/Vega.md 4.1; AmdgpuCore.md 6.4) reachable two ways, as the hardware is:
//   - the frame-buffer aperture (BAR 0): an IRegisterSpace of `aperture_bytes` over offset 0 of VRAM, every width;
//   - MM_INDEX (bit 31 set: VRAM) / MM_INDEX_HI / MM_DATA on a register BAR model, for the whole of VRAM.
// Every 32-bit store is logged in order with the way it came, so a test can check the order of the two halves of a PTE. Words never
// written read as `fill` (0 by default; 0xFFFFFFFF models garbage left by the firmware).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "RegisterModel.hpp"

namespace amdgfx9test {

class FakeAmdGfx9Vram {
 public:
  struct Store {
    uint64_t offset;
    uint32_t value;
    bool through_index;   // MM_INDEX / MM_DATA (false: the aperture)
  };

  class Aperture final : public hardware::driver::IRegisterSpace {
   public:
    Aperture(FakeAmdGfx9Vram& vram, uint64_t bytes) : vram_(vram), bytes_(bytes) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      if (offset >= bytes_ || bytes_ - offset < bytes) return ~uint64_t{0};
      uint64_t value = 0;
      for (uint8_t i = 0; i < bytes; ++i) value |= uint64_t{vram_.byte(offset + i)} << (8 * i);
      return value;
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      if (offset >= bytes_ || bytes_ - offset < bytes) return;
      if (bytes == 4 && (offset & 3) == 0) {
        vram_.store(offset, static_cast<uint32_t>(value), false);
        return;
      }
      for (uint8_t i = 0; i < bytes; ++i) vram_.set_byte(offset + i, static_cast<uint8_t>(value >> (8 * i)));
    }
    uint64_t length() const override { return bytes_; }

   private:
    FakeAmdGfx9Vram& vram_;
    uint64_t bytes_;
  };

  FakeAmdGfx9Vram(uint64_t vram_bytes, uint64_t aperture_bytes) : vram_bytes(vram_bytes), aperture(*this, aperture_bytes) {}

  // Hooks MM_INDEX / MM_INDEX_HI / MM_DATA of a register BAR model.
  void attach_index(drivertest::RegisterModel& bar) {
    namespace fixed = hardware::amd_core::fixed_reg;
    bar.define(uint64_t{fixed::kMmIndex} * 4).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      index_ = static_cast<uint32_t>(v);
    });
    bar.define(uint64_t{fixed::kMmIndexHi} * 4).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      index_hi_ = static_cast<uint32_t>(v);
    });
    bar.define(uint64_t{fixed::kMmData} * 4)
        .on_write([this](uint64_t v) {
          const uint64_t at = indexed();
          if (at != kNotVram) store(at, static_cast<uint32_t>(v), true);
        })
        .on_read([this](uint64_t) -> uint64_t {
          const uint64_t at = indexed();
          return at == kNotVram ? 0xFFFFFFFFu : word(at);
        });
  }

  uint32_t word(uint64_t offset) const { return word_at(offset >> 2); }
  uint64_t qword(uint64_t offset) const { return word(offset) | uint64_t{word(offset + 4)} << 32; }
  void poke(uint64_t offset, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    words_[offset >> 2] = value;
  }
  // How many words were ever stored (sparse size).
  size_t stored_words() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return words_.size();
  }
  std::vector<Store> stores() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return log_;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    log_.clear();
  }
  // Loses every byte (a power-off): all of VRAM reads `fill` again.
  void lose_contents() {
    std::lock_guard<std::mutex> guard(mutex_);
    words_.clear();
  }

  const uint64_t vram_bytes;
  uint8_t fill = 0;
  bool logging = true;
  Aperture aperture;

 private:
  static constexpr uint64_t kNotVram = ~uint64_t{0};

  uint64_t indexed() const {
    std::lock_guard<std::mutex> guard(mutex_);
    if ((index_ & hardware::amd_core::kMmIndexVram) == 0) return kNotVram;
    const uint64_t at = (index_ & 0x7FFFFFFFu) | uint64_t{index_hi_} << 31;
    return at < vram_bytes ? at : kNotVram;
  }
  uint32_t word_at(uint64_t word_index) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto it = words_.find(word_index);
    return it == words_.end() ? uint32_t{fill} * 0x01010101u : it->second;
  }
  uint8_t byte(uint64_t offset) const { return static_cast<uint8_t>(word_at(offset >> 2) >> (8 * (offset & 3))); }
  void set_byte(uint64_t offset, uint8_t value) {
    const uint32_t shift = 8 * (offset & 3);
    const uint32_t old = word_at(offset >> 2);
    std::lock_guard<std::mutex> guard(mutex_);
    words_[offset >> 2] = (old & ~(0xFFu << shift)) | uint32_t{value} << shift;
  }
  void store(uint64_t offset, uint32_t value, bool through_index) {
    std::lock_guard<std::mutex> guard(mutex_);
    words_[offset >> 2] = value;
    if (logging) log_.push_back(Store{offset, value, through_index});
  }

  mutable std::mutex mutex_;
  std::map<uint64_t, uint32_t> words_;
  std::vector<Store> log_;
  uint32_t index_ = 0, index_hi_ = 0;
};

}  // namespace amdgfx9test
