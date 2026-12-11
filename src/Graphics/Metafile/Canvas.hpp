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

// The target of the metafile players: a surface of premultiplied 0xAARRGGBB pixels, the clip (a Mask, or none), and the operations that
// write to it, each the coverage of device-space polygons (Raster.hpp) times the clip:
//  - fill(): a Paint (Paint.hpp) composed source over (or copied: SourceCopy, coverage mixing the old and the new), optionally in linear
//    light (CompositingQualityGammaCorrected), or with a binary raster operation of GDI (R2_BLACK 1 ... R2_WHITE 16, on the colour bits).
//  - draw_image(): a picture through a device-to-picture transform with a filter and a wrap mode, at an opacity.
//  - blit(): GDI's ternary raster operations (ROP3) of the destination, a source picture (nearest pixel) and a pattern paint.
// What was written is collected in damage().
#pragma once
#include "Graphics/Metafile/Paint.hpp"

namespace graphics::metafile {

struct Surface {
  ArrayView<uint32_t> pixels;
  uint32_t width = 0, height = 0;
  bool valid() const { return width != 0 && height != 0 && pixels.size() >= uint64_t{width} * height; }
};

enum class CompositeMode : uint8_t { Over, Copy };
constexpr uint8_t kRop2CopyPen = 13;

struct DrawMode {
  CompositeMode composite = CompositeMode::Over;
  bool gamma = false;            // compose in linear light
  uint8_t rop2 = kRop2CopyPen;   // GDI's binary raster operation (R2_COPYPEN: plain composition)
  const uint8_t* coverage_map = nullptr;   // 256 entries applied to the coverage (text contrast), or null
};

// The binary and ternary raster operations on the colour bits (the result is opaque).
uint32_t apply_rop2(uint8_t rop2, uint32_t pen, uint32_t dst);
uint32_t apply_rop3(uint8_t rop3, uint32_t dst, uint32_t src, uint32_t pattern);

class Canvas {
 public:
  explicit Canvas(allocators::IAllocator& allocator);
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;

  void set_target(const Surface& surface) { surface_ = surface; }
  const Surface& target() const { return surface_; }
  IRect bounds() const { return IRect{0, 0, int32_t(surface_.width), int32_t(surface_.height)}; }
  // The clip (null: none). The mask must be the target's size and outlive its use.
  void set_clip(const Mask* clip) { clip_ = clip; }
  const Mask* clip() const { return clip_; }
  Rasterizer& rasterizer() { return raster_; }
  allocators::IAllocator& allocator() const { return allocator_; }

  // The paint over the polygons. `extra` (null: none) is a mask the coverage is multiplied by too. False if memory ran out.
  [[nodiscard]] bool fill(const Polygons& polygons, FillRule rule, bool antialias, const Paint& paint, const DrawMode& mode, const Mask* extra = nullptr);
  // A picture over the polygons: pixel centres map to the picture by `to_image`.
  [[nodiscard]] bool draw_image(const Polygons& area, bool antialias, const ImageView& image, const Matrix& to_image, Filter filter, Wrap wrap, uint32_t clamp,
                                uint32_t opacity, const DrawMode& mode);
  // GDI's raster operation `rop3` over the polygons (aliased); `source` (null: none) is read at the pixel `to_source` maps the centre to,
  // `pattern` (null: black) is the brush.
  [[nodiscard]] bool blit(const Polygons& area, const ImageView* source, const Matrix& to_source, const Paint* pattern, uint8_t rop3);
  // The whole target (inside the clip) set to a colour (straight ARGB), as EmfPlusClear.
  void clear(uint32_t argb);

  const IRect& damage() const { return damage_; }
  void reset_damage() { damage_ = IRect{}; }
  void add_damage(const IRect& r) { unite(&damage_, intersect(r, bounds())); }

 private:
  friend class CanvasSink;
  void compose(int32_t y, int32_t x0, ArrayView<const uint8_t> coverage);

  allocators::IAllocator& allocator_;
  Rasterizer raster_;
  Surface surface_;
  const Mask* clip_ = nullptr;
  IRect damage_;
  List<uint8_t> coverage_;
  List<uint32_t> colors_;
  GammaTables gamma_;
  // What compose() does, set by the operation in progress.
  enum class Job : uint8_t { Paint, Image, Blit } job_ = Job::Paint;
  const Paint* paint_ = nullptr;
  const Mask* extra_ = nullptr;
  DrawMode mode_;
  const ImageView* image_ = nullptr;
  Matrix to_image_;
  Filter filter_ = Filter::Bilinear;
  Wrap wrap_ = Wrap::Extend;
  uint32_t clamp_ = 0, opacity_ = 255;
  uint8_t rop3_ = 0xCC;
};

}  // namespace graphics::metafile
