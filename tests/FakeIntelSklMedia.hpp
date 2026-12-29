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

// Host tests only: a model of a Gen9 video command streamer for FakeIntelSklBoard's executor hook, written from
// docs/Hardware/Intel/Gen9Skylake.md 7.3, 10.5 and 13, the MI and MFX encodings of the Commands companion and the Media companion 2 and 5,
// not from the driver. It is FakeIntelSklRing's ring walk with a fuller batch walk:
//
//  1. The ring as in FakeIntelSklRing (assumptions 1 to 3 there): HEAD, TAIL and RING_START found in the image's register state, the
//     16 KiB ring walked from HEAD to TAIL, MI_STORE_DWORD_IMM, MI_FLUSH_DW and PIPE_CONTROL post-sync stores, MI_BATCH_BUFFER_START
//     running a batch at its PPGTT address (= the GGTT address), HEAD = TAIL saved afterwards.
//  2. In a batch: MI commands (bits 31:29 = 0) with opcode < 0x10 are one dword, MI_LOAD_REGISTER_IMM (0x22) (bits 7:0) + 2, others
//     (bits 5:0) + 2. MI_STORE_DWORD_IMM (0x20) stores dword 3 at dwords 1-2; MI_STORE_REGISTER_MEM (0x24) stores `registers[dword 1]`
//     (0 when unset) at dwords 2-3; MI_FLUSH_DW (0x26) is recorded (header kept) and stores its immediate with post-sync op 1.
//     MFX/MFD/HCP commands (bits 31:27 = 0x0E: type 3, pipeline 2) are (bits 11:0) + 2 dwords and go to `media` with the engine's base
//     and the command's dwords; MFX_WAIT (0x68000000, bit 8 the sync flag) is one dword. Anything else of type 2 or 3 is (bits 7:0) + 2
//     and counted as unknown on a video engine (the render engine's golden batch is walked, not checked or recorded). MI_BATCH_BUFFER_END (0x05000000) ends the batch; then `batch_end` is called with the base.
//  3. The callbacks run with the model's lock held (they must not submit).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "FakeIntelSklBoard.hpp"

namespace drivertest {

class FakeIntelSklMedia {
 public:
  static constexpr uint32_t kRingBytes = 16 * 1024;

  struct Batch {
    uint32_t base = 0;
    uint64_t address = 0;
    std::vector<uint32_t> headers;   // every command of the batch, in order
  };

  explicit FakeIntelSklMedia(FakeIntelSklBoard& board) : board_(board) {
    board_.set_executor([this](uint32_t base, uint64_t descriptor) { execute(base, descriptor); });
  }
  ~FakeIntelSklMedia() { board_.set_executor(nullptr); }

  std::function<void(uint32_t base, const uint32_t* dwords, uint32_t count)> media;
  std::function<void(uint32_t base)> batch_end;
  std::map<uint32_t, uint32_t> registers;
  uint32_t unknown_header = 0;   // the first command the batch walk did not know   // what MI_STORE_REGISTER_MEM reads (set before a run, or by `media`)

  // The CPU's view of `bytes` at a GGTT address (null when not mapped), for the callbacks.
  uint8_t* gtt(uint64_t address, uint64_t bytes) { return board_.gtt_pointer(address, bytes); }

  std::vector<Batch> batches() const {
    std::lock_guard<std::mutex> g(m_);
    return batches_;
  }
  uint32_t errors() const {
    std::lock_guard<std::mutex> g(m_);
    return errors_;
  }
  const char* first_error() const {
    std::lock_guard<std::mutex> g(m_);
    return first_error_;
  }
  void fail(const char* why) {
    if (errors_++ == 0) first_error_ = why;
  }

 private:
  uint32_t* at(uint64_t ggtt, uint64_t bytes = 4) { return reinterpret_cast<uint32_t*>(board_.gtt_pointer(ggtt, bytes)); }
  void store(uint64_t ggtt, uint32_t value) {
    uint32_t* p = at(ggtt);
    if (!p) {
      fail("store to an unmapped address");
      return;
    }
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
  }

  static uint32_t mi_length(uint32_t header) {
    const uint32_t op = (header >> 23) & 0x3F;
    return op < 0x10 ? 1 : op == 0x22 ? (header & 0xFF) + 2 : (header & 0x3F) + 2;
  }

  void run_batch(uint32_t base, uint64_t address) {
    const bool video = base == 0x12000 || base == 0x1C000;   // VCS0, VCS1 (the others' batches are walked, not recorded)
    Batch batch;
    batch.base = base;
    batch.address = address;
    for (uint32_t i = 0; i < 1u << 16; ++i) {
      uint32_t* h = at(address);
      if (!h) {
        fail("batch address unmapped");
        break;
      }
      const uint32_t header = *h;
      batch.headers.push_back(header);
      if (header == 0x05000000u) {
        if (!video) return;
        if (batch_end) batch_end(base);
        batches_.push_back(batch);
        return;
      }
      const uint32_t type = header >> 29;
      uint32_t length = 1;
      if (type == 0) {
        length = mi_length(header);
        const uint32_t op = (header >> 23) & 0x3F;
        uint32_t* d = at(address, uint64_t{length} * 4);
        if (!d) {
          fail("command past the mapped batch");
          break;
        }
        if (op == 0x20) store(d[1] | (uint64_t{d[2]} << 32), d[3]);
        if (op == 0x24) {
          if (length != 4) fail("MI_STORE_REGISTER_MEM of a wrong length");
          if (header & (1u << 22)) fail("MI_STORE_REGISTER_MEM through the GGTT in a user batch");
          const auto found = registers.find(d[1] & 0x7FFFFCu);
          store((d[2] & ~3u) | (uint64_t{d[3]} << 32), found == registers.end() ? 0 : found->second);
        }
        if (op == 0x26 && ((header >> 14) & 3) == 1) store((d[1] & ~7u) | (uint64_t{d[2] & 0xFFFF} << 32), d[3]);
      } else if (type == 3 && (header >> 27) == 0xEu) {
        length = (header & 0xFFF) + 2;
        uint32_t* d = at(address, uint64_t{length} * 4);
        if (!d) {
          fail("media command past the mapped batch");
          break;
        }
        if (media) media(base, d, length);
      } else if ((header & 0xFFFF0000u) == 0x68000000u) {
        length = 1;   // MFX_WAIT
      } else {
        length = (header & 0xFF) + 2;
        if (video) {
          if (errors_ == 0) unknown_header = header;
          fail("unknown command in a video batch");
        }
      }
      address += uint64_t{length} * 4;
    }
    fail("no MI_BATCH_BUFFER_END");
    batches_.push_back(batch);
  }

  void execute(uint32_t base, uint64_t descriptor) {
    std::lock_guard<std::mutex> g(m_);
    const uint64_t image = descriptor & 0xFFFFF000u;
    uint32_t* state = at(image + 4096, 0x40 * 4);
    if (!state) {
      fail("register state unmapped");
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
      return;
    }
    uint32_t* ring = at(state[start_i] & 0xFFFFF000u, kRingBytes);
    if (!ring) {
      fail("ring unmapped");
      return;
    }
    uint32_t pos = state[head_i] & (kRingBytes - 4);
    const uint32_t tail = state[tail_i] & (kRingBytes - 8);
    auto dword = [&](uint32_t k) { return ring[((pos / 4) + k) % (kRingBytes / 4)]; };
    for (uint32_t guard = 0; pos != tail && guard < kRingBytes / 4; ++guard) {
      const uint32_t header = dword(0);
      const uint32_t type = header >> 29;
      uint32_t length = 1;
      if (type == 0) {
        const uint32_t op = (header >> 23) & 0x3F;
        length = mi_length(header);
        if (op == 0x20) store(dword(1) | (uint64_t{dword(2)} << 32), dword(3));
        if (op == 0x26 && ((header >> 14) & 3) == 1) {
          const uint64_t address = dword(1) | (uint64_t{dword(2)} << 32);
          store((header & (1u << 21)) ? image + (address & 0xFFC) : address, dword(3));
        }
        if (op == 0x31) run_batch(base, dword(1) | (uint64_t{dword(2) & 0xFFFF} << 32));
      } else if (type == 3) {
        length = (header & 0xFF) + 2;
        const uint32_t flags = dword(1);
        if (((flags >> 14) & 3) == 1) {
          const uint64_t address = (dword(2) & ~3u) | (uint64_t{dword(3)} << 32);
          store((flags & (1u << 21)) ? image + (address & 0xFFC) : address, dword(4));
        }
      } else {
        fail("unknown command type in a ring");
      }
      pos = (pos + length * 4) % kRingBytes;
    }
    if (pos != tail) fail("command past TAIL");
    state[head_i] = tail;
  }

  FakeIntelSklBoard& board_;
  mutable std::mutex m_;
  std::vector<Batch> batches_;
  uint32_t errors_ = 0;
  const char* first_error_ = "";
};

}  // namespace drivertest
