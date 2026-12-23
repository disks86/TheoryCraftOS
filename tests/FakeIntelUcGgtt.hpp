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

// A GGTT for the GuC/HuC unit's tests: IUcGgtt over host memory. Blocks get consecutive 4 KiB-aligned GGTT addresses from `next_ggtt`, are
// zeroed, and are poisoned for AddressSanitizer once released (the memory is kept until the GGTT is destroyed, so a late access is reported
// instead of landing in a reused block). A device model finds memory by GGTT address with `at()`.
//
// Switches: fail_after(n) makes the n-th allocation from now (0 = the next) and every later one fail until fail_after(-1); `below_floor`
// hands out address 0x1000 (under any WOPCM), so that the caller's range check is exercised.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define INTEL_UC_GGTT_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define INTEL_UC_GGTT_ASAN 1
#endif
#ifdef INTEL_UC_GGTT_ASAN
#include <sanitizer/asan_interface.h>
#endif

namespace drivertest {

class FakeIntelUcGgtt final : public hardware::intel_uc::IUcGgtt {
 public:
  struct Block {
    uint8_t* memory = nullptr;
    uint64_t bytes = 0, ggtt = 0;
    hardware::intel_uc::UcMemoryPlace place = hardware::intel_uc::UcMemoryPlace::System;
    bool live = false;
  };

  uint64_t next_ggtt = 0x00800000;
  bool below_floor = false;

  ~FakeIntelUcGgtt() {
    for (Block& block : blocks_) {
#ifdef INTEL_UC_GGTT_ASAN
      ASAN_UNPOISON_MEMORY_REGION(block.memory, block.bytes);
#endif
      free(block.memory);
    }
  }

  bool allocate(uint64_t bytes, hardware::intel_uc::UcMemoryPlace place, hardware::intel_uc::UcGgttBlock* out) override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++allocations_;
    if (fail_countdown_ == 0) return false;
    if (fail_countdown_ > 0) --fail_countdown_;
    const uint64_t rounded = (bytes + 4095) & ~uint64_t{4095};
    uint8_t* memory = static_cast<uint8_t*>(aligned_alloc(4096, rounded));
    if (!memory) return false;
    for (uint64_t i = 0; i < rounded; ++i) memory[i] = 0;
    Block block;
    block.memory = memory;
    block.bytes = rounded;
    block.place = place;
    block.ggtt = below_floor ? 0x1000 : next_ggtt;
    if (!below_floor) next_ggtt += rounded + 4096;   // (a gap, so that an overrun does not reach the next block's address)
    block.live = true;
    blocks_.push_back(block);
    out->cpu = ByteView(memory, rounded);
    out->ggtt = block.ggtt;
    out->cookie = blocks_.size() - 1;
    return true;
  }

  void release(const hardware::intel_uc::UcGgttBlock& block) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (block.cookie >= blocks_.size() || !blocks_[block.cookie].live || blocks_[block.cookie].ggtt != block.ggtt) {
      violations_.push_back("release of a block that is not live");
      return;
    }
    Block& b = blocks_[block.cookie];
    b.live = false;
#ifdef INTEL_UC_GGTT_ASAN
    ASAN_POISON_MEMORY_REGION(b.memory, b.bytes);
#endif
  }

  void cpu_wrote(ConstByteView range) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!inside_live(range)) violations_.push_back("cpu_wrote outside a live block");
    ++cpu_wrote_calls_;
  }
  void device_wrote(ConstByteView range) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!inside_live(range)) violations_.push_back("device_wrote outside a live block");
  }

  // The CPU address of [ggtt, ggtt + bytes) inside one live block, or null.
  uint8_t* at(uint64_t ggtt, uint64_t bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    for (Block& block : blocks_) {
      if (!block.live || ggtt < block.ggtt || ggtt - block.ggtt > block.bytes || bytes > block.bytes - (ggtt - block.ggtt)) continue;
      return block.memory + (ggtt - block.ggtt);
    }
    return nullptr;
  }

  void fail_after(int64_t allocations) {
    std::lock_guard<std::mutex> guard(mutex_);
    fail_countdown_ = allocations;
  }
  uint64_t live() const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t n = 0;
    for (const Block& block : blocks_) n += block.live;
    return n;
  }
  uint64_t allocations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return allocations_;
  }
  uint64_t cpu_wrote_calls() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return cpu_wrote_calls_;
  }
  std::vector<Block> blocks() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return blocks_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  bool inside_live(ConstByteView range) const {
    const uint8_t* p = range.data();
    for (const Block& block : blocks_) {
      if (!block.live || p < block.memory || p > block.memory + block.bytes) continue;
      if (range.size() <= static_cast<uint64_t>(block.memory + block.bytes - p)) return true;
    }
    return false;
  }

  mutable std::mutex mutex_;
  std::vector<Block> blocks_;
  std::vector<std::string> violations_;
  int64_t fail_countdown_ = -1;
  uint64_t allocations_ = 0, cpu_wrote_calls_ = 0;
};

}  // namespace drivertest
