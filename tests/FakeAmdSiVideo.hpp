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

// A model of the UVD 3.1 / 4.2 and VCE 1.0 / 2.0 blocks of Southern and Sea Islands for the AmdSi host tests, written from
// docs/Hardware/AMD/VideoCodecs.md (7.2, 7.5, 9.1, 10.1 to 10.5, 18) and SouthernSeaIslands.md 14.2, independently of the driver's encoders:
//   - UVD: the VCPU reports running (UVD_STATUS bit 1) while its clock is on and its soft reset is clear; UVD 3.1's key check answers DONE |
//     PASS once UVD_FW_START is non-zero; a write of UVD_RBC_RB_WPTR runs the ring from UVD_RBC_RB_RPTR: PACKET0 pairs (type-2 fillers
//     skipped) write the register, GPCOM command 0 is the fence (UVD_CONTEXT_ID to DATA0 | DATA1[7:0] << 32), 2 the trap (source 124), and
//     a write of UVD_RBC_IB_SIZE runs the IB at UVD_RBC_IB_BASE, whose command 0 hands over a message (recorded);
//   - VCE: VCE_STATUS bit 1 (firmware loaded) while the VCPU clock is on and the ECPU reset is clear; VCE 1.0's signature check answers
//     DONE | PASS once VCE_LMI_FW_START_KEYSEL is non-zero; a write of a ring's write pointer runs NOP, END, IB (the IB's packets recorded),
//     FENCE and TRAP (source 167 with the ring, GFX7 only) up to it;
//   - both read memory through the GART (VM_CONTEXT0's table and start, the entries of FakeAmdSiVram).
// Knobs make the VCPU or the ECPU never boot, a key check fail, a ring stall, a fence be dropped.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeAmdSiVram.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace amdsitest {

class FakeAmdSiVideo {
 public:
  // Byte offsets (dword x 4).
  static constexpr uint64_t kUvdStatus = 0x3DAF * 4, kUvdSoftReset = 0x3DA0 * 4, kUvdVcpuCntl = 0x3D98 * 4, kUvdFwStart = 0x3D47 * 4,
                            kUvdFwStatus = 0x3D57 * 4, kUvdLmiStatus = 0x3D67 * 4, kUvdExt40 = 0x3D26 * 4, kUvdRbBase = 0x3DA3 * 4,
                            kUvdRbRptr = 0x3DA4 * 4, kUvdRbWptr = 0x3DA5 * 4, kUvdRbCntl = 0x3DA9 * 4, kUvdIbBase = 0x3DA1 * 4,
                            kUvdIbSize = 0x3DA2 * 4, kUvdContextId = 0x3DBD * 4, kUvdPgfsm = 0x38F8 * 4;
  static constexpr uint32_t kUvdCmd = 0x3BC3, kUvdData0 = 0x3BC4, kUvdData1 = 0x3BC5, kUvdIbSizeDword = 0x3DA2;
  static constexpr uint64_t kVceStatus = 0x8001 * 4, kVceVcpuCntl = 0x8005 * 4, kVceSoftReset = 0x8048 * 4, kVceFwRegStatus = 0x8384 * 4,
                            kVceKeysel = 0x8386 * 4;
  struct VceRingRegs {
    uint64_t base_lo, base_hi, size, rptr, wptr;
  };
  static constexpr VceRingRegs kVceRings[2] = {{0x8060 * 4, 0x8061 * 4, 0x8062 * 4, 0x8063 * 4, 0x8064 * 4},
                                               {0x805B * 4, 0x805C * 4, 0x805D * 4, 0x805E * 4, 0x805F * 4}};

  struct UvdMessage {
    uint32_t size = 0, type = 0, handle = 0;
  };
  struct VcePacket {
    uint32_t ring = 0, id = 0, handle = 0;
  };

  FakeAmdSiVideo(FakeAmdSiGpu& gpu, FakeAmdSiVram& vram, bool gfx7) : gpu_(gpu), vram_(vram), gfx7_(gfx7) {
    auto& bar = gpu.bar;
    bar.define(kUvdStatus).on_read([this](uint64_t v) { return (v & ~uint64_t{2}) | (uvd_running() ? 2u : 0u); });
    bar.define(kUvdFwStatus).on_read([this](uint64_t) -> uint64_t {
      if (gpu_.bar.peek(kUvdFwStart) == 0) return 0;
      return (1u << 8) | (uvd_key_reject ? 0u : 1u << 16);
    });
    bar.define(kUvdLmiStatus).reset_value(0x3FF);
    bar.define(kUvdExt40).on_write([this](uint64_t v) {
      if (((v >> 16) & 0x1F) == 7) uvd_ring_high_ = v & 0xFF;
    });
    bar.define(kUvdRbWptr).on_write([this](uint64_t v) { run_uvd(static_cast<uint32_t>(v)); });
    bar.define(kVceStatus).on_read([this](uint64_t v) { return (v & ~uint64_t{2}) | (vce_loaded() ? 2u : 0u); });
    bar.define(kVceFwRegStatus).on_read([this](uint64_t) -> uint64_t {
      if (gpu_.bar.peek(kVceKeysel) == 0) return 0;
      return (1u << 11) | (vce_signature_reject ? 0u : 1u << 3);
    });
    bar.define(gfx7 ? 0x8527 * 4 : 0x83A7 * 4).reset_value(0x337F | 0x240);   // VCE_LMI_STATUS: idle and clean
    for (uint32_t ring = 0; ring < 2; ++ring) {
      bar.define(kVceRings[ring].wptr).on_write([this, ring](uint64_t v) { run_vce(ring, static_cast<uint32_t>(v)); });
    }
  }

  // Knobs.
  std::atomic<bool> uvd_no_boot{false}, uvd_key_reject{false}, uvd_stalled{false}, uvd_drop_fence{false};
  std::atomic<bool> vce_no_boot{false}, vce_signature_reject{false}, vce_stalled{false}, vce_drop_fence{false};
  // What happened.
  std::atomic<int> uvd_fences{0}, uvd_traps{0}, uvd_faults{0}, vce_fences{0}, vce_traps{0}, vce_faults{0}, vce_ends{0};
  std::function<void(uint32_t source, uint32_t data)> on_interrupt;

  std::vector<UvdMessage> uvd_messages() {
    std::lock_guard<std::mutex> g(mutex_);
    return uvd_messages_;
  }
  std::vector<VcePacket> vce_packets() {
    std::lock_guard<std::mutex> g(mutex_);
    return vce_packets_;
  }
  bool uvd_running() {
    return !uvd_no_boot && (gpu_.bar.peek(kUvdVcpuCntl) & (1u << 9)) != 0 && (gpu_.bar.peek(kUvdSoftReset) & (1u << 3)) == 0;
  }
  bool vce_loaded() { return !vce_no_boot && (gpu_.bar.peek(kVceVcpuCntl) & 1) != 0 && (gpu_.bar.peek(kVceSoftReset) & 1) == 0; }
  // The CPU address behind a GART address, or null.
  uint8_t* translate(uint64_t gpu_address) {
    const uint64_t table = gpu_.bar.peek(0x153C) << 12;
    const uint64_t start = gpu_.bar.peek(0x155C) << 12;
    if (gpu_address < start) return nullptr;
    const uint64_t entry = vram_.peek64(table + ((gpu_address - start) >> 12) * 8);
    if ((entry & 1) == 0) return nullptr;
    return hardware::driver::dma_pointer((entry & 0xFFFFFFF000ull) | (gpu_address & 0xFFF));
  }

 private:
  bool load(uint64_t address, uint32_t* out) {
    uint8_t* p = translate(address);
    if (!p) return false;
    *out = __atomic_load_n(reinterpret_cast<uint32_t*>(p), __ATOMIC_ACQUIRE);
    return true;
  }
  bool store(uint64_t address, uint32_t value) {
    uint8_t* p = translate(address);
    if (!p) return false;
    __atomic_store_n(reinterpret_cast<uint32_t*>(p), value, __ATOMIC_RELEASE);
    return true;
  }
  void interrupt(uint32_t source, uint32_t data) {
    if (on_interrupt) on_interrupt(source, data);
  }

  // One PACKET0 write (or GPCOM command) of the ring (`in_ib` false) or of an IB.
  void uvd_register(uint32_t reg, uint32_t value, bool in_ib) {
    auto& bar = gpu_.bar;
    if (reg == kUvdCmd) {
      const uint64_t address = bar.peek(kUvdData0 * 4) | (bar.peek(kUvdData1 * 4) & 0xFF) << 32;
      if (in_ib) {
        if (value != 0) return;
        UvdMessage m;
        if (!load(address, &m.size) || !load(address + 4, &m.type) || !load(address + 8, &m.handle)) {
          ++uvd_faults;
          return;
        }
        std::lock_guard<std::mutex> g(mutex_);
        uvd_messages_.push_back(m);
        return;
      }
      if (value == 0) {
        if (uvd_drop_fence) return;
        if (!store(address, static_cast<uint32_t>(bar.peek(kUvdContextId)))) ++uvd_faults;
        ++uvd_fences;
      } else if (value == 2) {
        ++uvd_traps;
        interrupt(124, 0);
      }
      return;
    }
    bar.poke(uint64_t{reg} * 4, value);
    if (!in_ib && reg == kUvdIbSizeDword) run_uvd_ib(bar.peek(kUvdIbBase), value);
  }
  void run_uvd_ib(uint64_t address, uint32_t dwords) {
    for (uint32_t at = 0; at + 1 < dwords; at += 2) {
      uint32_t header = 0, value = 0;
      if (!load(address + 4ull * at, &header) || !load(address + 4ull * at + 4, &value) || (header >> 30) != 0) {
        ++uvd_faults;
        return;
      }
      uvd_register(header & 0xFFFF, value, true);
    }
  }
  void run_uvd(uint32_t wptr) {
    if (uvd_stalled || !uvd_running()) return;
    auto& bar = gpu_.bar;
    const uint64_t base = bar.peek(kUvdRbBase) | uvd_ring_high_ << 32;
    const uint32_t dwords = (1u << (bar.peek(kUvdRbCntl) & 0x1F)) / 4;
    uint32_t rptr = static_cast<uint32_t>(bar.peek(kUvdRbRptr));
    while (rptr != wptr && dwords >= 4) {
      uint32_t header = 0;
      if (!load(base + 4ull * rptr, &header)) {
        ++uvd_faults;
        break;
      }
      if (header == 0x80000000u) {   // type-2 filler
        rptr = (rptr + 1) % dwords;
        continue;
      }
      uint32_t value = 0;
      if ((header >> 30) != 0 || !load(base + 4ull * ((rptr + 1) % dwords), &value)) {
        ++uvd_faults;
        break;
      }
      rptr = (rptr + 2) % dwords;
      uvd_register(header & 0xFFFF, value, false);
    }
    bar.poke(kUvdRbRptr, rptr);
  }

  void run_vce_ib(uint32_t ring, uint64_t address, uint32_t dwords) {
    uint32_t at = 0, handle = 0;
    while (at + 1 < dwords) {
      uint32_t size = 0, id = 0;
      if (!load(address + 4ull * at, &size) || !load(address + 4ull * at + 4, &id)) {
        ++vce_faults;
        return;
      }
      if (size == 0) return;   // the zero padding after the packets
      if (size < 8 || (size & 3) != 0) {
        ++vce_faults;
        return;
      }
      if (id == 1 && !load(address + 4ull * at + 8, &handle)) ++vce_faults;
      {
        std::lock_guard<std::mutex> g(mutex_);
        vce_packets_.push_back({ring, id, handle});
      }
      at += size / 4;
    }
  }
  void run_vce(uint32_t ring, uint32_t wptr) {
    if (vce_stalled || !vce_loaded()) return;
    auto& bar = gpu_.bar;
    const VceRingRegs& r = kVceRings[ring];
    const uint64_t base = bar.peek(r.base_lo) | bar.peek(r.base_hi) << 32;
    const uint32_t dwords = static_cast<uint32_t>(bar.peek(r.size));
    uint32_t rptr = static_cast<uint32_t>(bar.peek(r.rptr));
    auto word = [&](uint32_t index, uint32_t* out) { return load(base + 4ull * ((rptr + index) % dwords), out); };
    while (rptr != wptr && dwords >= 16) {
      uint32_t command = 0;
      if (!word(0, &command)) {
        ++vce_faults;
        break;
      }
      uint32_t used = 1;
      if (command == 1) {
        ++vce_ends;
      } else if (command == 2) {   // IB: address low, high, size
        uint32_t lo = 0, hi = 0, size = 0;
        if (!word(1, &lo) || !word(2, &hi) || !word(3, &size)) {
          ++vce_faults;
          break;
        }
        run_vce_ib(ring, lo | uint64_t{hi} << 32, size);
        used = 4;
      } else if (command == 3) {   // FENCE: address low, high, sequence
        uint32_t lo = 0, hi = 0, sequence = 0;
        if (!word(1, &lo) || !word(2, &hi) || !word(3, &sequence)) {
          ++vce_faults;
          break;
        }
        if (!vce_drop_fence) {
          if (!store(lo | uint64_t{hi} << 32, sequence)) ++vce_faults;
          ++vce_fences;
        }
        used = 4;
      } else if (command == 4) {   // TRAP
        ++vce_traps;
        if (gfx7_) interrupt(167, ring);
      } else if (command != 0) {
        ++vce_faults;
        break;
      }
      rptr = (rptr + used) % dwords;
    }
    bar.poke(r.rptr, rptr);
  }

  FakeAmdSiGpu& gpu_;
  FakeAmdSiVram& vram_;
  bool gfx7_;
  uint64_t uvd_ring_high_ = 0;
  std::mutex mutex_;
  std::vector<UvdMessage> uvd_messages_;
  std::vector<VcePacket> vce_packets_;
};

}  // namespace amdsitest
