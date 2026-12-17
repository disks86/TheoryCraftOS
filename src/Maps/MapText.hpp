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

// Writing on the map: names beside a place or along a road, dark letters with a light rim so that they can be read on anything. The letters are the system's
// fonts' outlines, drawn by the map's own rasterizer (Coverage.hpp), which can turn each of them.
#pragma once
#include <stdint.h>
#include "Font/FontSet.hpp"
#include "Maps/Coverage.hpp"
#include "Maps/MapStyle.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace maps {

struct Box {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool meets(const Box& o) const { return x0 < o.x1 && o.x0 < x1 && y0 < o.y1 && o.y0 < y1; }
};

// Opaque pixels to write on, row after row.
struct Canvas {
  ArrayView<uint32_t> pixels;
  uint32_t width = 0, height = 0;
};

// A text made ready: its glyphs, each with its place from the text's top middle (or, for a text along a line, from the middle of its baseline).
class MapText {
 public:
  explicit MapText(allocators::IAllocator& a) : glyphs_(a), run_(a) {}
  float width() const { return width_; }
  float height() const { return height_; }

 private:
  friend class TextPainter;
  struct Glyph {
    uint32_t face, glyph;
    float x, y, advance;
    float right, up;   // how far from there it is drawn (the marks of Arabic and Hebrew)
  };
  List<Glyph> glyphs_;
  font::GlyphRun run_;
  float width_ = 0, height_ = 0, size_ = 0;
  uint32_t color_ = 0;
};

class TextPainter {
 public:
  explicit TextPainter(allocators::IAllocator& allocator);

  // `scale`: pixels a unit. Unless it is to go along a line, a long text is broken into up to three lines. False if there is nothing to write or memory ran out.
  [[nodiscard]] bool prepare(StringView text, const TextStyle& style, float scale, bool one_line, MapText* out);
  // With the middle of its top edge at `at`.
  void draw(const MapText& text, Vec2 at, const Canvas& canvas);
  // Finds the middle of the line for a text: where each glyph goes. False if it is too short or bends too much there. `boxes` gets what it covers.
  [[nodiscard]] bool fit(const MapText& text, ArrayView<const Vec2> line, List<Box>* boxes);
  // Writes it where fit() found (call it right after).
  void draw_fitted(const MapText& text, const Canvas& canvas);

 private:
  struct Outline {
    explicit Outline(allocators::IAllocator& a) : points(a), ends(a) {}
    List<Vec2> points;      // of an em of 1, y down, curves already cut into straight pieces
    List<uint32_t> ends;
  };
  struct Placed {
    Vec2 origin, along;      // the baseline's direction, of length 1
  };
  const Outline* outline(uint32_t face, uint32_t glyph);
  void put(const Outline& shape, const Placed& where, float size, Vec2 shift);
  void print(const Box& area, float size, uint32_t color, const Canvas& canvas, const MapText& text, bool fitted, Vec2 at);

  allocators::IAllocator& allocator_;
  font::FontSet fonts_;
  Coverage coverage_;
  List<uint8_t> letters_, rim_;
  List<UniquePointer<Outline>> outlines_;
  Dictionary<uint64_t, uint32_t> outline_index_;
  List<Placed> fitted_;
  List<Vec2> scratch_;
};

}  // namespace maps
