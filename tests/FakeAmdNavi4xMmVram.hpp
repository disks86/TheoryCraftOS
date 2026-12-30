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

// Host tests only: the whole of a Navi 4x GPU's video memory as the CPU reaches it (AmdgpuCore.md 6.4). The part below the aperture is the
// frame-buffer BAR (a FakeNavi4xVram); MM_INDEX (word 0, bit 31 selects video memory, bits 30:0 the low offset bits), MM_INDEX_HI
// (word 6, offset bits 62:31) and MM_DATA (word 1) reach every offset, the aperture's part included (it aliases the same bytes), and the
// rest is a sparse store of 32-bit words that reads 0 where nothing was written. Every MM_DATA access is counted; an MM_INDEX without
// bit 31 (a register access through the pair) is recorded as an error.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "FakeAmdNavi4xVram.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeNavi4xMmVram {
 public:
  static constexpr uint64_t kWordMmIndex = 0x0000, kWordMmData = 0x0001, kWordMmIndexHi = 0x0006;

  FakeNavi4xMmVram(RegisterModel& regs, FakeNavi4xVram& aperture) : regs_(regs), aperture_(aperture) {
    regs_.define(kWordMmIndex * 4);
    regs_.define(kWordMmIndexHi * 4);
    regs_.define(kWordMmData * 4)
        .on_read([this](uint64_t) -> uint64_t {
          const uint64_t offset = selected();
          std::lock_guard<std::mutex> guard(mutex_);
          ++reads;
          return word(offset);
        })
        .on_write([this](uint64_t value) {
          const uint64_t offset = selected();
          std::lock_guard<std::mutex> guard(mutex_);
          ++writes;
          set_word(offset, static_cast<uint32_t>(value));
        });
  }

  // Test access by offset (the aperture where the word lies inside it).
  uint32_t peek(uint64_t offset) {
    std::lock_guard<std::mutex> guard(mutex_);
    return word(offset);
  }
  void poke(uint64_t offset, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    set_word(offset, value);
  }
  void put(uint64_t offset, const std::vector<uint8_t>& bytes) {
    for (uint64_t i = 0; i < bytes.size(); i += 4) {
      uint32_t w = 0;
      for (uint64_t k = 0; k < 4 && i + k < bytes.size(); ++k) w |= uint32_t{bytes[i + k]} << (8 * k);
      poke(offset + i, w);
    }
  }
  std::vector<uint8_t> get(uint64_t offset, uint64_t bytes) {
    std::vector<uint8_t> out(bytes);
    for (uint64_t i = 0; i < bytes; i += 4) {
      const uint32_t w = peek(offset + i);
      for (uint64_t k = 0; k < 4 && i + k < bytes; ++k) out[i + k] = static_cast<uint8_t>(w >> (8 * k));
    }
    return out;
  }

  uint64_t reads = 0, writes = 0;
  std::vector<std::string> errors;

 private:
  uint64_t selected() {
    const uint64_t index = regs_.peek(kWordMmIndex * 4), hi = regs_.peek(kWordMmIndexHi * 4);
    if ((index & 0x80000000u) == 0) {
      std::lock_guard<std::mutex> guard(mutex_);
      errors.push_back("MM_INDEX without the video-memory bit");
    }
    return (index & 0x7FFFFFFFu) | (hi << 31);
  }
  bool in_aperture(uint64_t offset) const { return offset < aperture_.length() && aperture_.length() - offset >= 4; }
  uint32_t word(uint64_t offset) {   // (mutex_ held)
    if (in_aperture(offset)) return static_cast<uint32_t>(aperture_.read(offset, 4));
    auto found = words_.find(offset);
    return found == words_.end() ? 0 : found->second;
  }
  void set_word(uint64_t offset, uint32_t value) {   // (mutex_ held)
    if (in_aperture(offset)) {
      aperture_.write(offset, 4, value);
      return;
    }
    words_[offset] = value;
  }

  RegisterModel& regs_;
  FakeNavi4xVram& aperture_;
  std::mutex mutex_;
  std::map<uint64_t, uint32_t> words_;
};

}  // namespace drivertest
