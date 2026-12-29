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

// A model of the Haswell VEBOX (docs/Hardware/Intel/Gen7IvyBridgeHaswell.Video.md sections 8 and 9), written from the companion
// and not from the driver code:
//
//  - It parses one frame batch: MI_FLUSH_DW (4 dwords; the video-cache invalidate bit is an error on this ring), VEB_STATE,
//    VEB_SURFACE_STATE for the input then the output, VEB_DNDI_IECP_STATE, MI_BATCH_BUFFER_END (MI_NOOP allowed after it).
//    Every header and length is checked against the section 8 table; another order or command is an error.
//  - It decodes every field into Frame, the table addresses included, and reads the IECP table's CSC block (byte 220) from memory.
//  - It executes the CSC-only pass (IECP on, denoise and deinterlace off) on linear surfaces: NV12 and YUY2 input (chroma
//    replicated to each pixel), RGBA output, through the 10-bit pipeline of section 9 (8-bit samples x 4, plus the input offset,
//    the signed 2.10 matrix, plus the output offset, clamped, back to 8 bits with rounding). Alpha is written 255.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>

namespace fake_gen7_vebox {

struct Surface {
  uint32_t width = 0, height = 0, format = 0, pitch = 0, cb_row = 0, cb_x = 0, cr_row = 0, cr_x = 0;
  bool interleave = false, tiled = false, walk_y = false, half_pitch = false, output = false;
};

struct Frame {
  uint32_t veb_dw1 = 0;
  uint32_t dndi = 0, iecp = 0, gamut = 0, vertex = 0;
  Surface in, out;
  uint32_t process_width = 0;
  uint32_t slots[8] = {};   // current in, previous in, STMM in, STMM out, DN out, current out, previous out, statistics
  bool parsed = false;
};

class Vebox {
 public:
  Vebox(uint32_t base, uint32_t bytes) : base_(base), memory_(bytes, 0) {}

  uint8_t* at(uint32_t address) { return &memory_[address - base_]; }
  uint32_t errors() const { return errors_; }
  const Frame& frame() const { return frame_; }

  static int32_t sext(uint32_t v, uint32_t bits) {
    const uint32_t m = 1u << (bits - 1);
    v &= (1u << bits) - 1u;
    return int32_t(v ^ m) - int32_t(m);
  }

  bool parse(const uint32_t* dw, uint32_t count) {
    frame_ = Frame{};
    uint32_t i = 0;
    const auto need = [&](uint32_t n) {
      if (count - i < n) { ++errors_; return false; }
      return true;
    };
    // MI_FLUSH_DW: opcode 0x26 in bits 28:23, length field 2.
    if (!need(4) || (dw[0] >> 23) != 0x26 || (dw[0] & 0x3f) != 2) { ++errors_; return false; }
    if ((dw[0] >> 7) & 1) ++errors_;   // the video pipeline cache invalidate is for the BSD ring
    i += 4;
    // VEB_STATE.
    if (!need(6) || dw[i] != 0x74020004u) { ++errors_; return false; }
    frame_.veb_dw1 = dw[i + 1];
    frame_.dndi = dw[i + 2];
    frame_.iecp = dw[i + 3];
    frame_.gamut = dw[i + 4];
    frame_.vertex = dw[i + 5];
    for (uint32_t a : {frame_.dndi, frame_.iecp, frame_.gamut, frame_.vertex})
      if (a == 0 || (a & 4095) != 0) ++errors_;
    if (((frame_.veb_dw1 >> 8) & 3) == 3) ++errors_;
    i += 6;
    for (int s = 0; s < 2; ++s) {
      if (!need(6) || dw[i] != 0x74000004u) { ++errors_; return false; }
      Surface& sf = s == 0 ? frame_.in : frame_.out;
      sf.output = dw[i + 1] & 1;
      if (sf.output != (s == 1)) ++errors_;
      sf.height = (dw[i + 2] >> 18) + 1;
      sf.width = ((dw[i + 2] >> 4) & 0x3fff) + 1;
      sf.format = dw[i + 3] >> 28;
      sf.interleave = (dw[i + 3] >> 27) & 1;
      sf.pitch = ((dw[i + 3] >> 3) & 0x1ffff) + 1;
      sf.half_pitch = (dw[i + 3] >> 2) & 1;
      sf.tiled = (dw[i + 3] >> 1) & 1;
      sf.walk_y = dw[i + 3] & 1;
      sf.cb_x = (dw[i + 4] >> 16) & 0x1fff;
      sf.cb_row = dw[i + 4] & 0x7fff;
      sf.cr_x = (dw[i + 5] >> 16) & 0x1fff;
      sf.cr_row = dw[i + 5] & 0x7fff;
      if (sf.format > 13) ++errors_;
      if (sf.tiled && !sf.walk_y) ++errors_;   // the engine's surfaces are Y-major when tiled
      i += 6;
    }
    if (!need(10) || dw[i] != 0x74030008u) { ++errors_; return false; }
    frame_.process_width = (dw[i + 1] & 0x3fff) + 1;
    for (int s = 0; s < 8; ++s) {
      frame_.slots[s] = dw[i + 2 + s];
      if (frame_.slots[s] == 0) ++errors_;
    }
    i += 10;
    if (!need(1) || dw[i] != 0x05000000u) { ++errors_; return false; }
    ++i;
    for (; i < count; ++i)
      if (dw[i] != 0) ++errors_;
    if ((count & 1) != 0) ++errors_;
    frame_.parsed = true;
    return true;
  }

  uint32_t table_dword(uint32_t table, uint32_t index) {
    uint32_t v;
    memcpy(&v, at(table + index * 4), 4);
    return v;
  }

  // The CSC-only pass. Returns false (and counts an error) for anything outside the model.
  bool run_csc() {
    const Frame& f = frame_;
    if (!f.parsed) { ++errors_; return false; }
    const uint32_t d1 = f.veb_dw1;
    if (!((d1 >> 2) & 1) || ((d1 >> 3) & 1) || ((d1 >> 4) & 1)) { ++errors_; return false; }
    const uint32_t select = (d1 >> 8) & 3;
    if (select != 2) { ++errors_; return false; }
    if (f.in.tiled || f.out.tiled || f.out.format != 8 || (f.in.format != 4 && f.in.format != 0)) { ++errors_; return false; }
    if (f.in.width != f.out.width || f.in.height != f.out.height) { ++errors_; return false; }
    // CSC block, dwords 55 to 62 of the IECP table.
    uint32_t c[8];
    for (int k = 0; k < 8; ++k) c[k] = table_dword(f.iecp, 55 + k);
    if (!(c[0] & 1)) { ++errors_; return false; }
    int32_t m[9];
    m[0] = sext(c[0] >> 3, 13);
    m[1] = sext(c[0] >> 16, 13);
    m[2] = sext(c[1], 13);
    m[3] = sext(c[1] >> 13, 13);
    m[4] = sext(c[2], 13);
    m[5] = sext(c[2] >> 13, 13);
    m[6] = sext(c[3], 13);
    m[7] = sext(c[3] >> 13, 13);
    m[8] = sext(c[4], 13);
    int32_t in_off[3], out_off[3];
    for (int k = 0; k < 3; ++k) {
      in_off[k] = sext(c[5 + k], 11);
      out_off[k] = sext(c[5 + k] >> 11, 11);
    }
    const uint32_t src = f.slots[0], dst = f.slots[5];
    for (uint32_t y = 0; y < f.in.height; ++y) {
      for (uint32_t x = 0; x < f.in.width; ++x) {
        int32_t yuv[3];
        if (f.in.format == 4) {   // NV12
          if (!f.in.interleave) { ++errors_; return false; }
          yuv[0] = *at(src + y * f.in.pitch + x);
          const uint32_t crow = f.in.cb_row + y / 2;
          yuv[1] = *at(src + crow * f.in.pitch + (x & ~1u));
          yuv[2] = *at(src + crow * f.in.pitch + (x & ~1u) + 1);
        } else {                  // YUYV
          const uint32_t pair = src + y * f.in.pitch + (x & ~1u) * 2;
          yuv[0] = *at(pair + (x & 1) * 2);
          yuv[1] = *at(pair + 1);
          yuv[2] = *at(pair + 3);
        }
        uint8_t* out = at(dst + y * f.out.pitch + x * 4);
        for (int r = 0; r < 3; ++r) {
          int64_t acc = 0;
          for (int k = 0; k < 3; ++k) acc += int64_t(m[r * 3 + k]) * (yuv[k] * 4 + in_off[k]);
          int32_t v = int32_t((acc + 512) >> 10) + out_off[r];
          v = v < 0 ? 0 : v > 1023 ? 1023 : v;
          v = (v + 2) >> 2;
          out[r] = uint8_t(v > 255 ? 255 : v);
        }
        out[3] = 255;
      }
    }
    return true;
  }

 private:
  uint32_t base_;
  std::vector<uint8_t> memory_;
  uint32_t errors_ = 0;
  Frame frame_;
};

}  // namespace fake_gen7_vebox
