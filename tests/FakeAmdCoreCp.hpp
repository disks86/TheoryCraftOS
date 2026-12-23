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

// Host tests only: a model of an amdgpu command processor (PM4) and SDMA engine as AmdgpuCore.md 10 describes them, written independently
// of the unit's encoders. It owns a GPU address map (regions of host memory at GPU addresses), executes a ring from its read pointer to
// the write pointer when the doorbell (or the write-pointer register) is written, and writes the read pointer back to the ring's write-back
// slot. PM4: NOP and padding, SET_UCONFIG_REG, WRITE_DATA (register and memory), COPY_DATA (register to memory), RELEASE_MEM, WAIT_REG_MEM
// (memory and registers, including write-then-wait), INDIRECT_BUFFER (runs the IB), INVALIDATE_TLBS and the KIQ packets (recorded).
// SDMA: NOP, WRITE linear, FENCE, TRAP, INDIRECT, POLL_REGMEM, SRBM_WRITE. Every packet seen is recorded by name; anything it does not
// understand stops the engine and is recorded as an error. `hung` makes it ignore doorbells.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace amdcoretest {

class FakeAmdCoreCp {
 public:
  enum class Engine { kPm4, kSdma };
  struct Region {
    uint64_t gpu;
    uint32_t* host;
    uint64_t words;
  };

  explicit FakeAmdCoreCp(drivertest::RegisterModel& registers) : registers_(registers) {}

  void map(uint64_t gpu, uint32_t* host, uint64_t words) { regions_.push_back({gpu, host, words}); }
  uint32_t* at(uint64_t gpu) {
    for (Region& r : regions_)
      if (gpu >= r.gpu && gpu < r.gpu + 4 * r.words && (gpu & 3) == 0) return r.host + (gpu - r.gpu) / 4;
    return nullptr;
  }

  // The ring the engine reads: GPU address and size in words, the write-back address of the read pointer, and the pointer unit.
  void attach_ring(Engine engine, uint64_t ring_gpu, uint32_t words, uint64_t rptr_gpu) {
    engine_ = engine;
    ring_gpu_ = ring_gpu;
    ring_words_ = words;
    rptr_gpu_ = rptr_gpu;
    rptr_ = 0;
  }
  // Called with the new write pointer (words for PM4, bytes for SDMA, monotonic).
  void doorbell(uint64_t value) {
    if (hung) return;
    const uint64_t wptr = engine_ == Engine::kSdma ? value >> 2 : value;
    while (rptr_ < wptr && error.empty()) {
      const uint32_t used = engine_ == Engine::kPm4 ? pm4_ring_packet() : sdma_ring_packet();
      if (used == 0) break;
      rptr_ += used;
    }
    if (uint32_t* p = at(rptr_gpu_)) *p = static_cast<uint32_t>(engine_ == Engine::kSdma ? rptr_ << 2 : rptr_);
  }

  bool hung = false;
  bool ignore_fences = false;          // execute everything but never write fences
  std::string error;
  std::vector<std::string> seen;       // packet names in order
  std::vector<std::vector<uint32_t>> bodies;   // the words after each packet's header
  std::map<uint32_t, uint32_t> waits_failed;   // WAIT_REG_MEM on memory that would not pass: address low -> value found

 private:
  uint32_t ring_word(uint64_t index) {
    uint32_t* p = at(ring_gpu_ + 4 * (index & (ring_words_ - 1)));
    return p ? *p : 0;
  }
  void write_mem(uint64_t gpu, uint32_t value) {
    if (uint32_t* p = at(gpu)) {
      *p = value;
    } else {
      error = "write to unmapped GPU address";
    }
  }
  uint32_t read_mem(uint64_t gpu) {
    uint32_t* p = at(gpu);
    return p ? *p : 0xFFFFFFFFu;
  }
  uint32_t read_reg(uint32_t reg) { return static_cast<uint32_t>(registers_.read(uint64_t{reg} * 4, 4)); }
  void write_reg(uint32_t reg, uint32_t value) { registers_.write(uint64_t{reg} * 4, 4, value); }

  // --- PM4.
  uint32_t pm4_ring_packet() {
    std::vector<uint32_t> words;
    const uint32_t header = ring_word(rptr_);
    if (header == 0xFFFF1000u) return 1;   // padding NOP
    if ((header >> 30) != 3) {
      error = "not a type-3 header";
      return 0;
    }
    const uint32_t count = (header >> 16) & 0x3FFF;
    for (uint32_t i = 0; i <= count; ++i) words.push_back(ring_word(rptr_ + 1 + i));
    pm4_execute(static_cast<uint8_t>(header >> 8), words);
    return count + 2;
  }
  void pm4_run_ib(uint64_t address, uint32_t size) {
    uint32_t i = 0;
    while (i < size && error.empty()) {
      const uint32_t header = read_mem(address + 4 * i);
      if (header == 0xFFFF1000u) {
        ++i;
        continue;
      }
      if ((header >> 30) != 3) {
        error = "IB: not a type-3 header";
        return;
      }
      const uint32_t count = (header >> 16) & 0x3FFF;
      std::vector<uint32_t> words;
      for (uint32_t k = 0; k <= count; ++k) words.push_back(read_mem(address + 4 * (i + 1 + k)));
      pm4_execute(static_cast<uint8_t>(header >> 8), words);
      i += count + 2;
    }
  }
  static uint64_t addr(uint32_t lo, uint32_t hi) { return uint64_t{lo} | uint64_t{hi} << 32; }
  void pm4_execute(uint8_t opcode, const std::vector<uint32_t>& w) {
    bodies.push_back(w);
    switch (opcode) {
      case 0x10: seen.push_back("NOP"); return;
      case 0x79:
        seen.push_back("SET_UCONFIG_REG");
        for (size_t i = 1; i < w.size(); ++i) write_reg(0xC000 + w[0] + static_cast<uint32_t>(i - 1), w[i]);
        return;
      case 0x37: {
        seen.push_back("WRITE_DATA");
        const uint32_t dst = (w[0] >> 8) & 0xF;
        if (dst == 0) {
          write_reg(w[1], w[3]);
        } else if (dst == 5) {
          for (size_t i = 3; i < w.size(); ++i) write_mem(addr(w[1], w[2]) + 4 * (i - 3), w[i]);
        } else {
          error = "WRITE_DATA destination";
        }
        return;
      }
      case 0x40:
        seen.push_back("COPY_DATA");
        if ((w[0] & 0xF) != 0 || ((w[0] >> 8) & 0xF) != 5) error = "COPY_DATA selection";
        write_mem(addr(w[3], w[4]), read_reg(w[1]));
        return;
      case 0x49:
        seen.push_back("RELEASE_MEM");
        if (ignore_fences) return;
        if ((w[1] >> 29) == 2) {
          write_mem(addr(w[2], w[3]), w[4]);
          write_mem(addr(w[2], w[3]) + 4, w[5]);
        } else {
          write_mem(addr(w[2], w[3]), w[4]);
        }
        return;
      case 0x3C: {
        seen.push_back("WAIT_REG_MEM");
        const bool memory = (w[0] >> 4) & 1;
        const uint32_t op = (w[0] >> 6) & 3;
        if (op == 1) {
          write_reg(w[1], w[3]);
          const uint32_t got = read_reg(w[2]);
          if ((got & w[4]) != (w[3] & w[4])) waits_failed[w[2]] = got;
        } else if (memory) {
          const uint32_t got = read_mem(addr(w[1], w[2]));
          if ((got & w[4]) != w[3]) waits_failed[w[1]] = got;
        } else {
          const uint32_t got = read_reg(w[1]);
          if ((got & w[4]) != w[3]) waits_failed[w[1]] = got;
        }
        return;
      }
      case 0x3F: {
        seen.push_back("INDIRECT_BUFFER");
        pm4_run_ib(addr(w[0], w[1]) & ~uint64_t{3}, w[2] & 0xFFFFF);
        return;
      }
      case 0x98: seen.push_back("INVALIDATE_TLBS"); return;
      case 0xA0: seen.push_back("SET_RESOURCES"); return;
      case 0xA2: seen.push_back("MAP_QUEUES"); return;
      case 0xA3: seen.push_back("UNMAP_QUEUES"); return;
      case 0xA4:
        seen.push_back("QUERY_STATUS");
        write_mem(addr(w[2], w[3]), w[4]);
        write_mem(addr(w[2], w[3]) + 4, w[5]);
        return;
      case 0x42: seen.push_back("PFP_SYNC_ME"); return;
      case 0x28: seen.push_back("CONTEXT_CONTROL"); return;
      case 0x90: seen.push_back("FRAME_CONTROL"); return;
      case 0x22: seen.push_back("COND_EXEC"); return;
      case 0x8B: seen.push_back("SWITCH_BUFFER"); return;
      default: error = "unknown PM4 opcode " + std::to_string(opcode); return;
    }
  }

  // --- SDMA.
  uint32_t sdma_word(uint64_t index, bool ring, uint64_t base) { return ring ? ring_word(index) : read_mem(base + 4 * index); }
  uint32_t sdma_packet(uint64_t at, bool ring, uint64_t base) {
    const uint32_t h = sdma_word(at, ring, base);
    const uint32_t op = h & 0xFF;
    auto word = [&](uint32_t i) { return sdma_word(at + i, ring, base); };
    switch (op) {
      case 0:
        seen.push_back("SDMA_NOP");
        return 1 + ((h >> 16) & 0x3FFF);
      case 2: {
        seen.push_back("SDMA_WRITE");
        const uint32_t count = (word(3) & 0xFFFFF) + 1;   // SDMA 4 and later: count - 1
        for (uint32_t i = 0; i < count; ++i) write_mem(addr(word(1), word(2)) + 4 * i, word(4 + i));
        return 4 + count;
      }
      case 4: {
        seen.push_back("SDMA_INDIRECT");
        const uint64_t ib = addr(word(1), word(2));
        const uint32_t size = word(3) & 0xFFFFF;
        uint32_t i = 0;
        while (i < size && error.empty()) {
          const uint32_t n = sdma_packet(i, false, ib);
          if (n == 0) return 0;
          i += n;
        }
        return 6;
      }
      case 5:
        seen.push_back("SDMA_FENCE");
        if (!ignore_fences) write_mem(addr(word(1), word(2)), word(3));
        return 4;
      case 6: seen.push_back("SDMA_TRAP"); return 2;
      case 8: seen.push_back("SDMA_POLL_REGMEM"); return ((h >> 8) & 0xFF) == 4 ? 4 : 6;
      case 14:
        seen.push_back("SDMA_SRBM_WRITE");
        write_reg(word(1) & 0x3FFFF, word(2));
        return 3;
      default: error = "unknown SDMA opcode " + std::to_string(op); return 0;
    }
  }
  uint32_t sdma_ring_packet() { return sdma_packet(rptr_, true, 0); }

  drivertest::RegisterModel& registers_;
  std::vector<Region> regions_;
  Engine engine_ = Engine::kPm4;
  uint64_t ring_gpu_ = 0, rptr_gpu_ = 0;
  uint32_t ring_words_ = 1;
  uint64_t rptr_ = 0;
};

}  // namespace amdcoretest
