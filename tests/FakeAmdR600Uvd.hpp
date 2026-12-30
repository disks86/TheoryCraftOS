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

// A made-up UVD block of an R600/R700 for the host tests, written from docs/Hardware/AMD/R600R700.md 13.1 and RadeonKmsCore.md 13.1
// (not from hardware):
// - The VCPU reports running (UVD_STATUS bit 1) once UVD_SOFT_RESET is written 0 with the VCPU clock on (UVD_VCPU_CNTL bit 9) and the
//   block out of the system reset (SRBM_SOFT_RESET bit 18 clear); `boot_after` reset pulses of the VCPU are needed first (0: at once,
//   a large number: never).
// - The ring: base from UVD_RBC_RB_BASE with bits 39:32 from the last UVD_LMI_EXT40_ADDR of index 7, 4 KiB. A UVD_RBC_RB_WPTR write
//   runs the words from the read pointer: type-0 writes (count + 1 values) and type-2 fillers. The read pointer is published in
//   UVD_RBC_RB_RPTR. A hung block runs nothing.
// - On the ring, UVD_GPCOM_VCPU_CMD = 0 writes a fence (1.0: DATA1 to the address DATA0; 2.2: UVD_CONTEXT_ID to DATA0 | DATA1 << 32)
//   and CMD = 2 raises the trap (on_trap). UVD_RBC_IB_SIZE runs the IB at UVD_RBC_IB_BASE; in an IB, CMD = code << 1 names a buffer
//   by DATA0 | DATA1 << 32, and code 0 (the message) is read and acted on: create (type 0) takes the handle, destroy (type 2) frees it.
// - A made-up "decode": UVD_ENGINE_CNTL = 1 in an IB after a decode message (type 1) of a known handle writes a picture into the
//   buffer of command 2 (the target) at the message's dt_luma_top_offset / dt_chroma_top_offset with its dt_pitch: luma(x, y) =
//   (31 n + x + 2 y) & 0xFF, chroma pairs (17 n + x, 13 n + y) & 0xFF at chroma pair (x, y), n the message's feedback number, over the
//   message's width_in_samples x height_in_samples (H.264; VC-1 Advanced) or 16 x that in macroblocks (VC-1 Simple and Main). The
//   decode message is kept whole; the feedback buffer's first word is checked to be 2048. Nothing of the bitstream is decoded.
#pragma once
#include <stdint.h>
#include <functional>
#include <set>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdR600Uvd {
 public:
  static constexpr uint32_t kSrbmSoftReset = 0x0E60, kSoftReset = 0xF680, kVcpuCntl = 0xF660, kStatus = 0xF6BC, kRbBase = 0xF68C,
                            kRbRptr = 0xF690, kRbWptr = 0xF694, kRbCntl = 0xF6A4, kExt40 = 0xF498, kContextId = 0xF6F4, kCmd = 0xEF0C,
                            kData0 = 0xEF10, kData1 = 0xEF14, kIbBase = 0xF684, kIbSize = 0xF688, kEngineCntl = 0xEF18, kNoOp = 0xEFFC;
  static constexpr uint32_t kRingWords = 1024;

  struct Message {
    uint32_t size, type, handle, width, height;
  };
  struct Decode {
    std::vector<uint8_t> message;     // the whole decode message (3556 bytes)
    uint64_t dpb = 0, bitstream = 0, target = 0, feedback = 0;   // the buffers of the IB
    uint32_t feedback_word = 0;       // the first word of the feedback buffer
    std::vector<uint8_t> bits;        // the first bsd_size bytes of the bitstream buffer
    uint32_t word(uint32_t offset) const {
      return offset + 4 <= message.size() ? uint32_t{message[offset]} | uint32_t{message[offset + 1]} << 8 |
                                                uint32_t{message[offset + 2]} << 16 | uint32_t{message[offset + 3]} << 24
                                          : 0;
    }
  };
  static uint8_t luma(uint32_t n, uint32_t x, uint32_t y) { return static_cast<uint8_t>(31 * n + x + 2 * y); }
  static uint8_t cb(uint32_t n, uint32_t x) { return static_cast<uint8_t>(17 * n + x); }
  static uint8_t cr(uint32_t n, uint32_t y) { return static_cast<uint8_t>(13 * n + y); }

  FakeAmdR600Uvd(RegisterModel& bar, bool uvd22) : bar_(bar), uvd22_(uvd22) {
    bar_.poke(kSrbmSoftReset, 1u << 18);   // UVD held in the system reset at power-on
    bar_.define(kSoftReset).on_write([this](uint64_t v) {
      if ((v & (1u << 3)) != 0 && (last_soft_reset_ & (1u << 3)) == 0 && running_seen_ == false) ++pulses_;
      last_soft_reset_ = static_cast<uint32_t>(v);
      update_status();
    });
    bar_.define(kVcpuCntl).on_write([this](uint64_t) { update_status(); });
    bar_.define(kSrbmSoftReset).on_write([this](uint64_t) { update_status(); });
    bar_.define(kExt40).on_write([this](uint64_t v) {
      if (((v >> 16) & 0xF) == 7) ring_high_ = v & 0xFF;
    });
    bar_.define(kRbWptr).on_write([this](uint64_t v) { run(static_cast<uint32_t>(v)); });
    bar_.define(kRbRptr).on_write([this](uint64_t v) { rptr_ = static_cast<uint32_t>(v) & (kRingWords - 1); });
  }

  std::function<uint8_t*(uint64_t address, uint64_t bytes)> resolve;   // the board's translation of a GPU address
  std::function<void()> on_trap;
  uint32_t boot_after = 0;     // VCPU reset pulses needed before the VCPU runs
  bool hung = false;           // the ring executes nothing
  bool drop_context_writes = false;   // the ring ignores UVD_CONTEXT_ID (a failing ring test)
  bool ignore_messages = false;       // messages complete without a fence (a failing IB test)

  uint32_t traps() const { return traps_; }
  uint32_t fences() const { return fences_; }
  uint32_t ibs() const { return ibs_; }
  uint32_t bad_addresses() const { return bad_; }
  uint32_t unknown() const { return unknown_; }
  uint32_t pulses() const { return pulses_; }
  const std::vector<Message>& messages() const { return messages_; }
  const std::set<uint32_t>& handles() const { return handles_; }
  const std::vector<uint32_t>& ib_commands() const { return commands_; }
  const std::vector<Decode>& decodes() const { return decodes_; }
  uint32_t engine_starts() const { return starts_; }
  uint32_t refused_decodes() const { return refused_; }
  bool hang_on_decode = false;   // the next decode never finishes: the ring stops (no fence) until revive()
  void revive() {
    hung = false;
    stopped_ = false;
    hang_on_decode = false;
  }

 private:
  void update_status() {
    const bool clock = (bar_.peek(kVcpuCntl) & (1u << 9)) != 0;
    const bool released = (bar_.peek(kSrbmSoftReset) & (1u << 18)) == 0;
    const bool runs = clock && released && last_soft_reset_ == 0 && pulses_ >= boot_after;
    if (runs) running_seen_ = true;
    if (!clock) running_seen_ = false;
    bar_.poke(kStatus, runs ? 2u : 0u);
  }

  bool read32(uint64_t address, uint32_t* value) {
    const uint8_t* p = resolve ? resolve(address, 4) : nullptr;
    if (!p) {
      ++bad_;
      return false;
    }
    *value = uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
    return true;
  }
  void write32(uint64_t address, uint32_t value) {
    uint8_t* p = resolve ? resolve(address, 4) : nullptr;
    if (!p) {
      ++bad_;
      return;
    }
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
  }

  uint64_t ring_address() const { return (bar_.peek(kRbBase) & 0xFFFFFFFFu) | ring_high_ << 32; }

  void run(uint32_t wptr) {
    if (hung || bar_.peek(kRbBase) == 0) return;   // (start step 12 writes the pointer before the base: nothing to fetch yet)
    wptr &= kRingWords - 1;
    uint32_t* ring = reinterpret_cast<uint32_t*>(resolve ? resolve(ring_address(), kRingWords * 4) : nullptr);
    if (!ring) {
      ++bad_;
      return;
    }
    while (rptr_ != wptr && !stopped_) {
      const uint32_t header = ring[rptr_];
      rptr_ = (rptr_ + 1) & (kRingWords - 1);
      const uint32_t type = header >> 30;
      if (type == 2) continue;
      if (type != 0) {
        ++unknown_;
        continue;
      }
      const uint32_t reg = (header & 0xFFFF) << 2;
      const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t value = ring[rptr_];
        rptr_ = (rptr_ + 1) & (kRingWords - 1);
        write_register(reg, value, false);
      }
    }
    bar_.poke(kRbRptr, rptr_);
  }

  void write_register(uint32_t reg, uint32_t value, bool in_ib) {
    if (reg == kContextId && drop_context_writes) return;
    if (reg == kEngineCntl && in_ib && value == 1) {
      bar_.poke(reg, value);
      ++starts_;
      decode();
      return;
    }
    if (reg == kNoOp || reg == kEngineCntl) {
      bar_.poke(reg, value);
      return;
    }
    if (reg != kContextId && reg != kData0 && reg != kData1 && reg != kCmd && reg != kIbBase && reg != kIbSize &&
        !(reg >= 0xEF00 && reg < 0xF700)) {
      ++unknown_;
      return;
    }
    bar_.poke(reg, value);
    if (reg == kIbSize) {
      run_ib((bar_.peek(kIbBase) & 0xFFFFFFFFu) | ring_high_ << 32, value);
      return;
    }
    if (reg != kCmd) return;
    const uint32_t data0 = static_cast<uint32_t>(bar_.peek(kData0)), data1 = static_cast<uint32_t>(bar_.peek(kData1));
    if (in_ib) {
      commands_.push_back(value >> 1);
      const uint64_t address = uint64_t{data0} | uint64_t{data1} << 32;
      if ((value >> 1) == 0) message(address);
      if ((value >> 1) == 1) current_.dpb = address;
      if ((value >> 1) == 2) current_.target = address;
      if ((value >> 1) == 3) current_.feedback = address;
      if ((value >> 1) == 0x100) current_.bitstream = address;
      return;
    }
    if (value == 0) {
      if (data0 == 0 && data1 == 0) return;
      ++fences_;
      if (uvd22_) {
        write32(uint64_t{data0} | uint64_t{data1 & 0xFF} << 32, static_cast<uint32_t>(bar_.peek(kContextId)));
      } else {
        write32(data0, data1);
      }
    } else if (value == 2) {
      ++traps_;
      if (on_trap) on_trap();
    }
  }

  void run_ib(uint64_t address, uint32_t words) {
    ++ibs_;
    for (uint32_t at = 0; at < words;) {
      uint32_t header = 0;
      if (!read32(address + 4ull * at, &header)) return;
      ++at;
      const uint32_t type = header >> 30;
      if (type == 2) continue;
      if (type != 0) {
        ++unknown_;
        continue;
      }
      const uint32_t reg = (header & 0xFFFF) << 2;
      const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
      for (uint32_t i = 0; i < count && at < words; ++i, ++at) {
        uint32_t value = 0;
        if (!read32(address + 4ull * at, &value)) return;
        write_register(reg, value, true);
      }
    }
  }

  void message(uint64_t address) {
    if (ignore_messages) {
      hung = true;   // the VCPU never gets past the message: no fence follows
      return;
    }
    current_ = Decode{};
    message_address_ = address;
    uint32_t w[11] = {};
    for (uint32_t i = 0; i < 11; ++i) {
      if (!read32(address + 4 * i, &w[i])) return;
    }
    messages_.push_back({w[0], w[1], w[2], w[7], w[8]});
    if (w[1] == 0) handles_.insert(w[2]);
    if (w[1] == 2) handles_.erase(w[2]);
  }

  uint8_t* at(uint64_t address) { return resolve ? resolve(address, 1) : nullptr; }

  void decode() {
    uint32_t type = 0;
    if (!read32(message_address_ + 4, &type) || type != 1) {
      ++refused_;
      return;
    }
    Decode d = current_;
    d.message.resize(3556);
    for (uint32_t i = 0; i < 3556; i += 4) {
      uint32_t w = 0;
      if (!read32(message_address_ + i, &w)) return;
      for (uint32_t b = 0; b < 4 && i + b < 3556; ++b) d.message[i + b] = static_cast<uint8_t>(w >> (8 * b));
    }
    if (handles_.count(d.word(8)) == 0 || d.target == 0 || d.bitstream == 0 || d.dpb == 0) {
      ++refused_;
      return;
    }
    (void)read32(d.feedback, &d.feedback_word);
    const uint32_t bsd = d.word(0x58);
    d.bits.resize(bsd);
    for (uint32_t i = 0; i < bsd; ++i) {
      const uint8_t* p = at(d.bitstream + i);
      if (!p) {
        ++bad_;
        return;
      }
      d.bits[i] = *p;
    }
    if (hang_on_decode) {
      hung = true;
      stopped_ = true;   // the rest of the ring (the fence) is not executed
      decodes_.push_back(d);
      return;
    }
    const uint32_t n = d.word(0x0C), stream = d.word(0x10);
    uint32_t width = d.word(0x18), height = d.word(0x1C);
    const uint32_t profile = d.word(0xE0);
    if (stream == 1 && profile != 2) {   // VC-1 Simple and Main: macroblocks
      width *= 16;
      height *= 16;
    }
    const uint32_t pitch = d.word(0x70);
    const uint64_t luma_top = d.word(0x80), chroma_top = d.word(0x88);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        uint8_t* p = at(d.target + luma_top + uint64_t{y} * pitch + x);
        if (!p) {
          ++bad_;
          return;
        }
        *p = luma(n, x, y);
      }
    }
    // The chroma plane's pitch is that of R8G8 elements at half width: the same bytes per row as the luma plane here.
    for (uint32_t y = 0; y < height / 2; ++y) {
      for (uint32_t x = 0; x < width / 2; ++x) {
        uint8_t* p = at(d.target + chroma_top + uint64_t{y} * pitch + 2 * x);
        uint8_t* q = at(d.target + chroma_top + uint64_t{y} * pitch + 2 * x + 1);
        if (!p || !q) {
          ++bad_;
          return;
        }
        *p = cb(n, x);
        *q = cr(n, y);
      }
    }
    decodes_.push_back(d);
  }

  RegisterModel& bar_;
  bool uvd22_;
  Decode current_;
  uint64_t message_address_ = 0;
  uint32_t starts_ = 0, refused_ = 0;
  bool stopped_ = false;
  std::vector<Decode> decodes_;
  uint32_t last_soft_reset_ = 0;
  bool running_seen_ = false;
  uint64_t ring_high_ = 0;
  uint32_t rptr_ = 0;
  uint32_t pulses_ = 0, traps_ = 0, fences_ = 0, ibs_ = 0, bad_ = 0, unknown_ = 0;
  std::vector<Message> messages_;
  std::set<uint32_t> handles_;
  std::vector<uint32_t> commands_;
};

}  // namespace drivertest
