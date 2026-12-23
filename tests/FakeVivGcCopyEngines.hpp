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

// A model of the RS and the BLT engine of a GC core (GCSeries.md section 11), written from the document's state tables, not from the
// driver: it replays the state writes the front-end model executed (FakeVivGcFe::writes) and, at each RS_KICKER = 0xBEEBBEEB or BLT
// CLEAR_IMAGE / COPY_IMAGE command, performs the operation on a byte array that stands for GPU memory.
//
// Assumptions of this model:
//   - Layouts (section 11 "Image layouts"): linear, tiled (4x4 tiles, a row of tiles is 4 x the pixel-row stride), super-tiled (the
//     document's group / tile / pixel formula, super-tile n at n x 4096 x bpp), and the split forms (the tile number of the unsplit layout
//     picks the pipe base, even 0, odd 1, and the offset from each base is halved).
//   - RS: the stride fields hold 4 x the pixel-row stride for tiled layouts; SOURCE_TILED / DEST_TILED with TILING select super-tiling and
//     MULTI the split forms. Pipe p covers the window rows [RS_PIPE_OFFSET(p).Y, + WINDOW_SIZE.HEIGHT) from RS_PIPE_*_ADDR(p) (pipe 0 and,
//     for a split layout, pipe 1 as the second base) when `per_pipe` is set; otherwise one window from RS_SOURCE/DEST_ADDR. A clear
//     (MODE ENABLED1) fills each pixel's bytes from FILL_VALUE(0) at (byte address mod 4) for pixels of up to 4 bytes, and from the
//     64-bit FILL_VALUE(1):FILL_VALUE(0) at (byte address mod 8) for 8-byte pixels (64BPP_CLEAR); only BITS 0xFFFF is modelled. A copy moves pixels of the same size unchanged; downsampling, flip and format conversion are not modelled.
//     A width not a multiple of 16 or a height not a multiple of 4 is a violation (the hardware corrupts memory).
//   - BLT: a command is accepted only between BLT_ENABLE = 1 and 0 and between two BLT_SET_COMMAND = 3 writes. CLEAR_IMAGE fills the
//     rectangle of the destination with BLT_CLEAR_COLOR1:0 (bpp = CLEAR_BPP + 1 bytes of it); COPY_IMAGE copies the rectangle unchanged
//     between images of the same format, FLIP_Y mirroring the destination rows. The tiling codes are 0 linear, 1 tiled, 3 super-tiled.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace drivertest {

class FakeVivGcCopyEngines {
 public:
  static constexpr uint32_t kBase = 0x40000000;
  static constexpr uint32_t kBytes = 4u << 20;

  explicit FakeVivGcCopyEngines(uint32_t pipes = 1, bool per_pipe = false) : memory(kBytes, 0), pipes_(pipes), per_pipe_(per_pipe) {}

  std::vector<uint8_t> memory;
  std::vector<std::string> violations;
  uint32_t rs_operations = 0, blt_operations = 0;

  uint8_t* at(uint32_t address) { return address >= kBase && address - kBase < kBytes ? memory.data() + (address - kBase) : nullptr; }

  void replay(const std::vector<std::pair<uint32_t, uint32_t>>& writes) {
    for (const auto& [offset, value] : writes) {
      state_[offset] = value;
      if (offset == 0x01600 && value == 0xBEEBBEEB) rs_kick();
      if (offset == 0x140B8) blt_enabled_ = (value & 1) != 0;
      if (offset == 0x140AC) {
        if (value != 3) violations.push_back("BLT_SET_COMMAND not 3");
        if (pending_command_ != 0) {
          blt_execute(pending_command_);
          pending_command_ = 0;
        } else {
          armed_ = true;
        }
      }
      if (offset == 0x14060) {
        if (!blt_enabled_ || !armed_) violations.push_back("BLT_COMMAND outside its bracket");
        armed_ = false;
        pending_command_ = value & 0xF;
      }
    }
    if (pending_command_ != 0) violations.push_back("BLT_COMMAND without the closing SET_COMMAND");
  }

  // Section 11's texel offsets.
  static uint64_t offset_of(uint32_t layout, uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride) {
    switch (layout) {
      case kLinear: return uint64_t{y} * stride + uint64_t{x} * bpp;
      case kTiled: return uint64_t{y / 4} * stride * 4 + uint64_t{x / 4} * 16 * bpp + ((y % 4) * 4 + x % 4) * bpp;
      default: {
        const uint32_t per_row = stride / bpp / 64;   // super-tiles across
        const uint64_t n = uint64_t{y / 64} * per_row + x / 64;
        const uint32_t sx = x % 64, sy = y % 64;
        const uint32_t group = (sy / 16) * 8 + sx / 8, tile = ((sy % 16) / 4) * 2 + (sx % 8) / 4, pixel = (sy % 4) * 4 + sx % 4;
        return n * 4096 * bpp + (uint64_t{group} * 8 * 16 + tile * 16 + pixel) * bpp;
      }
    }
  }
  static constexpr uint32_t kLinear = 0, kTiled = 1, kSuper = 2;

 private:
  uint32_t get(uint32_t offset) const {
    auto it = state_.find(offset);
    return it == state_.end() ? 0 : it->second;
  }

  static uint32_t rs_bpp(uint32_t format) {
    if (format <= 0x4 || format == 0x7 || format == 0x18) return 2;
    if (format == 0x5 || format == 0x6 || format == 0x16 || format == 0x17) return 4;
    if (format == 0x10) return 1;
    if (format == 0x15) return 8;
    return 0;
  }

  struct Surface {
    uint32_t base[2];
    uint32_t layout;
    bool multi;
    uint32_t stride;   // pixel row
    uint32_t bpp;
  };

  uint8_t* texel(const Surface& s, uint32_t x, uint32_t y) {
    uint64_t offset = offset_of(s.layout, x, y, s.bpp, s.stride);
    uint32_t base = s.base[0];
    if (s.multi) {
      const uint64_t tile = offset / (16 * s.bpp);
      base = s.base[tile % 2];
      offset = (tile / 2) * 16 * s.bpp + offset % (16 * s.bpp);
    }
    uint8_t* p = at(static_cast<uint32_t>(base + offset));
    if (!p || !at(static_cast<uint32_t>(base + offset + s.bpp - 1))) violations.push_back("RS/BLT access outside memory");
    return p;
  }

  void rs_kick() {
    ++rs_operations;
    const uint32_t config = get(0x01604);
    const uint32_t src_stride = get(0x0160C), dst_stride = get(0x01614);
    const uint32_t window = get(0x01620);
    const uint32_t width = window & 0xFFFF, height = window >> 16;
    if (width % 16 != 0 || width == 0) violations.push_back("RS width not a multiple of 16");
    if (height % 4 != 0 || height == 0) violations.push_back("RS height not a multiple of 4");
    const uint32_t sbpp = rs_bpp(config & 0x1F), dbpp = rs_bpp((config >> 8) & 0x1F);
    if (sbpp == 0 || dbpp == 0) {
      violations.push_back("RS format not modelled");
      return;
    }
    auto surface = [&](bool source) {
      const uint32_t word = source ? src_stride : dst_stride;
      const bool tiled = (config >> (source ? 7 : 14)) & 1;
      Surface s{};
      s.layout = !tiled ? kLinear : (word >> 31) ? kSuper : kTiled;
      s.multi = (word >> 30) & 1;
      s.stride = tiled ? (word & 0x3FFFF) / 4 : (word & 0x3FFFF);
      s.bpp = source ? sbpp : dbpp;
      return s;
    };
    Surface src = surface(true), dst = surface(false);
    const uint32_t clear = get(0x0163C);
    const uint32_t mode = (clear >> 16) & 3;
    if (mode != 0 && (clear & 0xFFFF) != 0xFFFF) violations.push_back("RS partial clear mask not modelled");
    if ((config & 0x60) != 0 || (config >> 29) != 0) {
      return;   // downsample / swap / flip: not modelled (the tests check those states)
    }
    const uint64_t pattern = uint64_t{get(0x01640)} | uint64_t{get(0x01644)} << 32;
    const uint32_t passes = per_pipe_ ? pipes_ : 1;
    for (uint32_t p = 0; p < passes; ++p) {
      if (per_pipe_) {
        src.base[0] = get(0x016C0);
        src.base[1] = get(0x016C4);
        dst.base[0] = get(0x016E0);
        dst.base[1] = get(0x016E4);
        if (!src.multi && get(0x016C0 + 4 * p) != src.base[0]) violations.push_back("RS pipe source base differs");
        if (!dst.multi && get(0x016E0 + 4 * p) != dst.base[0]) violations.push_back("RS pipe dest base differs");
      } else {
        src.base[0] = src.base[1] = get(0x01608);
        dst.base[0] = dst.base[1] = get(0x01610);
      }
      const uint32_t origin = per_pipe_ ? (get(0x01700 + 4 * p) >> 16) : 0;
      for (uint32_t y = origin; y < origin + height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          uint8_t* d = texel(dst, x, y);
          if (!d) return;
          if (mode != 0) {
            const uint32_t address = static_cast<uint32_t>(d - memory.data()) + kBase;
            const uint32_t period = dbpp == 8 ? 8 : 4;
            for (uint32_t b = 0; b < dbpp; ++b) d[b] = static_cast<uint8_t>(pattern >> (8 * ((address + b) % period)));
          } else {
            const uint8_t* s = texel(src, x, y);
            if (!s) return;
            if (sbpp != dbpp) {
              violations.push_back("RS conversion not modelled");
              return;
            }
            for (uint32_t b = 0; b < dbpp; ++b) d[b] = s[b];
          }
        }
      }
    }
  }

  Surface blt_surface(bool source) const {
    const uint32_t stride = get(source ? 0x14008 : 0x14024);
    const uint32_t tiling = (stride >> 29) & 3;
    Surface s{};
    s.layout = tiling == 0 ? kLinear : tiling == 1 ? kTiled : kSuper;
    s.multi = false;
    s.stride = stride & 0xFFFFF;
    s.base[0] = s.base[1] = get(source ? 0x14000 : 0x14018);
    return s;
  }

  void blt_execute(uint32_t command) {
    ++blt_operations;
    const uint32_t size = get(0x14030);
    const uint32_t width = size & 0xFFFF, height = size >> 16;
    const uint32_t dpos = get(0x1402C);
    const uint32_t dx = dpos & 0xFFFF, dy = dpos >> 16;
    Surface dst = blt_surface(false);
    if (command == 1) {
      const uint32_t bpp = ((get(0x14064) >> 7) & 7) + 1;
      dst.bpp = bpp;
      const uint64_t value = uint64_t{get(0x14044)} | uint64_t{get(0x14048)} << 32;
      if (get(0x1404C) != 0xFFFFFFFF || get(0x14050) != 0xFFFFFFFF) violations.push_back("BLT partial clear mask not modelled");
      for (uint32_t y = dy; y < dy + height; ++y)
        for (uint32_t x = dx; x < dx + width; ++x) {
          uint8_t* d = texel(dst, x, y);
          if (!d) return;
          for (uint32_t b = 0; b < bpp; ++b) d[b] = static_cast<uint8_t>(value >> (8 * b));
        }
      return;
    }
    if (command == 2) {
      Surface src = blt_surface(true);
      const uint32_t sformat = (get(0x14008) >> 21) & 0x3F, dformat = (get(0x14024) >> 21) & 0xFF;
      if (sformat != dformat) {
        violations.push_back("BLT conversion not modelled");
        return;
      }
      const uint32_t bpp = blt_bpp(sformat);
      if (bpp == 0) {
        violations.push_back("BLT format not modelled");
        return;
      }
      src.bpp = dst.bpp = bpp;
      const uint32_t spos = get(0x14014);
      const uint32_t sx = spos & 0xFFFF, sy = spos >> 16;
      const bool flip = (get(0x14028) & 0x80000) != 0;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const uint8_t* s = texel(src, sx + x, sy + y);
          uint8_t* d = texel(dst, dx + x, dy + (flip ? height - 1 - y : y));
          if (!s || !d) return;
          for (uint32_t b = 0; b < bpp; ++b) d[b] = s[b];
        }
    }
  }

  static uint32_t blt_bpp(uint32_t format) {
    if (format == 0x5 || format == 0x6 || format == 0x16) return 4;
    if (format <= 0x4 || format == 0x18 || format == 0x24 || format == 0x20) return 2;
    if (format == 0x10 || format == 0x21 || format == 0x23) return 1;
    if (format == 0x1C) return 8;
    return 0;
  }

  uint32_t pipes_;
  bool per_pipe_;
  std::map<uint32_t, uint32_t> state_;
  bool blt_enabled_ = false, armed_ = false;
  uint32_t pending_command_ = 0;
};

}  // namespace drivertest
