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

// A Sandy Bridge GT as a register model for the IntelGen6 tests (docs/Hardware/Intel/Gen6SandyBridge.md sections 5 and 6):
//
//  - FORCEWAKE (0xA18C) and FORCEWAKE_ACK (0x130090): the acknowledge follows bit 0 of the request (Mode::Never: it never sets);
//  - GTFIFOCTL (0x120008) reports `fifo_free` free entries; GT_THREAD_STATUS (0x13805C) reads 0;
//  - the masked registers the set-up touches keep bits 15:0, and a write changes only the bits whose mask bit (31:16) is set (6.4);
//  - `stuck_low(offset, bits)` makes bits of a register read 0 whatever is written (a register that does not latch);
//  - MCH_SSKPD and the MAD_DIMM pair read what the test sets.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelGen6Gt {
 public:
  enum class Mode { Follow, Never };

  explicit FakeIntelGen6Gt(Mode mode = Mode::Follow) : regs("bar0", 0x200000), mode_(mode) {
    regs.define(kForcewake).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      const uint32_t mask = static_cast<uint32_t>(v >> 16);
      const uint32_t before = requested_;
      requested_ = mask == 0 ? static_cast<uint32_t>(v & 0xFFFF) : ((requested_ & ~mask) | (static_cast<uint32_t>(v) & mask & 0xFFFF));
      wakes_ += (requested_ & ~before) & 1u;
    });
    regs.define(kForcewakeAck).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m_);
      return mode_ == Mode::Never ? 0u : (requested_ & 1u);
    });
    regs.define(0x120008).on_read([this](uint64_t v) -> uint64_t { return (v & ~uint64_t{0x7F}) | fifo_free; });
    regs.define(0x13805C).on_read([](uint64_t) -> uint64_t { return 0; });
    for (uint32_t offset : kMasked) masked(offset);
    regs.poke(0x145D10, 12);   // MCH_SSKPD WM0 as the document expects
  }

  // Makes `offset` a masked register (bits 31:16 enable writes of bits 15:0).
  void masked(uint32_t offset) {
    {
      std::lock_guard<std::mutex> g(m_);
      shadow_[offset] = 0;
    }
    regs.define(offset).on_write([this, offset](uint64_t v) {
      uint32_t now;
      {
        std::lock_guard<std::mutex> g(m_);
        const uint32_t mask = static_cast<uint32_t>(v >> 16);
        uint32_t& s = shadow_[offset];
        s = ((s & ~mask) | (static_cast<uint32_t>(v) & mask)) & 0xFFFF;
        s &= ~stuck_[offset];
        now = s;
      }
      regs.poke(offset, now);
    });
  }
  void stuck_low(uint32_t offset, uint32_t bits) {
    std::lock_guard<std::mutex> g(m_);
    stuck_[offset] |= bits;
    if (shadow_.count(offset) == 0) {
      // Not a masked register: a plain register whose stuck bits drop out after each write.
      regs.define(offset).on_write([this, offset](uint64_t v) {
        uint32_t bitsnow;
        {
          std::lock_guard<std::mutex> g2(m_);
          bitsnow = stuck_[offset];
        }
        regs.poke(offset, v & ~uint64_t{bitsnow});
      });
    }
  }
  // The masked register's latched bits 15:0.
  uint32_t latched(uint32_t offset) {
    std::lock_guard<std::mutex> g(m_);
    return shadow_[offset];
  }
  bool awake() {
    std::lock_guard<std::mutex> g(m_);
    return (requested_ & 1u) != 0;
  }
  uint32_t wakes() {
    std::lock_guard<std::mutex> g(m_);
    return wakes_;
  }

  static constexpr uint32_t kForcewake = 0xA18C, kForcewakeAck = 0x130090;
  static constexpr uint32_t kMasked[] = {0x209C /*MI_MODE*/, 0x2520 /*GFX_MODE*/, 0x2084 /*3D_CHICKEN*/, 0x2090 /*3D_CHICKEN3*/,
                                         0x20D0 /*GT_MODE*/, 0x2120 /*CACHE_MODE_0*/, 0x20C0 /*INSTPM*/, 0x4030 /*ARB_MODE*/};

  RegisterModel regs;
  uint32_t fifo_free = 64;

 private:
  std::mutex m_;
  Mode mode_;
  uint32_t requested_ = 0;
  uint32_t wakes_ = 0;
  std::map<uint32_t, uint32_t> shadow_;
  std::map<uint32_t, uint32_t> stuck_;
};

}  // namespace drivertest
