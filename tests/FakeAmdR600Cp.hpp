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

// A made-up R600/R700 command processor for the host tests, written from docs/Hardware/AMD/R600R700.md 10.1 to 10.6: when the driver
// writes CP_RB_WPTR into a RegisterModel, it executes the ring words from its read pointer up to the new write pointer (type 0 and
// SET_CONFIG_REG register writes, MEM_WRITE, EVENT_WRITE_EOP data, INDIRECT_BUFFER calls into mapped memory, semaphores recorded),
// then publishes its read pointer in CP_RB_RPTR and, when a write-back page is mapped, at byte 1024 of it. A packet it does not know
// is counted, and a hung CP executes nothing.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdR600Cp {
 public:
  struct Region {
    uint64_t gpu;
    uint8_t* data;
    uint64_t bytes;
  };
  static constexpr uint32_t kCpRbWptr = 0xC114, kCpRbRptr = 0x8700;

  FakeAmdR600Cp(RegisterModel& bar, uint32_t* ring, uint32_t ring_words) : bar_(bar), ring_(ring), mask_(ring_words - 1) {
    bar_.define(kCpRbWptr).on_write([this](uint64_t wptr) { run(static_cast<uint32_t>(wptr)); });
    bar_.define(0x8020).on_write([this](uint64_t value) {   // GRBM_SOFT_RESET.SOFT_RESET_CP: the CP starts again at word 0
      if (value & 1) rptr_ = 0;
    });
  }
  // A CP whose ring is given later (set_ring), for a board that learns the ring from the driver's CP_RB_BASE write.
  explicit FakeAmdR600Cp(RegisterModel& bar) : FakeAmdR600Cp(bar, nullptr, 1) {}
  void set_ring(uint32_t* ring, uint32_t words) {
    ring_ = ring;
    mask_ = words - 1;
    rptr_ = 0;
  }
  void map(uint64_t gpu, uint8_t* data, uint64_t bytes) { regions_.push_back({gpu, data, bytes}); }
  void set_writeback(uint8_t* page) { writeback_ = page; }
  // Memory outside the mapped regions: the board's translation of a GPU address (VRAM or GTT), or null for an unmapped address.
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> resolve;
  void set_hung(bool hung) { hung_ = hung; }
  std::function<void()> on_eop;   // the fence interrupt (EOP, or RB_INT_STAT written to CP_INT_STATUS)

  uint32_t rptr() const { return rptr_; }
  uint32_t unknown_packets() const { return unknown_; }
  uint32_t bad_addresses() const { return bad_addresses_; }
  const std::vector<uint32_t>& me_initialize() const { return me_init_; }
  const std::vector<uint64_t>& semaphores() const { return semaphores_; }   // address | 1 for a wait
  uint32_t ibs() const { return ibs_; }
  uint32_t interrupts() const { return interrupts_; }

  bool write32(uint64_t address, uint32_t value) {
    for (const Region& r : regions_) {
      if (address >= r.gpu && address + 4 <= r.gpu + r.bytes) {
        for (int i = 0; i < 4; ++i) r.data[address - r.gpu + i] = static_cast<uint8_t>(value >> (8 * i));
        return true;
      }
    }
    if (uint8_t* p = resolve ? resolve(address, 4) : nullptr) {
      for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
      return true;
    }
    ++bad_addresses_;
    return false;
  }
  bool read32(uint64_t address, uint32_t* value) const {
    for (const Region& r : regions_) {
      if (address >= r.gpu && address + 4 <= r.gpu + r.bytes) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t{r.data[address - r.gpu + i]} << (8 * i);
        *value = v;
        return true;
      }
    }
    if (const uint8_t* p = resolve ? resolve(address, 4) : nullptr) {
      uint32_t v = 0;
      for (int i = 0; i < 4; ++i) v |= uint32_t{p[i]} << (8 * i);
      *value = v;
      return true;
    }
    return false;
  }

 private:
  // Reads word `i` of the current stream: the ring (wrapping) or an IB.
  struct Stream {
    FakeAmdR600Cp* cp;
    bool ring;
    uint64_t ib_address;
    uint32_t at(uint32_t i) const {
      if (ring) return cp->ring_[i & cp->mask_];
      uint32_t v = 0;
      if (!cp->read32(ib_address + 4ull * i, &v)) ++cp->bad_addresses_;
      return v;
    }
  };

  void run(uint32_t wptr) {
    if (hung_ || !ring_) return;
    wptr &= mask_;
    Stream ring{this, true, 0};
    while (rptr_ != wptr) {
      const uint32_t used = execute(ring, rptr_);
      rptr_ = (rptr_ + used) & mask_;
    }
    bar_.poke(kCpRbRptr, rptr_);
    if (writeback_) {
      for (int i = 0; i < 4; ++i) writeback_[1024 + i] = static_cast<uint8_t>(rptr_ >> (8 * i));
    }
  }
  void run_ib(uint64_t address, uint32_t words) {
    ++ibs_;
    Stream ib{this, false, address};
    for (uint32_t at = 0; at < words;) at += execute(ib, at);
  }
  // Executes the packet at `at`; returns its length in words.
  uint32_t execute(const Stream& s, uint32_t at) {
    const uint32_t header = s.at(at);
    const uint32_t type = header >> 30;
    if (type == 2) return 1;
    const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
    if (type == 0) {
      const uint32_t reg = (header & 0xFFFF) << 2;
      for (uint32_t i = 0; i < count; ++i) poke_register(reg + 4 * i, s.at(at + 1 + i));
      return 1 + count;
    }
    if (type != 3) {
      ++unknown_;
      return 1;
    }
    auto w = [&](uint32_t i) { return s.at(at + 1 + i); };
    switch ((header >> 8) & 0xFF) {
      case 0x68:   // SET_CONFIG_REG
        for (uint32_t i = 1; i < count; ++i) poke_register(0x8000 + (w(0) << 2) + 4 * (i - 1), w(i));
        break;
      case 0x3D:   // MEM_WRITE
        (void)write32((uint64_t{w(1) & 0xFF} << 32) | (w(0) & ~3u), w(2));
        break;
      case 0x47:   // EVENT_WRITE_EOP
        (void)write32((uint64_t{w(2) & 0xFF} << 32) | (w(1) & ~3u), w(3));
        if (((w(2) >> 24) & 0x3) == 2) {
          ++interrupts_;
          if (on_eop) on_eop();
        }
        break;
      case 0x32:   // INDIRECT_BUFFER
        run_ib((uint64_t{w(1) & 0xFF} << 32) | (w(0) & ~3u), w(2));
        break;
      case 0x39:   // MEM_SEMAPHORE
        semaphores_.push_back(((uint64_t{w(1) & 0xFF} << 32) | w(0)) | ((w(1) >> 29) == 7 ? 1 : 0));
        break;
      case 0x44:   // ME_INITIALIZE
        for (uint32_t i = 0; i < count; ++i) me_init_.push_back(w(i));
        break;
      case 0x10: case 0x43: case 0x46: break;   // NOP, SURFACE_SYNC, EVENT_WRITE: nothing visible here
      default: ++unknown_; break;
    }
    return 1 + count;
  }
  void poke_register(uint32_t reg, uint32_t value) {
    bar_.poke(reg, value);
    if (reg == 0xC128 && (value & 0x80000000u)) {   // CP_INT_STATUS.RB_INT_STAT: the ring interrupt
      ++interrupts_;
      if (on_eop) on_eop();
    }
  }

  RegisterModel& bar_;
  uint32_t* ring_;
  uint32_t mask_;
  uint8_t* writeback_ = nullptr;
  std::vector<Region> regions_;
  uint32_t rptr_ = 0;
  bool hung_ = false;
  uint32_t unknown_ = 0, bad_addresses_ = 0, ibs_ = 0, interrupts_ = 0;
  std::vector<uint32_t> me_init_;
  std::vector<uint64_t> semaphores_;
};

}  // namespace drivertest
