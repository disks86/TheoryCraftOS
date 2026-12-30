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

// One Sandy Bridge geometry-stage thread on the EU model, for the host tests of the unit's stream-output kernel (IntelGen6SolKernel) and
// the geometry stage of the 3D pipeline model (FakeIntelGen6Pipeline.hpp). Written from docs/Hardware/Intel/Gen6SandyBridge.md 11.8 and
// docs/Hardware/Intel/ExecutionUnitIsa.md 11.10.1, 11.11.4 and 11.12.10, not from the kernel generator.
//
// The ALU and the flags are those of the independent EU model tests/FakeIntelEuShaderMachine.hpp; this file adds what a geometry thread
// sends and the payload it starts with:
//   - the payload: r0 (DW2 the topology in bits 4:0 and the polygon edge bits 8 and 9, DW5 a thread ID), r1 the SVBI payload (SVBI 0 to 3
//     in DW0 to DW3, the maximum index of SVBI 0 in DW4) when the stage state enables it, then the input vertices from the dispatch GRF
//     start, `read_length` registers each, register r of a vertex holding VUE slots 2r (DW0 to DW3) and 2r + 1 (DW4 to DW7);
//   - SEND payloads in the MRF (a Gen6 SEND reads message registers, 11.10.1); every instruction NoMask, flow control by JMPI;
//   - the URB unit (SFID 6, Gen4 to Gen6 descriptor: opcode 3:0, global offset 9:4, swizzle 11:10, allocate 13, used 14, complete 15,
//     header 19, response length 24:20, message length 28:25): FF_SYNC (opcode 1 with allocate, message length 1, response length 1)
//     answers with the first output handle in DW0 and SVBI 0 to 3 in DW1 to DW4, once per thread and before any write; a block write
//     (opcode 0, no swizzle, a header and an even number of data registers on Gen6) writes rows offset + n of the entry whose handle is
//     header DW0, which the thread must own (from FF_SYNC or an allocating write) and which is not complete; "complete" finishes the entry
//     with header DW2 (bit 0 end, bit 1 start, bits 6:2 the topology); "allocate" answers a new handle; EOT needs "complete";
//   - the streamed vertex buffer write (render cache SFID 5, message type 13 in bits 16:13, binding table index 7:0, commit bit 17,
//     message length 1 with the header): DW0 onward of the header are written, as many as the binding's surface format has components,
//     to the buffer surface at entry DW5 (base + DW5 x pitch) when DW5 is below the surface's entry count (the surface's bounds check
//     drops it otherwise); the commit answers one register; the thread must read that register before it ends, and its last write before
//     the end must be a committed one (11.12.10).
// Assumptions: handles are 0x80000000 | 0x100 upwards (the handle-valid bit set); writes to an entry in any order until it is complete.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelEuShaderMachine.hpp"

namespace fake_gen6_gs {

using namespace hardware::intel_eu;
using fake_intel_eu_shader::Machine;
using fake_intel_eu_shader::Placed;

// A buffer surface of the GS binding table.
struct SvbSurface {
  uint64_t base = 0;
  uint32_t entries = 0, pitch = 0, components = 0;
};
// What the thread's streamed vertex buffer writes reach.
class SvbTargets {
 public:
  virtual ~SvbTargets() = default;
  virtual bool surface(uint32_t binding, SvbSurface* out) = 0;
  virtual bool write(uint64_t address, const void* data, uint32_t bytes) = 0;
};

struct OutputVertex {
  std::vector<uint32_t> rows;   // 8 dwords per URB row
  uint32_t dw2 = 0;             // header DW2 of the completing write
};

struct GsPayload {
  uint32_t r0_dw2 = 0;
  bool svbi_enabled = false;
  uint32_t svbi[4] = {}, max_index = 0;
  uint32_t grf_start = 2, read_length = 1;
  std::vector<std::vector<uint32_t>> vertices;   // per input vertex: 4 dwords per VUE slot
};

class GsThread {
 public:
  GsThread() : m(Generation::Gen6) {}

  Machine m;
  std::vector<OutputVertex> outputs;   // the completed entries in completion order
  uint32_t ff_syncs = 0, svb_writes = 0, svb_dropped = 0, commits = 0;
  uint32_t so_primitives_reported = 0;   // header DW2 bits 31:16 of an unused final write (the programmable GS's count)
  std::string error;

  bool fail(const std::string& why) {
    if (error.empty()) error = why;
    return false;
  }

  // Runs `code` (decoded, offsets in bytes) to its EOT with `payload`; the SVB writes go to `targets`.
  bool run(const std::vector<Placed>& code, const GsPayload& payload, SvbTargets& targets, uint32_t limit = 100000) {
    // (one GsThread runs many threads: everything a thread leaves is cleared)
    outputs.clear();
    entries_.clear();
    ff_syncs = svb_writes = svb_dropped = commits = so_primitives_reported = ff_sync_dw1 = 0;
    error.clear();
    pending_commit_ = -1;
    uncommitted_ = false;
    m.executed = 0;
    memset(m.grf, 0, sizeof(m.grf));
    memset(m.mrf, 0, sizeof(m.mrf));
    memset(m.flag, 0, sizeof(m.flag));
    m.error = nullptr;
    m.ended = false;
    m.dispatch = 0xF;
    for (uint32_t& w : m.wait) w = Machine::kActive;
    m.set_dword(0, 2, payload.r0_dw2);
    m.set_dword(0, 5, 0x2A);   // FFTID
    if (payload.svbi_enabled) {
      for (uint32_t i = 0; i < 4; ++i) m.set_dword(1, i, payload.svbi[i]);
      m.set_dword(1, 4, payload.max_index);
    }
    svbi_ = payload;
    for (size_t v = 0; v < payload.vertices.size(); ++v) {
      for (uint32_t r = 0; r < payload.read_length; ++r) {
        const uint32_t reg = payload.grf_start + uint32_t(v) * payload.read_length + r;
        if (reg >= 128) return fail("the GS payload leaves the GRF");
        for (uint32_t d = 0; d < 8; ++d) {
          const size_t at = size_t(r) * 8 + d;
          m.set_dword(reg, d, at < payload.vertices[v].size() ? payload.vertices[v][at] : 0u);
        }
      }
    }
    targets_ = &targets;
    uint32_t ip = 0, executed = 0;
    while (!m.ended) {
      if (++executed > limit) return fail("the GS kernel does not end");
      const Placed* p = nullptr;
      for (const Placed& c : code)
        if (c.offset == ip) p = &c;
      if (!p) return fail("execution left the GS kernel");
      const Instruction& in = p->inst;
      uint32_t next = ip + p->size;
      if (!in.no_mask) return fail("a GS instruction without NoMask");
      // A read of the commit register clears the pending commit (ExecutionUnitIsa.md 11.12.10: a move from it waits).
      for (const Operand& s : in.src)
        if (pending_commit_ >= 0 && s.file == RegFile::Grf && s.nr == uint32_t(pending_commit_) && in.op != Mnemonic::Send) pending_commit_ = -1;
      switch (in.op) {
        case Mnemonic::Nop: break;
        case Mnemonic::Send:
          if (in.send.sfid == 6) {
            if (!urb(in)) return false;
          } else if (in.send.sfid == 5) {
            if (!svb(in)) return false;
          } else {
            return fail("a GS message to a shared function the model does not have");
          }
          break;
        case Mnemonic::Jmpi: {
          if (in.exec_size != 1) return fail("a JMPI of more than one channel");
          const bool pred = in.pred_control ? (m.flag_bit(in.flag_nr, in.flag_subnr, 0) != in.pred_inv) : true;
          if (pred) next = ip + uint32_t(in.jip);
          break;
        }
        case Mnemonic::If: case Mnemonic::Else: case Mnemonic::Endif: case Mnemonic::While:
          return fail("structured flow control in the GS kernel (the model takes JMPI)");
        default:
          if (!m.alu(in)) return fail(m.error ? m.error : "alu");
          break;
      }
      ip = next;
    }
    if (pending_commit_ >= 0) return fail("the thread ended before it waited for the write commit");
    if (uncommitted_) return fail("the thread's last streamed vertex buffer write was not committed");
    return error.empty();
  }

 private:
  struct Entry {
    uint32_t handle = 0;
    std::vector<uint32_t> rows;
    bool complete = false;
  };

  bool mrf_dword(uint32_t reg, uint32_t dw, uint32_t* out) const {
    if (reg >= 16) return false;
    memcpy(out, &m.mrf[reg * 32u + dw * 4u], 4);
    return true;
  }
  bool respond(const Instruction& in, const uint32_t* dwords) {
    if (in.dst.file != RegFile::Grf || in.dst.nr >= 128) return fail("a response to something other than a GRF");
    for (uint32_t d = 0; d < 8; ++d) m.set_dword(in.dst.nr, d, dwords[d]);
    return true;
  }

  bool urb(const Instruction& in) {
    const uint32_t desc = in.send.desc;
    const uint32_t opcode = desc & 0xFu, offset = (desc >> 4) & 0x3Fu, swizzle = (desc >> 10) & 3u;
    const bool allocate = (desc >> 13) & 1u, used = (desc >> 14) & 1u, complete = (desc >> 15) & 1u, header = (desc >> 19) & 1u;
    const uint32_t rlen = (desc >> 20) & 0x1Fu, mlen = (desc >> 25) & 0xFu;
    if (in.src[0].file != RegFile::Mrf) return fail("a Gen6 URB message whose payload is not in the MRF");
    const uint32_t base = in.src[0].nr;
    if (!header || mlen == 0 || base + mlen > 16) return fail("a URB message without a header or past m15");
    uint32_t h[8];
    for (uint32_t d = 0; d < 8; ++d) mrf_dword(base, d, &h[d]);
    if (opcode == 1) {
      if (!allocate || mlen != 1 || rlen != 1 || in.send.eot) return fail("FF_SYNC other than allocate, mlen 1, rlen 1, no EOT");
      if (ff_syncs++) return fail("a second FF_SYNC");
      if (!entries_.empty()) return fail("a URB write before FF_SYNC");
      ff_sync_dw1 = h[1];
      uint32_t r[8] = {new_handle(), svbi_.svbi[0], svbi_.svbi[1], svbi_.svbi[2], svbi_.svbi[3], 0, 0, 0};
      return respond(in, r);
    }
    if (opcode != 0) return fail("a URB opcode other than write and FF_SYNC");
    if (swizzle != 0) return fail("a GS URB write with a swizzle");
    if (ff_syncs == 0) return fail("a GS URB write before FF_SYNC");
    if (((mlen - 1) & 1u) != 0) return fail("a Gen6 URB write with an odd data length");
    if (in.send.eot && !complete) return fail("EOT without complete");
    if (allocate != (rlen == 1) || rlen > 1) return fail("an allocating write without a one-register response (or a response without allocate)");
    if (!used) {
      // The header-only final write of a programmable GS: complete, unused, EOT, DW2 31:16 the primitives written to stream output.
      if (mlen != 1 || !complete || !in.send.eot) return fail("an unused URB write other than the final header-only one");
      so_primitives_reported = h[2] >> 16;
      m.ended = true;
      return true;
    }
    Entry* e = nullptr;
    for (Entry& x : entries_)
      if (x.handle == h[0]) e = &x;
    if (!e) return fail("a URB write to a handle the thread does not own");
    if (e->complete) return fail("a URB write to a completed entry");
    for (uint32_t r = 1; r < mlen; ++r) {
      const uint32_t row = offset + r - 1;
      if (e->rows.size() < (row + 1) * 8u) e->rows.resize((row + 1) * 8u, 0);
      for (uint32_t d = 0; d < 8; ++d) mrf_dword(base + r, d, &e->rows[row * 8u + d]);
    }
    if (complete) {
      e->complete = true;
      OutputVertex o;
      o.rows = e->rows;
      o.dw2 = h[2];
      outputs.push_back(o);
    }
    if (allocate) {
      uint32_t r[8] = {new_handle(), 0, 0, 0, 0, 0, 0, 0};
      if (!respond(in, r)) return false;
    }
    if (in.send.eot) m.ended = true;
    return true;
  }

  bool svb(const Instruction& in) {
    const uint32_t desc = in.send.desc;
    const uint32_t binding = desc & 0xFFu, type = (desc >> 13) & 0xFu, commit = (desc >> 17) & 1u;
    const bool header = (desc >> 19) & 1u;
    const uint32_t rlen = (desc >> 20) & 0x1Fu, mlen = (desc >> 25) & 0xFu;
    if (type != 13) return fail("a render cache message other than the streamed vertex buffer write");
    if (in.src[0].file != RegFile::Mrf) return fail("a Gen6 SVB write whose payload is not in the MRF");
    if (!header || mlen != 1 || rlen != commit || in.send.eot) return fail("an SVB write other than header-only, rlen = commit, no EOT");
    const uint32_t base = in.src[0].nr;
    uint32_t h[8];
    for (uint32_t d = 0; d < 8; ++d) mrf_dword(base, d, &h[d]);
    SvbSurface s;
    if (!targets_->surface(binding, &s)) return fail("an SVB write to a binding that is not a buffer surface");
    ++svb_writes;
    if (h[5] < s.entries) {
      if (!targets_->write(s.base + uint64_t(h[5]) * s.pitch, h, 4u * s.components)) return fail("an SVB write outside GPU memory");
    } else {
      ++svb_dropped;
    }
    uncommitted_ = commit == 0;
    if (commit) {
      ++commits;
      uint32_t r[8] = {};
      if (!respond(in, r)) return false;
      pending_commit_ = int32_t(in.dst.nr);
    }
    return true;
  }

  uint32_t new_handle() {
    const uint32_t h = 0x80000000u | (0x100u + uint32_t(entries_.size()));
    Entry e;
    e.handle = h;
    entries_.push_back(e);
    return h;
  }

 public:
  uint32_t ff_sync_dw1 = 0;

 private:
  GsPayload svbi_;
  SvbTargets* targets_ = nullptr;
  std::vector<Entry> entries_;
  int32_t pending_commit_ = -1;
  bool uncommitted_ = false;
};

}  // namespace fake_gen6_gs
