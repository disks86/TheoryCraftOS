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

// A fixed-function EU thread of the Gen4, G45 and Ironlake clip, setup and geometry stages, for the host tests of the Intel Gen4 unit's
// kernels (IntelGen4FfKernels, IntelGen4ClipKernel). Written from docs/Hardware/Intel/ExecutionUnitIsa.md 11.11.4 and 11.12.10 and
// Gen4Gen5.md 11.7 to 11.9, not from the unit's kernel generator.
//
// The ALU, the flags, JMPI and the math shared function are those of the independent EU model tests/FakeIntelEuShaderMachine.hpp
// (written for the ExecutionUnitIsa unit from the same document); this file adds what those stages' threads send to the URB unit:
//   - the block URB write (opcode 0) of 11.11.4: descriptor bits 3:0 opcode, 9:4 global offset in rows, 11:10 swizzle, 13 allocate,
//     14 used, 15 complete; lengths in bits 23:20 / 19:16 on Gen4 and G45, 28:25 / 24:20 on Ironlake; the payload in the message
//     registers from the SEND's base MRF, a GRF source 0 moved into it first (the implied move); the header must be a copy of r0 (DW5,
//     the FFTID, is compared); the handle is header DW0, the entry's rows are offset + n; "allocate" returns a new handle in DW0 of the
//     one-register response; EOT needs "complete";
//   - FF_SYNC (opcode 1 with allocate, mlen 1, rlen 1): the response's DW0 is the first output handle, header DW1 the primitive count.
//     On Ironlake a URB write before FF_SYNC fails (the handle in r0 DW0 is reserved there); on Gen4 and G45 r0 DW0 holds the first
//     handle.
// Assumptions: the URB unit accepts writes to a handle in any order until it is completed and none after; handles are 0x100 upwards.
// The threads start with channels 0 to 3 enabled only (ExecutionUnitIsa.md 11.12.10), so an instruction without NoMask that needs more
// channels computes the wrong result here as on the part.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeIntelEuShaderMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"

namespace fake_intel_gen4_eu {

using namespace hardware::intel_eu;
using fake_intel_eu_shader::Placed;

struct UrbMessage {
  uint32_t header[8] = {};
  uint32_t offset = 0, rows = 0, swizzle = 0;
  bool allocate = false, used = false, complete = false, eot = false;
  uint32_t data[14][8] = {};
};

struct UrbEntry {
  std::vector<std::vector<uint32_t>> rows;   // row -> 8 dwords
  bool complete = false;
  uint32_t dw2 = 0;                          // header DW2 of the completing write
  uint32_t order = 0;                        // completion order
};

struct FfThread {
  explicit FfThread(Generation generation) : g(generation), m(generation, false) { m.dispatch = 0xF; }

  Generation g;
  fake_intel_eu_shader::Machine m;
  std::vector<UrbMessage> messages;
  std::map<uint32_t, UrbEntry> entries;
  std::vector<uint32_t> completed;           // handles in completion order
  std::vector<uint32_t> owned;               // handles the thread may write
  uint32_t next_handle = 0x100;
  uint32_t ff_syncs = 0, ff_sync_dw1 = 0;
  bool sync_stage = false;                   // a clip or geometry thread (FF_SYNC on Ironlake); the setup stage's handle is in r0
  const char* error = nullptr;

  bool fail(const char* why) {
    if (!error) error = why;
    return false;
  }

  // r0 DW0 holds the first handle on Gen4 and G45.
  void set_r0(uint32_t handle, uint32_t dw2, uint32_t fftid) {
    m.set_dword(0, 0, handle);
    m.set_dword(0, 2, dw2);
    m.set_dword(0, 5, fftid);
    if (!(g == Generation::Gen5 && sync_stage)) owned.push_back(handle);
  }

  bool mrf_dword(uint32_t reg, uint32_t dw, uint32_t& out) const {
    if (reg >= 16) return false;
    memcpy(&out, &m.mrf[reg * 32u + dw * 4u], 4);
    return true;
  }

  bool urb(const Instruction& in) {
    const uint32_t desc = in.send.desc;
    const bool g5 = g == Generation::Gen5;
    const uint32_t mlen = g5 ? (desc >> 25) & 0xFu : (desc >> 20) & 0xFu;
    const uint32_t rlen = g5 ? (desc >> 20) & 0x1Fu : (desc >> 16) & 0xFu;
    if (g5 && !((desc >> 19) & 1u)) return fail("an Ironlake URB message without the header bit");
    const uint32_t opcode = desc & 0xFu;
    const uint32_t base = in.send.base_mrf;
    if (mlen == 0 || base + mlen > 16) return fail("URB payload beyond m15");
    if (in.src[0].file == RegFile::Grf) memcpy(&m.mrf[base * 32u], &m.grf[in.src[0].nr * 32u], 32);
    else if (!(in.src[0].file == RegFile::Arf && in.src[0].nr == arf::kNull)) return fail("URB SEND source 0 neither GRF nor null");
    UrbMessage msg;
    for (uint32_t d = 0; d < 8; ++d) mrf_dword(base, d, msg.header[d]);
    if (msg.header[5] != m.dword(0, 5)) return fail("a URB header whose DW5 (FFTID) is not r0's");
    msg.offset = (desc >> 4) & 0x3Fu;
    msg.swizzle = (desc >> 10) & 3u;
    msg.allocate = (desc >> 13) & 1u;
    msg.used = (desc >> 14) & 1u;
    msg.complete = (desc >> 15) & 1u;
    msg.eot = in.send.eot;
    if (!in.no_mask) return fail("a fixed-function URB SEND without NoMask");
    auto respond = [&](uint32_t handle) -> bool {
      if (rlen != 1 || in.dst.file != RegFile::Grf) return fail("an allocating message without a one-register response");
      for (uint32_t d = 0; d < 8; ++d) m.set_dword(in.dst.nr, d, 0);
      m.set_dword(in.dst.nr, 0, handle);
      owned.push_back(handle);
      return true;
    };
    if (opcode == 1) {
      if (!msg.allocate || mlen != 1 || msg.eot) return fail("FF_SYNC other than allocate, mlen 1, no EOT");
      if (ff_syncs++) return fail("a second FF_SYNC");
      ff_sync_dw1 = msg.header[1];
      messages.push_back(msg);
      return respond(next_handle++);
    }
    if (opcode != 0) return fail("a URB opcode other than write or FF_SYNC");
    if (g5 && sync_stage && ff_syncs == 0) return fail("an Ironlake URB write before FF_SYNC");
    if (msg.eot && !msg.complete) return fail("EOT without complete");
    if (mlen - 1 > 14) return fail("more than 14 data registers");
    msg.rows = mlen - 1;
    for (uint32_t r = 0; r < msg.rows; ++r)
      for (uint32_t d = 0; d < 8; ++d) mrf_dword(base + 1 + r, d, msg.data[r][d]);
    const uint32_t handle = msg.header[0];
    bool mine = false;
    for (uint32_t h : owned) mine = mine || h == handle;
    // A header-only write with "unused" ends the thread without writing an entry.
    if (msg.rows > 0 || msg.used) {
      if (!mine) return fail("a URB write to a handle the thread does not own");
      UrbEntry& e = entries[handle];
      if (e.complete) return fail("a URB write to a completed entry");
      for (uint32_t r = 0; r < msg.rows; ++r) {
        const uint32_t row = msg.offset + r;
        if (e.rows.size() <= row) e.rows.resize(row + 1, std::vector<uint32_t>(8, 0));
        for (uint32_t d = 0; d < 8; ++d) e.rows[row][d] = msg.data[r][d];
      }
      if (msg.complete) {
        e.complete = true;
        e.dw2 = msg.header[2];
        e.order = static_cast<uint32_t>(completed.size());
        completed.push_back(handle);
      }
    }
    messages.push_back(msg);
    if (msg.allocate) {
      if (!respond(next_handle++)) return false;
    } else if (rlen != 0) {
      return fail("a response without allocate");
    }
    if (msg.eot) m.ended = true;
    return true;
  }

  uint16_t a0[16] = {};
  uint32_t indirect_accesses = 0;
  bool resolve(Operand& o) {
    if (!o.indirect) return true;
    if (o.file != RegFile::Grf) return fail("an indirect operand outside the GRF");
    const int32_t at = int32_t(a0[o.subnr & 15u]) + o.addr_imm;
    if (at < 0 || at >= 128 * 32) return fail("an indirect address outside the register file");
    o.indirect = false;
    o.nr = static_cast<uint16_t>(at / 32);
    o.subnr = static_cast<uint8_t>(at % 32);
    o.addr_imm = 0;
    ++indirect_accesses;
    return true;
  }

  bool run(const std::vector<Placed>& code, uint32_t limit = 200000) {
    for (uint32_t& w : m.wait) w = fake_intel_eu_shader::Machine::kActive;
    uint32_t ip = 0, executed = 0;
    while (!m.ended) {
      if (++executed > limit) return fail("the kernel does not end");
      const Placed* p = nullptr;
      for (const Placed& c : code)
        if (c.offset == ip) p = &c;
      if (!p) return fail("execution left the kernel");
      const Instruction& in = p->inst;
      uint32_t next = ip + p->size;
      switch (in.op) {
        case Mnemonic::Nop: case Mnemonic::Nenop: break;
        case Mnemonic::Send:
          if (in.send.sfid == 6) {
            if (!urb(in)) return false;
          } else if (!m.send(in)) {
            return fail(m.error ? m.error : "send");
          }
          break;
        case Mnemonic::Jmpi: {
          if (in.exec_size != 1) return fail("a JMPI of more than one channel");
          const bool pred = in.pred_control ? (m.flag_bit(in.flag_nr, in.flag_subnr, 0) != in.pred_inv) : true;
          if (pred) next = ip + uint32_t(in.jip);
          break;
        }
        case Mnemonic::If: case Mnemonic::Else: case Mnemonic::Endif: case Mnemonic::Iff:
          return fail("structured flow control in a fixed-function kernel (single program flow)");
        default: {
          if (!in.no_mask) return fail("an instruction without NoMask");
          // The address register a0 (word subregisters) and register-indirect operands (ExecutionUnitIsa.md 6.1), which the shared
          // model does not have: a0 is kept here and indirect operands become the direct ones a0 points at.
          if (in.dst.file == RegFile::Arf && in.dst.nr == arf::kAddress) {
            if (in.op != Mnemonic::Mov || in.exec_size != 1 || in.dst.type != Type::UW || in.pred_control || in.src[0].indirect)
              return fail("an address register write other than a scalar word move");
            fake_intel_eu_shader::Machine::Val v;
            if (!m.read(in.src[0], 0, v)) return fail(m.error ? m.error : "a0 source");
            a0[in.dst.subnr & 15u] = static_cast<uint16_t>(v.raw);
            break;
          }
          Instruction direct = in;
          if (!resolve(direct.dst)) return false;
          for (Operand& o : direct.src)
            if (!resolve(o)) return false;
          if (!m.alu(direct)) return fail(m.error ? m.error : "alu");
          break;
        }
      }
      ip = next;
    }
    return error == nullptr;
  }
};

// The assembled kernel decoded again (compacted words expanded).
inline bool decode_program(const DeviceTraits& d, const uint64_t* qwords, size_t count, std::vector<Placed>& out) {
  size_t at = 0;
  while (at < count) {
    Placed p;
    p.offset = static_cast<uint32_t>(at * 8);
    Word128 w;
    if ((qwords[at] >> 29) & 1u) {
      if (expand(d, qwords[at], w) != ExpandStatus::Ok) return false;
      p.size = 8;
      at += 1;
    } else {
      if (at + 2 > count) return false;
      w.qw[0] = qwords[at];
      w.qw[1] = qwords[at + 1];
      p.size = 16;
      at += 2;
    }
    if (decode(d, w, p.inst) != DecodeStatus::Ok) return false;
    out.push_back(p);
  }
  return true;
}

}  // namespace fake_intel_gen4_eu
