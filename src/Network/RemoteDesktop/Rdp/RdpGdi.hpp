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

// The rasterizer of the RDP drawing orders (MS-RDPEGDI): what Windows' GDI does to a 32-bit surface for the orders' operations, written so
// that every write is clipped to the target and to the order's clipping rectangle.
//  - blit(): the 256 ternary raster operations (ROP3) of a destination D, a source S (a picture, possibly the target itself) and a pattern P
//    (an 8x8 brush placed at its origin). Bit i of the ROP code holds the result for the operand bits i = (P << 2) | (S << 1) | D. The common
//    codes (SRCCOPY, PATCOPY, BLACKNESS, WHITENESS, DSTINVERT, PATINVERT, SRCINVERT, SRCAND, SRCPAINT, SRCERASE, NOTSRCCOPY, NOTSRCERASE,
//    MERGECOPY, MERGEPAINT, PATPAINT, the text codes 0xB8 and 0xE2, ...) get a loop of their own, chosen once before the rows; the others go
//    through the generic evaluator.
//  - line(): a one-pixel pen with a binary raster operation (ROP2, R2_BLACK 1 to R2_WHITE 16), Bresenham as Windows draws it: the first pixel
//    drawn and the last one not, the error term's ties broken by the octant's bias (octants 3, 5, 6 and 8 take it, as in Wine's dibdrv).
//  - polygon(): a filled polygon, alternate (even-odd) or winding (non-zero) fill, of the pixels whose centres lie inside (the top and left
//    edges in, the bottom and right edges out).
//  - ellipse(): the ellipse inscribed in a rectangle (right and bottom exclusive, as GDI's Ellipse), filled (the pixels whose centres lie in
//    it) or outlined (those of them with a 4-neighbour outside).
//  - glyph(): a 1-bit glyph (rows padded to a byte, the most significant bit leftmost) whose set bits take the brush.
//  - nine_grid(): a NineGrid bitmap (MS-RDPEGDI 2.2.2.2.1.3.4.1, 4.4) drawn into a rectangle as Windows' DrawNineGrid (DrvNineGrid) does: the
//    four corners keep their size, the top and bottom edges are stretched or tiled across, the left and right ones down, the centre both
//    ways (DSDNG_TILE tiles the edges and the centre, from their first pixel; otherwise they are stretched, each shown pixel taking the
//    source pixel under its centre, as StretchBlt's COLORONCOLOR mode). A destination narrower or lower than the two borders shrinks them
//    in proportion, as does a source part smaller than its borders. DSDNG_TRUESIZE draws the source part unscaled from the top left,
//    clipped to the rectangle; DSDNG_MUSTFLIP mirrors the result left to right. The pixels are composed with AlphaBlend's per-pixel alpha
//    (the source premultiplied: D = S + D (255 - As) / 255) with DSDNG_PERPIXELALPHA, with TransparentBlt (the transparent colour left out)
//    with DSDNG_TRANSPARENT, else copied.
// Pixels are 0xAARRGGBB; alpha is always written as 0xFF (the raster operations act on the colour bits).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace network::remote::rdp::gdi {

constexpr uint32_t kOpaque = 0xFF000000u;

// A rectangle, right and bottom exclusive.
struct Rect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
  bool empty() const { return left >= right || top >= bottom; }
};
Rect intersect(const Rect& a, const Rect& b);
// Grows `*into` to hold `r` too (an empty rectangle adds nothing).
void unite(Rect* into, const Rect& r);

struct Point {
  int32_t x = 0, y = 0;
};

// A surface to draw on: `width` pixels to a row, rows one after the other.
struct Target {
  ArrayView<uint32_t> pixels;
  uint32_t width = 0, height = 0;
  bool valid() const { return pixels.size() >= uint64_t{width} * height; }
  Rect bounds() const { return Rect{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)}; }
};

// An 8x8 brush: the colours (top row first) and, for a brush of two colours, which pixels are the background colour (bit 0x80 >> x of
// background[y]), for the transparent background mode. Pixel (x, y) of the target takes pixels[((y - origin_y) & 7) * 8 + ((x - origin_x) & 7)].
struct Brush {
  uint32_t pixels[64] = {};
  uint8_t background[8] = {};
  int32_t origin_x = 0, origin_y = 0;
  static Brush solid(uint32_t color);
};

// The picture a blit reads: `width` x `height` pixels, and the point of it that goes to the destination rectangle's top left.
struct Source {
  ArrayView<const uint32_t> pixels;
  uint32_t width = 0, height = 0;
  int32_t x = 0, y = 0;
};

// NINEGRID_BITMAP_INFO: the DSDNG_* flags, the borders' sizes and the transparent colour (0xRRGGBB).
struct NineGridInfo {
  static constexpr uint32_t kStretch = 0x01, kTile = 0x02, kPerPixelAlpha = 0x04, kTransparent = 0x08, kMustFlip = 0x10, kTrueSize = 0x20;
  uint32_t flags = 0;
  uint32_t left_width = 0, right_width = 0, top_height = 0, bottom_height = 0;
  uint32_t transparent = 0;
};

// The ternary raster operation `rop` on one value of each operand, bit by bit (the generic evaluator; for the tests and the rare codes).
uint32_t rop3(uint8_t rop, uint32_t d, uint32_t s, uint32_t p);
// The ROP3 code of a binary raster operation (R2_BLACK 1 ... R2_WHITE 16; the pen or brush is the pattern).
constexpr uint8_t rop2_to_rop3(uint8_t rop2) {
  // A ROP2 code minus one is the truth table over (P << 1) | D; the ROP3 code repeats it for S = 0 and S = 1.
  const uint32_t t = (rop2 - 1u) & 0x0F;
  const uint32_t lo = t & 0x3, hi = (t >> 2) & 0x3;   // (P = 0: bits 0-1, P = 1: bits 2-3)
  return static_cast<uint8_t>(lo | (lo << 2) | (hi << 4) | (hi << 6));
}
constexpr bool rop3_uses_source(uint8_t rop) { return (((rop >> 2) ^ rop) & 0x33) != 0; }
constexpr bool rop3_uses_pattern(uint8_t rop) { return (((rop >> 4) ^ rop) & 0x0F) != 0; }

class Rasterizer {
 public:
  explicit Rasterizer(allocators::IAllocator& allocator);

  // `rop` over `rect` of `target`, clipped to `clip` and the target (and, with a source, to the source picture). `source` may be null (the
  // source operand is then black) and its pixels may be the target's own (overlap is handled). With `transparent`, the pixels of the brush's
  // background are left alone. `*drawn` grows by what was written. False if memory for an overlapping copy ran out (nothing drawn).
  [[nodiscard]] bool blit(Target& target, const Rect& rect, const Rect& clip, uint8_t rop, const Source* source, const Brush& brush, bool transparent,
                          Rect* drawn);
  // A line from `from` (drawn) to `to` (not drawn) with a one-pixel pen of `color` and the binary raster operation `rop2`.
  void line(Target& target, Point from, Point to, uint8_t rop2, uint32_t color, const Rect& clip, Rect* drawn);
  // A filled polygon (the last point joins the first). False if memory ran out.
  [[nodiscard]] bool polygon(Target& target, ArrayView<const Point> points, bool winding, uint8_t rop2, const Brush& brush, bool transparent, const Rect& clip,
                             Rect* drawn);
  // The ellipse inscribed in `box`, filled or as its outline, drawn with the brush and `rop2`.
  void ellipse(Target& target, const Rect& box, bool filled, uint8_t rop2, const Brush& brush, bool transparent, const Rect& clip, Rect* drawn);
  // A 1-bit glyph of cx x cy with its top left at (x, y): the set bits take the brush. `bits` holds ((cx + 7) / 8) * cy bytes (or more);
  // nothing is drawn if it holds less.
  void glyph(Target& target, int32_t x, int32_t y, uint32_t cx, uint32_t cy, ConstByteView bits, const Brush& brush, const Rect& clip, Rect* drawn);

  // The part `part` of `bitmap` (`width` x `height` premultiplied 0xAARRGGBB pixels) drawn into `dest` with the NineGrid transformation of
  // `info`, clipped to `clip` and the target. False if memory ran out (nothing drawn).
  [[nodiscard]] bool nine_grid(Target& target, ArrayView<const uint32_t> bitmap, uint32_t width, uint32_t height, const Rect& part, const Rect& dest,
                               const NineGridInfo& info, const Rect& clip, Rect* drawn);

  // The pixels [*x0, *x1) of row y inside the ellipse inscribed in `box`; false if the row has none.
  static bool ellipse_span(const Rect& box, int32_t y, int32_t* x0, int32_t* x1);

 private:
  struct Edge {
    int32_t x0, y0, x1, y1;   // (y0 < y1)
    int32_t direction;        // +1 drawn downwards, -1 upwards
  };
  struct Crossing {
    int64_t x;
    int32_t direction;
  };
  // Row y from x0 to x1 (clipped already) with `rop` and the brush.
  void span(Target& target, int32_t y, int32_t x0, int32_t x1, uint8_t rop, const Brush& brush, bool transparent, Rect* drawn);

  // One axis of a NineGrid: for each shown pixel the source pixel (-1: none).
  [[nodiscard]] static bool nine_grid_axis(List<int32_t>* table, int32_t first, uint32_t source, uint32_t shown, uint32_t before, uint32_t after,
                                           bool tile, bool true_size);

  List<uint32_t> scratch_;
  List<int32_t> columns_, rows_;
  List<Edge> edges_;
  List<Crossing> crossings_;
};

}  // namespace network::remote::rdp::gdi
