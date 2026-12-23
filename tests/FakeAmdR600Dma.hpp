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

// A made-up R600/R700 asynchronous DMA engine for the host tests, written from docs/Hardware/AMD/R600R700.md 10.8: when the driver
// writes DMA_RB_WPTR (a byte offset) while DMA_RB_CNTL has the enable bit, it runs the ring from its read pointer to the new write
// pointer: WRITE, linear COPY in the R6xx (4-word) or R7xx (5-word) form, CONSTANT_FILL, FENCE, TRAP (counted, and the callback),
// SEMAPHORE (recorded), INDIRECT_BUFFER (run from mapped memory) and NOP. It then publishes the read pointer in DMA_RB_RPTR and, with
// the read-pointer write-back enabled, at the address in DMA_RB_RPTR_ADDR_HI/LO. Unknown commands are counted; a hung engine runs
// nothing.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdR600Dma {
 public:
  static constexpr uint32_t kCntl = 0xD000, kRptr = 0xD008, kWptr = 0xD00C, kAddrHi = 0xD01C, kAddrLo = 0xD020;
  struct Region {
    uint64_t gpu;
    uint8_t* data;
    uint64_t bytes;
  };

  FakeAmdR600Dma(RegisterModel& bar, uint32_t* ring, uint32_t ring_words, bool r7xx)
      : bar_(bar), ring_(ring), mask_(ring_words - 1), r7xx_(r7xx) {
    bar_.define(kWptr).on_write([this](uint64_t wptr) { run(static_cast<uint32_t>(wptr)); });
  }
  // An engine whose ring is given later (set_ring), for a board that learns it from the driver's DMA_RB_BASE write.
  FakeAmdR600Dma(RegisterModel& bar, bool r7xx) : FakeAmdR600Dma(bar, nullptr, 1, r7xx) {}
  void set_ring(uint32_t* ring, uint32_t words) {
    ring_ = ring;
    mask_ = words - 1;
    rptr_ = 0;
  }
  void map(uint64_t gpu, uint8_t* data, uint64_t bytes) { regions_.push_back({gpu, data, bytes}); }
  // Memory outside the mapped regions (the board's GPU address translation), or null.
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> resolve;
  void set_hung(bool hung) { hung_ = hung; }
  std::function<void()> on_trap;

  uint32_t rptr_words() const { return rptr_; }
  uint32_t unknown() const { return unknown_; }
  uint32_t bad_addresses() const { return bad_; }
  uint32_t traps() const { return traps_; }
  uint32_t ibs() const { return ibs_; }
  const std::vector<uint64_t>& semaphores() const { return semaphores_; }   // address | 1 for a signal

  bool write32(uint64_t address, uint32_t value) {
    uint8_t* p = at(address);
    if (!p) return false;
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
    return true;
  }
  bool read32(uint64_t address, uint32_t* value) {
    uint8_t* p = at(address);
    if (!p) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{p[i]} << (8 * i);
    *value = v;
    return true;
  }

 private:
  uint8_t* at(uint64_t address) {
    for (const Region& r : regions_) {
      if (address >= r.gpu && address + 4 <= r.gpu + r.bytes) return r.data + (address - r.gpu);
    }
    if (uint8_t* p = resolve ? resolve(address, 4) : nullptr) return p;
    ++bad_;
    return nullptr;
  }
  struct Stream {
    FakeAmdR600Dma* dma;
    bool ring;
    uint64_t ib;
    uint32_t operator()(uint32_t i) const {
      if (ring) return dma->ring_[i & dma->mask_];
      uint32_t v = 0;
      (void)dma->read32(ib + 4ull * i, &v);
      return v;
    }
  };

  void run(uint32_t wptr_bytes) {
    if (hung_ || !ring_ || (bar_.peek(kCntl) & 1) == 0) return;
    const uint32_t wptr = (wptr_bytes >> 2) & mask_;
    Stream ring{this, true, 0};
    while (rptr_ != wptr) rptr_ = (rptr_ + execute(ring, rptr_)) & mask_;
    bar_.poke(kRptr, rptr_ << 2);
    if (bar_.peek(kCntl) & (1u << 12)) {
      const uint64_t address = (uint64_t{bar_.peek(kAddrHi) & 0xFF} << 32) | (bar_.peek(kAddrLo) & ~3ull);
      (void)write32(address, rptr_ << 2);
    }
  }
  // Runs the packet at `i`, returns its words.
  uint32_t execute(const Stream& s, uint32_t i) {
    const uint32_t h = s(i);
    const uint32_t cmd = h >> 28, n = h & 0xFFFF;
    auto addr = [&](uint32_t lo, uint32_t hi, uint32_t shift) { return (uint64_t{(s(i + hi) >> shift) & 0xFF} << 32) | (s(i + lo) & ~3u); };
    switch (cmd) {
      case 0x2: {   // WRITE
        const uint64_t dst = addr(1, 2, 0);
        for (uint32_t k = 0; k < n; ++k) (void)write32(dst + 4ull * k, s(i + 3 + k));
        return 3 + n;
      }
      case 0x3: {   // linear COPY
        const uint64_t dst = r7xx_ ? addr(1, 3, 0) : addr(1, 3, 16);
        const uint64_t src = r7xx_ ? addr(2, 4, 0) : addr(2, 3, 0);
        for (uint32_t k = 0; k < n; ++k) {
          uint32_t v = 0;
          if (read32(src + 4ull * k, &v)) (void)write32(dst + 4ull * k, v);
        }
        return r7xx_ ? 5 : 4;
      }
      case 0xD: {   // CONSTANT_FILL
        const uint64_t dst = addr(1, 3, 16);
        for (uint32_t k = 0; k < n; ++k) (void)write32(dst + 4ull * k, s(i + 2));
        return 4;
      }
      case 0x4: {   // INDIRECT_BUFFER
        ++ibs_;
        const uint64_t ib = (uint64_t{s(i + 2) & 0xFF} << 32) | (s(i + 1) & ~0x1Fu);
        const uint32_t words = s(i + 2) >> 16;
        Stream sub{this, false, ib};
        for (uint32_t k = 0; k < words;) k += execute(sub, k);
        return 3;
      }
      case 0x5:   // SEMAPHORE
        semaphores_.push_back(addr(1, 2, 0) | ((h >> 22) & 1));
        return 3;
      case 0x6:   // FENCE
        (void)write32(addr(1, 2, 0), s(i + 3));
        return 4;
      case 0x7:   // TRAP
        ++traps_;
        if (on_trap) on_trap();
        return 1;
      case 0xF:
        return 1;
      default:
        ++unknown_;
        return 1;
    }
  }

  RegisterModel& bar_;
  uint32_t* ring_;
  uint32_t mask_;
  bool r7xx_;
  bool hung_ = false;
  std::vector<Region> regions_;
  uint32_t rptr_ = 0, unknown_ = 0, bad_ = 0, traps_ = 0, ibs_ = 0;
  std::vector<uint64_t> semaphores_;
};

}  // namespace drivertest
