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

// A model of a UVD or VCN decode engine for the host tests of AmdVideoDecodeBridge, AmdVideoUvdDecodeBridge and the devices over them: the
// ring front end of a UVD or VCN 1-3 decode ring (PACKET0 words, docs/Hardware/AMD/VideoCodecs.md 10.2) or of a VCN 4+ unified ring (IB, FENCE, TRAP command words, 10.5), and
// the firmware's reading of the decode IB: the GPCOM register writes of 10.4 in the numbers of each version, or the unified decode package
// of 10.7 (rvcn_decode_buffer_t, VideoCodecs.DecodeMessages.md). Every number here is written out from the document, independently of the
// code under test.
//
// When the write pointer moves, the model walks the ring from its read pointer, reads each IB from DMA memory, hands every buffer it names to
// on_buffer(command, address) in IB order (unified: in structure order) and the start of the engine to on_start() (unified: after every
// package), then writes the fence and moves the read pointer. A
// stalled engine reads nothing. Every word it does not understand is counted in `unknown` (a test expects 0).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdVideoDecodeEngine {
 public:
  enum class Form { Vcn10, Vcn20, Vcn25, Unified, Uvd, Uvd7 };

  // 10.4, as PACKET0 takes them (byte address >> 2), and the ring registers of 10.2 the ring frames jobs with.
  struct IbRegs {
    uint32_t cmd, data0, data1, engine_cntl, no_op;
  };
  struct RingRegs {
    uint32_t cmd, data0, data1, context_id, ib_vmid, ib_low, ib_high, ib_size, no_op;
    uint32_t fence;   // the FENCE command word: VCN_DEC_KMD_CMD | (0 << 1) on VCN 2.0+, 0 on VCN 1.0 (vcn_v1_0 writes no KMD bit)
  };
  static IbRegs ib_regs(Form form) {
    switch (form) {
      case Form::Vcn10: return {0x2070C / 4, 0x20710 / 4, 0x20714 / 4, 0x20718 / 4, 0x7E00 + 0x3FF};
      case Form::Vcn20: return {0x503, 0x504, 0x505, 0x506, 0x53F};
      case Form::Uvd: return {0xEF0C / 4, 0xEF10 / 4, 0xEF14 / 4, 0xEF18 / 4, 0x3BFF};                // UVD 3.1 to 6.x (pre-SOC15)
      case Form::Uvd7: return {0x2070C / 4, 0x20710 / 4, 0x20714 / 4, 0x20718 / 4, 0x207FC / 4};      // UVD 7 (SOC15 segment 1)
      default: return {0x3C / 4, 0x40 / 4, 0x44 / 4, 0x9B4 / 4, 0x29};
    }
  }

  FakeAmdVideoDecodeEngine(RegisterModel& mmio, uint64_t rptr_offset, Form form, RingRegs ring_regs, const uint32_t* ring_words, uint32_t ring_dwords)
      : mmio_(mmio), rptr_offset_(rptr_offset), form_(form), ring_regs_(ring_regs), ring_(ring_words), ring_dwords_(ring_dwords) {}

  bool stalled = false;
  uint32_t unknown = 0, jobs = 0, fences = 0;
  std::vector<std::vector<uint32_t>> ibs;   // every IB, as the engine read it
  std::function<void(uint32_t command, uint64_t address)> on_buffer;
  std::function<void()> on_start;
  // Unified: the decode package's flags and its 16 address slots (in structure order) of the last IB.
  uint32_t last_flags = 0;
  uint64_t last_slots[16] = {};

  void kick(uint32_t wptr) {
    if (stalled) return;
    const uint32_t mask = ring_dwords_ - 1;
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(rptr_offset_)) & mask;
    std::vector<uint32_t> words;
    while (rptr != (wptr & mask)) {
      words.push_back(ring_[rptr]);
      rptr = (rptr + 1) & mask;
    }
    if (form_ == Form::Unified) run_unified_ring(words);
    else run_decode_ring(words);
    mmio_.poke(rptr_offset_, rptr);
  }

 private:
  static uint32_t at(const std::vector<uint32_t>& w, size_t i) { return i < w.size() ? w[i] : 0; }

  void fence(uint64_t address, uint32_t sequence) {
    memcpy(hardware::driver::dma_pointer(address), &sequence, 4);
    ++fences;
  }

  std::vector<uint32_t> read_ib(uint64_t address, uint32_t dwords) {
    std::vector<uint32_t> ib(dwords);
    if (dwords) memcpy(ib.data(), hardware::driver::dma_pointer(address), uint64_t{dwords} * 4);
    ibs.push_back(ib);
    ++jobs;
    return ib;
  }

  void run_decode_ring(const std::vector<uint32_t>& words) {
    uint32_t data0 = 0, data1 = 0, context = 0, ib_low = 0, ib_high = 0;
    for (size_t i = 0; i + 1 < words.size(); i += 2) {
      const uint32_t header = words[i], value = words[i + 1];
      if ((header >> 16) != 0) {
        ++unknown;
        continue;
      }
      const uint32_t reg = header & 0xFFFF;
      const RingRegs& r = ring_regs_;
      if (reg == r.data0) data0 = value;
      else if (reg == r.data1) data1 = value;
      else if (reg == r.context_id) context = value;
      else if (reg == r.ib_low) ib_low = value;
      else if (reg == r.ib_high) ib_high = value;
      else if (reg == r.ib_size) run_gpcom_ib(read_ib((uint64_t{ib_high} << 32) | ib_low, value));
      else if (reg == r.cmd) {
        if (value == r.fence) fence((uint64_t{data1 & 0xFF} << 32) | data0, context);
      } else if (reg != r.ib_vmid && reg != r.no_op) {
        ++unknown;
      }
    }
  }

  void run_gpcom_ib(const std::vector<uint32_t>& ib) {
    const IbRegs r = ib_regs(form_);
    uint32_t data0 = 0, data1 = 0;
    if (ib.size() % 16 != 0) ++unknown;   // 64-byte IB size alignment
    for (size_t i = 0; i + 1 < ib.size(); i += 2) {
      const uint32_t header = ib[i], value = ib[i + 1];
      const uint32_t reg = header & 0xFFFF;
      if ((header >> 16) != 0) ++unknown;
      else if (reg == r.data0) data0 = value;
      else if (reg == r.data1) data1 = value;
      else if (reg == r.cmd) {
        if (on_buffer) on_buffer(value >> 1, (uint64_t{data1} << 32) | data0);
      } else if (reg == r.engine_cntl) {
        if (value == 1 && on_start) on_start();
      } else if (reg != r.no_op) {
        ++unknown;
      }
    }
  }

  void run_unified_ring(const std::vector<uint32_t>& words) {
    for (size_t i = 0; i < words.size();) {
      switch (words[i]) {
        case 0x0: i += 1; break;                                                       // NO_OP
        case 0x4: i += 1; break;                                                       // TRAP
        case 0x2: {                                                                    // IB: vmid, lo, hi, dwords
          const uint64_t address = (uint64_t{at(words, i + 3)} << 32) | at(words, i + 2);
          run_unified_ib(read_ib(address, at(words, i + 4)));
          i += 5;
          break;
        }
        case 0x3:                                                                      // FENCE: lo, hi, seq
          fence((uint64_t{at(words, i + 2)} << 32) | at(words, i + 1), at(words, i + 3));
          i += 4;
          break;
        default: ++unknown; i += 1; break;
      }
    }
  }

  // The command of each rvcn_decode_buffer_t slot (RDECODE_CMD_*; luma histogram, scaler coefficients and target and the MPEG-2 slots have
  // none: 0xFFFF).
  static constexpr uint32_t kSlotCommand[16] = {0x0, 0x1, 0x2, 0x5, 0x100, 0x206, 0x3, 0xFFFF, 0x4, 0xFFFF, 0x204, 0xFFFF, 0x700, 0xFFFF, 0xFFFF, 0xFFFF};
  static constexpr uint32_t kSlotFlag[16] = {0x1, 0x2, 0x8, 0x100000, 0x4, 0x800, 0x10, 0x80000, 0x1000, 0x8000, 0x200, 0x400, 0x40000, 0x20, 0x40, 0x80};

  void run_unified_ib(const std::vector<uint32_t>& ib) {
    // (signature: 0x10, 0x30000002, checksum, n), engine info: 0x10, 0x30000001, 3 (decode), size; then {140, 1, buffer}.
    size_t i = 0;
    if (at(ib, 1) == 0x30000002u) {
      uint32_t sum = 0;
      const uint32_t n = at(ib, 3);
      if (n + 4 != ib.size()) ++unknown;
      for (size_t k = 4; k < ib.size(); ++k) sum += ib[k];
      if (sum != at(ib, 2)) ++unknown;
      i = 4;
    }
    if (at(ib, i + 1) != 0x30000001u || at(ib, i + 2) != 3) ++unknown;
    i += 4;
    if (at(ib, i) != 140 || at(ib, i + 1) != 1) {
      ++unknown;
      return;
    }
    i += 2;
    last_flags = at(ib, i);
    uint32_t flags = 0;
    for (uint32_t s = 0; s < 16; ++s) {
      last_slots[s] = (uint64_t{at(ib, i + 1 + 2 * s)} << 32) | at(ib, i + 2 + 2 * s);
      if (last_slots[s] != 0) flags |= kSlotFlag[s];
    }
    if (flags != last_flags) ++unknown;
    if (ib.size() != i + 33) ++unknown;
    for (uint32_t s = 0; s < 16; ++s)
      if (last_slots[s] != 0 && on_buffer) on_buffer(kSlotCommand[s], last_slots[s]);
    // The package has no start of its own: the firmware acts on the message's type (on_start() reads it, as on the GPCOM form after
    // ENGINE_CNTL; a create or destroy message is acted on in on_buffer()).
    if (on_start) on_start();
  }

  RegisterModel& mmio_;
  uint64_t rptr_offset_;
  Form form_;
  RingRegs ring_regs_;
  const uint32_t* ring_;
  uint32_t ring_dwords_;
};

}  // namespace drivertest
