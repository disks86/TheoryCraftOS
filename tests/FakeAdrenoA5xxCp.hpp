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

// A model of the A5xx command processor's ring fetch for host tests of AdrenoA5xxCp (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 steps 26 to 38, 10).
//
// Assumptions of this model:
//   - A write of CP_RB_WPTR makes the CP fetch ring 0 from CP_RB_BASE (32 KiB, 8192 dwords) between its read pointer and the new write pointer at
//     once, inside the write. Ring switches are not modelled: the fetched ring is always the one at CP_RB_BASE.
//   - Type-7 and type-4 headers are decoded for their length only (bits 13:0 and 6:0); every packet is recorded with its payload. Indirect
//     buffers are not followed.
//   - After the fetch the read pointer equals the write pointer: CP_RB_RPTR reads it, and each CP_WHERE_AM_I seen in the batch makes the CP
//     write it to the packet's address.
//   - `stall_after` batches: the CP stops fetching (the read pointer stays), for the "ring did not drain" path. `busy` keeps RBBM_STATUS busy.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace drivertest {

class FakeAdrenoA5xxCp {
 public:
  struct Packet {
    uint8_t type;      // 7 or 4
    uint32_t code;     // the opcode (type 7) or first register (type 4)
    std::vector<uint32_t> payload;
  };

  FakeAdrenoA5xxCp(RegisterModel& gpu, FakeAdrenoA5xxGpuMap& map) : gpu_(gpu), map_(map) {
    using namespace hardware::adreno_a5xx;
    gpu_.define(reg::byte(reg::kCpRbWptr)).on_write([this](uint64_t value) { fetch(static_cast<uint32_t>(value)); });
    gpu_.define(reg::byte(reg::kRbbmStatus)).on_read([this](uint64_t v) { return busy ? uint64_t{0x80000000} : v; });
  }

  int stall_after = -1;   // batches fetched before the CP stops (-1: never)
  bool busy = false;
  uint32_t batches = 0, faults = 0, bad_headers = 0;
  std::vector<Packet> packets;

  // The packets of type 7 with this opcode.
  std::vector<const Packet*> find(uint8_t opcode) const {
    std::vector<const Packet*> out;
    for (const Packet& p : packets)
      if (p.type == 7 && p.code == opcode) out.push_back(&p);
    return out;
  }
  // Index of the first packet (from `from`) with this opcode, or -1.
  int index_of(uint8_t opcode, size_t from = 0) const {
    for (size_t i = from; i < packets.size(); ++i)
      if (packets[i].type == 7 && packets[i].code == opcode) return static_cast<int>(i);
    return -1;
  }

 private:
  static constexpr uint32_t kRingDwords = 8192;
  void fetch(uint32_t wptr) {
    using namespace hardware::adreno_a5xx;
    if (stall_after >= 0 && batches >= static_cast<uint32_t>(stall_after)) return;
    ++batches;
    const uint64_t base = gpu_.peek(reg::byte(reg::kCpRbBase)) | gpu_.peek(reg::byte(reg::kCpRbBase) + 4) << 32;
    const uint8_t* ring = map_.translate(base, kRingDwords * 4);
    if (!ring) {
      ++faults;
      return;
    }
    auto dword = [&](uint32_t i) {
      uint32_t v = 0;
      memcpy(&v, ring + uint64_t{i % kRingDwords} * 4, 4);
      return v;
    };
    std::vector<uint64_t> where;
    uint32_t pos = rptr_;
    while (pos != wptr % kRingDwords) {
      const uint32_t h = dword(pos);
      Packet p;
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
        break;
      }
      for (uint32_t i = 0; i < count; ++i) p.payload.push_back(dword(pos + 1 + i));
      pos = (pos + 1 + count) % kRingDwords;
      if (p.type == 7 && p.code == 0x62 && p.payload.size() == 2) where.push_back(p.payload[0] | uint64_t{p.payload[1]} << 32);
      packets.push_back(std::move(p));
    }
    rptr_ = wptr % kRingDwords;
    gpu_.poke(reg::byte(reg::kCpRbRptr), rptr_);
    for (uint64_t address : where) {
      uint8_t* shadow = map_.translate(address, 4);
      if (!shadow) {
        ++faults;
        continue;
      }
      memcpy(shadow, &rptr_, 4);
    }
  }

  RegisterModel& gpu_;
  FakeAdrenoA5xxGpuMap& map_;
  uint32_t rptr_ = 0;
};

}  // namespace drivertest
