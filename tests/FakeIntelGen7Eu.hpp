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

// Host tests only: a model of the Gen7 render engine's media pipeline running the unit's motion-estimation batch, written from
// docs/Hardware/Intel/Gen6SandyBridge.Video.md section 4 (the command sequence, the state, the thread payload),
// docs/Hardware/Intel/ExecutionUnitIsa.md (the instruction encoding, through the EuIsa unit's decoder and compaction expansion) and
// ExecutionUnitIsa.Media.md sections 1 and 3 (media block messages, VME and CRE messages), not from the driver:
//
//  - the first-level batch: PIPE_CONTROL, PIPELINE_SELECT (which must select media), STATE_BASE_ADDRESS, MEDIA_VFE_STATE,
//    MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, MI_BATCH_BUFFER_START into the second level (MEDIA_OBJECTs, MI_NOOP,
//    MI_BATCH_BUFFER_END);
//  - per MEDIA_OBJECT one thread: r0 with the dispatch ID in byte 20, the CURBE registers the descriptor reads, then the inline data;
//    the kernel decoded from the instruction heap (compacted words expanded) and run straight through to its end-of-thread message;
//  - the EU instructions the VME kernels use: MOV, AND, OR, ADD over GRF regions and immediates, a0.0 as a descriptor register;
//    SEND to the data port (media block read and write through the binding table's RENDER_SURFACE_STATE, Y-tiled or linear, reads
//    outside the surface clamped to its edge), to the VME (SFID 8: the Gen7 intra and mixed messages, the Haswell IME) and the CRE
//    (SFID 13: SIC), and the thread spawner's end of thread;
//  - a VME of its own: the intra check tries the four 16x16 luma predictions the neighbour flags allow on the source macroblock and
//    returns the cheapest (sum of absolute differences); the inter search tries every whole-pixel 16x16 position of the reference window
//    and returns the cheapest as a quarter-pixel vector. It checks what the kernels put in the messages against the pictures: the
//    window, the source position, the neighbour pixels of Media 3.5, the Haswell cost table and search path against the CURBE.
// The response layout is that of ExecutionUnitIsa.Media.md 3.6 and ExecutionUnitIsa.Vme.md `UNIOutput`; the model's macroblock
// types are its own (a real VME's choices are not specified).
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMedia.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuVme.hpp"

namespace fake_gen7_eu {

using namespace hardware::intel_eu;

// The Y-tile walk of the Gen7 document (section 9): tiles of 128 bytes x 32 rows, inside a tile columns of 16 bytes x 32 rows.
inline uint64_t y_tile_offset(uint32_t pitch, uint32_t x, uint32_t y, bool swizzle) {
  uint64_t o = uint64_t(y / 32) * pitch * 32 + uint64_t(y % 32) * 16 + uint64_t(x / 16) * 512 + (x % 16);
  if (swizzle) o ^= (o >> 3) & 0x40;
  return o;
}

struct Surface {
  uint8_t* base = nullptr;
  uint32_t width = 0, height = 0, pitch = 0;   // width in bytes
  bool tiled = false;
  bool swizzle = false;
  uint32_t chroma_row = 0, rows = 0;          // VME surfaces: the CbCr plane's row and all rows
  // Any row of the surface (the chroma plane of a VME surface included), clamped to the width and the rows.
  uint8_t raw(int32_t x, int32_t y) const {
    const int32_t last = int32_t(rows ? rows : height) - 1;
    x = x < 0 ? 0 : (x >= int32_t(width) ? int32_t(width) - 1 : x);
    y = y < 0 ? 0 : (y > last ? last : y);
    return base[tiled ? y_tile_offset(pitch, uint32_t(x), uint32_t(y), swizzle) : uint64_t(y) * pitch + uint32_t(x)];
  }
  uint8_t at(int32_t x, int32_t y) const {
    x = x < 0 ? 0 : (x >= int32_t(width) ? int32_t(width) - 1 : x);
    y = y < 0 ? 0 : (y >= int32_t(height) ? int32_t(height) - 1 : y);
    return base[tiled ? y_tile_offset(pitch, uint32_t(x), uint32_t(y), swizzle) : uint64_t(y) * pitch + uint32_t(x)];
  }
  bool put(int32_t x, int32_t y, uint8_t v) {
    if (x < 0 || y < 0 || x >= int32_t(width) || y >= int32_t(height)) return false;
    base[tiled ? y_tile_offset(pitch, uint32_t(x), uint32_t(y), swizzle) : uint64_t(y) * pitch + uint32_t(x)] = v;
    return true;
  }
};

struct Stats {
  uint32_t threads = 0, reads = 0, writes = 0, intra = 0, mixed = 0, ime = 0, sic = 0, eots = 0;
  uint32_t problems = 0;
  std::string first_problem;
};

// What the VME model needs of the binding table.
struct Bindings {
  std::function<bool(uint32_t bti, Surface* out)> media;   // a RENDER_SURFACE_STATE entry
  std::function<bool(uint32_t bti, Surface* out)> vme;     // an advanced (VME) entry
};

class Thread {
 public:
  Thread(Generation g, Stats& stats) : g_(g), stats_(stats) { memset(grf_, 0, sizeof grf_); }
  uint8_t* reg(uint32_t n) { return &grf_[n * 32]; }
  uint32_t dword(uint32_t n, uint32_t i) const { uint32_t v; memcpy(&v, &grf_[n * 32 + i * 4], 4); return v; }
  void set_dword(uint32_t n, uint32_t i, uint32_t v) { memcpy(&grf_[n * 32 + i * 4], &v, 4); }

  // Runs `program` (decoded instructions in order) to its end-of-thread message.
  bool run(const std::vector<Instruction>& program, const Bindings& b) {
    for (const Instruction& in : program) {
      if (!step(in, b)) return false;
      if (ended_) return true;
    }
    return problem("a kernel without an end of thread");
  }

  // Expected neighbours for the checks (set by the caller before run()).
  const Surface* source = nullptr;
  // The CURBE the thread got (Haswell cost table and search path checks).
  std::vector<uint8_t> curbe;

 private:
  bool problem(const std::string& what) {
    if (stats_.problems++ == 0) stats_.first_problem = what;
    return false;
  }
  static uint32_t size_of(Type t) {
    switch (t) {
      case Type::UB: case Type::B: return 1;
      case Type::UW: case Type::W: return 2;
      case Type::UD: case Type::D: return 4;
      default: return 0;
    }
  }
  bool read(const Operand& o, uint32_t c, int64_t& v) const {
    const uint32_t size = size_of(o.type);
    if (size == 0) return false;
    if (o.file == RegFile::Immediate) {
      const uint64_t raw = o.imm;
      switch (o.type) {
        case Type::UD: v = uint32_t(raw); return true;
        case Type::D: v = int32_t(uint32_t(raw)); return true;
        case Type::UW: v = uint16_t(raw); return true;
        case Type::W: v = int16_t(uint16_t(raw)); return true;
        default: return false;
      }
    }
    if (o.file != RegFile::Grf || o.indirect) return false;
    const uint32_t w = o.region.width ? o.region.width : 1;
    const uint32_t at = o.nr * 32u + o.subnr + ((c / w) * o.region.vstride + (c % w) * o.region.hstride) * size;
    if (at + size > sizeof grf_) return false;
    uint32_t raw = 0;
    memcpy(&raw, &grf_[at], size);
    switch (o.type) {
      case Type::UB: v = uint8_t(raw); break;
      case Type::B: v = int8_t(uint8_t(raw)); break;
      case Type::UW: v = uint16_t(raw); break;
      case Type::W: v = int16_t(uint16_t(raw)); break;
      case Type::UD: v = raw; break;
      case Type::D: v = int32_t(raw); break;
      default: return false;
    }
    return true;
  }
  bool write(const Operand& o, uint32_t c, int64_t v) {
    if (o.file == RegFile::Arf && (o.nr & 0xF0) == arf::kAddress) {
      if (c != 0 || o.subnr != 0) return problem("an address register write other than a0.0");
      a0_ = uint32_t(v);
      return true;
    }
    const uint32_t size = size_of(o.type);
    if (o.file != RegFile::Grf || o.indirect || size == 0) return false;
    const uint32_t at = o.nr * 32u + o.subnr + c * (o.hstride ? o.hstride : 1u) * size;
    if (at + size > sizeof grf_) return false;
    const uint32_t raw = uint32_t(v);
    memcpy(&grf_[at], &raw, size);
    return true;
  }

  bool step(const Instruction& in, const Bindings& b) {
    switch (in.op) {
      case Mnemonic::Mov: case Mnemonic::And: case Mnemonic::Or: case Mnemonic::Add: {
        if (in.pred_control != 0 || in.cond_modifier != 0 || in.saturate) return problem("predication or conditions in a VME kernel");
        int64_t values[32];
        const uint32_t n = in.exec_size;
        for (uint32_t c = 0; c < n; ++c) {
          int64_t a = 0, s1 = 0;
          if (!read(in.src[0], c, a)) return problem("an unreadable source 0");
          if (in.op != Mnemonic::Mov && !read(in.src[1], c, s1)) return problem("an unreadable source 1");
          values[c] = in.op == Mnemonic::Mov ? a : in.op == Mnemonic::And ? (a & s1) : in.op == Mnemonic::Or ? (a | s1) : a + s1;
        }
        for (uint32_t c = 0; c < n; ++c)
          if (!write(in.dst, c, values[c])) return problem("an unwritable destination");
        return true;
      }
      case Mnemonic::Send: case Mnemonic::Sendc: return send(in, b);
      case Mnemonic::Nop: return true;
      default: return problem("an instruction the model does not have");
    }
  }

  bool send(const Instruction& in, const Bindings& b) {
    const uint32_t desc = in.send.desc_is_reg ? a0_ : in.send.desc;
    const Descriptor d = parse_descriptor(g_, desc);
    const uint32_t payload = in.src[0].nr;
    const uint32_t response = in.dst.file == RegFile::Grf ? in.dst.nr : 0;
    if (payload + d.mlen > 128 || response + d.rlen > 128) return problem("a message outside the register file");
    const uint8_t sfid = in.send.sfid;
    if (in.send.eot) {
      if (sfid != 7) return problem("an end of thread to another shared function");
      if (payload < 112) return problem("an end-of-thread payload outside the last 16 registers");
      ended_ = true;
      ++stats_.eots;
      return true;
    }
    if (sfid == 8 || sfid == 13) return vme(sfid, desc, d, payload, response, b);
    const Optional<MediaBlockMessage> m = parse_media_block_descriptor(g_, sfid, desc);
    if (!m.has_value()) return problem("a message the model does not know");
    Surface s;
    if (!b.media || !b.media(m.value().binding_table_index, &s)) return problem("a media block on a bad binding table entry");
    const int32_t x = int32_t(dword(payload, 0)), y = int32_t(dword(payload, 1));
    const uint32_t size = dword(payload, 2);
    const uint32_t width = (size & 0xFFFF) + 1, height = (size >> 16) + 1;
    const Optional<uint32_t> pitch = media_block_pitch(width);
    const Optional<uint32_t> regs = media_block_registers(width, height);
    if (!pitch.has_value() || !regs.has_value()) return problem("a media block of a bad size");
    if (m.value().write) {
      if (d.mlen != 1 + regs.value()) return problem("a media block write whose length does not match its header");
      ++stats_.writes;
      for (uint32_t r = 0; r < height; ++r)
        for (uint32_t c = 0; c < width; ++c)
          if (!s.put(x + int32_t(c), y + int32_t(r), grf_[(payload + 1) * 32 + r * pitch.value() + c]))
            return problem("a media block write outside its surface");
      return true;
    }
    if (d.rlen != regs.value()) return problem("a media block read whose response length does not match its header");
    ++stats_.reads;
    for (uint32_t r = 0; r < height; ++r)
      for (uint32_t c = 0; c < width; ++c) grf_[response * 32 + r * pitch.value() + c] = s.at(x + int32_t(c), y + int32_t(r));
    return true;
  }

  // ---- the VME model

  uint32_t sad16(const Surface& src, int32_t sx, int32_t sy, const uint8_t* pred) const {
    uint32_t sum = 0;
    for (int32_t r = 0; r < 16; ++r)
      for (int32_t c = 0; c < 16; ++c) {
        const int32_t a = src.at(sx + c, sy + r), p = pred[r * 16 + c];
        sum += uint32_t(a > p ? a - p : p - a);
      }
    return sum;
  }

  // Checks the neighbour registers against the source picture (Media 3.5).
  void check_neighbours(uint32_t top_reg, uint32_t left_reg, uint32_t chroma_reg, uint8_t avail, int32_t x, int32_t y, bool sic) {
    const uint8_t* top = reg(top_reg);
    const uint8_t* left = reg(left_reg);
    if (avail & 0x10)
      for (int32_t c = 0; c < 16; ++c)
        if (top[8 + c] != source->at(x + c, y - 1)) { problem("a top neighbour pixel"); return; }
    if (avail & 0x08)
      for (int32_t c = 0; c < 8; ++c)
        if (top[24 + c] != source->at(x + 16 + c, y - 1)) { problem("a top-right neighbour pixel"); return; }
    if ((avail & 0x04) && top[7] != source->at(x - 1, y - 1)) { problem("the top-left neighbour pixel"); return; }
    uint32_t dw0, dw1;
    memcpy(&dw0, top, 4);
    memcpy(&dw1, top + 4, 4);
    if (dw0 != 0 || (dw1 & 0x00FF00FFu) != 0 || (dw1 & 0xFF00u) != (sic ? 0x100u : 0u)) { problem("the top register's first bytes"); return; }
    if (avail & 0x60)
      for (int32_t r = 0; r < 16; ++r)
        if (left[r] != source->at(x - 1, y + r)) { problem("a left neighbour pixel"); return; }
    uint32_t modes;
    memcpy(&modes, left + 16, 4);
    if (modes != 0x11111111u) { problem("the neighbours' modes"); return; }
    if (sic) {
      uint32_t penalty;
      memcpy(&penalty, left + 28, 4);
      if (penalty != 0x010101u) { problem("the intra mode penalty"); return; }
      const uint8_t* chroma = reg(chroma_reg);
      const int32_t cy = int32_t(source->chroma_row) + y / 2;
      if (left[20] != source->raw(x - 2, cy - 1) || left[21] != source->raw(x - 1, cy - 1)) { problem("the top-left chroma pair"); return; }
      for (int32_t c = 0; c < 16; ++c)
        if (chroma[16 + c] != source->raw(x + c, cy - 1)) { problem("a top chroma neighbour"); return; }
      for (int32_t r = 0; r < 8; ++r)
        if (chroma[2 * r] != source->raw(x - 2, cy + r) || chroma[2 * r + 1] != source->raw(x - 1, cy + r)) { problem("a left chroma neighbour"); return; }
    }
  }

  // The cheapest 16x16 luma prediction the flags allow: 0 vertical, 1 horizontal, 2 DC, 3 plane.
  void intra(const Surface& src, int32_t x, int32_t y, uint8_t avail, uint32_t* mode, uint32_t* cost) const {
    const bool t = (avail & 0x10) != 0, l = (avail & 0x60) != 0, tl = (avail & 0x04) != 0;
    uint8_t pred[256];
    uint32_t best = ~0u, best_mode = 2;
    for (uint32_t m = 0; m < 4; ++m) {
      if ((m == 0 && !t) || (m == 1 && !l) || (m == 3 && !(t && l && tl))) continue;
      for (int32_t r = 0; r < 16; ++r)
        for (int32_t c = 0; c < 16; ++c) {
          int32_t v = 128;
          if (m == 0) v = src.at(x + c, y - 1);
          if (m == 1) v = src.at(x - 1, y + r);
          if (m == 2) {
            int32_t sum = 0, n = 0;
            for (int32_t i = 0; i < 16; ++i) {
              if (t) { sum += src.at(x + i, y - 1); ++n; }
              if (l) { sum += src.at(x - 1, y + i); ++n; }
            }
            v = n ? (sum + n / 2) / n : 128;
          }
          if (m == 3) {
            int32_t h = 0, vv = 0;
            for (int32_t i = 0; i < 8; ++i) {
              h += (i + 1) * (src.at(x + 8 + i, y - 1) - src.at(x + 6 - i, y - 1));
              vv += (i + 1) * (src.at(x - 1, y + 8 + i) - src.at(x - 1, y + 6 - i));
            }
            const int32_t a = 16 * (src.at(x - 1, y + 15) + src.at(x + 15, y - 1));
            const int32_t bb = (5 * h + 32) >> 6, cc = (5 * vv + 32) >> 6;
            v = (a + bb * (c - 7) + cc * (r - 7) + 16) >> 5;
            v = v < 0 ? 0 : v > 255 ? 255 : v;
          }
          pred[r * 16 + c] = uint8_t(v);
        }
      const uint32_t s = sad16(src, x, y, pred);
      if (s < best) { best = s; best_mode = m; }
    }
    *mode = best_mode;
    *cost = best;
  }

  void put_intra(uint32_t response, uint32_t mode, uint32_t cost) {
    // DW0: IntraMbMode 0 (16x16) in bits 5:4, the intra flag (bit 13), IntraMbType (byte 2) 1 + mode. Bytes 12-13 the distortion,
    // DW4 the 16x16 mode, DW6 byte 0 the chroma mode (DC).
    uint32_t dw0 = dword(response, 0) | (1u << 13) | ((1u + mode) << 16);
    set_dword(response, 0, dw0);
    const uint32_t d3 = (dword(response, 3) & 0xFFFF0000u) | (cost > 0xFFFF ? 0xFFFFu : cost);
    set_dword(response, 3, d3);
    set_dword(response, 4, mode);
    set_dword(response, 5, 0);
  }

  bool vme(uint8_t sfid, uint32_t desc, const Descriptor& d, uint32_t payload, uint32_t response, const Bindings& b) {
    const Optional<VmeMessage> m = parse_vme_descriptor(g_, sfid, desc);
    if (!m.has_value()) return problem("a VME descriptor the EuIsa parser refuses");
    const VmeOperation op = m.value().op;
    const bool gen7 = g_ == Generation::Gen7;
    if (gen7 != (op == VmeOperation::Intra || op == VmeOperation::Mixed)) return problem("a VME message of another generation");
    if (source == nullptr) return problem("no source picture");
    Surface src, ref;
    if (!b.vme || !b.vme(m.value().binding_table_index, &src)) return problem("a VME source surface");
    const uint8_t* m0 = reg(payload);
    const uint8_t* m1 = reg(payload + 1);
    int16_t ox, oy;
    memcpy(&ox, m0 + 0, 2);
    memcpy(&oy, m0 + 2, 2);
    uint16_t sx, sy;
    memcpy(&sx, m0 + 8, 2);
    memcpy(&sy, m0 + 10, 2);
    if (memcmp(m0, m0 + 4, 4) != 0) return problem("reference window 1 differs from window 0");
    const uint32_t dispatch = m0[20];
    (void)dispatch;
    const uint32_t ww = m0[22], wh = m0[23];
    if (ww != 48 || wh != 40) return problem("a reference window other than 48 x 40");
    if (sx % 16 || sy % 16 || sx >= src.width || sy >= src.height) return problem("a source position outside the picture");
    uint32_t m1dw0, m1dw1, m1dw2;
    memcpy(&m1dw0, m1, 4);
    memcpy(&m1dw1, m1 + 4, 4);
    memcpy(&m1dw2, m1 + 8, 4);
    if (m1dw0 != 2 || (m1dw1 & 0xFF) != 0x20 || m1dw2 != 0x30003030u) return problem("M1's adaptive search, vector count or path lengths");
    const uint8_t avail = m1[29];
    // The response starts zeroed.
    memset(reg(response), 0, d.rlen * 32u);
    const bool want_intra = op == VmeOperation::Intra || op == VmeOperation::Mixed || op == VmeOperation::Sic;
    const bool want_inter = op == VmeOperation::Mixed || op == VmeOperation::Ime;
    if (op == VmeOperation::Intra) ++stats_.intra;
    if (op == VmeOperation::Mixed) ++stats_.mixed;
    if (op == VmeOperation::Ime) ++stats_.ime;
    if (op == VmeOperation::Sic) ++stats_.sic;
    if (gen7) {
      if (d.mlen != 5) return problem("a Gen7 VME message that is not 5 registers");
      for (uint32_t i = 0; i < 32; ++i)
        if (reg(payload + 2)[i] != 0) return problem("a Gen7 m2 that is not 0");
      check_neighbours(payload + 3, payload + 4, 0, avail, sx, sy, false);
    } else {
      // Haswell: m2 the cost table, the CURBE's r3.
      if (curbe.size() < 192 || memcmp(reg(payload + 2), &curbe[64], 32) != 0) return problem("the cost table");
      if (op == VmeOperation::Ime) {
        if (d.mlen != 5) return problem("an IME message that is not 5 registers");
        if (memcmp(reg(payload + 3), &curbe[96], 64) != 0) return problem("the IME search path");
      } else {
        if (d.mlen != 7) return problem("a SIC message that is not 7 registers");
        for (uint32_t i = 0; i < 32; ++i)
          if (reg(payload + 3)[i] != 0) return problem("SIC m3 is not 0");
        check_neighbours(payload + 4, payload + 5, payload + 6, avail, sx, sy, true);
      }
    }
    if (want_intra) {
      uint32_t mode = 0, cost = 0;
      intra(src, sx, sy, avail, &mode, &cost);
      put_intra(response, mode, cost);
    }
    if (want_inter) {
      if (!b.vme(1, &ref)) return problem("a VME reference surface");
      const int32_t wx = int32_t(sx) + ox, wy = int32_t(sy) + oy;
      uint32_t best = ~0u;
      int32_t bx = 0, by = 0;
      uint8_t block[256];
      for (int32_t py = 0; py + 16 <= int32_t(wh); ++py)
        for (int32_t px = 0; px + 16 <= int32_t(ww); ++px) {
          for (int32_t r = 0; r < 16; ++r)
            for (int32_t c = 0; c < 16; ++c) block[r * 16 + c] = ref.at(wx + px + c, wy + py + r);
          const uint32_t s = sad16(src, sx, sy, block);
          const int32_t vx = wx + px - int32_t(sx), vy = wy + py - int32_t(sy);
          // Ties go to the shorter vector.
          if (s < best || (s == best && (vx * vx + vy * vy) < (bx * bx + by * by))) { best = s; bx = vx; by = vy; }
        }
      // DW0: InterMbMode 0 (16x16), InterMbType (byte 1) 1; DW2 the distortion; the 16 list-0 vectors (quarter pixels) of r1 and r2.
      // The mixed message reports in DW0 the better of the two (inter when its cost is below the intra one); the intra modes and
      // distortion stay where they are.
      const uint32_t intra_cost = dword(response, 3) & 0xFFFF;
      if (op == VmeOperation::Ime || best < intra_cost) set_dword(response, 0, 1u << 8);
      set_dword(response, 2, gen7 ? best : (best > 0xFFFF ? 0xFFFFu : best));
      for (uint32_t i = 0; i < 16; ++i) {
        const int16_t v[2] = {int16_t(bx * 4), int16_t(by * 4)};
        memcpy(reg(response + 1 + i / 8) + (i % 8) * 4, v, 4);
      }
    }
    return true;
  }

  Generation g_;
  Stats& stats_;
  uint8_t grf_[128 * 32];
  uint32_t a0_ = 0;
  bool ended_ = false;
};

// Decodes a kernel from the instruction heap: native and compacted words, to the end-of-thread SEND.
inline bool decode_kernel(const DeviceTraits& device, const uint8_t* code, uint64_t bytes, std::vector<Instruction>* out, std::string* why) {
  out->clear();
  uint64_t at = 0;
  while (at + 8 <= bytes) {
    uint64_t q0;
    memcpy(&q0, code + at, 8);
    Word128 w;
    if ((q0 >> 29) & 1) {
      if (expand(device, q0, w) != ExpandStatus::Ok) { *why = "a compacted word that does not expand"; return false; }
      at += 8;
    } else {
      if (at + 16 > bytes) { *why = "a native word past the kernel"; return false; }
      memcpy(&w.qw[0], code + at, 8);
      memcpy(&w.qw[1], code + at + 8, 8);
      at += 16;
    }
    Instruction in;
    if (decode(device, w, in) != DecodeStatus::Ok) { *why = "a word that does not decode"; return false; }
    out->push_back(in);
    if ((in.op == Mnemonic::Send || in.op == Mnemonic::Sendc) && in.send.eot) return true;
  }
  *why = "no end of thread";
  return false;
}

// The render engine's media pipeline over a GPU address space (`host` maps a GPU address range to host memory, or null).
class MediaEngine {
 public:
  explicit MediaEngine(Generation g) : g_(g), device_(default_device_traits(g)) {}
  std::function<uint8_t*(uint64_t address, uint64_t bytes)> host;
  bool swizzle = false;
  Stats stats;
  uint32_t batches = 0, objects = 0;
  // The last batch's state, for the tests.
  uint32_t surface_base = 0, dynamic_base = 0, instruction_base = 0;
  uint32_t vfe[8] = {};
  uint32_t curbe_length = 0, curbe_offset = 0, idd_length = 0, idd_offset = 0;
  bool media_selected = false;

  bool problem(const std::string& what) {
    if (stats.problems++ == 0) stats.first_problem = what;
    return false;
  }
  uint32_t rd(uint64_t a) {
    uint8_t* p = host ? host(a, 4) : nullptr;
    if (!p) return 0;
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
  }

  // Runs a first-level batch at `address`.
  bool run(uint32_t address) {
    ++batches;
    media_selected = false;
    uint64_t at = address;
    bool second = false;
    for (uint32_t guard = 0; guard < 1u << 22; ++guard) {
      if (!host(at, 4)) return problem("a batch outside the address space");
      const uint32_t d0 = rd(at);
      const uint32_t type = d0 >> 29;
      if (type == 0) {
        const uint32_t opcode = (d0 >> 23) & 0x3F;
        if (opcode == 0) { at += 4; continue; }
        if (opcode == 0x0A) return true;   // MI_BATCH_BUFFER_END
        if (opcode == 0x31) {               // MI_BATCH_BUFFER_START
          if (second) return problem("a third-level batch");
          if ((d0 & (1u << 8)) == 0) return problem("a jump outside the PPGTT");
          at = rd(at + 4);
          second = true;
          continue;
        }
        const uint32_t len = opcode < 0x10 ? 1 : (opcode == 0x22 ? (d0 & 0xFF) + 2 : (d0 & 0x3F) + 2);
        at += 4ull * len;
        continue;
      }
      if (type != 3) return problem("a command of an unknown type");
      const uint32_t pipeline = (d0 >> 27) & 3, op = (d0 >> 24) & 7, sub = (d0 >> 16) & 0xFF;
      if (pipeline == 2) {
        const uint32_t len = (d0 & 0xFFFF) + 2;
        if (op == 0 && sub == 0) {
          for (uint32_t i = 0; i < 8; ++i) vfe[i] = rd(at + 4 * i);
          if (len != 8) return problem("MEDIA_VFE_STATE of another length");
        } else if (op == 0 && sub == 1) {
          curbe_length = rd(at + 8);
          curbe_offset = rd(at + 12);
        } else if (op == 0 && sub == 2) {
          idd_length = rd(at + 8);
          idd_offset = rd(at + 12);
        } else if (op == 1 && sub == 0) {
          if (!second) return problem("a MEDIA_OBJECT in the first-level batch");
          if (!media_selected) return problem("a MEDIA_OBJECT without the media pipeline");
          if (len != 16) return problem("a MEDIA_OBJECT that is not 64 bytes");
          if (!object(at, len)) return false;
        } else if (!(op == 0 && sub == 4)) {
          return problem("a media command the model does not know");
        }
        at += 4ull * len;
        continue;
      }
      if (pipeline == 1 && op == 1 && sub == 4) {   // PIPELINE_SELECT (one dword)
        media_selected = (d0 & 3) == 1;
        at += 4;
        continue;
      }
      if (pipeline == 0 && op == 1 && sub == 1) {   // STATE_BASE_ADDRESS
        surface_base = rd(at + 8) & ~0xFFFu;
        dynamic_base = rd(at + 12) & ~0xFFFu;
        instruction_base = rd(at + 20) & ~0xFFFu;
        at += 4ull * ((d0 & 0xFF) + 2);
        continue;
      }
      at += 4ull * ((d0 & 0xFF) + 2);   // PIPE_CONTROL and the other 3D commands
    }
    return problem("a batch that does not end");
  }

 private:
  bool surface_at(uint32_t bti, bool advanced, Surface* out, uint32_t binding_table) {
    const uint32_t entry = rd(uint64_t(surface_base) + binding_table + 4 * bti);
    const uint64_t s = uint64_t(surface_base) + entry;
    uint32_t dw[8];
    for (uint32_t i = 0; i < 8; ++i) dw[i] = rd(s + 4 * i);
    Surface r;
    r.swizzle = swizzle;
    if (advanced) {
      r.width = ((dw[1] >> 4) & 0x3FFF) + 1;
      r.height = ((dw[1] >> 18) & 0x3FFF) + 1;
      r.pitch = ((dw[2] >> 3) & 0x3FFFF) + 1;
      r.tiled = (dw[2] >> 1) & 1;
      r.chroma_row = dw[3] & 0x7FFF;
      r.rows = r.chroma_row + r.height / 2;
      if (((dw[2] >> 28) & 0xF) != 4 || !((dw[2] >> 27) & 1) || !(dw[2] & 1) || !r.tiled) return problem("a VME surface that is not Y-tiled NV12");
      r.base = host(dw[0], uint64_t(r.pitch) * (r.chroma_row + r.height / 2));
    } else {
      if ((dw[0] >> 29) != 1) return problem("a media surface that is not 2D");
      const uint32_t format = (dw[0] >> 18) & 0x1FF;
      const uint32_t bpp = format == 320 ? 1 : format == 215 ? 4 : 0;
      if (bpp == 0) return problem("a media surface format the model does not know");
      r.tiled = (dw[0] >> 14) & 1;
      if (r.tiled && !((dw[0] >> 13) & 1)) return problem("an X-tiled media surface");
      r.width = ((dw[2] & 0x3FFF) + 1) * bpp;
      r.height = ((dw[2] >> 16) & 0x3FFF) + 1;
      r.pitch = (dw[3] & 0x3FFFF) + 1;
      r.base = host(dw[1], uint64_t(r.pitch) * r.height);
    }
    if (!r.base) return problem("a surface outside the address space");
    *out = r;
    return true;
  }

  bool object(uint64_t at, uint32_t len) {
    ++objects;
    const uint32_t idd_index = rd(at + 4) & 0x1F;
    if (32 * (idd_index + 1) > idd_length) return problem("an interface descriptor past the loaded ones");
    const uint64_t idd = uint64_t(dynamic_base) + idd_offset + 32 * idd_index;
    const uint32_t kernel = rd(idd) & ~0x3Fu;
    const uint32_t binding_table = rd(idd + 12) & ~0x1Fu;
    const uint32_t read_length = rd(idd + 16) >> 16;
    // r0, the CURBE, then the inline data.
    Thread t(g_, stats);
    t.set_dword(0, 5, (stats.threads++) & 0xFF);
    const uint32_t curbe_regs = read_length;
    if (curbe_regs * 32 > curbe_length) return problem("a CURBE read past the loaded constants");
    t.curbe.resize(curbe_regs * 32);
    for (uint32_t i = 0; i < curbe_regs * 8; ++i) {
      const uint32_t v = rd(uint64_t(dynamic_base) + curbe_offset + 4 * i);
      t.set_dword(1 + i / 8, i % 8, v);
      memcpy(&t.curbe[4 * i], &v, 4);
    }
    for (uint32_t i = 6; i < len; ++i) t.set_dword(1 + curbe_regs + (i - 6) / 8, (i - 6) % 8, rd(at + 4 * i));
    std::vector<Instruction>& program = programs_[kernel];
    if (program.empty()) {
      uint8_t* code = host(uint64_t(instruction_base) + kernel, 16);
      std::string why;
      if (!code) return problem("a kernel outside the address space");
      // Decode stops at the end of thread; the bytes available are those to the end of the heap's mapping (at most 8 KiB).
      uint64_t bytes = 8192;
      while (bytes > 16 && !host(uint64_t(instruction_base) + kernel, bytes)) bytes -= 16;
      uint8_t* whole = host(uint64_t(instruction_base) + kernel, bytes);
      if (!decode_kernel(device_, whole, bytes, &program, &why)) return problem("kernel: " + why);
    }
    Surface source;
    if (!surface_at(0, true, &source, binding_table)) return false;
    t.source = &source;
    Bindings b;
    b.media = [&](uint32_t bti, Surface* out) { return surface_at(bti, false, out, binding_table); };
    b.vme = [&](uint32_t bti, Surface* out) { return surface_at(bti, true, out, binding_table); };
    return t.run(program, b);
  }

  Generation g_;
  DeviceTraits device_;
  std::map<uint32_t, std::vector<Instruction>> programs_;
};

}  // namespace fake_gen7_eu
