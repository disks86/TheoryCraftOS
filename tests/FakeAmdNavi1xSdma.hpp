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

// A model of one SDMA 5.0 engine of Navi 1x and its kernel ("gfx") queue, written from docs/Hardware/AMD/Navi1x.md 10.8, 5.2, 5.3, 4.1
// and the packet tables of Navi1x.Structures.md (not from the unit's code). It reads its ring set-up from the register model the driver
// programs (instance 1 at + 0x1800 bytes), runs when its doorbell is written, consumes packets from its read pointer to the new write
// pointer (both in bytes), writes the read pointer back to the read-pointer slot when RPTR_WRITEBACK_ENABLE is set, and records every
// packet.
//
// Assumptions of this model:
// - The engine runs only while SDMA0_F32_CNTL.HALT is clear, SDMA0_GFX_RB_CNTL.RB_ENABLE is set and the doorbell is accepted: GFX_DOORBELL
//   ENABLE (bit 28) set, DOORBELL_OFFSET.OFFSET equal to the written slot, and that slot inside the NBIO BIF_SDMAn_DOORBELL_RANGE
//   (OFFSET, SIZE in slots). A doorbell that is not accepted is dropped (4.1: "or writes are ignored").
// - A write of SDMA0_GFX_RB_RPTR/_RPTR_HI sets the engine's read pointer (bytes).
// - Packets: NOP (header count = extra dwords), WRITE linear (dword 3 = count - 1), INDIRECT (6 dwords; the IB is run from memory; it
//   must end on an 8-dword boundary of the ring, else it is counted in `misaligned_ib`), FENCE (4 dwords, MTYPE in header bits 18:16 is
//   recorded), TRAP (2 dwords), POLL_REGMEM (6 dwords: HDP_FLUSH writes the reference to the request register named by address high >> 2
//   and the NBIO answers at once in the done register; MEM_POLL reads memory, else the register at address low >> 2; an unsatisfied poll
//   stalls the queue for good, since the model has no time of its own), SRBM_WRITE (3 dwords, byte enable 0xF required). Anything else
//   stalls the queue and counts as a bad packet.
// - SDMA0_FREEZE.FREEZE set makes FROZEN read 1 unless `freeze_hangs`; clearing FREEZE clears FROZEN.
// - `hang` makes the engine consume nothing.
#pragma once
#include <stdint.h>
#include <functional>
#include <vector>
#include "RegisterModel.hpp"

namespace navi1xtest {

class FakeAmdNavi1xSdma {
 public:
  struct Packet {
    uint8_t opcode;
    std::vector<uint32_t> words;
    bool from_ib;
  };
  using Memory = std::function<uint32_t*(uint64_t gpu_address)>;

  static constexpr uint8_t kNop = 0, kWrite = 2, kIndirect = 4, kFence = 5, kTrap = 6, kPoll = 8, kSrbmWrite = 14;

  // Register offsets of instance 0 (Navi1x.md 5.3 and the register companion).
  static constexpr uint32_t kF32Cntl = 0x04A28, kFreeze = 0x04A2C, kRbCntl = 0x04B80, kRbBase = 0x04B84, kRbBaseHi = 0x04B88;
  static constexpr uint32_t kRbRptr = 0x04B8C, kRbRptrHi = 0x04B90, kRptrAddrHi = 0x04BA0, kRptrAddrLo = 0x04BA4;
  static constexpr uint32_t kDoorbell = 0x04BC8, kDoorbellOffset = 0x04C2C;
  static constexpr uint32_t kBifRange0 = 0x03BC0;
  static constexpr uint32_t kStride = 0x1800;

  FakeAmdNavi1xSdma(uint32_t instance, drivertest::RegisterModel& bar, Memory memory)
      : base_(instance * kStride), range_(kBifRange0 + 4 * instance), bar_(bar), memory_(std::move(memory)) {
    bar_.define(base_ + kRbRptr).on_write([this](uint64_t v) { rptr_ = (rptr_ & ~uint64_t{0xFFFFFFFF}) | v; });
    bar_.define(base_ + kRbRptrHi).on_write([this](uint64_t v) { rptr_ = (rptr_ & 0xFFFFFFFFull) | v << 32; });
    bar_.define(base_ + kFreeze).on_write([this](uint64_t v) {
      const bool freeze = (v >> 4) & 1;
      bar_.poke(base_ + kFreeze, (v & ~uint64_t{1u << 5}) | (freeze && !freeze_hangs ? 1u << 5 : 0));
    });
  }

  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(bar_.peek(base_ + offset)); }

  // The doorbell: the 32-bit slot index that was written and the new write pointer in bytes.
  void doorbell(uint32_t slot, uint64_t wptr_bytes) {
    ++doorbells;
    const uint32_t range = static_cast<uint32_t>(bar_.peek(range_));
    const uint32_t range_offset = (range >> 2) & 0x3FF, range_size = (range >> 16) & 0x1F;
    const bool accepted = ((reg(kDoorbell) >> 28) & 1) != 0 && ((reg(kDoorbellOffset) >> 2) & 0x3FFFFFF) == slot &&
                          slot >= range_offset && slot < range_offset + range_size;
    if (!accepted) {
      ++dropped_doorbells;
      return;
    }
    wptr_ = wptr_bytes;
    run();
  }

  // Runs the queue again (after the driver un-halted or enabled it).
  void run() {
    if (hang || stalled || (reg(kF32Cntl) & 1) != 0 || (reg(kRbCntl) & 1) == 0) return;
    const uint64_t ring = (uint64_t{reg(kRbBase)} | uint64_t{reg(kRbBaseHi) & 0xFFFFFF} << 32) << 8;
    const uint32_t words = 1u << ((reg(kRbCntl) >> 1) & 0x1F);
    const uint32_t mask = words - 1;
    auto at = [&](uint64_t index) -> uint32_t {
      uint32_t* w = memory_(ring + 4 * (index & mask));
      if (w == nullptr) {
        ++bad_memory;
        return 0;
      }
      return *w;
    };
    while (!stalled && ((rptr_ >> 2) & mask) != ((wptr_ >> 2) & mask)) {
      const uint64_t pos = rptr_ >> 2;
      uint32_t length = 0;
      std::vector<uint32_t> packet;
      const uint32_t header = at(pos);
      length = packet_length(header, [&](uint32_t i) { return at(pos + i); });
      if (length == 0) {
        ++bad_packets;
        stalled = true;
        break;
      }
      for (uint32_t i = 0; i < length; ++i) packet.push_back(at(pos + i));
      if ((header & 0xFF) == kIndirect && ((pos + 6) & 7) != 0) ++misaligned_ib;
      if (!execute(packet, false)) {
        stalled = true;
        break;
      }
      rptr_ += 4ull * length;
    }
    bar_.poke(base_ + kRbRptr, static_cast<uint32_t>(rptr_));
    bar_.poke(base_ + kRbRptrHi, static_cast<uint32_t>(rptr_ >> 32));
    if (((reg(kRbCntl) >> 12) & 1) != 0) {
      const uint64_t slot = uint64_t{reg(kRptrAddrLo) & 0xFFFFFFFCu} | uint64_t{reg(kRptrAddrHi)} << 32;
      if (uint32_t* w = memory_(slot)) {
        w[0] = static_cast<uint32_t>(rptr_);
      } else {
        ++bad_memory;
      }
    }
  }

  std::vector<Packet> of(uint8_t opcode) const {
    std::vector<Packet> out;
    for (const Packet& p : packets)
      if (p.opcode == opcode) out.push_back(p);
    return out;
  }

  std::vector<Packet> packets;
  bool hang = false, freeze_hangs = false, stalled = false;
  uint32_t doorbells = 0, dropped_doorbells = 0, bad_packets = 0, bad_memory = 0, misaligned_ib = 0, traps = 0;
  uint64_t rptr() const { return rptr_; }

 private:
  // The words of the packet starting with `header`; 0 for an opcode the model does not know.
  template <class At>
  static uint32_t packet_length(uint32_t header, At&& at) {
    switch (header & 0xFF) {
      case kNop: return 1 + ((header >> 16) & 0x3FFF);
      case kWrite: return 4 + (at(3) & 0xFFFFF) + 1;
      case kIndirect: return 6;
      case kFence: return 4;
      case kTrap: return 2;
      case kPoll: return 6;
      case kSrbmWrite: return 3;
      default: return 0;
    }
  }

  void store(uint64_t address, uint32_t value) {
    uint32_t* w = memory_(address);
    if (w == nullptr) {
      ++bad_memory;
      return;
    }
    *w = value;
  }
  uint32_t load(uint64_t address) {
    uint32_t* w = memory_(address);
    if (w == nullptr) {
      ++bad_memory;
      return 0;
    }
    return *w;
  }

  bool execute(const std::vector<uint32_t>& w, bool from_ib) {
    const uint8_t op = static_cast<uint8_t>(w[0]);
    packets.push_back({op, w, from_ib});
    switch (op) {
      case kNop: return true;
      case kWrite: {
        const uint64_t address = uint64_t{w[1]} | uint64_t{w[2]} << 32;
        for (size_t i = 4; i < w.size(); ++i) store(address + 4 * (i - 4), w[i]);
        return true;
      }
      case kFence: store(uint64_t{w[1]} | uint64_t{w[2]} << 32, w[3]); return true;
      case kTrap: ++traps; return true;
      case kSrbmWrite:
        if ((w[0] >> 28) != 0xF) return false;
        bar_.write32(uint64_t{w[1] & 0x3FFFF} * 4, w[2]);
        return true;
      case kPoll: {
        const bool hdp = (w[0] >> 26) & 1, memory = (w[0] >> 31) & 1;
        const uint32_t function = (w[0] >> 28) & 7;
        uint32_t value = 0;
        if (hdp) {
          bar_.write32(uint64_t{w[2] >> 2} * 4, w[3]);
          bar_.poke_bits(uint64_t{w[1] >> 2} * 4, w[3]);   // the NBIO completes the flush at once
          value = static_cast<uint32_t>(bar_.peek(uint64_t{w[1] >> 2} * 4));
        } else if (memory) {
          value = load(uint64_t{w[1]} | uint64_t{w[2]} << 32);
        } else {
          value = bar_.read32(uint64_t{w[1] >> 2} * 4);
        }
        return function != 3 || (value & w[4]) == w[3];
      }
      case kIndirect: {
        const uint64_t ib = uint64_t{w[1]} | uint64_t{w[2]} << 32;
        const uint32_t size = w[3] & 0xFFFFF;
        if ((ib & 31) != 0) return false;
        uint32_t i = 0;
        while (i < size) {
          const uint32_t length = packet_length(load(ib + 4ull * i), [&](uint32_t k) { return load(ib + 4ull * (i + k)); });
          if (length == 0 || i + length > size) {
            ++bad_packets;
            return false;
          }
          std::vector<uint32_t> inner;
          for (uint32_t k = 0; k < length; ++k) inner.push_back(load(ib + 4ull * (i + k)));
          if (!execute(inner, true)) return false;
          i += length;
        }
        return true;
      }
      default: ++bad_packets; return false;
    }
  }

  uint32_t base_, range_;
  drivertest::RegisterModel& bar_;
  Memory memory_;
  uint64_t rptr_ = 0, wptr_ = 0;
};

}  // namespace navi1xtest
