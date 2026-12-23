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

// A model of the R300-R500 command processor, written from docs/Hardware/AMD/R300.md 10.1-10.6 (not from the driver): a write of
// CP_RB_WPTR runs the ring from the read pointer to the new write pointer. Type-0 packets write registers of the register model (one
// register or consecutive ones), a type-0 write of two words at CP_IB_BASE runs an indirect buffer, type-2 words are skipped and type-3
// packets are recorded. Scratch registers whose SCRATCH_UMSK bit is set are copied to the write-back page at SCRATCH_ADDR, and the read
// pointer goes to the write-back page at CP_RB_RPTR_ADDR << 2 unless RB_NO_UPDATE is set. GPU addresses are turned into CPU memory by
// the test's translate function; an address it does not know is a fault (counted, the CP stops).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdR300Cp {
 public:
  struct Packet3 {
    uint32_t opcode;
    std::vector<uint32_t> body;
  };
  // Returns the CPU address of `bytes` at a GPU address, or nullptr.
  using Translate = std::function<uint8_t*(uint64_t gpu, uint64_t bytes)>;

  FakeAmdR300Cp(RegisterModel& model, Translate translate) : model_(model), translate_(std::move(translate)) {
    model_.define(0x0714).on_write([this](uint64_t value) { run_to(static_cast<uint32_t>(value)); });
    model_.define(0x0710);
    // 10.2: with RB_RPTR_WR_ENA (CP_RB_CNTL bit 31) a write of CP_RB_RPTR_WR sets the read pointer (the ring restarts there).
    model_.define(0x071C).on_write([this](uint64_t value) {
      if ((model_.peek(0x0704) & (1u << 31)) != 0) {
        rptr_ = static_cast<uint32_t>(value) & (ring_words() - 1);
        model_.poke(0x0710, rptr_);
      }
    });
  }

  void set_hung(bool hung) { hung_ = hung; }   // a hung CP fetches nothing
  // Sees each register write the CP makes before it is stored; returning true means the hook did what the write does (a register with
  // side effects: GEN_INT_STATUS's software-interrupt fire bit), and the plain store is skipped.
  void on_register_write(std::function<bool(uint32_t reg, uint32_t value)> hook) { hook_ = std::move(hook); }
  uint32_t rptr() const { return rptr_; }
  uint32_t faults() const { return faults_; }
  uint32_t executed_ibs() const { return ibs_; }
  const std::vector<Packet3>& packets3() const { return type3_; }
  // Register writes the CP made, in order.
  const std::vector<std::pair<uint32_t, uint32_t>>& cp_writes() const { return writes_; }

 private:
  uint32_t ring_words() const {
    const uint32_t bufsz = static_cast<uint32_t>(model_.peek(0x0704)) & 0x3F;
    return 2u << bufsz;
  }

  void reg_write(uint32_t reg, uint32_t value) {
    writes_.push_back({reg, value});
    if (hook_ && hook_(reg, value)) return;
    model_.poke(reg, value);
    if (reg >= 0x15E0 && reg < 0x15E0 + 8 * 4) {
      const uint32_t index = (reg - 0x15E0) / 4;
      if ((model_.peek(0x0770) >> index) & 1u) {
        uint8_t* slot = translate_(model_.peek(0x0774) + 4 * index, 4);
        if (!slot) { ++faults_; return; }
        store(slot, value);
      }
    }
  }

  // Runs `count` words starting at `fetch(i)`; returns false on a fault.
  // The chip writes a write-back slot while the driver may read it: one aligned 32-bit store, as the bus does (the slots are 4-byte
  // aligned in the write-back page).
  static void store(uint8_t* slot, uint32_t value) {
    if ((reinterpret_cast<uintptr_t>(slot) & 3u) == 0) {
      __atomic_store_n(reinterpret_cast<uint32_t*>(slot), value, __ATOMIC_RELEASE);
    } else {
      memcpy(slot, &value, 4);
    }
  }

  bool run(const std::function<bool(uint32_t, uint32_t*)>& fetch, uint32_t count, bool in_ib) {
    uint32_t i = 0;
    while (i < count) {
      uint32_t header = 0;
      if (!fetch(i++, &header)) return false;
      const uint32_t type = header >> 30;
      if (type == 2) continue;
      const uint32_t n = ((header >> 16) & 0x3FFF) + 1;
      if (i + n > count) { ++faults_; return false; }   // a packet past the end of what was submitted
      std::vector<uint32_t> body(n);
      for (uint32_t k = 0; k < n; ++k) if (!fetch(i++, &body[k])) return false;
      if (type == 0) {
        const uint32_t reg = (header & 0x1FFF) << 2;
        const bool one = (header & (1u << 15)) != 0;
        if (reg == 0x0738 && n == 2 && !in_ib) {
          if (!run_ib(body[0], body[1])) return false;
          continue;
        }
        for (uint32_t k = 0; k < n; ++k) reg_write(one ? reg : reg + 4 * k, body[k]);
      } else if (type == 3) {
        type3_.push_back({(header >> 8) & 0xFF, body});
      } else {
        ++faults_;
        return false;
      }
    }
    return true;
  }

  bool run_ib(uint32_t gpu, uint32_t dwords) {
    uint8_t* base = translate_(gpu, uint64_t{dwords} * 4);
    if (!base) { ++faults_; return false; }
    ++ibs_;
    return run([&](uint32_t i, uint32_t* word) { memcpy(word, base + 4 * i, 4); return true; }, dwords, true);
  }

  void run_to(uint32_t wptr) {
    if (hung_) return;
    const uint32_t size = ring_words();
    uint8_t* ring = translate_(model_.peek(0x0700), uint64_t{size} * 4);
    if (!ring) { ++faults_; return; }
    const uint32_t count = (wptr - rptr_) & (size - 1);
    const uint32_t start = rptr_;
    const bool ok = run([&](uint32_t i, uint32_t* word) { memcpy(word, ring + 4 * ((start + i) & (size - 1)), 4); return true; }, count, false);
    if (!ok) return;
    rptr_ = wptr & (size - 1);
    model_.poke(0x0710, rptr_);
    if ((model_.peek(0x0704) & (1u << 27)) == 0) {
      uint8_t* slot = translate_(model_.peek(0x070C) << 2, 4);
      if (!slot) { ++faults_; return; }
      store(slot, rptr_);
    }
  }

  RegisterModel& model_;
  Translate translate_;
  uint32_t rptr_ = 0;
  uint32_t faults_ = 0;
  uint32_t ibs_ = 0;
  bool hung_ = false;
  std::function<bool(uint32_t, uint32_t)> hook_;
  std::vector<Packet3> type3_;
  std::vector<std::pair<uint32_t, uint32_t>> writes_;
};

}  // namespace drivertest
