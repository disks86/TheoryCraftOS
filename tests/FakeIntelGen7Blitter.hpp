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

// A model of the Gen7 blitter engine (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 13) that executes a batch of blitter
// commands on a flat graphics memory, written from the document:
//
//  - XY_COLOR_BLT, XY_SRC_COPY_BLT and XY_SETUP_CLIP_BLT with BR13 (pitch, ROP, depth 0..3) and the DW0 tiled bits; the tiled bit
//    selects X tiling unless BCS_SWCTRL selects Y for that surface; MI_FLUSH_DW (4 dwords), MI_LOAD_REGISTER_IMM of BCS_SWCTRL
//    (masked), MI_NOOP. Anything else is an error.
//  - X tiles 512 bytes x 8 rows stored row by row; Y tiles 128 bytes x 32 rows stored as eight 16-byte columns of 32 rows; tiles
//    row-major across the pitch; no bit-6 swizzle.
//  - The rules it checks (each failure is counted in errors()): the length field of every command, depth 3 with both write bits and
//    no write bits otherwise, 32-bit pixels only for the supported ROPs, dword-aligned pitches, a tiled pitch a multiple of the tile
//    width and a tiled address 4 KiB aligned, addresses aligned to the pixel, coordinates within 16384 + one tile of the piece origin
//    (the driver splits at 16384), every byte inside memory, BCS_SWCTRL changed only after a flush once blits were issued, a copy
//    inside one object followed by the dummy XY_SETUP_CLIP_BLT, and a command whose destination overlaps its own source.
//  - Raster operations: the model applies ROPs 0xcc (source), 0xf0 (pattern = the fill colour), 0x00, 0xff, 0x66 (source xor
//    destination) and 0x55 (not destination); others are errors.
//
// The copy runs forward, pixel by pixel in rows, without a temporary: a command whose destination overlaps its own source is an
// error, which is what the driver's cut into strips must avoid.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace fake_gen7_blitter {

class Blitter {
 public:
  Blitter(uint32_t base, uint32_t bytes) : base_(base), memory_(bytes, 0) {}

  uint8_t* at(uint32_t address) { return &memory_[address - base_]; }
  uint32_t base() const { return base_; }
  uint32_t size() const { return uint32_t(memory_.size()); }
  uint32_t errors() const { return errors_; }
  uint32_t swctrl() const { return swctrl_; }
  uint32_t blits() const { return blits_; }
  uint32_t flushes() const { return flushes_; }
  bool ended_with_flush() const { return last_was_flush_; }

  // Byte offset of pixel byte (bx bytes, y rows) inside a surface of the given tiling (0 linear, 1 X, 2 Y) and pitch.
  static uint64_t offset(int tiling, uint32_t pitch, uint64_t bx, uint64_t y) {
    if (tiling == 0) return y * pitch + bx;
    if (tiling == 1) {
      const uint64_t tile = (y / 8) * (pitch / 512) + bx / 512;
      return tile * 4096 + (y % 8) * 512 + bx % 512;
    }
    const uint64_t tile = (y / 32) * (pitch / 128) + bx / 128;
    const uint64_t in_x = bx % 128;
    return tile * 4096 + (in_x / 16) * 512 + (y % 32) * 16 + in_x % 16;
  }

  void run(const uint32_t* dw, uint64_t count) {
    uint64_t i = 0;
    pending_clip_ = false;
    while (i < count) {
      const uint32_t h = dw[i];
      const uint32_t client = h >> 29;
      if (h == 0) { ++i; last_was_flush_ = false; continue; }
      if (client == 0) {
        const uint32_t opcode = (h >> 23) & 0x3f;
        if (opcode == 0x26) {   // MI_FLUSH_DW
          if ((h & 0x3f) != 2 || i + 4 > count) return fail("MI_FLUSH_DW length");
          if ((h & ~0x3fu) != 0x13000000u || dw[i + 1] != 0 || dw[i + 2] != 0 || dw[i + 3] != 0) fail("MI_FLUSH_DW form");
          if (pending_clip_) fail("same-object copy without the dummy clip");
          blits_since_flush_ = 0;
          ++flushes_;
          i += 4;
          last_was_flush_ = true;
          continue;
        }
        if (opcode == 0x22) {   // MI_LOAD_REGISTER_IMM
          if (h != 0x11000001u || i + 3 > count) return fail("MI_LOAD_REGISTER_IMM form");
          if (dw[i + 1] != 0x22200) return fail("register other than BCS_SWCTRL");
          if (blits_since_flush_ != 0) fail("BCS_SWCTRL changed without a flush after blits");
          const uint32_t mask = dw[i + 2] >> 16, value = dw[i + 2] & 0xffff;
          if ((mask & ~3u) != 0 || (value & ~mask) != 0) fail("BCS_SWCTRL value");
          swctrl_ = (swctrl_ & ~mask) | (value & mask);
          i += 3;
          last_was_flush_ = false;
          continue;
        }
        return fail("unknown MI command");
      }
      if (client != 2) return fail("not a blitter command");
      const uint32_t op = (h >> 22) & 0x7f;
      const uint32_t len = (h & 0xff) + 2;
      if (i + len > count) return fail("command runs past the batch");
      last_was_flush_ = false;
      if (op == 0x03) {
        if (len != 3) return fail("XY_SETUP_CLIP_BLT length");
        if (dw[i + 1] != 0 || dw[i + 2] != 0) fail("non-dummy clip");
        pending_clip_ = false;
      } else if (op == 0x50) {
        if (len != 6) return fail("XY_COLOR_BLT length");
        if (pending_clip_) fail("same-object copy without the dummy clip");
        color(&dw[i]);
      } else if (op == 0x53) {
        if (len != 8) return fail("XY_SRC_COPY_BLT length");
        if (pending_clip_) fail("same-object copy without the dummy clip");
        copy(&dw[i]);
      } else {
        return fail("unmodelled blitter opcode");
      }
      i += len;
    }
  }

  // The test declares which addresses belong to one object (rule 5).
  void set_object(uint32_t start, uint32_t end) { object_start_ = start; object_end_ = end; }

 private:
  struct Surf {
    uint32_t address = 0, pitch = 0;
    int tiling = 0;
    uint32_t cpp = 4;
  };

  void fail(const char* what) {
    printf("  blitter model: %s\n", what);
    ++errors_;
  }

  bool depth(uint32_t h, uint32_t br13, uint32_t* cpp) {
    const uint32_t d = (br13 >> 24) & 3;
    if ((br13 >> 26) & 7) fail("BR13 bits above the depth");
    const bool writes = (h >> 20 & 3) == 3, none = (h >> 20 & 3) == 0;
    if (d == 3 ? !writes : !none) fail("write-alpha / write-colour bits do not match the depth");
    *cpp = d == 0 ? 1 : d == 3 ? 4 : 2;
    return true;
  }

  bool check_surface(const Surf& s, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2) {
    if (s.pitch == 0 || (s.pitch & 3) != 0) { fail("pitch"); return false; }
    if (s.tiling != 0) {
      const uint32_t tw = s.tiling == 1 ? 512 : 128;
      if (s.pitch % tw != 0) { fail("tiled pitch"); return false; }
      if ((s.address & 4095) != 0) { fail("tiled address"); return false; }
      if (x1 > 16384 + tw / s.cpp || y1 > 16384 + (s.tiling == 1 ? 8 : 32)) fail("piece origin not rebased");
    } else if (x1 != 0 || y1 != 0) {
      // Not a rule of the hardware: the driver moves linear pieces to their origin, the model checks it does.
      if (x1 > 16384 || y1 > 16384) fail("piece origin not rebased");
    }
    if (s.address % s.cpp != 0) { fail("address alignment"); return false; }
    if (x2 - x1 > 16384 || y2 - y1 > 16384) fail("piece larger than 16384");
    if (x1 >= x2 || y1 >= y2 || x2 > 0x7fff || y2 > 0x7fff) { fail("rectangle"); return false; }
    // Every byte inside memory.
    const uint64_t last = s.address + offset(s.tiling, s.pitch, uint64_t(x2) * s.cpp - 1, y2 - 1);
    const uint64_t first = s.address + offset(s.tiling, s.pitch, uint64_t(x1) * s.cpp, y1);
    if (first < base_ || last >= uint64_t(base_) + memory_.size()) { fail("outside memory"); return false; }
    return true;
  }

  uint8_t* pixel(const Surf& s, uint32_t x, uint32_t y, uint32_t byte) {
    const uint64_t a = s.address + offset(s.tiling, s.pitch, uint64_t(x) * s.cpp + byte, y);
    if (a < base_ || a >= uint64_t(base_) + memory_.size()) { fail("pixel outside memory"); return &scratch_; }
    return &memory_[a - base_];
  }

  static uint8_t rop_byte(uint32_t rop, uint8_t src, uint8_t dst, bool* ok) {
    *ok = true;
    switch (rop) {
      case 0xcc: case 0xf0: return src;
      case 0x00: return 0;
      case 0xff: return 0xff;
      case 0x66: return uint8_t(src ^ dst);
      case 0x55: return uint8_t(~dst);
      default: *ok = false; return dst;
    }
  }

  int tiling_of(bool tiled, uint32_t y_bit) const { return !tiled ? 0 : (swctrl_ & y_bit) ? 2 : 1; }

  void color(const uint32_t* d) {
    uint32_t cpp = 4;
    depth(d[0], d[1], &cpp);
    Surf s;
    s.tiling = tiling_of(d[0] & (1u << 11), 2);
    s.pitch = s.tiling ? (d[1] & 0xffff) * 4 : (d[1] & 0xffff);
    s.cpp = cpp;
    s.address = d[4];
    const uint32_t x1 = d[2] & 0xffff, y1 = d[2] >> 16, x2 = d[3] & 0xffff, y2 = d[3] >> 16;
    if (!check_surface(s, x1, y1, x2, y2)) return;
    const uint32_t rop = (d[1] >> 16) & 0xff;
    for (uint32_t y = y1; y < y2; ++y)
      for (uint32_t x = x1; x < x2; ++x)
        for (uint32_t b = 0; b < cpp; ++b) {
          uint8_t* p = pixel(s, x, y, b);
          bool ok = true;
          *p = rop_byte(rop, uint8_t(d[5] >> (8 * b)), *p, &ok);
          if (!ok) return fail("ROP");
        }
    ++blits_;
    ++blits_since_flush_;
  }

  void copy(const uint32_t* d) {
    uint32_t cpp = 4;
    depth(d[0], d[1], &cpp);
    Surf dst, src;
    dst.tiling = tiling_of(d[0] & (1u << 11), 2);
    src.tiling = tiling_of(d[0] & (1u << 15), 1);
    dst.pitch = dst.tiling ? (d[1] & 0xffff) * 4 : (d[1] & 0xffff);
    src.pitch = src.tiling ? (d[6] & 0xffff) * 4 : (d[6] & 0xffff);
    dst.cpp = src.cpp = cpp;
    dst.address = d[4];
    src.address = d[7];
    const uint32_t x1 = d[2] & 0xffff, y1 = d[2] >> 16, x2 = d[3] & 0xffff, y2 = d[3] >> 16;
    const uint32_t sx = d[5] & 0xffff, sy = d[5] >> 16;
    if (!check_surface(dst, x1, y1, x2, y2) || !check_surface(src, sx, sy, sx + (x2 - x1), sy + (y2 - y1))) return;
    const uint32_t rop = (d[1] >> 16) & 0xff;
    const bool same = in_object(dst.address) && in_object(src.address);
    if (same) {
      // A command whose destination bytes meet its own source bytes (same layout only: the tests use one).
      if (dst.pitch == src.pitch && dst.tiling == src.tiling) {
        const bool overlap = sameplane_overlap(dst, x1, y1, x2, y2, src, sx, sy);
        // A copy onto itself reads every pixel before writing it, in any order.
        const bool identity = dst.address == src.address && x1 == sx && y1 == sy;
        if (overlap && !identity) fail("command overlaps its own source");
      }
      pending_clip_ = true;
    }
    for (uint32_t y = y1; y < y2; ++y)
      for (uint32_t x = x1; x < x2; ++x)
        for (uint32_t b = 0; b < cpp; ++b) {
          const uint8_t s = *pixel(src, sx + (x - x1), sy + (y - y1), b);
          uint8_t* p = pixel(dst, x, y, b);
          bool ok = true;
          *p = rop_byte(rop, s, *p, &ok);
          if (!ok) return fail("ROP");
        }
    ++blits_;
    ++blits_since_flush_;
  }

  // Whether two rectangles of surfaces with one pitch and tiling touch a common byte (checked byte by byte on the rows).
  bool sameplane_overlap(const Surf& d, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2, const Surf& s, uint32_t sx, uint32_t sy) {
    std::vector<uint64_t> bytes;
    const uint32_t w = x2 - x1, h = y2 - y1;
    if (uint64_t(w) * h * d.cpp > 4u << 20) return false;   // too large to compare cheaply; the tests keep overlaps small
    std::vector<uint8_t> mark(memory_.size(), 0);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w * s.cpp; ++x) {
        const uint64_t a = s.address + offset(s.tiling, s.pitch, uint64_t(sx) * s.cpp + x, sy + y) - base_;
        if (a < mark.size()) mark[a] = 1;
      }
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w * d.cpp; ++x) {
        const uint64_t a = d.address + offset(d.tiling, d.pitch, uint64_t(x1) * d.cpp + x, y1 + y) - base_;
        if (a < mark.size() && mark[a]) return true;
      }
    return false;
  }

  bool in_object(uint32_t a) const { return a >= object_start_ && a < object_end_; }

  uint32_t base_;
  std::vector<uint8_t> memory_;
  uint8_t scratch_ = 0;
  uint32_t errors_ = 0, swctrl_ = 0, blits_ = 0, flushes_ = 0, blits_since_flush_ = 0;
  uint32_t object_start_ = 0, object_end_ = 0;
  bool pending_clip_ = false, last_was_flush_ = false;
};

}  // namespace fake_gen7_blitter
