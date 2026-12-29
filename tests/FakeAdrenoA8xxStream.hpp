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

// A model of the A8xx CP register file for the 3D-state tests: it walks a PM4 stream (type 4 register writes, type 7 packets) decoded with the
// A8xx header rules, keeps the register file and every write in order, and logs every packet and every draw with the registers at that point.
// It refuses a truncated or malformed packet, and a write to a register the kernel owns on A8xx (AdrenoA8xx.md section 11), so a stream that
// would break that rule fails the test. Shaders are not run.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxUserInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "ObjectContainer/List.hpp"

namespace drivertest {

class FakeA8xxStreamModel {
 public:
  struct Op {
    uint8_t opcode = 0;
    std::vector<uint32_t> payload;
  };
  struct Draw {
    std::vector<uint32_t> payload;
    std::map<uint32_t, uint32_t> regs;
  };

  std::map<uint32_t, uint32_t> regs;
  std::vector<Op> ops;
  std::vector<Draw> draws;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  const char* error = nullptr;

  uint32_t reg(uint32_t r) const {
    auto it = regs.find(r);
    return it == regs.end() ? 0 : it->second;
  }
  bool has(uint32_t r) const { return regs.count(r) != 0; }
  uint64_t reg64(uint32_t r) const { return reg(r) | uint64_t{reg(r + 1)} << 32; }
  size_t count_ops(uint8_t opcode) const {
    size_t n = 0;
    for (const Op& o : ops) n += o.opcode == opcode;
    return n;
  }
  size_t count_writes(uint32_t r) const {
    size_t n = 0;
    for (const auto& w : writes) n += w.first == r;
    return n;
  }

  bool run(const List<uint32_t>& stream) {
    std::vector<uint32_t> words(stream.count());
    for (uint64_t i = 0; i < stream.count(); ++i) words[i] = stream[i];
    return run(words.data(), words.size());
  }

  bool run(const uint32_t* words, size_t count) {
    size_t i = 0;
    while (i < count) {
      const hardware::adreno_cs::PacketHeader h = hardware::adreno_cs::decode_header(hardware::adreno_cs::Generation::A8xx, words[i]);
      if (!h.ok() || h.total_dwords() > count - i) return fail("bad packet");
      const uint32_t* p = words + i + 1;
      if (h.is_register_write()) {
        for (uint32_t k = 0; k < h.count; ++k) {
          if (hardware::adreno_a8xx::kernel_owned(h.reg + k)) return fail("write to a kernel-owned register");
          regs[h.reg + k] = p[k];
          writes.push_back({h.reg + k, p[k]});
        }
      } else if (h.is_opcode()) {
        Op op;
        op.opcode = h.opcode;
        op.payload.assign(p, p + h.count);
        ops.push_back(op);
        if (h.opcode == hardware::adreno_a8xx::hw::adreno_pm4_type3_packets::kCpDrawIndxOffset) {
          if (op.payload.size() != 3 && op.payload.size() != 7) return fail("bad draw");
          draws.push_back(Draw{op.payload, regs});
        }
      } else {
        return fail("unexpected packet type");
      }
      i += h.total_dwords();
    }
    return true;
  }

 private:
  bool fail(const char* why) {
    error = why;
    return false;
  }
};

}  // namespace drivertest
