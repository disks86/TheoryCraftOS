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

// Models of the command engines of an Evergreen / Northern Islands GPU for the submission tests, written from
// docs/Hardware/AMD/EvergreenNorthernIslands.md 10.1, 10.2, 10.5, 10.6 and 10.8 and R600R700.md 10.1, 10.4 and 10.6, not from the
// driver code: they read the ring registers the driver programmed, fetch the packets from the ring memory when the write pointer is
// written, execute them against a GPU address map, and move the read pointer (register and write-back mirror).
//
// Assumptions of these models:
// - Memory is a list of mapped host ranges at GPU addresses; an access outside them is counted (bad_addresses) and ignored.
// - The CP model runs ring 0 only (CP_RB_BASE, CP_RB_CNTL, CP_RB_WPTR / CP_RB_RPTR, the RPTR_ADDR write-back unless RB_NO_UPDATE), and
//   executes: type-2 NOPs, type-0 register writes (recorded and poked into the register model), SET_CONFIG_REG (poked), MEM_WRITE,
//   EVENT_WRITE_EOP with DATA_SEL 1 (a 32-bit store; INT_SEL 2 counts an interrupt), INDIRECT_BUFFER (one level, executed from memory);
//   every other type-3 packet is skipped by its count and counted by opcode.
// - The DMA model runs both engines (0xD000 and 0xD800): WRITE (and the PTE_PDE generator form), linear COPY, CONSTANT_FILL,
//   INDIRECT_BUFFER (32-byte aligned, length from bit 12), SEMAPHORE (recorded), FENCE, TRAP (counted, `on_trap` called), SRBM_WRITE
//   (recorded), SRBM_READ / poll (recorded), NOP. Any other command is counted as unknown and ends the run.
// - `stalled` makes an engine fetch nothing (a hung engine): the write pointer moves, the read pointer does not.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdEvergreenMemory {
 public:
  void map(uint64_t gpu, void* host, uint64_t bytes) { ranges_.push_back({gpu, static_cast<uint8_t*>(host), bytes}); }
  // Called for an address no mapped range holds (a board's GART translation); null: not mapped.
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> fallback;
  // An aligned dword is accessed as one atomic access, as a device's 32-bit DMA write is seen by the CPU (the driver reads write-back
  // and fence slots with atomic loads while the engine models write them from another thread); an unaligned one byte by byte.
  bool read32(uint64_t address, uint32_t* value) {
    uint8_t* p = find(address, 4);
    if (!p) return false;
    if (uint32_t* word = aligned_word(p)) {
      *value = from_le(__atomic_load_n(word, __ATOMIC_ACQUIRE));
      return true;
    }
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{p[i]} << (8 * i);
    *value = v;
    return true;
  }
  bool write32(uint64_t address, uint32_t value) {
    uint8_t* p = find(address, 4);
    if (!p) return false;
    if (uint32_t* word = aligned_word(p)) {
      __atomic_store_n(word, from_le(value), __ATOMIC_RELEASE);
      return true;
    }
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
    return true;
  }

 private:
  struct Range {
    uint64_t gpu;
    uint8_t* host;
    uint64_t bytes;
  };
  // The dword at p when it is 4-byte aligned (the mapped ranges are host buffers of uint32_t or bytes; a 4-aligned address in them
  // holds a whole uint32_t object for the duration of the access), else null.
  static uint32_t* aligned_word(uint8_t* p) {
    return (reinterpret_cast<uintptr_t>(p) & 3) == 0 ? reinterpret_cast<uint32_t*>(p) : nullptr;
  }
  // Memory is little-endian; swaps on a big-endian host (the operation is its own inverse).
  static uint32_t from_le(uint32_t v) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(v);
#else
    return v;
#endif
  }
  uint8_t* find(uint64_t address, uint64_t bytes) {
    for (const Range& r : ranges_) {
      if (address >= r.gpu && address - r.gpu <= r.bytes - bytes) return r.host + (address - r.gpu);
    }
    return fallback ? fallback(address, bytes) : nullptr;
  }
  std::vector<Range> ranges_;
};

struct FakeRegisterWrite {
  uint32_t reg;
  uint32_t value;
  bool operator==(const FakeRegisterWrite& o) const { return reg == o.reg && value == o.value; }
};

class FakeAmdEvergreenCp {
 public:
  FakeAmdEvergreenCp(RegisterModel& mmio, FakeAmdEvergreenMemory& memory) : mmio_(mmio), memory_(memory) {
    mmio_.define(0xC114).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
  }
  bool stalled = false;
  uint32_t interrupts() const { return interrupts_; }
  uint32_t ibs() const { return ibs_; }
  uint32_t bad_addresses() const { return bad_addresses_; }
  uint32_t skipped(uint32_t opcode) const { return skipped_[opcode & 0xFF]; }
  const std::vector<FakeRegisterWrite>& type0_writes() const { return type0_; }
  std::function<void()> on_interrupt;

 private:
  void run(uint32_t wptr) {
    if (stalled) return;
    const uint32_t cntl = static_cast<uint32_t>(mmio_.peek(0xC104));
    const uint32_t words = 2u << (cntl & 0x3F);   // RB_BUFSZ = log2(bytes / 8)
    const uint64_t base = mmio_.peek(0xC100) << 8;
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(0x8700));
    if (rptr == (wptr & (words - 1))) return;   // nothing to fetch (the ring set-up writes the pointer before the write-back address)
    auto fetch = [&](uint32_t index) {
      uint32_t v = 0;
      if (!memory_.read32(base + uint64_t{index & (words - 1)} * 4, &v)) ++bad_addresses_;
      return v;
    };
    while (rptr != (wptr & (words - 1))) {
      const uint32_t used = execute([&](uint32_t i) { return fetch(rptr + i); }, false);
      rptr = (rptr + used) & (words - 1);
    }
    mmio_.poke(0x8700, rptr);
    if ((cntl & (1u << 27)) == 0) {
      const uint64_t wb = (mmio_.peek(0xC110) << 32) | mmio_.peek(0xC10C);
      if (!memory_.write32(wb, rptr)) ++bad_addresses_;
    }
  }
  // Executes one packet; returns its length in words.
  using Fetch = std::function<uint32_t(uint32_t)>;
  uint32_t execute(const Fetch& fetch, bool in_ib) {
    const uint32_t h = fetch(0);
    const uint32_t type = h >> 30;
    if (type == 2) return 1;
    const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
    if (type == 0) {
      const uint32_t reg = (h & 0xFFFF) << 2;
      for (uint32_t i = 0; i < n; ++i) {
        type0_.push_back({reg + 4 * i, fetch(1 + i)});
        mmio_.poke(reg + 4 * i, fetch(1 + i));
      }
      return 1 + n;
    }
    if (type != 3) return 1;
    const uint32_t op = (h >> 8) & 0xFF;
    switch (op) {
      case 0x68:   // SET_CONFIG_REG
        for (uint32_t i = 1; i < n; ++i) mmio_.poke(0x8000 + fetch(1) * 4 + 4 * (i - 1), fetch(1 + i));
        break;
      case 0x3D: {   // MEM_WRITE
        const uint64_t a = (fetch(1) & ~3u) | (uint64_t{fetch(2) & 0xFF} << 32);
        if (!memory_.write32(a, fetch(3))) ++bad_addresses_;
        break;
      }
      case 0x47: {   // EVENT_WRITE_EOP
        const uint32_t hi = fetch(3);
        const uint64_t a = (fetch(2) & ~3u) | (uint64_t{hi & 0xFF} << 32);
        if (((hi >> 29) & 7) == 1 && !memory_.write32(a, fetch(4))) ++bad_addresses_;
        if (((hi >> 24) & 3) == 2) {
          ++interrupts_;
          if (on_interrupt) on_interrupt();
        }
        break;
      }
      case 0x32: {   // INDIRECT_BUFFER
        if (in_ib) break;
        ++ibs_;
        const uint64_t a = (fetch(1) & ~3u) | (uint64_t{fetch(2) & 0xFF} << 32);
        const uint32_t len = fetch(3) & 0xFFFFF;
        uint32_t i = 0;
        while (i < len) {
          i += execute([&](uint32_t k) {
            uint32_t v = 0;
            if (!memory_.read32(a + uint64_t{i + k} * 4, &v)) ++bad_addresses_;
            return v;
          }, true);
        }
        break;
      }
      default:
        ++skipped_[op];
        break;
    }
    return 1 + n;
  }

  RegisterModel& mmio_;
  FakeAmdEvergreenMemory& memory_;
  uint32_t interrupts_ = 0, ibs_ = 0, bad_addresses_ = 0;
  uint32_t skipped_[256] = {};
  std::vector<FakeRegisterWrite> type0_;
};

class FakeAmdEvergreenDma {
 public:
  FakeAmdEvergreenDma(RegisterModel& mmio, FakeAmdEvergreenMemory& memory, uint32_t engine)
      : mmio_(mmio), memory_(memory), base_(0xD000 + 0x800 * engine) {
    mmio_.define(base_ + 0x0C).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
    mmio_.define(base_ + 0x34).reset_value(1);   // DMA_STATUS_REG: idle
  }
  bool stalled = false;
  uint32_t traps() const { return traps_; }
  uint32_t ibs() const { return ibs_; }
  uint32_t unknown() const { return unknown_; }
  uint32_t bad_addresses() const { return bad_addresses_; }
  const std::vector<FakeRegisterWrite>& srbm_writes() const { return srbm_writes_; }
  const std::vector<FakeRegisterWrite>& srbm_reads() const { return srbm_reads_; }
  const std::vector<uint64_t>& semaphores() const { return semaphores_; }   // address | 1 for a signal
  std::function<void()> on_trap;

 private:
  void run(uint32_t wptr_bytes) {
    const uint32_t cntl = static_cast<uint32_t>(mmio_.peek(base_));
    if (stalled || (cntl & 1) == 0) return;
    const uint32_t words = 1u << ((cntl >> 1) & 0x1F);
    const uint64_t base = mmio_.peek(base_ + 0x04) << 8;
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(base_ + 0x08) & 0x3FFFC) >> 2;
    const uint32_t wptr = (wptr_bytes & 0x3FFFC) >> 2;
    if (rptr == (wptr & (words - 1))) return;
    while (rptr != (wptr & (words - 1))) {
      const uint32_t used = execute([&](uint32_t i) {
        uint32_t v = 0;
        if (!memory_.read32(base + uint64_t{(rptr + i) & (words - 1)} * 4, &v)) ++bad_addresses_;
        return v;
      }, false);
      if (used == 0) break;
      rptr = (rptr + used) & (words - 1);
    }
    mmio_.poke(base_ + 0x08, rptr << 2);
    if (cntl & (1u << 12)) {
      const uint64_t wb = (mmio_.peek(base_ + 0x1C) << 32) | mmio_.peek(base_ + 0x20);
      if (!memory_.write32(wb, rptr << 2)) ++bad_addresses_;
    }
  }
  void store(uint64_t a, uint32_t v) {
    if (!memory_.write32(a, v)) ++bad_addresses_;
  }
  uint32_t load(uint64_t a) {
    uint32_t v = 0;
    if (!memory_.read32(a, &v)) ++bad_addresses_;
    return v;
  }
  using Fetch = std::function<uint32_t(uint32_t)>;
  uint32_t execute(const Fetch& fetch, bool in_ib) {
    const uint32_t h = fetch(0);
    const uint32_t cmd = h >> 28, n = h & 0xFFFFF;
    switch (cmd) {
      case 0x2: {
        const uint64_t a = fetch(1) | (uint64_t{fetch(2) & 0xFF} << 32);
        if (h & (1u << 26)) {   // PTE_PDE generator: dst lo, dst hi, mask, 0, value lo, value hi, incr, 0
          const uint64_t mask = fetch(3);
          uint64_t value = fetch(5) | (uint64_t{fetch(6)} << 32);
          const uint64_t incr = fetch(7);
          for (uint32_t i = 0; i < n / 2; ++i) {
            const uint64_t entry = value | mask;
            store(a + 8ull * i, static_cast<uint32_t>(entry));
            store(a + 8ull * i + 4, static_cast<uint32_t>(entry >> 32));
            value += incr;
          }
          return 9;
        }
        for (uint32_t i = 0; i < n; ++i) store((a & ~3ull) + 4ull * i, fetch(3 + i));
        return 3 + n;
      }
      case 0x3: {
        const uint64_t dst = (fetch(1) & ~3u) | (uint64_t{fetch(3) & 0xFF} << 32);
        const uint64_t src = (fetch(2) & ~3u) | (uint64_t{fetch(4) & 0xFF} << 32);
        for (uint32_t i = 0; i < n; ++i) store(dst + 4ull * i, load(src + 4ull * i));
        return 5;
      }
      case 0xD: {
        const uint64_t dst = (fetch(1) & ~3u) | (uint64_t{(fetch(3) >> 16) & 0xFF} << 32);
        for (uint32_t i = 0; i < n; ++i) store(dst + 4ull * i, fetch(2));
        return 4;
      }
      case 0x4: {
        if (in_ib) return 3;
        ++ibs_;
        const uint64_t a = (fetch(1) & ~0x1Fu) | (uint64_t{fetch(2) & 0xFF} << 32);
        const uint32_t len = fetch(2) >> 12;
        uint32_t i = 0;
        while (i < len) {
          const uint32_t used = execute([&](uint32_t k) { return load(a + uint64_t{i + k} * 4); }, true);
          if (used == 0) break;
          i += used;
        }
        return 3;
      }
      case 0x5:
        semaphores_.push_back(((fetch(1) & ~3u) | (uint64_t{fetch(2) & 0xFF} << 32)) | ((h >> 22) & 1));
        return 3;
      case 0x6:
        store((fetch(1) & ~3u) | (uint64_t{fetch(2) & 0xFF} << 32), fetch(3));
        return 4;
      case 0x7:
        ++traps_;
        if (on_trap) on_trap();
        return 1;
      case 0x9:
        if (h & (1u << 27)) {
          srbm_reads_.push_back({(fetch(1) & 0xFFFF) << 2, fetch(3)});
          return 4;
        }
        srbm_writes_.push_back({(fetch(1) & 0xFFFF) << 2, fetch(2)});
        return 3;
      case 0xF:
        return 1;
      default:
        ++unknown_;
        return 0;
    }
  }

  RegisterModel& mmio_;
  FakeAmdEvergreenMemory& memory_;
  uint32_t base_;
  uint32_t traps_ = 0, ibs_ = 0, unknown_ = 0, bad_addresses_ = 0;
  std::vector<FakeRegisterWrite> srbm_writes_, srbm_reads_;
  std::vector<uint64_t> semaphores_;
};

}  // namespace drivertest
