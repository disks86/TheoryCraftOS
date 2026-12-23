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
    while (rptr_ != wptr) {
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
      if ((value >> 1) == 0) message(uint64_t{data0} | uint64_t{data1} << 32);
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
    uint32_t w[11] = {};
    for (uint32_t i = 0; i < 11; ++i) {
      if (!read32(address + 4 * i, &w[i])) return;
    }
    messages_.push_back({w[0], w[1], w[2], w[7], w[8]});
    if (w[1] == 0) handles_.insert(w[2]);
    if (w[1] == 2) handles_.erase(w[2]);
  }

  RegisterModel& bar_;
  bool uvd22_;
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
