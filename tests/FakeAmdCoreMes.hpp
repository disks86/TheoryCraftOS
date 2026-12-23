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

// Host tests only: a model of one MES pipe as AmdgpuCore.md 10.9, Navi3x.md 10.2 and Navi4x.md 10.4 describe it, written from the frame
// tables of AmdgpuCore.Mes.md by hand (it does not use the generated AmdCoreMesTables.hpp, so that the test compares two readings of the
// document). When its doorbell is written it reads 64-dword frames from the ring's read pointer to the write pointer, checks each header
// (type 1, size 64), records the frame, carries out the few commands that touch registers or memory (MISC WRITE_REG / READ_REG /
// WAIT_REG_MEM, QUERY_SCHEDULER_STATUS GET_CTX_ARRAY_SIZE / CHECK_HEALTHY, RESET with hang detection), then writes the frame's completion
// value to its api_status address. A command listed in `fail_opcodes` (or a register wait that does not hold) fails: API v11 leaves the
// completion slot untouched, API v12 writes 0 in the low word and the error word in the high word.
//
// Assumptions of this model:
// - The firmware handles frames in ring order and synchronously within the doorbell write.
// - A register wait is decided at once (the model's registers do not change by themselves); a wait that does not hold fails the command.
// - The completion value is written as 64 bits (the api_completion_fence_value member is 64 bits in both APIs).
#pragma once
#include <stdint.h>
#include <set>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace amdcoretest {

class FakeAmdCoreMes {
 public:
  struct Region {
    uint64_t gpu;
    uint32_t* host;
    uint64_t words;
  };
  struct Frame {
    uint32_t opcode;
    std::vector<uint32_t> words;
    uint32_t dword(uint32_t byte) const { return words[byte / 4]; }
    uint64_t qword(uint32_t byte) const { return uint64_t{words[byte / 4]} | uint64_t{words[byte / 4 + 1]} << 32; }
  };

  FakeAmdCoreMes(drivertest::RegisterModel& registers, bool v12) : registers_(registers), v12_(v12) {}

  void map(uint64_t gpu, uint32_t* host, uint64_t words) { regions_.push_back({gpu, host, words}); }
  void attach_ring(uint64_t ring_gpu, uint32_t words, uint64_t rptr_gpu) {
    ring_gpu_ = ring_gpu;
    ring_words_ = words;
    rptr_gpu_ = rptr_gpu;
    rptr_ = 0;
  }

  // The new write pointer in dwords (monotonic).
  void doorbell(uint64_t wptr) {
    ++doorbells;
    if (hung) return;
    while (rptr_ + 64 <= wptr && error.empty()) {
      Frame f;
      for (uint32_t i = 0; i < 64; ++i) f.words.push_back(ring_word(rptr_ + i));
      rptr_ += 64;
      run(f);
    }
    if (rptr_ != wptr && error.empty()) error = "write pointer not on a frame boundary";
    if (uint32_t* p = at(rptr_gpu_)) *p = static_cast<uint32_t>(rptr_);
  }

  // Byte offset of api_status in each command frame, from the tables of AmdgpuCore.Mes.md.
  uint32_t status_offset(uint32_t opcode) const {
    switch (opcode) {
      case 0: return 0x0C8;                    // SET_HW_RESOURCES
      case 19: return v12_ ? 0x008 : 0x004;    // SET_HW_RESOURCES_1
      case 2: return v12_ ? 0x098 : 0x094;     // ADD_QUEUE
      case 3: return v12_ ? 0x018 : 0x014;     // REMOVE_QUEUE
      case 6: return v12_ ? 0x020 : 0x01C;     // SUSPEND
      case 7: return 0x010;                    // RESUME
      case 8: return v12_ ? 0x070 : 0x060;     // RESET
      case 11: return 0x008;                   // QUERY_SCHEDULER_STATUS
      case 14: return 0x008;                   // MISC
      case 15: return v12_ ? 0x018 : 0x014;    // UPDATE_ROOT_PAGE_TABLE
      case 20: return v12_ ? 0x008 : 0;        // INV_TLBS (v12 only)
      default: return 0;
    }
  }

  bool hung = false;               // ignores doorbells
  bool skip_completion = false;    // runs commands but writes no completion (not even the fence frame's)
  std::set<uint32_t> fail_opcodes;
  uint32_t error_detail = 0x05, error_category = 1;
  uint32_t process_array_size = 128, gang_array_size = 512, healthy_value = 0x1;
  uint32_t hung_queues[8] = {};
  std::string error;
  std::vector<Frame> frames;       // every frame in order, the fence frames included
  uint32_t doorbells = 0;

  // The command frames only (QUERY_SCHEDULER_STATUS frames without a sub-command address are the fence frames).
  std::vector<Frame> commands() const {
    std::vector<Frame> out;
    for (size_t i = 0; i < frames.size(); ++i)
      if (i % 2 == 0) out.push_back(frames[i]);
    return out;
  }

 private:
  uint32_t* at(uint64_t gpu) {
    for (Region& r : regions_)
      if (gpu >= r.gpu && gpu < r.gpu + 4 * r.words && (gpu & 3) == 0) return r.host + (gpu - r.gpu) / 4;
    return nullptr;
  }
  uint32_t ring_word(uint64_t index) {
    uint32_t* p = at(ring_gpu_ + 4 * (index % ring_words_));
    return p ? *p : 0;
  }
  bool write64(uint64_t gpu, uint64_t value) {
    uint32_t* lo = at(gpu);
    uint32_t* hi = at(gpu + 4);
    if (!lo || !hi) {
      error = "write to an unmapped address";
      return false;
    }
    // The driver polls these words (fences, api_status) from other threads with atomic loads, as it would read DMA writes of
    // the firmware: store them atomically too, so the model is race-free under ThreadSanitizer.
    __atomic_store_n(lo, static_cast<uint32_t>(value), __ATOMIC_RELEASE);
    __atomic_store_n(hi, static_cast<uint32_t>(value >> 32), __ATOMIC_RELEASE);
    return true;
  }
  bool write32(uint64_t gpu, uint32_t value) {
    uint32_t* p = at(gpu);
    if (!p) {
      error = "write to an unmapped address";
      return false;
    }
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
    return true;
  }
  uint32_t reg(uint32_t index) { return static_cast<uint32_t>(registers_.read(uint64_t{index} * 4, 4)); }

  void run(Frame& f) {
    const uint32_t header = f.words[0];
    f.opcode = (header >> 4) & 0xFF;
    frames.push_back(f);
    if ((header & 0xF) != 1 || ((header >> 12) & 0xFF) != 64) {
      error = "bad frame header";
      return;
    }
    const uint32_t status = status_offset(f.opcode);
    if (status == 0) {
      error = "unknown opcode " + std::to_string(f.opcode);
      return;
    }
    bool ok = fail_opcodes.count(f.opcode) == 0;
    if (ok) ok = execute(f);
    if (skip_completion) return;
    const uint64_t address = f.qword(status), value = f.qword(status + 8);
    if (ok) {
      (void)write64(address, value);
    } else if (v12_) {
      const uint32_t misc = f.opcode == 14 ? f.dword(0x004) : 0;
      const uint32_t word = 1u << 31 | (error_category & 0x7F) << 24 | (misc & 0xFF) << 16 | f.opcode << 8 | (error_detail & 0xFF);
      (void)write64(address, uint64_t{word} << 32);
    }
  }

  bool execute(const Frame& f) {
    switch (f.opcode) {
      case 14: {   // MISC
        const uint32_t op = f.dword(0x004);
        if (op == 0) {                                   // WRITE_REG
          registers_.write(uint64_t{f.dword(0x018)} * 4, 4, f.dword(0x01C));
        } else if (op == 3) {                            // READ_REG
          return write32(f.qword(v12_ ? 0x020 : 0x01C), reg(f.dword(0x018)));
        } else if (op == 4) {                            // WAIT_REG_MEM
          const uint32_t wrm = f.dword(0x018), reference = f.dword(0x01C), mask = f.dword(0x020);
          const uint32_t reg1 = f.dword(0x024), reg2 = f.dword(0x028);
          if (wrm == 1) {
            registers_.write(uint64_t{reg1} * 4, 4, reference);
            return (reg(reg2) & mask) == (reference & mask);
          }
          return (reg(reg1) & mask) == (reference & mask);
        }
        return true;
      }
      case 11: {   // QUERY_SCHEDULER_STATUS
        const uint64_t a = f.qword(0x020), b = f.qword(0x028);
        if (f.dword(0x004) == 0 && a != 0) return write32(a, process_array_size) && write32(b, gang_array_size);
        if (f.dword(0x004) == 1 && a != 0) return write32(a, healthy_value);
        return true;
      }
      case 8: {    // RESET
        const uint32_t flags = f.dword(0x004);
        if (flags & 6) {                                 // hang detection
          const uint64_t array = f.qword(v12_ ? 0x018 : 0x014);
          for (uint32_t i = 0; i < 8; ++i)
            if (!write32(array + 4 * i, hung_queues[i])) return false;
        }
        return true;
      }
      default:
        return true;
    }
  }

  drivertest::RegisterModel& registers_;
  bool v12_;
  std::vector<Region> regions_;
  uint64_t ring_gpu_ = 0, rptr_gpu_ = 0;
  uint32_t ring_words_ = 1;
  uint64_t rptr_ = 0;
};

}  // namespace amdcoretest
