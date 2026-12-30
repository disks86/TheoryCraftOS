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

// Host tests only: a model of a Gen9 command streamer that executes what a submitted context's ring holds, for FakeIntelSklBoard's
// executor hook. Written from docs/Hardware/Intel/Gen9Skylake.md 7.3, 10.1, 10.2 and 10.5 and the MI/PIPE_CONTROL encodings of the
// Commands companion, not from the driver.
//
// Assumptions:
//  1. The descriptor's bits 31:12 are the image's GGTT address; the register state is the image's second page. RING_HEAD, RING_TAIL and
//     RING_START are found as the dword after their register offsets (engine base + 0x34, + 0x30, + 0x38) in the first 0x40 dwords of
//     the register state; the ring is 16 KiB (the only size the tests use) and contiguous behind its GGTT address.
//  2. From HEAD to TAIL (wrapping): MI commands (bits 31:29 = 0) with opcode < 0x10 are one dword; MI_LOAD_REGISTER_IMM (0x22) is
//     (bits 7:0) + 2 dwords; other MI commands (bits 5:0) + 2. PIPE_CONTROL (type 3, 0x7A00xxxx) is (bits 7:0) + 2.
//     MI_STORE_DWORD_IMM (0x20) stores dword 3 at the address of dwords 1-2 (GGTT). MI_FLUSH_DW (0x26) and PIPE_CONTROL with post-sync
//     op 1 (bits 15:14) store their immediate at the address (bit 21 store-data-index: an offset in the per-process status page; else
//     GGTT). MI_BATCH_BUFFER_START (0x31) runs the batch, whose PPGTT addresses equal the GGTT addresses (the driver's kernel address
//     space maps client buffers so): inside it only MI_STORE_DWORD_IMM is executed, MI_BATCH_BUFFER_END (0x05000000) ends it; other
//     commands are skipped by their length (MI as above, 2D and 3D bits 7:0 + 2; PIPELINE_SELECT (0x6904) and 3DSTATE_VF_STATISTICS
//     (0x780B) are one dword). A test's batch model (`set_batch_hook`) sees each batch first, with the engine's base.
//  3. Afterwards HEAD = TAIL is saved into the image (the context save).
#pragma once
#include <stdint.h>
#include <functional>
#include <mutex>
#include <vector>
#include "FakeIntelSklBoard.hpp"

namespace drivertest {

class FakeIntelSklRing {
 public:
  static constexpr uint32_t kRingBytes = 16 * 1024;

  struct Record {
    uint32_t base = 0;
    uint64_t descriptor = 0;
    uint32_t head = 0, tail = 0;
    std::vector<uint32_t> commands;   // the header dword of each command executed in the ring
    std::vector<uint64_t> batches;
  };

  explicit FakeIntelSklRing(FakeIntelSklBoard& board) : board_(board) {
    board_.set_executor([this](uint32_t base, uint64_t descriptor) { execute(base, descriptor); });
  }
  ~FakeIntelSklRing() { board_.set_executor(nullptr); }

  // Called (under the model's lock) with the engine base and the GGTT address of every batch before its stores run.
  using BatchHook = std::function<void(uint32_t base, uint64_t batch)>;
  void set_batch_hook(BatchHook hook) {
    std::lock_guard<std::mutex> g(m_);
    hook_ = std::move(hook);
  }

  std::vector<Record> records() const {
    std::lock_guard<std::mutex> g(m_);
    return records_;
  }
  uint32_t errors() const {
    std::lock_guard<std::mutex> g(m_);
    return errors_;
  }
  // The first thing the model could not execute (empty: nothing).
  const char* first_error() const {
    std::lock_guard<std::mutex> g(m_);
    return first_error_;
  }

 private:
  uint32_t* at(uint64_t ggtt, uint64_t bytes = 4) { return reinterpret_cast<uint32_t*>(board_.gtt_pointer(ggtt, bytes)); }
  void fail(const char* why) {
    if (errors_++ == 0) first_error_ = why;
  }
  void store(uint64_t ggtt, uint32_t value) {
    uint32_t* p = at(ggtt);
    if (!p) {
      fail("store to an unmapped address");
      return;
    }
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
  }

  void run_batch(uint64_t address) {
    for (uint32_t i = 0; i < (1u << 20); ++i) {
      uint32_t* h = at(address);
      if (!h) {
        fail("batch address unmapped");
        return;
      }
      const uint32_t header = *h;
      if (header == 0x05000000u) return;
      const uint32_t op = (header >> 23) & 0x3F;
      const uint32_t type = header >> 29;
      // MI: as in the ring; 2D (type 2) and 3D/media (type 3): bits 7:0 + 2.
      const uint32_t opcode = header >> 16;
      const bool one_dword = type == 3 && (opcode == 0x6904u || opcode == 0x780Bu);
      const uint32_t length = type == 0 ? (op < 0x10 ? 1 : op == 0x22 ? (header & 0xFF) + 2 : (header & 0x3F) + 2)
                                        : one_dword ? 1 : (header & 0xFF) + 2;
      if (type == 0 && op == 0x20) {
        uint32_t* d = at(address, 16);
        if (d) store(d[1] | (uint64_t{d[2]} << 32), d[3]);
      }
      address += uint64_t{length} * 4;
    }
    fail("no MI_BATCH_BUFFER_END");   // no MI_BATCH_BUFFER_END
  }

  void execute(uint32_t base, uint64_t descriptor) {
    std::lock_guard<std::mutex> g(m_);
    Record r;
    r.base = base;
    r.descriptor = descriptor;
    const uint64_t image = descriptor & 0xFFFFF000u;
    uint32_t* state = at(image + 4096, 0x40 * 4);
    if (!state) {
      fail("register state unmapped");
      records_.push_back(r);
      return;
    }
    int head_i = -1, tail_i = -1, start_i = -1;
    for (int i = 0; i + 1 < 0x40; ++i) {
      if (state[i] == base + 0x34 && head_i < 0) head_i = i + 1;
      if (state[i] == base + 0x30 && tail_i < 0) tail_i = i + 1;
      if (state[i] == base + 0x38 && start_i < 0) start_i = i + 1;
    }
    if (head_i < 0 || tail_i < 0 || start_i < 0) {
      fail("ring registers not found");
      records_.push_back(r);
      return;
    }
    const uint64_t ring_ggtt = state[start_i] & 0xFFFFF000u;
    uint32_t* ring = at(ring_ggtt, kRingBytes);
    uint32_t pos = state[head_i] & (kRingBytes - 4);
    const uint32_t tail = state[tail_i] & (kRingBytes - 8);
    r.head = pos;
    r.tail = tail;
    if (!ring) {
      fail("ring unmapped");
      records_.push_back(r);
      return;
    }
    auto dword = [&](uint32_t k) { return ring[((pos / 4) + k) % (kRingBytes / 4)]; };
    for (uint32_t guard = 0; pos != tail && guard < kRingBytes / 4; ++guard) {
      const uint32_t header = dword(0);
      const uint32_t type = header >> 29;
      uint32_t length = 1;
      if (type == 0) {
        const uint32_t op = (header >> 23) & 0x3F;
        length = op < 0x10 ? 1 : op == 0x22 ? (header & 0xFF) + 2 : (header & 0x3F) + 2;
        if (op == 0x20) store(dword(1) | (uint64_t{dword(2)} << 32), dword(3));
        if (op == 0x26 && ((header >> 14) & 3) == 1) {
          const uint64_t address = dword(1) | (uint64_t{dword(2)} << 32);
          store((header & (1u << 21)) ? image + (address & 0xFFC) : address, dword(3));
        }
        if (op == 0x31) {
          const uint64_t batch = dword(1) | (uint64_t{dword(2) & 0xFFFF} << 32);
          r.batches.push_back(batch);
          if (hook_) hook_(base, batch);
          run_batch(batch);
        }
      } else if (type == 3) {
        length = (header & 0xFF) + 2;
        const uint32_t flags = dword(1);
        if (((flags >> 14) & 3) == 1) {
          const uint64_t address = (dword(2) & ~3u) | (uint64_t{dword(3)} << 32);
          store((flags & (1u << 21)) ? image + (address & 0xFFC) : address, dword(4));
        }
      } else {
        fail("unknown command type in a ring");   // nothing else belongs in a ring
      }
      r.commands.push_back(header);
      pos = (pos + length * 4) % kRingBytes;
    }
    if (pos != tail) fail("command past TAIL");   // a command ran past TAIL
    state[head_i] = tail;
    records_.push_back(r);
  }

  FakeIntelSklBoard& board_;
  mutable std::mutex m_;
  std::vector<Record> records_;
  uint32_t errors_ = 0;
  const char* first_error_ = "";
  BatchHook hook_;
};

}  // namespace drivertest
