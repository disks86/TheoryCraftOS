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

// The three Sandy Bridge interrupt banks (Gen6SandyBridge.md 14.1) on top of tests/FakeIntelGen6Gt.hpp, written from the document:
//
//  - each bank has ISR (read-only status), IMR (1 = the source does not set IIR), IIR (write 1 to clear) and IER (plain storage);
//  - raise(bank, bits): the sources go active; an unmasked bit sets IIR, and if it is already set it is queued behind it (one deep): the
//    write that clears it lets the queued one latch at once (the reason 14.3 clears IIR twice);
//  - `stuck(bank, bits)`: IIR bits that never clear;
//  - line(): the CPU interrupt, (IIR & IER) of any bank while DEIER bit 31 is set;
//  - the engines' RING_IMR registers are plain storage (RegisterModel's default).
#pragma once
#include <stdint.h>
#include <mutex>
#include "FakeIntelGen6Gt.hpp"

namespace drivertest {

class FakeIntelGen6Irq {
 public:
  static constexpr uint32_t kDe = 0x44000, kGt = 0x44010, kPm = 0x44020;
  static constexpr uint32_t kImr = 4, kIir = 8, kIer = 0xC;

  explicit FakeIntelGen6Irq(FakeIntelGen6Gt& gt) : gt_(gt) {
    for (uint32_t bank : {kDe, kGt, kPm}) attach(bank);
  }

  void raise(uint32_t bank, uint32_t bits) {
    std::lock_guard<std::mutex> g(m_);
    const uint32_t imr = static_cast<uint32_t>(gt_.regs.peek(bank + kImr));
    const uint32_t iir = static_cast<uint32_t>(gt_.regs.peek(bank + kIir));
    const uint32_t latch = bits & ~imr;
    queued_[slot(bank)] |= latch & iir;
    gt_.regs.poke(bank + kIir, iir | latch);
    gt_.regs.poke(bank, gt_.regs.peek(bank) | bits);
  }
  void stuck(uint32_t bank, uint32_t bits) {
    std::lock_guard<std::mutex> g(m_);
    stuck_[slot(bank)] |= bits;
    gt_.regs.poke(bank + kIir, gt_.regs.peek(bank + kIir) | bits);
  }
  uint32_t queued(uint32_t bank) {
    std::lock_guard<std::mutex> g(m_);
    return queued_[slot(bank)];
  }
  uint32_t iir(uint32_t bank) { return static_cast<uint32_t>(gt_.regs.peek(bank + kIir)); }
  uint32_t imr(uint32_t bank) { return static_cast<uint32_t>(gt_.regs.peek(bank + kImr)); }
  uint32_t ier(uint32_t bank) { return static_cast<uint32_t>(gt_.regs.peek(bank + kIer)); }
  bool line() {
    if ((ier(kDe) & (1u << 31)) == 0) return false;
    for (uint32_t bank : {kDe, kGt, kPm}) {
      if ((iir(bank) & ier(bank)) != 0) return true;
    }
    return false;
  }

 private:
  static uint32_t slot(uint32_t bank) { return (bank - kDe) / 0x10; }
  void attach(uint32_t bank) {
    gt_.regs.define(bank).read_only();
    gt_.regs.define(bank + kIir).write_one_to_clear(0xFFFFFFFFu).on_write([this, bank](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      const uint32_t s = slot(bank);
      const uint32_t cleared = static_cast<uint32_t>(v);
      const uint32_t back = (queued_[s] & cleared) | stuck_[s];
      queued_[s] &= ~cleared;
      if (back) gt_.regs.poke(bank + kIir, gt_.regs.peek(bank + kIir) | back);
    });
  }

  FakeIntelGen6Gt& gt_;
  std::mutex m_;
  uint32_t queued_[3] = {};
  uint32_t stuck_[3] = {};
};

}  // namespace drivertest
