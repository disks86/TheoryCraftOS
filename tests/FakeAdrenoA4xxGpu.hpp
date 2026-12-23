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

// A model of the Adreno A4xx as the kernel sees it, for host tests. It is an independent reading of docs/Hardware/Qualcomm/AdrenoA4xx.md (sections 5,
// 6, 7, 8, 10, 14 and 15), not derived from the driver's code: its packet decoder is its own (the type 0/2/3 encodings of section 10).
//
//   - CP_ME_RAM_WADDR / CP_ME_RAM_DATA and CP_PFP_UCODE_ADDR / CP_PFP_UCODE_DATA fill the two microcode RAMs (the address auto-increments).
//   - CP_ME_CNTL = 0 starts the CP, HALT (bit 28) stops it. CP_RB_BASE resets the read pointer; CP_RB_CNTL.BUFSZ gives the ring size (2^n x 8 bytes).
//   - Writing CP_RB_WPTR makes a started CP consume the ring up to WPTR: type-0 writes land in the registers, indirect buffers (0x37, 0x3f) are read
//     from memory and executed (two levels: IB1 and IB2), CP_EVENT_WRITE CACHE_FLUSH_TS writes its value to its address and, with bit 31, raises INT0 bit 20.
//     CP_RB_RPTR follows. A malformed header stops the CP (faulted).
//   - RBBM_INT_0_STATUS collects interrupt bits, RBBM_INT_CLEAR_CMD clears them; the line is raised while (status & RBBM_INT_0_MASK) != 0 when a bit
//     arrives.
//   - RBBM_POWER_CNTL_IP 0x00778000 powers SP/TP up (RBBM_POWER_STATUS bit 20), SW_COLLAPSE (bit 0) powers them down; RBBM_SW_RESET_CMD = 1 resets the
//     CP and turns the rail off (15); VBIF_XIN_HALT_CTRL0 = 0x1F makes CTRL1 read 0x1F, 0 releases it.
//   - RBBM_STATUS bit 31 (GPU_BUSY) reads `busy`.
//   - The microcode bootstrap of section 8: CP_BOOTSTRAP_UCODE fills both RAMs from the ring once the opcode is registered (PFP 0x400 = 0x006f0009); it
//     must be followed by the CP_REG_RMW on CP_RB_WPTR, which moves the CP's write pointer itself. CP_INTERRUPT is counted. The upload-port runs are
//     recorded, so a test sees whether a whole image or only a jump table was written.
//   - RBBM_SW_RESET_CMD also clears the busy counter (RBBM_PERFCTR_RBBM_1); tests poke it.
// Faults to inject: `hung` (WPTR writes ignored), `drop_fences` (that many CACHE_FLUSH_TS writes are lost: the GPU looks hung while RPTR moves),
// `rail_stuck`, `vbif_stuck`, `busy`. Memory is only touched inside live DmaArena device allocations (anything else is counted in bad_accesses).
//
// Thread-safe: the model's own state is under its mutex, which is never held while the interrupt routine runs or a register-model call is made that
// could call back into it.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoA4xxGpu {
 public:
  // Dword offsets (AdrenoA4xx.Registers.md), as the model knows them.
  static constexpr uint32_t kRbbmSwReset = 0x0022, kIntClear = 0x0036, kIntMask = 0x0037, kPowerCntlIp = 0x0098, kIntStatus = 0x017d,
                            kRbbmStatus = 0x0191, kPowerStatus = 0x01b0;
  static constexpr uint32_t kRbBase = 0x0200, kRbCntl = 0x0201, kRbRptr = 0x0204, kRbWptr = 0x0205, kPfpAddr = 0x0223, kPfpData = 0x0224,
                            kMeAddr = 0x0225, kMeData = 0x0227, kMeCntl = 0x022d;
  static constexpr uint32_t kVbifHalt0 = 0x3080, kVbifHalt1 = 0x3081;
  static constexpr uint32_t kCpDebug = 0x022e, kBusyLo = 0x00ae, kBusyHi = 0x00af;
  static constexpr uint32_t kBootstrapRegistrationAddress = 0x400, kBootstrapRegistration = 0x006f0009;

  struct Packet {
    uint8_t type = 3;         // 0, 2 or 3
    uint8_t opcode = 0;       // type 3
    uint32_t reg = 0;         // type 0
    bool from_ib = false;
    uint8_t depth = 0;        // 0 the ring, 1 a buffer the ring called, 2 a buffer called from that one
    std::vector<uint32_t> payload;
  };

  FakeAdrenoA4xxGpu(RegisterModel& regs, DmaArena* arena, FakeInterruptLines* lines = nullptr, uint32_t irq = 0)
      : regs_(regs), arena_(arena), lines_(lines), irq_(irq) {
    regs.define(b(kMeAddr)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      me_addr_ = static_cast<uint32_t>(v);
      me_runs.push_back({me_addr_, 0});
    });
    regs.define(b(kMeData)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      if (me_runs.empty()) me_runs.push_back({me_addr_, 0});
      ++me_runs.back().second;
      put(me_ram, me_addr_, static_cast<uint32_t>(v));
    });
    regs.define(b(kPfpAddr)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      pfp_addr_ = static_cast<uint32_t>(v);
      pfp_runs.push_back({pfp_addr_, 0});
    });
    regs.define(b(kPfpData)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      if (pfp_runs.empty()) pfp_runs.push_back({pfp_addr_, 0});
      ++pfp_runs.back().second;
      put(pfp_ram, pfp_addr_, static_cast<uint32_t>(v));
    });
    regs.define(b(kMeCntl)).on_write([this](uint64_t v) { std::lock_guard<std::mutex> g(mutex_); started_ = (v & (1u << 28)) == 0; });
    regs.define(b(kRbCntl)).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      ring_dwords_ = (8u << (v & 0x3f)) / 4;
    });
    regs.define(b(kRbBase)).on_write([this](uint64_t v) {
      {
        std::lock_guard<std::mutex> g(mutex_);
        ring_base_ = static_cast<uint32_t>(v);
        rptr_ = 0;
      }
      regs_.poke(b(kRbRptr), 0);
    });
    regs.define(b(kRbWptr)).on_write([this](uint64_t v) { consume(static_cast<uint32_t>(v)); });
    regs.define(b(kIntClear)).on_write([this](uint64_t v) { regs_.poke_bits(b(kIntStatus), 0, v); });
    regs.define(b(kRbbmStatus)).on_read([this](uint64_t) -> uint64_t { return busy ? 0x80000000u : 0; });
    regs.define(b(kPowerCntlIp)).on_write([this](uint64_t v) {
      if (v & 1) regs_.poke_bits(b(kPowerStatus), 0, 1u << 20);
      else if (!rail_stuck) regs_.poke_bits(b(kPowerStatus), 1u << 20, 0);
    });
    regs.define(b(kRbbmSwReset)).on_write([this](uint64_t v) {
      if ((v & 1) == 0) return;
      {
        std::lock_guard<std::mutex> g(mutex_);
        started_ = false;
        rptr_ = 0;
        ++soft_resets;
      }
      regs_.poke(b(kRbRptr), 0);
      regs_.poke_bits(b(kPowerStatus), 0, 1u << 20);
      regs_.poke(b(kIntStatus), 0);
      for (uint32_t r : {kBusyLo, kBusyHi}) regs_.poke(b(r), 0);   // (the performance counters start again from 0)
    });
    regs.define(b(kVbifHalt0)).on_write([this](uint64_t v) {
      if ((v & 0x1F) == 0x1F && !vbif_stuck) regs_.poke(b(kVbifHalt1), 0x1F);
      if (v == 0) regs_.poke(b(kVbifHalt1), 0);
    });
  }

  // Raises interrupt bits from outside (tests of error interrupts).
  void raise(uint32_t bits) {
    regs_.poke_bits(b(kIntStatus), bits, 0);
    if (lines_ && (regs_.peek(b(kIntStatus)) & regs_.peek(b(kIntMask)))) lines_->raise(irq_);
  }

  bool started() const {
    std::lock_guard<std::mutex> g(mutex_);
    return started_;
  }
  uint32_t fences_written() const {
    std::lock_guard<std::mutex> g(mutex_);
    return fences_written_;
  }
  std::vector<Packet> packets_copy() const {
    std::lock_guard<std::mutex> g(mutex_);
    return packets;
  }

  // Results (read after the driver is quiet, or through the accessors above).
  std::vector<uint32_t> me_ram, pfp_ram;
  // Each run of the upload ports: (start address, dwords written).
  std::vector<std::pair<uint32_t, uint32_t>> me_runs, pfp_runs;
  // CP_BOOTSTRAP_UCODE packets executed, and the rules of section 8 broken: the opcode not registered, CP_DEBUG bit 14 clear where `chicken_bit_required`,
  // a packet other than the WPTR CP_REG_RMW right after it, or a WPTR that already covered what the RMW should publish (the PFP fetching while loading).
  uint32_t bootstraps = 0, bootstrap_violations = 0, cp_interrupts = 0;
  bool chicken_bit_required = false;
  std::vector<Packet> packets;
  uint32_t soft_resets = 0;
  uint32_t bad_accesses = 0;
  bool faulted = false;
  // Faults.
  bool hung = false, rail_stuck = false, vbif_stuck = false;
  volatile bool busy = false;
  std::atomic<uint32_t> drop_fences{0};

 private:
  static uint64_t b(uint32_t dword) { return uint64_t{dword} * 4; }
  static void put(std::vector<uint32_t>& ram, uint32_t& address, uint32_t value) {
    if (ram.size() <= address) ram.resize(address + 1);
    ram[address++] = value;
  }

  bool read_memory(uint64_t address, uint32_t* out) {
    if (!arena_ || !arena_->device_range_ok(address, 4)) {
      ++bad_accesses;
      return false;
    }
    memcpy(out, hardware::driver::dma_pointer(address), 4);
    return true;
  }
  bool write_memory(uint64_t address, uint32_t value) {
    if (!arena_ || !arena_->device_range_ok(address, 4)) {
      ++bad_accesses;
      return false;
    }
    memcpy(hardware::driver::dma_pointer(address), &value, 4);
    return true;
  }

  struct Effects {
    std::vector<std::pair<uint32_t, uint32_t>> register_writes;
    uint32_t interrupts = 0;
  };

  // One packet at `words` (header first). Returns the dwords it took, 0 when the header is bad or the packet runs past `available`.
  uint32_t execute(const uint32_t* words, uint32_t available, uint32_t depth, Effects& fx) {
    const bool from_ib = depth != 0;
    const uint32_t header = words[0];
    const uint32_t kind = header >> 30;
    Packet p;
    p.from_ib = from_ib;
    p.depth = static_cast<uint8_t>(depth);
    if (header == 0x80000000u) {
      p.type = 2;
      packets.push_back(p);
      return 1;
    }
    if (kind != 0 && kind != 3) return 0;
    const uint32_t count = ((header >> 16) & 0x3fff) + 1;
    if (count + 1 > available) return 0;
    p.payload.assign(words + 1, words + 1 + count);
    if (kind == 0) {
      p.type = 0;
      p.reg = header & 0x7fff;
      for (uint32_t i = 0; i < count; ++i) fx.register_writes.push_back({p.reg + i, words[1 + i]});
      packets.push_back(p);
      return count + 1;
    }
    p.type = 3;
    p.opcode = static_cast<uint8_t>(header >> 8);
    packets.push_back(p);
    // Indirect buffers: the ring calls IB1s, an IB1 calls IB2s (two levels, as the CP has).
    if ((p.opcode == 0x3f || p.opcode == 0x37) && count == 2 && depth < 2) {
      std::vector<uint32_t> ib(words[2]);
      for (uint32_t i = 0; i < words[2]; ++i)
        if (!read_memory(uint64_t{words[1]} + 4ull * i, &ib[i])) return count + 1;
      for (uint32_t at = 0; at < ib.size();) {
        const uint32_t used = execute(ib.data() + at, static_cast<uint32_t>(ib.size() - at), depth + 1, fx);
        if (used == 0) {
          faulted = true;
          break;
        }
        at += used;
      }
    }
    if (expect_rmw_ && !from_ib && !(p.opcode == 0x21 && count == 3 && (words[1] & 0x7fff) == kRbWptr)) {
      ++bootstrap_violations;
      expect_rmw_ = false;
      return 0;
    }
    if (p.opcode == 0x6f && !from_ib) {
      // CP_BOOTSTRAP_UCODE: PFP count, PFP address, PM4 count, PM4 address, the PM4 words, the PFP words (8).
      const bool registered = pfp_ram.size() > kBootstrapRegistrationAddress && pfp_ram[kBootstrapRegistrationAddress] == kBootstrapRegistration &&
                              me_ram.size() >= 6;
      if (!registered || count < 4 || count != 4ull + words[1] + words[3]) {
        ++bootstrap_violations;
        return 0;
      }
      if (chicken_bit_required && (regs_.peek(b(kCpDebug)) & (1u << 14)) == 0) ++bootstrap_violations;
      uint32_t pm4_at = words[4], pfp_at = words[2];
      for (uint32_t i = 0; i < words[3]; ++i) put(me_ram, pm4_at, words[5 + i]);
      for (uint32_t i = 0; i < words[1]; ++i) put(pfp_ram, pfp_at, words[5 + words[3] + i]);
      ++bootstraps;
      expect_rmw_ = true;
    }
    if (p.opcode == 0x21 && count == 3 && !from_ib) {
      // CP_REG_RMW: reg = (reg AND mask) OR value, or + value with SRC1_ADD (bit 29). On CP_RB_WPTR the CP moves its own write pointer.
      const uint32_t target_reg = words[1] & 0x7fff;
      const bool add = (words[1] & (1u << 29)) != 0;
      if (target_reg == kRbWptr) {
        rmw_wptr_ = add ? (wptr_target_ & words[2]) + words[3] : (wptr_target_ & words[2]) | words[3];
        rmw_pending_ = true;
        expect_rmw_ = false;
      } else {
        const uint32_t old_value = static_cast<uint32_t>(regs_.peek(b(target_reg)));
        fx.register_writes.push_back({target_reg, add ? (old_value & words[2]) + words[3] : (old_value & words[2]) | words[3]});
      }
    }
    if (p.opcode == 0x40) ++cp_interrupts;
    if (p.opcode == 0x46 && count == 3 && (words[1] & 0xff) == 4) {
      if (drop_fences > 0) {
        --drop_fences;
      } else if (write_memory(words[2], words[3])) {
        ++fences_written_;
        if (words[1] & 0x80000000u) fx.interrupts |= 1u << 20;
      }
    }
    return count + 1;
  }

  void consume(uint32_t wptr) {
    Effects fx;
    uint32_t rptr;
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (hung || !started_ || faulted || ring_dwords_ == 0) return;
      const uint32_t mask = ring_dwords_ - 1;
      wptr_target_ = wptr & mask;
      while (rptr_ != wptr_target_) {
        // Copy the packet out of the ring (it may wrap), header first.
        uint32_t header;
        if (!read_memory(ring_base_ + 4ull * rptr_, &header)) {
          faulted = true;
          break;
        }
        const uint32_t total = header == 0x80000000u ? 1 : ((header >> 16) & 0x3fff) + 2;
        std::vector<uint32_t> words(total);
        bool ok = true;
        for (uint32_t i = 0; i < total && ok; ++i) ok = read_memory(ring_base_ + 4ull * ((rptr_ + i) & mask), &words[i]);
        const uint32_t used = ok ? execute(words.data(), total, 0, fx) : 0;
        if (used == 0) {
          faulted = true;
          break;
        }
        rptr_ = (rptr_ + used) & mask;
        if (rmw_pending_) {
          rmw_pending_ = false;
          // The RMW must be the last thing published: anything past it would have been fetched by the PFP while it was loading.
          if (rptr_ != wptr_target_) ++bootstrap_violations;
          wptr_target_ = rmw_wptr_ & mask;
          wptr_moved_ = true;
        }
      }
      rptr = rptr_;
      if (wptr_moved_) {
        wptr_moved_ = false;
        fx.register_writes.push_back({kRbWptr, wptr_target_});
      }
    }
    for (const auto& [reg, value] : fx.register_writes) regs_.poke(b(reg), value);
    regs_.poke(b(kRbRptr), rptr);
    if (fx.interrupts) raise(fx.interrupts);
  }

  RegisterModel& regs_;
  DmaArena* arena_;
  FakeInterruptLines* lines_;
  uint32_t irq_;
  mutable std::mutex mutex_;
  uint32_t me_addr_ = 0, pfp_addr_ = 0;
  bool started_ = false;
  uint32_t ring_base_ = 0, ring_dwords_ = 0, rptr_ = 0;
  uint32_t wptr_target_ = 0, rmw_wptr_ = 0;
  bool expect_rmw_ = false, rmw_pending_ = false, wptr_moved_ = false;
  uint32_t fences_written_ = 0;
};

}  // namespace drivertest
