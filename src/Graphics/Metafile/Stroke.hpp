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

// The stroker of the metafile library: flattened lines (Raster.hpp's Polygons, open or closed contours) to the polygons a pen covers,
// all of a positive orientation so that the non-zero rule unites them. It works in the pen's own space, where the pen is round: the caller
// maps the line there (by the inverse of the pen transform), strokes, and maps the outline back (pen transform, then world to device),
// which is exact for affine transforms.
//  - Joins (LineJoinType): miter (a bevel beyond the miter limit), bevel, round, miter clipped (cut at the miter limit).
//  - Caps (LineCapType): flat, square, round, triangle, and the anchors (no anchor, square, round, diamond, arrow; drawn twice the pen's
//    width across, centred on the end point, the arrow's tip on it), and custom caps (CapShape: a fill and a stroke path in cap units, the
//    cap's y axis along the line, scaled by the pen width times the cap's width scale, with the line shortened by the base inset).
//  - Dashes: a pattern of dash and gap lengths starting `dash_offset` into it, with the dash cap (flat, round, triangle) on the inner ends.
//  - Compound lines: bands across the pen (pairs of fractions of its width), each stroked on its own.
#pragma once
#include "Graphics/Metafile/Raster.hpp"

namespace graphics::metafile {

// LineCapType and LineJoinType values (MS-EMFPLUS 2.1.1.17, 2.1.1.18).
enum : uint8_t {
  kCapFlat = 0x00, kCapSquare = 0x01, kCapRound = 0x02, kCapTriangle = 0x03, kCapNoAnchor = 0x10, kCapSquareAnchor = 0x11,
  kCapRoundAnchor = 0x12, kCapDiamondAnchor = 0x13, kCapArrowAnchor = 0x14, kCapCustom = 0xFF
};
enum : uint8_t { kJoinMiter = 0, kJoinBevel = 1, kJoinRound = 2, kJoinMiterClipped = 3 };

// A custom line cap (EmfPlusCustomLineCap): in cap units, y along the line away from it, x across; the end point is the origin.
struct CapShape {
  explicit CapShape(allocators::IAllocator& allocator) : fill(allocator), outline(allocator) {}
  Polygons fill;      // filled with the pen's brush
  Polygons outline;   // stroked with the pen
  bool has_fill = false, has_outline = false;
  double base_inset = 0, width_scale = 1;
  uint8_t base_cap = kCapFlat, stroke_start = kCapFlat, stroke_end = kCapFlat, stroke_join = kJoinMiter;
  double stroke_miter = 10;
};

struct StrokeStyle {
  double width = 1;
  uint8_t start_cap = kCapFlat, end_cap = kCapFlat, dash_cap = kCapFlat, join = kJoinMiter;
  double miter_limit = 10;
  ArrayView<const double> dashes;    // dash, gap, dash, gap ... in the pen's units (empty: solid)
  double dash_offset = 0;
  ArrayView<const double> compound;  // pairs of fractions of the width, increasing (empty: one band)
  const CapShape* custom_start = nullptr;
  const CapShape* custom_end = nullptr;
  double tolerance = 0.1;            // of the flattened arcs, in the pen's units
};

class Stroker {
 public:
  explicit Stroker(allocators::IAllocator& allocator);
  // Adds the outline of `lines` stroked with `style` to `out`. False if memory ran out.
  [[nodiscard]] bool stroke(const Polygons& lines, const StrokeStyle& style, Polygons* out);

 private:
  bool stroke_band(ArrayView<const PointF> v, bool closed, const StrokeStyle& s, double half, uint8_t first_cap, uint8_t last_cap, const CapShape* first_custom,
                   const CapShape* last_custom, Polygons* out);
  bool dashed(ArrayView<const PointF> v, bool closed, const StrokeStyle& s, Polygons* out);
  bool compound(ArrayView<const PointF> v, bool closed, const StrokeStyle& s, uint8_t first_cap, uint8_t last_cap, const CapShape* first_custom,
                const CapShape* last_custom, Polygons* out);
  bool cap(PointF at, PointF direction, double half, uint8_t type, const CapShape* custom, const StrokeStyle& s, Polygons* out);
  bool circle(PointF c, double r, double tolerance, Polygons* out);

  allocators::IAllocator& allocator_;
  List<PointF> clean_, offset_, dash_;
  Polygons scratch_;
};

// The points of the ellipse arc of centre (cx, cy) and radii (rx, ry) from `start` sweeping `sweep` degrees (clockwise in a y-down space,
// as GDI+ measures), added to the contour in progress of `out`, flattened as Bezier quarters to `tolerance`.
[[nodiscard]] bool add_arc(Polygons* out, double cx, double cy, double rx, double ry, double start, double sweep, double tolerance, bool move_to_start);

}  // namespace graphics::metafile
