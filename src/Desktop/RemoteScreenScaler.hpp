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

// Scales the remote computer's screen (0xFFRRGGBB pixels) to the size it is shown at in Remote Desktop's window (docs/RemoteDesktop.md).
//
// Smaller than the source, every shown pixel is the average of the source pixels it covers (area averaging: text stays readable, nothing
// flickers as the picture changes); larger (on one side or both), each is the bilinear blend of the four source pixels around its centre.
// The source and destination positions of every column and row are worked out once per size (configure()) into tables, one array per
// quantity (structure of arrays), so the loops that scale walk the source rows in address order with no branches beyond their own bounds.
// Only the part of the picture that changed is scaled again: affected() says which shown pixels a changed source rectangle reaches.
#pragma once
#include "Graphics/GraphicsTypes.hpp"
#include "ObjectContainer/List.hpp"

namespace desktop {

class RemoteScreenScaler {
 public:
  explicit RemoteScreenScaler(allocators::IAllocator& allocator);

  // The sizes: a source of `source_width` x `source_height` pixels shown as `width` x `height`. False (and nothing configured: width() is 0)
  // if a size is 0 or memory ran out.
  [[nodiscard]] bool configure(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height);
  bool configured_for(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height) const {
    return width_ && source_width == source_width_ && source_height == source_height_ && width == width_ && height == height_;
  }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint32_t source_width() const { return source_width_; }
  uint32_t source_height() const { return source_height_; }
  // True when it averages (the picture is made smaller on both sides, or kept as it is), false when it blends bilinearly.
  bool averaging() const { return averaging_; }

  // The shown pixels that depend on the source pixels of `source` (clipped to both): what must be scaled again when they change.
  graphics::Rect2D affected(const graphics::Rect2D& source) const;
  // Scales the shown pixels of `area` (clipped to width() x height()) into `out` (width() pixels a row, height() rows) from `source`
  // (source_height() rows of source_width() pixels, each `source_pitch` pixels after the last). False, with nothing written, if either view is
  // too short.
  bool scale(ArrayView<const uint32_t> source, uint32_t source_pitch, ArrayView<uint32_t> out, const graphics::Rect2D& area);
  // The source pixel shown at (x, y) (shown pixels, clamped to the picture): the one under the pixel's centre.
  void source_pixel(int32_t x, int32_t y, int32_t* source_x, int32_t* source_y) const;

  // The shown size of a `source_width` x `source_height` picture in a `width` x `height` area, keeping its shape: as large as fits, at least
  // one pixel each way. (0 x 0 when a size is 0.)
  static void fit(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height, uint32_t* out_width, uint32_t* out_height);

 private:
  // One axis' tables: averaging - the first source pixel, how many, and 2^24 / how many; bilinear - the source pixel before the centre, the
  // one after (the same at the far edge) and the weight of the second (0..256).
  struct Axis {
    explicit Axis(allocators::IAllocator& allocator) : first(allocator), second(allocator), weight(allocator) {}
    List<uint32_t> first, second, weight;
  };
  [[nodiscard]] static bool build(Axis* axis, uint32_t source, uint32_t shown, bool averaging);
  void average(ArrayView<const uint32_t> source, uint32_t source_pitch, ArrayView<uint32_t> out, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1);
  void blend(ArrayView<const uint32_t> source, uint32_t source_pitch, ArrayView<uint32_t> out, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1);

  Axis columns_, rows_;
  List<uint64_t> sum_r_, sum_g_, sum_b_;   // one per shown column (averaging)
  uint32_t source_width_ = 0, source_height_ = 0, width_ = 0, height_ = 0;
  bool averaging_ = true;
};

}  // namespace desktop
