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

// A media pipeline root thread of the Gen4, G45 and Ironlake VFE for the host tests of the Intel Gen4 unit's media kernels
// (IntelGen4Mpeg2Kernels). Written from docs/Hardware/Intel/ExecutionUnitIsa.Media.md section 1 and ExecutionUnitIsa.md 11.10, not from
// the unit's kernel generator. The ALU, flags, JMPI and register-indirect operands are those of fake_intel_gen4_eu::FfThread (its a0
// and the shared EU model); this file adds the messages such a thread sends:
//   - media block read (SFID 4: Gen4 read type 2 in descriptor bits 13:12 with the cache in 15:14; G45 and Ironlake type 4 in bits
//     13:11) and write (SFID 5, type 2 in bits 14:12, commit bit 15): BTI in bits 7:0, field access in 10:8 (bit 10 override, bit 9
//     stride, bit 8 offset), lengths in bits 23:20 / 19:16 (Gen4, G45) or 28:25 / 24:20 with the header bit 19 (Ironlake); the header
//     (the implied move into the base MRF) DW0 x in bytes, DW1 y in rows (signed), DW2 width - 1 in 4:0 and height - 1 in 21:16, DW5
//     bits 7:0 the FFTID (compared with r0); rows at a pitch of the next power of two of the width (at least 4), the response length
//     ceil(height x pitch / 32); reads outside the surface return the edge sample, writes outside are dropped; a Gen4 read and every
//     write need x and width multiples of 4; widths 1 to 32 and heights up to 256 bytes of rows;
//   - the thread spawner's end of thread (SFID 7, mlen 1, rlen 0, descriptor bits 4:0 = 0 for a root thread that dereferences its
//     URB entry) with EOT, its payload a copy of r0.
// Surfaces are frames of 8-bit samples (a plane each); field access reads and writes every other row of the frame.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeIntelGen4Eu.hpp"

namespace fake_intel_gen4_media {

using namespace hardware::intel_eu;
using fake_intel_eu_shader::Placed;

struct Plane {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> px;
  Plane() = default;
  Plane(uint32_t w, uint32_t h) : width(w), height(h), px(size_t(w) * h, 0) {}
  uint8_t at(int32_t x, int32_t y) const {
    x = x < 0 ? 0 : (x >= int32_t(width) ? int32_t(width) - 1 : x);
    y = y < 0 ? 0 : (y >= int32_t(height) ? int32_t(height) - 1 : y);
    return px[size_t(y) * width + size_t(x)];
  }
};

struct MediaThread {
  explicit MediaThread(Generation generation) : t(generation) {}

  fake_intel_gen4_eu::FfThread t;
  std::map<uint32_t, Plane*> surfaces;   // binding table index -> plane
  uint32_t reads = 0, writes = 0, field_reads = 0, field_writes = 0;
  bool ended = false;
  const char* error = nullptr;

  bool fail(const char* why) {
    if (!error) error = why;
    return false;
  }
  uint32_t mrf_dword(uint32_t reg, uint32_t dw) const {
    uint32_t v;
    memcpy(&v, &t.m.mrf[reg * 32u + dw * 4u], 4);
    return v;
  }

  // The rows of a plane a field access names: frame rows, or every second row from `offset`.
  struct Rows {
    uint32_t stride = 1, offset = 0;
  };
  static Rows rows_of(uint32_t field) {
    Rows r;
    if (field & 4u) {
      r.stride = (field & 2u) ? 2u : 1u;
      r.offset = (field & 2u) ? (field & 1u) : 0u;
    }
    return r;
  }

  bool media(const Instruction& in) {
    const Generation g = t.g;
    const uint32_t desc = in.send.desc;
    const bool g5 = g == Generation::Gen5;
    const uint32_t mlen = g5 ? (desc >> 25) & 0xFu : (desc >> 20) & 0xFu;
    const uint32_t rlen = g5 ? (desc >> 20) & 0x1Fu : (desc >> 16) & 0xFu;
    if (g5 && !((desc >> 19) & 1u)) return fail("an Ironlake media block message without the header bit");
    const bool write = in.send.sfid == 5;
    if (write) {
      if (((desc >> 12) & 7u) != 2) return fail("a data port write other than the media block write");
    } else if (g == Generation::Gen4) {
      if (((desc >> 12) & 3u) != 2) return fail("a Gen4 data port read other than the media block read");
      const uint32_t cache = (desc >> 14) & 3u;
      if (cache != 1 && cache != 2) return fail("a Gen4 media block read with a reserved cache");
    } else {
      if (((desc >> 11) & 7u) != 4) return fail("a data port read other than the media block read");
      if (((desc >> 14) & 3u) == 0) return fail("a media block read with no cache");
    }
    if (!in.no_mask) return fail("a media block SEND without NoMask");
    const uint32_t base = in.send.base_mrf;
    if (mlen == 0 || base + mlen > 16) return fail("a media block payload beyond m15");
    if (in.src[0].file == RegFile::Grf) memcpy(&t.m.mrf[base * 32u], &t.m.grf[in.src[0].nr * 32u], 32);
    else return fail("a media block SEND whose header is not a GRF");
    const int32_t x = int32_t(mrf_dword(base, 0)), y = int32_t(mrf_dword(base, 1));
    const uint32_t dw2 = mrf_dword(base, 2);
    const uint32_t width = (dw2 & 0x1Fu) + 1, height = ((dw2 >> 16) & 0x3Fu) + 1;
    if ((mrf_dword(base, 5) & 0xFFu) != (t.m.dword(0, 5) & 0xFFu)) return fail("a media block header without the thread's FFTID");
    const uint32_t pitch = width <= 4 ? 4 : (width <= 8 ? 8 : (width <= 16 ? 16 : 32));
    if (height * pitch > 256) return fail("a media block larger than 256 bytes");
    const uint32_t regs = (height * pitch + 31) / 32;
    if ((write || g == Generation::Gen4) && ((x & 3) || (width & 3u))) return fail("a media block x or width not a multiple of 4");
    const auto found = surfaces.find(desc & 0xFFu);
    if (found == surfaces.end()) return fail("a media block message to an unbound surface");
    Plane& p = *found->second;
    const uint32_t field = (desc >> 8) & 7u;
    const Rows rows = rows_of(field);
    const int32_t surface_rows = int32_t((p.height - rows.offset + rows.stride - 1) / rows.stride);
    if (write) {
      if (mlen != 1 + regs || rlen != ((desc >> 15) & 1u)) return fail("a media block write with the wrong lengths");
      if (in.send.eot) return fail("EOT on a media block write");
      for (uint32_t r = 0; r < height; ++r)
        for (uint32_t c = 0; c < width; ++c) {
          const int32_t sx = x + int32_t(c), sy = y + int32_t(r);
          if (sx < 0 || sx >= int32_t(p.width) || sy < 0 || sy >= surface_rows) continue;   // dropped
          p.px[size_t(uint32_t(sy) * rows.stride + rows.offset) * p.width + uint32_t(sx)] = t.m.mrf[(base + 1) * 32u + r * pitch + c];
        }
      ++writes;
      field_writes += (field & 4u) && rows.stride == 2;
      return true;
    }
    if (mlen != 1 || rlen != regs) return fail("a media block read with the wrong lengths");
    if (in.dst.file != RegFile::Grf || in.dst.nr + regs > 128) return fail("a media block response outside the register file");
    uint8_t* out = &t.m.grf[in.dst.nr * 32u];
    memset(out, 0xCD, regs * 32u);   // bytes beyond the width are undefined
    for (uint32_t r = 0; r < height; ++r)
      for (uint32_t c = 0; c < width; ++c) {
        int32_t sy = y + int32_t(r);
        sy = sy < 0 ? 0 : (sy >= surface_rows ? surface_rows - 1 : sy);
        out[r * pitch + c] = p.at(x + int32_t(c), sy * int32_t(rows.stride) + int32_t(rows.offset));
      }
    ++reads;
    field_reads += (field & 4u) && rows.stride == 2;
    return true;
  }

  bool spawner(const Instruction& in) {
    const Generation g = t.g;
    const uint32_t desc = in.send.desc;
    const bool g5 = g == Generation::Gen5;
    const uint32_t mlen = g5 ? (desc >> 25) & 0xFu : (desc >> 20) & 0xFu;
    const uint32_t rlen = g5 ? (desc >> 20) & 0x1Fu : (desc >> 16) & 0xFu;
    if (mlen != 1 || rlen != 0) return fail("a thread spawner message other than mlen 1, rlen 0");
    if (desc & 0x1Fu) return fail("a thread spawner message other than the root's end of thread");
    if (!in.send.eot) return fail("the root's end of thread without EOT");
    if (in.src[0].file != RegFile::Grf) return fail("a thread spawner payload outside the GRF");
    for (uint32_t d = 0; d < 8; ++d)
      if (t.m.dword(in.src[0].nr, d) != t.m.dword(0, d)) return fail("a thread spawner payload that is not a copy of r0");
    ended = true;
    return true;
  }

  bool run(const std::vector<Placed>& code, uint32_t limit = 2000000) {
    for (uint32_t& w : t.m.wait) w = fake_intel_eu_shader::Machine::kActive;
    uint32_t end = 0;
    for (const Placed& c : code) end = c.offset + c.size > end ? c.offset + c.size : end;
    std::vector<int32_t> at(end / 8 + 1, -1);
    for (size_t i = 0; i < code.size(); ++i) at[code[i].offset / 8] = int32_t(i);
    uint32_t ip = 0, executed = 0;
    while (!ended) {
      if (++executed > limit) return fail("the kernel does not end");
      if ((ip & 7u) || ip / 8 >= at.size() || at[ip / 8] < 0) return fail("execution left the kernel");
      const Placed& p = code[size_t(at[ip / 8])];
      const Instruction& in = p.inst;
      uint32_t next = ip + p.size;
      switch (in.op) {
        case Mnemonic::Nop: case Mnemonic::Nenop: break;
        case Mnemonic::Send:
          if (in.send.sfid == 4 || in.send.sfid == 5) {
            if (!media(in)) return false;
          } else if (in.send.sfid == 7) {
            if (!spawner(in)) return false;
          } else {
            return fail("a message other than media block or thread spawner");
          }
          break;
        case Mnemonic::Jmpi: {
          if (in.exec_size != 1) return fail("a JMPI of more than one channel");
          const bool pred = in.pred_control ? (t.m.flag_bit(in.flag_nr, in.flag_subnr, 0) != in.pred_inv) : true;
          if (pred) next = ip + uint32_t(in.jip);
          break;
        }
        case Mnemonic::If: case Mnemonic::Else: case Mnemonic::Endif: case Mnemonic::Iff:
          return fail("structured flow control in a media kernel (single program flow)");
        default: {
          if (!in.no_mask) return fail("an instruction without NoMask");
          if (in.dst.file == RegFile::Arf && in.dst.nr == arf::kAddress) {
            if (in.op != Mnemonic::Mov || in.exec_size != 1 || in.dst.type != Type::UW || in.pred_control || in.src[0].indirect)
              return fail("an address register write other than a scalar word move");
            fake_intel_eu_shader::Machine::Val v;
            if (!t.m.read(in.src[0], 0, v)) return fail(t.m.error ? t.m.error : "a0 source");
            t.a0[in.dst.subnr & 15u] = static_cast<uint16_t>(v.raw);
            break;
          }
          if (in.src[1].indirect) return fail("an indirect source 1");
          Instruction direct = in;
          if (!t.resolve(direct.dst)) return fail(t.error ? t.error : "indirect");
          for (Operand& o : direct.src)
            if (!t.resolve(o)) return fail(t.error ? t.error : "indirect");
          if (!t.m.alu(direct)) return fail(t.m.error ? t.m.error : "alu");
          break;
        }
      }
      ip = next;
    }
    return error == nullptr;
  }
};

}  // namespace fake_intel_gen4_media
