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

// A model of the A5xx command processor with several rings, for host tests of submission, retirement and preemption
// (docs/Hardware/Qualcomm/AdrenoA5xx.md 10 "Rings", "Submission sequence", "Fences and retire", "Preemption"). Written from the document's
// description of what the CP does, not from the driver's code.
//
// Assumptions of this model:
//   - A write of CP_RB_WPTR sets the active ring's write pointer and the CP executes that ring at once, inside the write, from its read pointer
//     to the write pointer. The active ring is the one at CP_RB_BASE until the first switch, then the one the last switch restored.
//   - Executed: type-4 writes (into the register model; CP_CONTEXT_SWITCH_SAVE_ADDR is remembered as the record to save to), CP_EVENT_WRITE
//     CACHE_FLUSH_TS (the seqno to the address, RBBM_INT_0_STATUS bit 20 when bit 31 asks for an interrupt), CP_WHERE_AM_I (the read pointer after
//     the packet to the address). Indirect buffers are recorded, not followed. Everything else is only recorded.
//   - A switch requested through CP_CONTEXT_SWITCH_CNTL = 1 happens at the next CP_CONTEXT_SWITCH_YIELD, or at once when the CP is already
//     stopped right after one with nothing left to fetch. The CP saves the read pointer into the record named by CP_CONTEXT_SWITCH_SAVE_ADDR (rptr,
//     and the dword at its rptr_addr, the ring's shadow), loads rbase, rptr and wptr from the record at CP_CONTEXT_SWITCH_RESTORE_ADDR, clears
//     CP_CONTEXT_SWITCH_CNTL and raises CP_SW (bit 8) when the yield's dword 3 bit 0 asks for it, then runs the new ring.
//   - Switches for the failure paths: `stuck` (the CP fetches nothing), `ignore_switch` (a requested switch never happens: watchdog),
//     `keep_cntl` (the switch happens but CP_CONTEXT_SWITCH_CNTL stays set: completion sees a fault).
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <map>
#include <vector>
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace drivertest {

class FakeAdrenoA5xxRingCp {
 public:
  struct Packet {
    uint8_t type;     // 7 or 4
    uint32_t code;    // opcode or first register
    std::vector<uint32_t> payload;
    uint64_t ring;    // the base of the ring it came from
  };
  static constexpr uint32_t kRingDwords = 8192;
  static constexpr uint32_t kCacheFlushTsBit = 1u << 20, kCpSwBit = 1u << 8;

  FakeAdrenoA5xxRingCp(RegisterModel& gpu, const FakeAdrenoA5xxGpuMemory& map) : gpu_(gpu), map_(map) {
    using namespace hardware::adreno_a5xx;
    gpu_.define(reg::byte(reg::kCpRbWptr)).on_write([this](uint64_t value) {
      wptr_[active()] = static_cast<uint32_t>(value) % kRingDwords;
      run();
    });
    gpu_.define(reg::byte(reg::kCpContextSwitchCntl)).on_write([this](uint64_t value) {
      if ((value & 1) == 0) return;
      ++switch_requests;
      requested_ = true;
      if (at_yield_ && rptr_[active()] == wptr_[active()]) yield_point(yield_irq_);
    });
  }

  // `stuck` may be set by a test thread while the driver runs the CP from another (AdrenoA5xxDeviceThreadsTest).
  std::atomic<bool> stuck{false};
  bool ignore_switch = false, keep_cntl = false;
  uint32_t switches = 0, switch_requests = 0, faults = 0, bad_headers = 0;
  std::vector<Packet> packets;

  uint64_t active() {
    if (active_ == 0) {
      using namespace hardware::adreno_a5xx;
      active_ = gpu_.peek(reg::byte(reg::kCpRbBase)) | gpu_.peek(reg::byte(reg::kCpRbBase) + 4) << 32;
    }
    return active_;
  }
  uint32_t rptr_of(uint64_t base) { return rptr_[base]; }
  // Packets of type 7 with this opcode (from the ring at `base`, or any ring with 0).
  std::vector<const Packet*> find(uint8_t opcode, uint64_t base = 0) const {
    std::vector<const Packet*> out;
    for (const Packet& p : packets)
      if (p.type == 7 && p.code == opcode && (base == 0 || p.ring == base)) out.push_back(&p);
    return out;
  }
  // The CP was stuck and recovers: runs the active ring again (after the test's reset, the driver writes CP_RB_BASE and WPTR anew).
  void power_cycle() {
    active_ = 0;
    rptr_.clear();
    wptr_.clear();
    requested_ = at_yield_ = false;
    save_record_ = 0;
  }

 private:
  uint32_t dword(const uint8_t* ring, uint32_t i) const {
    uint32_t v = 0;
    memcpy(&v, ring + uint64_t{i % kRingDwords} * 4, 4);
    return v;
  }
  bool read32(uint64_t address, uint32_t* out) {
    const uint8_t* p = map_.translate(address, 4);
    if (!p) return ++faults, false;
    memcpy(out, p, 4);
    return true;
  }
  void write32(uint64_t address, uint32_t value) {
    uint8_t* p = map_.translate(address, 4);
    if (!p) {
      ++faults;
      return;
    }
    memcpy(p, &value, 4);
  }
  uint64_t read64(uint64_t address) {
    uint32_t lo = 0, hi = 0;
    (void)read32(address, &lo);
    (void)read32(address + 4, &hi);
    return lo | uint64_t{hi} << 32;
  }

  void run() {
    using namespace hardware::adreno_a5xx;
    if (stuck || running_) return;
    running_ = true;
    for (;;) {
      const uint64_t base = active();
      const uint8_t* ring = map_.translate(base, kRingDwords * 4);
      if (!ring) {
        ++faults;
        break;
      }
      uint32_t& rptr = rptr_[base];
      const uint32_t wptr = wptr_[base];
      bool switched = false;
      while (rptr != wptr) {
        const uint32_t h = dword(ring, rptr);
        Packet p;
        p.ring = base;
        uint32_t count = 0;
        if ((h >> 28) == 7) {
          p.type = 7;
          p.code = (h >> 16) & 0x7f;
          count = h & 0x3fff;
        } else if ((h >> 28) == 4) {
          p.type = 4;
          p.code = (h >> 8) & 0x3ffff;
          count = h & 0x7f;
        } else {
          ++bad_headers;
          rptr = wptr;
          break;
        }
        for (uint32_t i = 0; i < count; ++i) p.payload.push_back(dword(ring, rptr + 1 + i));
        rptr = (rptr + 1 + count) % kRingDwords;
        gpu_.poke(reg::byte(reg::kCpRbRptr), rptr);
        at_yield_ = false;
        execute(p, rptr);
        packets.push_back(p);
        if (p.type == 7 && p.code == 0x6b) {
          at_yield_ = true;
          yield_irq_ = p.payload.size() == 4 && (p.payload[3] & 1) != 0;
          if (requested_ && !ignore_switch) {
            yield_point(yield_irq_, false);
            switched = true;
            break;
          }
        }
      }
      if (!switched) break;
    }
    running_ = false;
  }

  void execute(const Packet& p, uint32_t rptr_after) {
    using namespace hardware::adreno_a5xx;
    if (p.type == 4) {
      for (size_t i = 0; i < p.payload.size(); ++i) gpu_.poke(reg::byte(p.code + static_cast<uint32_t>(i)), p.payload[i]);
      if (p.code == reg::kCpContextSwitchSaveAddrLo && p.payload.size() >= 2) save_record_ = p.payload[0] | uint64_t{p.payload[1]} << 32;
      return;
    }
    if (p.code == 0x46 && p.payload.size() == 4 && (p.payload[0] & 0xff) == 4) {
      write32(p.payload[1] | uint64_t{p.payload[2]} << 32, p.payload[3]);
      if (p.payload[0] & (1u << 31)) gpu_.poke_bits(reg::byte(reg::kRbbmInt0Status), kCacheFlushTsBit);
    } else if (p.code == 0x62 && p.payload.size() == 2) {
      write32(p.payload[0] | uint64_t{p.payload[1]} << 32, rptr_after);
    }
  }

  // The switch at a yield point. `run_new`: run the new ring now (false when called from inside run(), which continues by itself).
  void yield_point(bool irq, bool run_new = true) {
    using namespace hardware::adreno_a5xx;
    if (ignore_switch) return;
    requested_ = false;
    const uint64_t from = active();
    if (save_record_ != 0) {
      write32(save_record_ + 0x10, rptr_[from]);
      const uint64_t shadow = read64(save_record_ + 0x18);
      if (shadow != 0) write32(shadow, rptr_[from]);
    }
    const uint64_t record = gpu_.peek(reg::byte(reg::kCpContextSwitchRestoreAddrLo)) | gpu_.peek(reg::byte(reg::kCpContextSwitchRestoreAddrHi)) << 32;
    uint32_t magic = 0, rptr = 0, wptr = 0;
    (void)read32(record, &magic);
    (void)read32(record + 0x10, &rptr);
    (void)read32(record + 0x14, &wptr);
    const uint64_t rbase = read64(record + 0x20);
    if (magic != 0x27C4BAFC || rbase == 0) {
      ++faults;
      return;
    }
    active_ = rbase;
    rptr_[rbase] = rptr % kRingDwords;
    wptr_[rbase] = wptr % kRingDwords;
    save_record_ = record;   // until the new ring's own stream names its record again
    at_yield_ = false;
    ++switches;
    if (!keep_cntl) gpu_.poke(reg::byte(reg::kCpContextSwitchCntl), 0);
    if (irq) gpu_.poke_bits(reg::byte(reg::kRbbmInt0Status), kCpSwBit);
    if (run_new) run();
  }

  RegisterModel& gpu_;
  const FakeAdrenoA5xxGpuMemory& map_;
  uint64_t active_ = 0;
  std::map<uint64_t, uint32_t> rptr_, wptr_;
  uint64_t save_record_ = 0;
  bool requested_ = false, at_yield_ = false, yield_irq_ = false, running_ = false;
};

}  // namespace drivertest
