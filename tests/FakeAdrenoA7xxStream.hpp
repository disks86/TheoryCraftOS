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

// A model of the A7xx CP and RB for the 3D-path tests: it walks a PM4 stream (type 4 register writes, type 7 packets) and the IB2s it calls,
// keeps the register file, logs every packet, every draw (with the registers at that point) and every CCU_RESOLVE, and carries out the resolves
// on a GMEM array and on GPU memory the test provides: LOAD copies a system surface's bin into GMEM, CLEAR fills the bin with the clear value,
// STORE copies the bin back. System surfaces are linear or TILE6_3; the TILE6_3 addressing here is written independently from
// docs/Hardware/Qualcomm/AdrenoA6xx.md 9.4 (4- and 8-channel macrotiles, no bank swizzle), so the unit's layout code is checked against it.
// Shaders are not run.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace drivertest {

class FakeA7xxStreamModel {
 public:
  struct Op {
    uint8_t opcode = 0;
    std::vector<uint32_t> payload;
    uint32_t depth = 0;   // 0 the stream given to run(), 1 an IB2 it called
  };
  struct Draw {
    std::vector<uint32_t> payload;
    std::map<uint32_t, uint32_t> regs;
  };
  struct Resolve {
    uint32_t type = 0, buffer_id = 0, clear_mask = 0;
    bool depth = false;
    uint32_t gmem_base = 0, format = 0, tile_mode = 0, swap = 0;
    uint64_t system_base = 0;
    uint32_t pitch = 0;
    uint32_t clear[4] = {};
    uint32_t window_x = 0, window_y = 0;
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // the window scissor
  };

  // GPU memory: returns a host pointer to `bytes` bytes at `address`, or null when they are not all mapped.
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> memory;
  std::vector<uint8_t> gmem;
  bool eight_channel = false;   // the TILE6_3 macrotile mode of the system surfaces

  std::map<uint32_t, uint32_t> regs;
  std::vector<Op> ops;
  std::vector<Draw> draws;
  std::vector<Resolve> resolves;
  std::vector<std::pair<uint32_t, uint32_t>> writes;   // every register write in order
  const char* error = nullptr;

  explicit FakeA7xxStreamModel(uint32_t gmem_bytes = 0) : gmem(gmem_bytes, 0) {}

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
  size_t count_events(uint8_t event) const {
    size_t n = 0;
    for (const Op& o : ops) n += o.opcode == hardware::adreno_cs::op::kCpEventWrite7 && !o.payload.empty() && (o.payload[0] & 0xff) == event;
    return n;
  }
  // Index of the first op with this opcode (and first payload word) at or after `from`; ops.size() when none.
  size_t find_op(uint8_t opcode, size_t from = 0) const {
    for (size_t i = from; i < ops.size(); ++i)
      if (ops[i].opcode == opcode) return i;
    return ops.size();
  }

  bool run(const uint32_t* words, size_t count, uint32_t depth = 0) {
    size_t i = 0;
    while (i < count) {
      const hardware::adreno_cs::PacketHeader h = hardware::adreno_cs::decode_header(hardware::adreno_cs::Generation::A7xx, words[i]);
      if (!h.ok() || i + h.total_dwords() > count) return fail("bad packet");
      const uint32_t* p = words + i + 1;
      if (h.is_register_write()) {
        for (uint32_t k = 0; k < h.count; ++k) {
          regs[h.reg + k] = p[k];
          writes.push_back({h.reg + k, p[k]});
        }
      } else {
        Op op;
        op.opcode = h.opcode;
        op.payload.assign(p, p + h.count);
        op.depth = depth;
        ops.push_back(op);
        if (!execute(op, depth)) return false;
      }
      i += h.total_dwords();
    }
    return true;
  }

 private:
  bool fail(const char* why) {
    if (!error) error = why;
    return false;
  }

  bool execute(const Op& op, uint32_t depth) {
    namespace op_ = hardware::adreno_cs::op;
    if (op.opcode == op_::kCpIndirectBuffer) {
      if (op.payload.size() != 3) return fail("CP_INDIRECT_BUFFER size");
      if (depth >= 1) return fail("IB3");
      const uint64_t address = op.payload[0] | uint64_t{op.payload[1]} << 32;
      const uint32_t dwords = op.payload[2] & 0xfffff;
      if (!memory) return fail("no memory");
      const uint8_t* host = memory(address, uint64_t{dwords} * 4);
      if (!host) return fail("IB outside memory");
      std::vector<uint32_t> ib(dwords);
      memcpy(ib.data(), host, uint64_t{dwords} * 4);
      return run(ib.data(), ib.size(), depth + 1);
    }
    if (op.opcode == op_::kCpDrawIndxOffset) {
      draws.push_back({op.payload, regs});
      return true;
    }
    if (op.opcode == op_::kCpEventWrite7 && !op.payload.empty() && (op.payload[0] & 0xff) == hardware::adreno_cs::event::kCcuResolve) return resolve();
    return true;
  }

  static uint32_t cpp_of(uint32_t format) {
    switch (format) {
      case 0x05: return 1;    // FMT6_8_UINT
      case 0x30: return 4;    // FMT6_8_8_8_8_UNORM
      case 0x4a: return 4;    // FMT6_32_FLOAT
      default: return 0;
    }
  }

  // AdrenoA6xx.md 9.4, written out again: the 256-byte block, bit interleave, macrotile terms.
  bool tiled_offset(uint32_t cpp, uint32_t pitch, uint32_t x, uint32_t y, uint64_t* offset) const {
    uint32_t bw = 0, bh = 0;
    switch (cpp) {
      case 1: bw = 32, bh = 8; break;
      case 2: bw = 32, bh = 4; break;
      case 4: bw = 16, bh = 4; break;
      case 8: bw = 8, bh = 4; break;
      case 16: bw = 4, bh = 4; break;
      default: return false;
    }
    const uint32_t px = x % bw, py = y % bh;
    // Bits: x0 y0 x1 y1 x2 x3 x4 y2, a bit dropped when the block has no such coordinate bit.
    struct Bit { bool is_x; uint32_t n; };
    const Bit order[8] = {{true, 0}, {false, 0}, {true, 1}, {false, 1}, {true, 2}, {true, 3}, {true, 4}, {false, 2}};
    uint32_t pixel = 0, out = 0;
    for (const Bit& b : order) {
      const uint32_t limit = b.is_x ? bw : bh;
      if ((1u << b.n) >= limit) continue;
      pixel |= (((b.is_x ? px : py) >> b.n) & 1u) << out++;
    }
    const uint32_t bx = x / bw, by = y / bh;
    uint32_t xt = ((bx & 1) * 7) ^ ((bx >> 1) << 3);
    if (cpp < 16) xt ^= eight_channel ? (bx & 6) : (bx & 2);
    uint32_t yt = ((by & 1) * 6) ^ (((by >> 1) & 1) * 3);
    if (eight_channel && cpp < 16) yt ^= by & 4;
    const uint32_t stride = pitch / (4 * bw * cpp);
    *offset = uint64_t{xt ^ yt} * 256 + uint64_t{by >> 2} * stride * 4096 + uint64_t{pixel} * cpp;
    return true;
  }

  bool resolve() {
    namespace r = hardware::adreno_a7xx::reg::gpu;
    Resolve rs;
    const uint32_t operation = reg(r::kRbResolveOperation);
    rs.type = r::kRbResolveOperation_Type.take(operation);
    rs.depth = r::kRbResolveOperation_Depth.take(operation) != 0;
    rs.clear_mask = r::kRbResolveOperation_ClearMask.take(operation);
    rs.buffer_id = r::kRbResolveOperation_BufferId.take(operation);
    rs.gmem_base = reg(r::kRbResolveGmemBufferBase);
    const uint32_t info = reg(r::kRbResolveSystemBufferInfo);
    rs.format = r::kRbResolveSystemBufferInfo_ColorFormat.take(info);
    rs.tile_mode = r::kRbResolveSystemBufferInfo_TileMode.take(info);
    rs.swap = r::kRbResolveSystemBufferInfo_ColorSwap.take(info);
    rs.system_base = reg64(r::kRbResolveSystemBufferBase);
    rs.pitch = reg(r::kRbResolveSystemBufferPitch);
    for (uint32_t k = 0; k < 4; ++k) rs.clear[k] = reg(r::kRbResolveClearColorDw0 + k);
    const uint32_t window = reg(r::kRbResolveWindowOffset);
    rs.window_x = window & 0x3fff;
    rs.window_y = (window >> 16) & 0x3fff;
    const uint32_t tl = reg(r::kGrasScWindowScissorTl), br = reg(r::kGrasScWindowScissorBr);
    rs.x0 = tl & 0x3fff, rs.y0 = (tl >> 16) & 0x3fff, rs.x1 = br & 0x3fff, rs.y1 = (br >> 16) & 0x3fff;
    resolves.push_back(rs);

    const uint32_t cpp = cpp_of(rs.format);
    if (cpp == 0) return fail("resolve format");
    const uint32_t cntl3 = reg(r::kRbResolveCntl3);
    const uint32_t bin_w = r::kRbResolveCntl3_Binw.take(cntl3) * 32;
    const uint32_t blit_br = reg(r::kRbResolveCntl2);
    const uint32_t bx1 = blit_br & 0x3fff, by1 = (blit_br >> 16) & 0x3fff;
    if (bin_w == 0) return fail("no bin size");
    for (uint32_t y = rs.y0; y <= rs.y1 && y <= by1; ++y) {
      for (uint32_t x = rs.x0; x <= rs.x1 && x <= bx1; ++x) {
        const uint64_t g = rs.gmem_base + (uint64_t{y - rs.window_y} * bin_w + (x - rs.window_x)) * cpp;
        if (g + cpp > gmem.size()) return fail("GMEM overflow");
        if (rs.type == 2) {   // CLEAR
          for (uint32_t b = 0; b < cpp; ++b) gmem[g + b] = static_cast<uint8_t>(rs.clear[0] >> (8 * b));
          continue;
        }
        uint64_t s = 0;
        if (rs.tile_mode == 0) s = uint64_t{y} * rs.pitch + uint64_t{x} * cpp;
        else if (!tiled_offset(cpp, rs.pitch, x, y, &s)) return fail("tile");
        if (!memory) return fail("no memory");
        uint8_t* host = memory(rs.system_base + s, cpp);
        if (!host) return fail("resolve outside memory");
        // GMEM holds the components in WZYX order; the system surface in its swap's (WXYZ: red and blue exchanged).
        if (rs.swap != 0 && !(rs.swap == 1 && cpp == 4)) return fail("resolve swap");
        uint8_t* from = rs.type == 3 ? host : &gmem[g];
        uint8_t* to = rs.type == 3 ? &gmem[g] : host;
        if (rs.type != 3 && rs.type != 0) return fail("resolve type");
        for (uint32_t b = 0; b < cpp; ++b) to[b] = from[rs.swap == 1 ? (b == 0 ? 2 : b == 2 ? 0 : b) : b];
      }
    }
    return true;
  }
};

}  // namespace drivertest
