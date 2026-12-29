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

// A model of the two copy engines of GFX6 (DMA) and GFX7 (SDMA) for the AmdSi host tests, written from
// docs/Hardware/AMD/SouthernSeaIslands.md sections 5.6, 7.10, 9.3, 10.8 and 10.9 independently of the driver's encoder:
//   - the ring registers of both engines (+0x800 for engine 1); a write of the write pointer (or the GFX7 un-halt) runs the engine;
//   - an engine runs only while its ring is enabled and, on GFX7, while not halted and after a microcode load (UCODE_ADDR = 0, the
//     words, then the version 64 as the last UCODE_DATA word);
//   - the packets of 10.8 / 10.9 decoded from their headers: NOP, WRITE, COPY (word and byte forms; GFX7 linear), CONSTANT_FILL, FENCE,
//     TRAP, SEMAPHORE, SRBM_WRITE (into the register model), INDIRECT_BUFFER (its 8-word end rule and the IB's 8-word padding checked),
//     the page-table generate packets of 9.3, POLL_REG_MEM, TIMESTAMP, COND_EXEC;
//   - memory: GART addresses through the context-0 table (VM_CONTEXT0_PAGE_TABLE_BASE_ADDR, _START_ADDR), anything below the video
//     memory size through the BAR 0 window;
//   - the read pointer reported as a byte offset at RPTR_ADDR when the write-back bit (12) is set, and in the RPTR register.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "FakeAmdSiVram.hpp"
#include "RegisterModel.hpp"

namespace amdsitest {

class FakeAmdSiDma {
 public:
  struct Packet {
    uint32_t engine;
    uint32_t opcode;   // GFX6 command (31:28), GFX7 opcode (7:0)
    std::vector<uint32_t> words;   // header included
    bool from_ib;
  };
  struct SrbmWrite {
    uint32_t engine, offset, value;
  };

  FakeAmdSiDma(drivertest::RegisterModel& bar, FakeAmdSiVram& vram, bool gfx7, uint64_t vram_bytes)
      : bar_(bar), vram_(vram), gfx7_(gfx7), vram_bytes_(vram_bytes) {
    for (uint32_t e = 0; e < 2; ++e) {
      bar_.define(reg(e, wptr_offset())).on_write([this, e](uint64_t) { run(e); });
      bar_.define(reg(e, cntl_offset())).on_write([this, e](uint64_t v) {
        if ((v & 1) == 0) return;
        std::lock_guard<std::recursive_mutex> g(mutex_);
        if (!enabled_[e]) rptr_[e] = 0;
        enabled_[e] = true;
      });
      if (gfx7_) {
        bar_.define(reg(e, 0x48)).on_write([this, e](uint64_t) { run(e); });
        bar_.define(reg(e, 0x0)).on_write([this, e](uint64_t v) {
          std::lock_guard<std::recursive_mutex> g(mutex_);
          if (v == 0) ucode_[e].clear();
        });
        bar_.define(reg(e, 0x4)).on_write([this, e](uint64_t v) {
          std::lock_guard<std::recursive_mutex> g(mutex_);
          ucode_[e].push_back(static_cast<uint32_t>(v));
        });
      }
    }
    // The soft reset of 7.10 empties the engines: their pointers go back to 0 and the rings must be enabled again.
    bar_.define(0xE60).on_write([this](uint64_t v) {
      std::lock_guard<std::recursive_mutex> g(mutex_);
      if (v & (1u << 20)) enabled_[0] = false, rptr_[0] = 0, ++resets;
      if (v & (1u << 6)) enabled_[1] = false, rptr_[1] = 0;
    });
  }

  static uint32_t reg(uint32_t engine, uint32_t offset) { return 0xD000 + 0x800 * engine + offset; }
  uint32_t cntl_offset() const { return gfx7_ ? 0x200 : 0x00; }
  uint32_t wptr_offset() const { return gfx7_ ? 0x210 : 0x0C; }

  // Memory as the engine sees it.
  uint8_t* system(uint64_t gpu) {
    const uint64_t table = bar_.peek(0x153C) << 12;
    const uint64_t start = bar_.peek(0x155C) << 12;
    if (gpu < start) return nullptr;
    const uint64_t entry = vram_.peek64(table + ((gpu - start) >> 12) * 8);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (gpu & 0xFFF));
  }
  bool read8(uint64_t a, uint8_t* out) {
    if (a < vram_bytes_) {
      const uint64_t v = vram_.read(a - vram_.mc_start(), 1);
      *out = static_cast<uint8_t>(v);
      return true;
    }
    uint8_t* p = system(a);
    if (!p) return ++faults, false;
    *out = *p;
    return true;
  }
  void write8(uint64_t a, uint8_t v) {
    if (a < vram_bytes_) return vram_.write(a - vram_.mc_start(), 1, v);
    uint8_t* p = system(a);
    if (!p) { ++faults; return; }
    *p = v;
  }
  bool read32(uint64_t a, uint32_t* out) {
    if (a < vram_bytes_) {
      *out = static_cast<uint32_t>(vram_.read(a - vram_.mc_start(), 4));
      return true;
    }
    uint8_t* p = system(a);
    if (!p) return ++faults, false;
    memcpy(out, p, 4);
    return true;
  }
  void write32(uint64_t a, uint32_t v) {
    if ((a & 3) != 0) ++misaligned;
    if (a < vram_bytes_) return vram_.write(a - vram_.mc_start(), 4, v);
    uint8_t* p = system(a);
    if (!p) { ++faults; return; }
    memcpy(p, &v, 4);
  }

  // A TRAP packet raises the engine's interrupt (5.6): `on_trap` runs for each one after the engine's lock is released, so that it may post
  // an IH entry and raise the line (the board model does).
  std::function<void(uint32_t engine)> on_trap;

  void run(uint32_t e) {
    int before = 0, after = 0;
    {
      std::lock_guard<std::recursive_mutex> g(mutex_);
      before = traps[e];
      run_locked(e);
      after = traps[e];
    }
    if (on_trap) {
      for (int i = before; i < after; ++i) on_trap(e);
    }
  }

 private:
  void run_locked(uint32_t e) {
    if (stalled || !enabled_[e] || (bar_.peek(reg(e, cntl_offset())) & 1) == 0) return;
    if (gfx7_) {
      if (bar_.peek(reg(e, 0x48)) & 1) return;                          // halted
      if (ucode_[e].size() < 2 || ucode_[e].back() != 64) return;       // no microcode
    }
    const uint32_t cntl = static_cast<uint32_t>(bar_.peek(reg(e, cntl_offset())));
    const uint32_t words = 1u << ((cntl >> 1) & 0x1F);   // log2(bytes / 4)
    uint64_t base = bar_.peek(reg(e, gfx7_ ? 0x204 : 0x04)) << 8;
    if (gfx7_) base |= bar_.peek(reg(e, 0x208)) << 40;
    const uint32_t wptr = (static_cast<uint32_t>(bar_.peek(reg(e, wptr_offset()))) & 0x3FFFC) >> 2 & (words - 1);
    std::vector<uint32_t> stream;
    const uint32_t first = rptr_[e];
    for (uint32_t at = rptr_[e]; at != wptr; at = (at + 1) & (words - 1)) {
      uint32_t w = 0;
      if (!read32(base + 4ull * at, &w)) break;
      stream.push_back(w);
    }
    execute(e, stream, false, first);
    rptr_[e] = wptr;
    bar_.poke(reg(e, gfx7_ ? 0x20C : 0x08), wptr << 2);
    if (cntl & (1u << 12)) {
      const uint64_t report = bar_.peek(reg(e, gfx7_ ? 0x224 : 0x20)) | (bar_.peek(reg(e, gfx7_ ? 0x220 : 0x1C)) << 32);
      write32(report, wptr << 2);
    }
  }

 public:
  // Packets from `s`; `position` is the ring (or IB) word index of s[0], for the INDIRECT_BUFFER end rule.
  void execute(uint32_t e, const std::vector<uint32_t>& s, bool from_ib, uint32_t position) {
    size_t k = 0;
    while (k < s.size()) {
      const uint32_t h = s[k];
      const size_t n = gfx7_ ? length7(s, k) : length6(s, k);
      if (n == 0 || k + n > s.size()) { ++bad_packets; return; }
      std::vector<uint32_t> p(s.begin() + k, s.begin() + k + n);
      const uint32_t at = position + static_cast<uint32_t>(k);
      k += n;
      const uint32_t op = gfx7_ ? (h & 0xFF) : (h >> 28);
      const bool nop = gfx7_ ? op == 0 : op == 0xF;
      if (nop) { ++nops; continue; }
      packets.push_back({e, op, p, from_ib});
      if (gfx7_) do7(e, p, from_ib, at); else do6(e, p, from_ib, at);
    }
  }

  size_t length6(const std::vector<uint32_t>& s, size_t k) const {
    const uint32_t h = s[k];
    switch (h >> 28) {
      case 0xF: return 1;
      case 0x2: return (h & (1u << 26)) && (h & (1u << 21)) ? 9 : 3 + (h & 0xFFFFF);
      case 0x3: return 5;
      case 0x4: return 3;
      case 0x5: return 3;
      case 0x6: return 4;
      case 0x7: return 1;
      case 0x9: return 3;
      case 0xD: return 4;
      default: return 0;
    }
  }
  size_t length7(const std::vector<uint32_t>& s, size_t k) const {
    const uint32_t h = s[k];
    switch (h & 0xFF) {
      case 0: return 1;
      case 1: return ((h >> 8) & 0xFF) == 0 ? 7 : 0;
      case 2: return k + 3 < s.size() ? 4 + (s[k + 3] & 0x3FFFFF) : 4;
      case 4: return 4;
      case 5: return 4;
      case 6: return 1;
      case 7: return 3;
      case 8: return 6;
      case 9: return 4;
      case 11: return 5;
      case 12: return 10;
      case 13: return 3;
      case 14: return 3;
      default: return 0;
    }
  }

  void run_ib(uint32_t e, uint64_t address, uint32_t length) {
    if (length % 8 != 0) ++unpadded_ibs;
    std::vector<uint32_t> ib;
    for (uint32_t i = 0; i < length; ++i) {
      uint32_t w = 0;
      if (!read32(address + 4ull * i, &w)) return;
      ib.push_back(w);
    }
    execute(e, ib, true, 0);
  }

  void copy(uint64_t dst, uint64_t src, uint64_t bytes) {
    for (uint64_t i = 0; i < bytes; ++i) {
      uint8_t b = 0;
      if (!read8(src + i, &b)) return;
      write8(dst + i, b);
    }
  }
  void generate(uint64_t dst, uint32_t count, uint64_t flags, uint64_t value, uint64_t increment) {
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t entry = (value + i * increment) | flags;
      write32(dst + 8ull * i, static_cast<uint32_t>(entry));
      write32(dst + 8ull * i + 4, static_cast<uint32_t>(entry >> 32));
    }
  }
  void srbm(uint32_t e, uint32_t offset, uint32_t value) {
    srbm_writes.push_back({e, offset, value});
    bar_.poke(offset, value);
  }

  void do6(uint32_t e, const std::vector<uint32_t>& p, bool from_ib, uint32_t at) {
    const uint32_t h = p[0];
    switch (h >> 28) {
      case 0x2: {
        const uint64_t dst = p[1] | (uint64_t{p[2] & 0xFF} << 32);
        if ((h & (1u << 26)) && (h & (1u << 21))) {
          generate(p[1] | (uint64_t{p[2] & 0xFF} << 32), (h & 0xFFFFF) / 2, p[3] | (uint64_t{p[4]} << 32), p[5] | (uint64_t{p[6]} << 32),
                   p[7] | (uint64_t{p[8]} << 32));
          return;
        }
        if (drop_writes) return;
        for (size_t i = 3; i < p.size(); ++i) write32(dst + 4 * (i - 3), p[i]);
        return;
      }
      case 0x3: {
        const bool bytes = (h & (1u << 26)) != 0;
        const uint64_t count = h & 0xFFFFF;
        copy(p[1] | (uint64_t{p[3] & 0xFF} << 32), p[2] | (uint64_t{p[4] & 0xFF} << 32), bytes ? count : count * 4);
        return;
      }
      case 0x4: {
        if (from_ib) { ++nested_ibs; return; }
        if (((at + 3) & 7) != 0) ++misplaced_ibs;
        ++ibs;
        last_ib_vmid = (h >> 20) & 0xF;
        run_ib(e, p[1] | (uint64_t{p[2] & 0xFF} << 32), p[2] >> 12);
        return;
      }
      case 0x5: semaphores.push_back({e, (h >> 22) & 1, p[1]}); return;
      case 0x6:
        if (!drop_fence) write32(p[1] | (uint64_t{p[2] & 0xFF} << 32), p[3]);
        return;
      case 0x7: ++traps[e]; return;
      case 0x9:
        if (((p[1] >> 16) & 0xF) != 0xF) ++bad_packets;
        srbm(e, (p[1] & 0xFFFF) << 2, p[2]);
        return;
      case 0xD: {
        const uint64_t dst = p[1] | (uint64_t{(p[3] >> 16) & 0xFF} << 32);
        for (uint32_t i = 0; i < (h & 0xFFFFF); ++i) write32(dst + 4ull * i, p[2]);
        return;
      }
      default: ++bad_packets; return;
    }
  }

  void do7(uint32_t e, const std::vector<uint32_t>& p, bool from_ib, uint32_t at) {
    const uint32_t h = p[0];
    const auto addr = [&](size_t i) { return p[i] | (uint64_t{p[i + 1]} << 32); };
    switch (h & 0xFF) {
      case 1: copy(addr(5), addr(3), p[1] & 0x3FFFFF); return;
      case 2:
        if (drop_writes) return;
        for (size_t i = 4; i < p.size(); ++i) write32(addr(1) + 4 * (i - 4), p[i]);
        return;
      case 4:
        if (from_ib) { ++nested_ibs; return; }
        if (((at + 4) & 7) != 0) ++misplaced_ibs;
        ++ibs;
        last_ib_vmid = (h >> 16) & 0xF;
        run_ib(e, addr(1), p[3] & 0xFFFFF);
        return;
      case 5:
        if (!drop_fence) write32(addr(1), p[3]);
        return;
      case 6: ++traps[e]; return;
      case 7: semaphores.push_back({e, (h >> 30) & 1, p[1]}); return;
      case 8: polls.push_back(p); return;
      case 11: {
        if ((h >> 30) != 2) ++bad_packets;   // the unit uses dword fills
        for (uint32_t i = 0; i < (p[4] & 0x3FFFFF) / 4; ++i) write32(addr(1) + 4ull * i, p[3]);
        return;
      }
      case 12: generate(addr(1), p[9] & 0x7FFFF, addr(3), addr(5), addr(7)); return;
      case 14:
        if ((h >> 28) != 0xF) ++bad_packets;
        srbm(e, (p[1] & 0xFFFF) << 2, p[2]);
        return;
      default: return;   // TIMESTAMP, COND_EXEC: recorded in `packets` only
    }
  }

  std::vector<uint32_t> ucode(uint32_t e) {
    std::lock_guard<std::recursive_mutex> g(mutex_);
    return ucode_[e];
  }

  struct Semaphore {
    uint32_t engine, signal, address;
  };

  bool stalled = false, drop_writes = false, drop_fence = false;
  int faults = 0, bad_packets = 0, misplaced_ibs = 0, unpadded_ibs = 0, nested_ibs = 0, ibs = 0, nops = 0, misaligned = 0, resets = 0;
  int traps[2] = {};
  uint32_t last_ib_vmid = 0;
  std::vector<Packet> packets;
  std::vector<SrbmWrite> srbm_writes;
  std::vector<Semaphore> semaphores;
  std::vector<std::vector<uint32_t>> polls;

 private:
  drivertest::RegisterModel& bar_;
  FakeAmdSiVram& vram_;
  bool gfx7_;
  uint64_t vram_bytes_;
  std::recursive_mutex mutex_;
  bool enabled_[2] = {};
  uint32_t rptr_[2] = {};
  std::vector<uint32_t> ucode_[2];
};

}  // namespace amdsitest
