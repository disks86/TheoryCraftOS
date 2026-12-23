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

// A model of a VCE encode engine for the host tests of AmdVideoVceEncodeBridge and the encode sessions over it: the ring front end of a VCE
// ring (the command words of docs/Hardware/AMD/VideoCodecs.md 10.5: NO_OP, END, IB with address low, high and length in physical mode, IB_VM
// with VMID, low, high, length in VM mode, FENCE low, high, sequence, TRAP, UPDATE_PTB, FLUSH_TLB, and the VCE 4 register write and wait),
// and the firmware's reading of a task IB (VideoCodecs.EncodeCommands.md part 3: `[size in bytes][command id][payload]` packets; session
// 0x00000001 with the handle; create 0x01000001 with the aligned width and height in dwords 6 and 7; destroy 0x02000001; bitstream
// 0x05000004 with the address hi, lo in dwords 2, 3 and the size in 4; feedback 0x05000005 with the address hi, lo in 2, 3; encode
// 0x03000001 with the luma address hi, lo in 9, 10, the chroma address in 11, 12, the luma rows in 13, the luma and chroma pitch in 14
// and 15, the picture type in 25 and the IDR flag in 26). Every number here is written out from the document, independently of the code
// under test.
//
// When the write pointer moves, the model walks the ring from its read pointer, reads each IB from DMA memory and runs its tasks: an encode
// packet calls on_encode() with the picture's addresses, which returns the bytes of bitstream the stand-in wrote (0: none); after the IB
// the firmware writes the feedback of 10.6 (dword 1 non-zero when there is a bitstream, dword 4 its size, dword 9 its offset 0) to the
// feedback buffer of the IB's last feedback packet. Then it writes the fence and moves the read pointer. A stalled engine reads nothing.
// Every word or packet it does not understand is counted in `unknown` (a test expects 0).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdVideoVceEngine {
 public:
  enum class Mode { Physical, Vm };

  struct Encode {
    uint32_t handle = 0;
    uint32_t width = 0, height = 0;          // from the session's create packet (aligned to 16)
    uint64_t luma = 0, chroma = 0;           // the input picture
    uint32_t rows = 0, luma_pitch = 0, chroma_pitch = 0;
    uint32_t picture_type = 0;
    bool idr = false;
    uint64_t bitstream = 0;
    uint32_t bitstream_bytes = 0;
  };

  FakeAmdVideoVceEngine(RegisterModel& mmio, uint64_t rptr_offset, Mode mode, const uint32_t* ring_words, uint32_t ring_dwords)
      : mmio_(mmio), rptr_offset_(rptr_offset), mode_(mode), ring_(ring_words), ring_dwords_(ring_dwords) {}

  bool stalled = false;
  uint32_t unknown = 0, jobs = 0, fences = 0, traps = 0, ends = 0;
  int creates = 0, destroys = 0, encodes = 0;
  std::vector<std::vector<uint32_t>> ibs;   // every IB, as the engine read it
  std::vector<uint32_t> ib_vmids;           // the VMID of each IB (0 in physical mode)
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> sessions;   // handle -> (width, height) of the created sessions
  // The engine's view of `bytes` at `address` (nullptr: the engine faults; counted in `unknown`).
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> memory;
  std::function<uint32_t(const Encode&)> on_encode;

  void kick(uint32_t wptr) {
    if (stalled) return;
    const uint32_t mask = ring_dwords_ - 1;
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(rptr_offset_)) & mask;
    std::vector<uint32_t> words;
    while (rptr != (wptr & mask)) {
      words.push_back(ring_[rptr]);
      rptr = (rptr + 1) & mask;
    }
    run_ring(words);
    mmio_.poke(rptr_offset_, rptr);
  }

 private:
  static uint32_t at(const std::vector<uint32_t>& w, size_t i) { return i < w.size() ? w[i] : 0; }

  void run_ring(const std::vector<uint32_t>& words) {
    for (size_t i = 0; i < words.size();) {
      switch (words[i]) {
        case 0x0: i += 1; break;                // NO_OP
        case 0x1: ++ends; i += 1; break;        // END
        case 0x4: ++traps; i += 1; break;       // TRAP
        case 0x2:                               // IB (physical mode): lo, hi, dwords
          if (mode_ != Mode::Physical) ++unknown;
          run_ib((uint64_t{at(words, i + 2)} << 32) | at(words, i + 1), at(words, i + 3), 0);
          i += 4;
          break;
        case 0x102:                             // IB_VM: vmid, lo, hi, dwords
          if (mode_ != Mode::Vm) ++unknown;
          run_ib((uint64_t{at(words, i + 3)} << 32) | at(words, i + 2), at(words, i + 4), at(words, i + 1));
          i += 5;
          break;
        case 0x3: {                             // FENCE: lo, hi, seq
          const uint32_t seq = at(words, i + 3);
          memcpy(hardware::driver::dma_pointer((uint64_t{at(words, i + 2)} << 32) | at(words, i + 1)), &seq, 4);
          ++fences;
          i += 4;
          break;
        }
        case 0x107: i += 3; break;              // UPDATE_PTB: vmid, pd >> 12
        case 0x108: i += 2; break;              // FLUSH_TLB: vmid
        case 0x109: i += 3; break;              // VCE 4 REG_WRITE: reg << 2, value
        case 0x10a: i += 4; break;              // VCE 4 REG_WAIT: reg << 2, mask, value
        default: ++unknown; i += 1; break;
      }
    }
  }

  uint8_t* view(uint64_t address, uint64_t bytes) {
    uint8_t* p = memory ? memory(address, bytes) : nullptr;
    if (!p) ++unknown;
    return p;
  }

  void run_ib(uint64_t address, uint32_t dwords, uint32_t vmid) {
    std::vector<uint32_t> ib(dwords);
    if (dwords) memcpy(ib.data(), hardware::driver::dma_pointer(address), uint64_t{dwords} * 4);
    ibs.push_back(ib);
    ib_vmids.push_back(vmid);
    ++jobs;
    uint32_t handle = 0;
    uint64_t feedback = 0, bitstream = 0;
    uint32_t bitstream_bytes = 0, written = 0;
    bool encoded = false;
    for (size_t i = 0; i < ib.size();) {
      const uint32_t len = ib[i];
      if (len < 8 || len % 4 != 0 || len / 4 > ib.size() - i) {
        ++unknown;
        return;
      }
      const uint32_t id = ib[i + 1];
      auto word = [&](uint32_t k) { return k < len / 4 ? ib[i + k] : (++unknown, 0u); };
      switch (id) {
        case 0x00000001: handle = word(2); break;
        case 0x00000002: break;   // task info
        case 0x01000001:
          sessions[handle] = {word(6), word(7)};
          ++creates;
          break;
        case 0x02000001:
          if (sessions.erase(handle) == 0) ++unknown;
          ++destroys;
          break;
        case 0x04000001:
        case 0x04000002:
        case 0x04000005:
        case 0x04000007:
        case 0x04000008:
        case 0x04000009:
        case 0x05000001:   // context buffer
        case 0x05000002:
        case 0x05000009:
        case 0x0500000c:
        case 0x0500000d: break;
        case 0x05000004:
          bitstream = (uint64_t{word(2)} << 32) | word(3);
          bitstream_bytes = word(4);
          break;
        case 0x05000005: feedback = (uint64_t{word(2)} << 32) | word(3); break;
        case 0x03000001: {
          const auto s = sessions.find(handle);
          if (s == sessions.end()) {
            ++unknown;
            break;
          }
          Encode e;
          e.handle = handle;
          e.width = s->second.first;
          e.height = s->second.second;
          e.luma = (uint64_t{word(9)} << 32) | word(10);
          e.chroma = (uint64_t{word(11)} << 32) | word(12);
          e.rows = word(13);
          e.luma_pitch = word(14);
          e.chroma_pitch = word(15);
          e.picture_type = word(25);
          e.idr = word(26) != 0;
          e.bitstream = bitstream;
          e.bitstream_bytes = bitstream_bytes;
          ++encodes;
          encoded = true;
          if (on_encode) written = on_encode(e);
          break;
        }
        default: ++unknown; break;
      }
      i += len / 4;
    }
    if (!encoded || feedback == 0) return;
    // 10.6: dword 1 non-zero once the task finished with data, the size is dword 4 - dword 9.
    uint8_t* fb = view(feedback, 40);
    if (!fb) return;
    const uint32_t words[10] = {0, written != 0 ? 1u : 0u, 0, 0, written, 0, 0, 0, 0, 0};
    memcpy(fb, words, sizeof(words));
  }

  RegisterModel& mmio_;
  uint64_t rptr_offset_;
  Mode mode_;
  const uint32_t* ring_;
  uint32_t ring_dwords_;

 public:
  // For on_encode(): the engine's view of memory, counting faults.
  uint8_t* engine_view(uint64_t address, uint64_t bytes) { return view(address, bytes); }
};

}  // namespace drivertest
