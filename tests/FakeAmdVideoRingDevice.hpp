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

// A model of an AMD video engine's ring front end for the host tests of AmdVideoRing and AmdVideoPowerManager: when the write pointer
// moves (a register write or a doorbell), it walks the ring from its read pointer to the new write pointer, in the ring's own packet
// language (docs/Hardware/AMD/VideoCodecs.md 10.2, 10.5, 10.8.2), performs the fence memory writes in DMA memory, the ring-test register
// writes and the END of the encode rings, and moves the read pointer. A stalled engine (`stalled`) reads nothing: the read pointer stays.
// Every packet it does not understand is counted in `unknown` (a test expects 0).
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoRing.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdVideoRingDevice {
 public:
  FakeAmdVideoRingDevice(RegisterModel& mmio, hardware::amd_video::reg::Reg rptr, hardware::amd_video::AmdVideoRing& ring)
      : mmio_(mmio), rptr_offset_(uint64_t{rptr.dword} * 4), ring_(ring) {}

  bool stalled = false;
  uint32_t unknown = 0, fences_written = 0, ibs = 0, ends = 0, flush_writes = 0;
  uint64_t last_ib = 0;
  std::vector<uint32_t> sequences;
  // The register a ring test writes through the ring (decode: the PACKET0 offset; JPEG: the JPEG_PITCH internal offset) and the MMIO
  // register it lands in.
  uint32_t test_packet_reg = 0;
  uint64_t test_mmio_offset = 0;

  // The new write pointer (dwords): runs the ring up to it.
  void kick(uint32_t wptr) {
    if (stalled) return;
    const uint32_t mask = ring_.dwords() - 1;
    uint32_t rptr = static_cast<uint32_t>(mmio_.peek(rptr_offset_)) & mask;
    words_.clear();
    while (rptr != (wptr & mask)) {
      words_.push_back(ring_.contents()[rptr]);
      rptr = (rptr + 1) & mask;
    }
    run();
    mmio_.poke(rptr_offset_, rptr);
  }

 private:
  void write_memory(uint64_t address, uint32_t value) {
    memcpy(hardware::driver::dma_pointer(address), &value, 4);
    ++fences_written;
    sequences.push_back(value);
  }
  uint32_t at(size_t i) const { return i < words_.size() ? words_[i] : 0; }

  void run() {
    using namespace hardware::amd_video;
    switch (ring_.flavor()) {
      case RingFlavor::Decode: run_decode(); break;
      case RingFlavor::Jpeg:
      case RingFlavor::Jpeg10: run_jpeg(); break;
      default: run_encode(); break;
    }
  }

  void run_decode() {
    using namespace hardware::amd_video;
    // The registers come from the ring's setup through the packets themselves: the model keeps the last value of every register.
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    for (size_t i = 0; i < words_.size();) {
      const uint32_t header = words_[i];
      if (header == kPacket2) {
        ++i;
        continue;
      }
      if ((header >> 30) != 0 || ((header >> 16) & 0x3FFF) != 0) {
        ++unknown;
        ++i;
        continue;
      }
      writes.emplace_back(header & 0xFFFF, at(i + 1));
      i += 2;
    }
    uint32_t context = 0, data0 = 0, data1 = 0, ib_low = 0, ib_high = 0;
    for (auto [reg, value] : writes) {
      if (reg == decode_.context_id) context = value;
      else if (reg == decode_.data0) data0 = value;
      else if (reg == decode_.data1) data1 = value;
      else if (reg == decode_.ib_low) ib_low = value;
      else if (reg == decode_.ib_high) ib_high = value;
      else if (reg == decode_.ib_size) {
        ++ibs;
        last_ib = (uint64_t{ib_high} << 32) | ib_low;
      } else if (reg == decode_.cmd) {
        uint32_t fence = 0;
        (void)gpcom_value(decode_.vcn_commands, DecodeCommand::Fence, &fence);
        if (value == fence) write_memory((uint64_t{data1 & 0xFF} << 32) | data0, context);
      } else if (test_packet_reg != 0 && reg == test_packet_reg) {
        mmio_.poke(test_mmio_offset, value);
      }
    }
  }

  void run_encode() {
    using namespace hardware::amd_video;
    const bool vce_physical = ring_.flavor() == RingFlavor::Vce;
    for (size_t i = 0; i < words_.size();) {
      const uint32_t command = words_[i];
      switch (command) {
        case enc::kNoOp: i += 1; break;
        case enc::kEnd: ++ends; i += 1; break;
        case enc::kTrap: i += 1; break;
        case enc::kIb:
          ++ibs;
          if (vce_physical) {
            last_ib = (uint64_t{at(i + 2)} << 32) | at(i + 1);
            i += 4;
          } else {
            last_ib = (uint64_t{at(i + 3)} << 32) | at(i + 2);
            i += 5;
          }
          break;
        case enc::kIbVm:
          ++ibs;
          last_ib = (uint64_t{at(i + 3)} << 32) | at(i + 2);
          i += 5;
          break;
        case enc::kFence:
          write_memory((uint64_t{at(i + 2)} << 32) | at(i + 1), at(i + 3));
          i += 4;
          break;
        case enc::kVcnRegWrite:
        case enc::kVce4RegWrite: ++flush_writes; i += 3; break;
        case enc::kVcnRegWait:
        case enc::kVce4RegWait: i += 4; break;
        case enc::kUpdatePtb: ++flush_writes; i += 3; break;
        case enc::kFlushTlb: ++flush_writes; i += 2; break;
        default: ++unknown; i += 1; break;
      }
    }
  }

  void run_jpeg() {
    using namespace hardware::amd_video;
    uint32_t data0 = 0, wr_low = 0, wr_high = 0;
    for (size_t i = 0; i + 1 < words_.size(); i += 2) {
      const uint32_t header = words_[i], value = words_[i + 1];
      const uint32_t reg = header & 0x3FFFF, type = header >> 28;
      if (type == pj::kType0) {
        if (reg == jpeg_.gpcom_data0) data0 = value;
        else if (reg == jpeg_.mem_wr_low) wr_low = value;
        else if (reg == jpeg_.mem_wr_high) wr_high = value;
        else if (reg == jpeg_.ib_size) ++ibs;
        else if (test_packet_reg != 0 && reg == test_packet_reg) mmio_.poke(test_mmio_offset, value);
      } else if (type == pj::kType4 && reg == jpeg_.gpcom_cmd) {
        write_memory((uint64_t{wr_high} << 32) | wr_low, data0);
      }
    }
  }

 public:
  // The registers the packets name (set by the test from the same tables it gave the ring).
  hardware::amd_video::DecodeRingRegs decode_;
  struct JpegNames {
    uint32_t gpcom_data0 = 0, mem_wr_low = 0, mem_wr_high = 0, gpcom_cmd = 0, ib_size = 0;
  } jpeg_;

 private:
  RegisterModel& mmio_;
  uint64_t rptr_offset_;
  hardware::amd_video::AmdVideoRing& ring_;
  std::vector<uint32_t> words_;
};

}  // namespace drivertest
