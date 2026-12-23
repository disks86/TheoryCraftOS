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

// A model of the 2D drawing engine of a GC core (GCSeries.md section 13, states of GCSeries.Registers2D.md), written from the document,
// not from the driver: it replays the state writes the front-end model executed (FakeVivGcFe::writes) up to each DRAW_2D it recorded and
// performs the drawing on a byte array that stands for GPU memory.
//
// Assumptions of this model:
//   - The DE draws only while GL_PIPE_SELECT selects the 2D pipe (a DRAW_2D on the 3D pipe is a violation).
//   - Linear, unrotated surfaces of 1, 2 or 4 bytes per pixel (A8; the 16-bit formats and RG16; X8R8G8B8 and A8R8G8B8); rotation, tiling,
//     alpha blending, YUV and monochrome sources and format conversion are not modelled (a DRAW_2D using them is skipped and counted).
//   - Rectangles are clipped to DE_CLIP_TOP_LEFT / DE_CLIP_BOTTOM_RIGHT, both corners exclusive at the bottom right (as the document's
//     image check shows). An empty rectangle is a violation.
//   - CLEAR writes the low bytes of DE_CLEAR_PIXEL_VALUE32, byte i only when bit i of DE_CLEAR_BYTE_MASK is set.
//   - BIT_BLT walks rows top to bottom and pixels left to right, BIT_BLT_REVERSED bottom to top and right to left, reading each source
//     pixel just before writing its destination (so an overlapping copy in the wrong direction smears, as on hardware).
//   - STRETCH_BLT reads source pixel origin + ((d x factor) >> 16) for destination offset d, the 15.16 DE_STRETCH_FACTOR_LOW/HIGH.
//   - The ROP is the ternary code ROP_FG with bit index (P << 2) | (S << 1) | D, applied bit by bit; P is DE_PATTERN_FG_COLOR for a solid
//     pattern, or for an 8x8 monochrome pattern bit ((y + ORIGIN_Y) & 7) * 8 + ((x + ORIGIN_X) & 7) of DE_PATTERN_HIGH:LOW selecting
//     DE_PATTERN_FG_COLOR (set) or DE_PATTERN_BG_COLOR (clear). The source must have the destination's format.
//   - Colour keys (DE_PE_TRANSPARENCY): SOURCE = KEY skips pixels whose source lies in [DE_SRC_COLOR_BG, DE_SRC_COLOR_KEY_HIGH];
//     DESTINATION = KEY writes only pixels whose destination lies in [DE_DEST_COLOR_KEY, DE_DEST_COLOR_KEY_HIGH].
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeVivGcFe.hpp"

namespace drivertest {

class FakeVivGc2d {
 public:
  static constexpr uint32_t kBase = 0x40000000;
  static constexpr uint32_t kBytes = 4u << 20;

  FakeVivGc2d() : memory(kBytes, 0) {}

  std::vector<uint8_t> memory;
  std::vector<std::string> violations;
  uint32_t drawn = 0, skipped = 0;   // DRAW_2D commands performed and not modelled

  uint8_t* at(uint32_t address) { return address >= kBase && address - kBase < kBytes ? memory.data() + (address - kBase) : nullptr; }
  uint32_t pixel(uint32_t address, uint32_t bpp) {
    uint32_t v = 0;
    if (uint8_t* p = at(address); p && address - kBase + bpp <= kBytes) memcpy(&v, p, bpp);
    return v;
  }
  void set_pixel(uint32_t address, uint32_t bpp, uint32_t value) {
    if (uint8_t* p = at(address); p && address - kBase + bpp <= kBytes) memcpy(p, &value, bpp);
  }

  void replay(const FakeVivGcFe& fe) {
    size_t next = 0;
    for (const FakeVivGcFe::Draw2d& draw : fe.draws_2d) {
      for (; next < draw.writes_before && next < fe.writes.size(); ++next) state_[fe.writes[next].first] = fe.writes[next].second;
      execute(draw.rectangles);
    }
  }

 private:
  uint32_t get(uint32_t offset) const {
    auto it = state_.find(offset);
    return it == state_.end() ? 0 : it->second;
  }
  static uint32_t bpp_of(uint32_t format) {
    if (format <= 0x4 || format == 0x13) return 2;
    if (format == 0x5 || format == 0x6) return 4;
    if (format == 0x10) return 1;
    return 0;
  }
  static uint32_t rop3(uint32_t code, uint32_t p, uint32_t s, uint32_t d) {
    uint32_t r = 0;
    for (uint32_t k = 0; k < 8; ++k) {
      if (!((code >> k) & 1)) continue;
      r |= ((k & 4) ? p : ~p) & ((k & 2) ? s : ~s) & ((k & 1) ? d : ~d);
    }
    return r;
  }

  void execute(const std::vector<uint32_t>& rects) {
    if ((get(0x3800) & 1) != 1) violations.push_back("DRAW_2D while the 3D pipe is selected");
    const uint32_t dest_config = get(0x1234);
    const uint32_t format = dest_config & 0x1F, command = (dest_config >> 12) & 0xF;
    const uint32_t bpp = bpp_of(format);
    const bool rotated = ((get(0x1230) >> 16) & 1) || ((get(0x1208) >> 16) & 1);
    const bool tiled = ((dest_config >> 8) & 1) || ((get(0x120C) >> 7) & 1);
    const bool blend = get(0x127C) & 1;
    if (bpp == 0 || rotated || tiled || blend || command > 4 || command == 1) {
      ++skipped;
      return;
    }
    const uint32_t dest = get(0x1228), dstride = get(0x122C) & 0x3FFFF;
    const uint32_t clip_l = get(0x1260) & 0x7FFF, clip_t = (get(0x1260) >> 16) & 0x7FFF;
    const uint32_t clip_r = get(0x1264) & 0x7FFF, clip_b = (get(0x1264) >> 16) & 0x7FFF;
    const uint32_t value = get(0x12C0), byte_mask = get(0x1268);
    const uint32_t rop = get(0x125C) & 0xFF;
    const uint32_t src = get(0x1200), sstride = get(0x1204) & 0x3FFFF, sformat = (get(0x120C) >> 24) & 0x1F;
    const uint32_t ox = get(0x1210) & 0xFFFF, oy = get(0x1210) >> 16;
    const uint32_t fx = get(0x1220) & 0x7FFFFFFF, fy = get(0x1224) & 0x7FFFFFFF;
    const uint32_t transparency = get(0x12D4);
    const bool skey = (transparency & 3) == 2, dkey = ((transparency >> 8) & 3) == 2;
    const uint32_t skey_lo = get(0x1218), skey_hi = get(0x12DC), dkey_lo = get(0x12C4), dkey_hi = get(0x12E0);
    const uint32_t pconfig = get(0x123C);
    const bool uses_source = ((rop >> 2) ^ rop) & 0x33, uses_pattern = ((rop >> 4) ^ rop) & 0x0F;
    if (command != 0 && uses_source && sformat != format) {
      ++skipped;   // format conversion is not modelled
      return;
    }
    if (command != 0 && uses_pattern && ((pconfig >> 4) & 1) && (pconfig & 0xF) != 0xA) {
      ++skipped;   // memory patterns are not modelled
      return;
    }
    const uint32_t mask = bpp == 4 ? 0xFFFFFFFF : ((1u << (8 * bpp)) - 1);
    for (size_t i = 0; i + 1 < rects.size(); i += 2) {
      const uint32_t l = rects[i] & 0xFFFF, t = rects[i] >> 16, r = rects[i + 1] & 0xFFFF, b = rects[i + 1] >> 16;
      if (r <= l || b <= t) {
        violations.push_back("empty DRAW_2D rectangle");
        continue;
      }
      const bool reverse = command == 3;
      for (uint32_t step_y = 0; step_y < b - t; ++step_y) {
        const uint32_t y = reverse ? b - 1 - step_y : t + step_y;
        for (uint32_t step_x = 0; step_x < r - l; ++step_x) {
          const uint32_t x = reverse ? r - 1 - step_x : l + step_x;
          if (x < clip_l || x >= clip_r || y < clip_t || y >= clip_b) continue;
          const uint32_t daddr = dest + y * dstride + x * bpp;
          if (!at(daddr)) {
            violations.push_back("DE write outside memory");
            return;
          }
          const uint32_t d = pixel(daddr, bpp);
          uint32_t out;
          if (command == 0) {
            out = d;
            for (uint32_t byte = 0; byte < bpp; ++byte)
              if ((byte_mask >> byte) & 1) out = (out & ~(0xFFu << (8 * byte))) | (value & (0xFFu << (8 * byte)));
          } else {
            uint32_t s = 0;
            const uint32_t sx = command == 4 ? ox + static_cast<uint32_t>((uint64_t{x - l} * fx) >> 16) : ox + (x - l);
            const uint32_t sy = command == 4 ? oy + static_cast<uint32_t>((uint64_t{y - t} * fy) >> 16) : oy + (y - t);
            if (uses_source) {
              const uint32_t saddr = src + sy * sstride + sx * bpp;
              if (!at(saddr)) {
                violations.push_back("DE read outside memory");
                return;
              }
              s = pixel(saddr, bpp);
            }
            uint32_t p = get(0x1254);
            if (((pconfig >> 4) & 1) && (pconfig & 0xF) == 0xA) {
              const uint32_t px = (x + ((pconfig >> 16) & 7)) & 7, py = (y + ((pconfig >> 20) & 7)) & 7;
              const uint64_t bits = (uint64_t{get(0x1244)} << 32) | get(0x1240);
              p = ((bits >> (py * 8 + px)) & 1) ? get(0x1254) : get(0x1250);
            }
            if (skey && uses_source && s >= skey_lo && s <= skey_hi) continue;
            if (dkey && !(d >= dkey_lo && d <= dkey_hi)) continue;
            out = rop3(rop, p, s, d);
          }
          set_pixel(daddr, bpp, out & mask);
        }
      }
    }
    ++drawn;
  }

  std::map<uint32_t, uint32_t> state_;
};

}  // namespace drivertest
