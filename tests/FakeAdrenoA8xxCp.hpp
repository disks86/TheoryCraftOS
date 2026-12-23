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

// A model of the A8xx command processor's ring front end, written from docs/Hardware/Qualcomm/AdrenoA8xx.md sections 5, 7 (hw_init steps 22-26)
// and 10 and the PM4 header layout of AdrenoCommandStream.md (type 4: bits 31:28 = 4, register 26:8, count 6:0; type 7: bits 31:28 = 7, opcode
// 22:16, count 14:0). It sits on the banked GPU register model and sees GPU memory through `memory` (GPU address -> host pointer, null when the
// address is not mapped).
//
// Assumptions of this model (readings of the documents, not hardware facts):
//   C1  The SQE runs once CP_SQE_CNTL (global copy) is written 1 and stops when it is written anything else (3 halts it).
//   C2  Writing CP_RB_BASE (either half) puts the read pointer back to 0. The ring is 32 KiB (CP_RB_CNTL 0x20c), so pointers wrap at 8192 dwords.
//   C3  A write of CP_RB_WPTR (global copy) makes the CP execute every packet up to it at once; it then writes the new read pointer to the BR and
//       BV shadow addresses of CP_RB_RPTR_ADDR / _BV (the APRIV hardware shadow) and to CP_RB_RPTR.
//   C4  Executed: type-4 register writes (into the global copy), CP_MEM_WRITE, CP_EVENT_WRITE7 with WRITE_ENABLED (bit 27: address and one value
//       follow; IRQ bit 31 sets RBBM_INT_0_STATUS bit 20, CP_CACHE_FLUSH_TS), CP_CONTEXT_SWITCH_YIELD (nothing to switch to). Every other packet is
//       recorded only. A packet whose header is neither type 4 nor 7, or a packet header the model cannot read from memory, stops the CP (`faulted`).
//   C5  `broken`: the SQE never fetches (models firmware that does not run): WPTR writes are ignored.
//   C6  Preemption (section 10 "Triggering a switch"): a write of CP_CONTEXT_SWITCH_CNTL with STOP (bit 0) makes the CP save the current ring's
//       read pointer, read the target's record at CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR (rbase at byte 40, wptr at 24, rptr_addr at 32,
//       bv_rptr_addr at 56), check the SMMU-info block at CP_CONTEXT_SWITCH_SMMU_INFO (magic 0x241350d5), switch CP_RB_BASE and the shadow
//       addresses to that ring, run it up to the record's wptr, clear STOP and set RBBM_INT_0_STATUS bit 8 (CP_SW). `switch_mode` Stuck leaves
//       STOP set and still raises CP_SW (a failed switch); Silent does nothing (the watchdog case). A record or block it cannot read is Stuck.
//       Each ring keeps its own read pointer (by ring base); a WPTR write runs the current ring.
//   C7  Recorded only: CP_INDIRECT_BUFFER (the IB is not executed), CP_REG_TO_MEM, CP_WAIT_TIMESTAMP, CP_THREAD_CONTROL, CP_SET_MARKER and the rest.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <vector>
#include "FakeAdrenoA8xxGpu.hpp"

namespace drivertest {

class FakeAdrenoA8xxCp {
 public:
  static constexpr uint32_t kRbBase = 0x800, kRbRptrAddr = 0x804, kRbRptr = 0x806, kRbWptr = 0x807, kRbRptrAddrBv = 0x808, kSqeCntl = 0x815;
  static constexpr uint32_t kRbbmInt0Status = 0x6a, kCacheFlushTsBit = 1u << 20, kCpSwBit = 1u << 8;
  static constexpr uint32_t kSwitchCntl = 0x8c0, kSwitchSmmuInfo = 0x8c1, kSwitchRestoreAddr = 0x8c3;
  enum class SwitchMode { Complete, Stuck, Silent };
  static constexpr uint32_t kRingDwords = 32 * 1024 / 4;

  struct Packet {
    bool type7 = false;
    uint32_t opcode = 0;   // type 7
    uint32_t reg = 0;      // type 4
    std::vector<uint32_t> payload;
  };

  // `memory(address, bytes)`: a host pointer to `bytes` bytes of GPU memory at `address`, or null.
  FakeAdrenoA8xxCp(FakeAdrenoA8xxGpu& gpu, std::function<uint8_t*(uint64_t, uint64_t)> memory) : gpu_(gpu), memory_(std::move(memory)) {
    gpu_.on_write = [this](uint32_t reg, uint32_t pipe, uint32_t slice, uint32_t value) {
      if (pipe == 0) on_register(reg, value);
      if (also_on_write) also_on_write(reg, pipe, slice, value);
    };
  }

  std::atomic<bool> broken{false};   // (atomic: a test thread may set it while the device thread rings the doorbell)
  SwitchMode switch_mode = SwitchMode::Complete;
  uint32_t switches() const { return switches_; }
  uint64_t current_base() const { return join(gpu_.peek(kRbBase), gpu_.peek(kRbBase + 1)); }
  // Further write hooks of the test (the GPU model has one hook, which this model takes).
  std::function<void(uint32_t, uint32_t, uint32_t, uint32_t)> also_on_write;
  // Called after RBBM_INT_0_STATUS gained a bit (the test raises the interrupt line).
  std::function<void()> interrupt;

  bool started() const { return started_; }
  bool faulted() const { return faulted_; }
  uint32_t rptr() const { return rptr_; }
  std::vector<Packet> packets() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return packets_;
  }
  std::vector<Packet> packets_with(uint32_t opcode) const {
    std::vector<Packet> out;
    for (const Packet& p : packets())
      if (p.type7 && p.opcode == opcode) out.push_back(p);
    return out;
  }
  void clear_packets() {
    std::lock_guard<std::mutex> guard(mutex_);
    packets_.clear();
  }

 private:
  static uint64_t join(uint32_t low, uint32_t high) { return uint64_t{high} << 32 | low; }
  uint32_t load(uint64_t address) {
    uint8_t* p = memory_(address, 4);
    if (!p) return 0;
    uint32_t value;
    memcpy(&value, p, 4);
    return value;
  }
  bool store(uint64_t address, uint32_t value) {
    uint8_t* p = memory_(address, 4);
    if (!p) return false;
    memcpy(p, &value, 4);
    return true;
  }

  void on_register(uint32_t reg, uint32_t value) {
    if (reg == kSqeCntl) started_ = value == 1;
    if (reg == kRbBase || reg == kRbBase + 1) {
      rptr_ = 0;
      saved_rptr_.clear();
    }
    if (reg == kRbWptr) consume(value);
    if (reg == kSwitchCntl && (value & 1u) != 0) context_switch();
  }

  static uint64_t load64_at(uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
  }
  void context_switch() {
    if (switch_mode == SwitchMode::Silent || broken || !started_) return;
    const uint64_t record = join(gpu_.peek(kSwitchRestoreAddr), gpu_.peek(kSwitchRestoreAddr + 1));
    const uint64_t info = join(gpu_.peek(kSwitchSmmuInfo), gpu_.peek(kSwitchSmmuInfo + 1));
    uint8_t* header = memory_(record, 64);
    uint8_t* block = memory_(info, 28);
    bool ok = switch_mode == SwitchMode::Complete && header != nullptr && block != nullptr;
    if (ok) {
      uint32_t magic, info_magic;
      memcpy(&magic, header, 4);
      memcpy(&info_magic, block, 4);
      ok = magic == 0xAE399D6Eu && info_magic == 0x241350d5u;
    }
    if (ok) {
      saved_rptr_[current_base()] = rptr_;
      const uint64_t rbase = load64_at(header + 40), rptr_addr = load64_at(header + 32), bv_rptr_addr = load64_at(header + 56);
      uint32_t wptr;
      memcpy(&wptr, header + 24, 4);
      gpu_.poke(kRbBase, static_cast<uint32_t>(rbase));
      gpu_.poke(kRbBase + 1, static_cast<uint32_t>(rbase >> 32));
      gpu_.poke(kRbRptrAddr, static_cast<uint32_t>(rptr_addr));
      gpu_.poke(kRbRptrAddr + 1, static_cast<uint32_t>(rptr_addr >> 32));
      gpu_.poke(kRbRptrAddrBv, static_cast<uint32_t>(bv_rptr_addr));
      gpu_.poke(kRbRptrAddrBv + 1, static_cast<uint32_t>(bv_rptr_addr >> 32));
      const auto found = saved_rptr_.find(rbase);
      rptr_ = found == saved_rptr_.end() ? 0 : found->second;
      ++switches_;
      gpu_.poke(kSwitchCntl, gpu_.peek(kSwitchCntl) & ~1u);
      gpu_.poke(kRbbmInt0Status, gpu_.peek(kRbbmInt0Status) | kCpSwBit);
      consume(wptr);
    } else {
      gpu_.poke(kRbbmInt0Status, gpu_.peek(kRbbmInt0Status) | kCpSwBit);
    }
    if (interrupt) interrupt();
  }

  void consume(uint32_t wptr) {
    if (broken || !started_ || faulted_) return;
    const uint64_t base = join(gpu_.peek(kRbBase), gpu_.peek(kRbBase + 1));
    bool raise = false;
    while (rptr_ != (wptr % kRingDwords)) {
      if (!memory_(base + uint64_t{rptr_} * 4, 4)) {
        faulted_ = true;
        break;
      }
      const uint32_t header = load(base + uint64_t{rptr_} * 4);
      Packet packet;
      uint32_t count;
      if ((header >> 28) == 7) {
        packet.type7 = true;
        packet.opcode = (header >> 16) & 0x7f;
        count = header & 0x7fff;
      } else if ((header >> 28) == 4) {
        packet.reg = (header >> 8) & 0x7ffff;
        count = header & 0x7f;
      } else {
        faulted_ = true;
        break;
      }
      for (uint32_t i = 1; i <= count; ++i) packet.payload.push_back(load(base + uint64_t{(rptr_ + i) % kRingDwords} * 4));
      rptr_ = (rptr_ + 1 + count) % kRingDwords;
      raise |= execute(packet);
      std::lock_guard<std::mutex> guard(mutex_);
      packets_.push_back(packet);
    }
    gpu_.poke(kRbRptr, rptr_);
    (void)store(join(gpu_.peek(kRbRptrAddr), gpu_.peek(kRbRptrAddr + 1)), rptr_);
    (void)store(join(gpu_.peek(kRbRptrAddrBv), gpu_.peek(kRbRptrAddrBv + 1)), rptr_);
    if (raise) {
      gpu_.poke(kRbbmInt0Status, gpu_.peek(kRbbmInt0Status) | kCacheFlushTsBit);
      if (interrupt) interrupt();
    }
  }

  // Returns true when the packet raises CP_CACHE_FLUSH_TS.
  bool execute(const Packet& p) {
    if (!p.type7) {
      for (uint32_t i = 0; i < p.payload.size(); ++i) gpu_.poke(p.reg + i, p.payload[i]);
      return false;
    }
    switch (p.opcode) {
      case 0x3d:   // CP_MEM_WRITE: address low, high, data...
        if (p.payload.size() >= 3) {
          const uint64_t address = join(p.payload[0], p.payload[1]);
          for (size_t i = 2; i < p.payload.size(); ++i) (void)store(address + (i - 2) * 4, p.payload[i]);
        }
        return false;
      case 0x46:   // CP_EVENT_WRITE7
        if (p.payload.size() >= 4 && (p.payload[0] & (1u << 27)) != 0) {
          (void)store(join(p.payload[1], p.payload[2]), p.payload[3]);
          return (p.payload[0] & (1u << 31)) != 0;
        }
        return false;
      default: return false;
    }
  }

  FakeAdrenoA8xxGpu& gpu_;
  std::function<uint8_t*(uint64_t, uint64_t)> memory_;
  mutable std::mutex mutex_;
  std::vector<Packet> packets_;
  bool started_ = false, faulted_ = false;
  uint32_t rptr_ = 0;
  uint32_t switches_ = 0;
  std::map<uint64_t, uint32_t> saved_rptr_;
};

}  // namespace drivertest
