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

// Pictures (ISO 32000-1, 8.9): samples of any colour space and depth, through every filter, with the masks that go with them, brought down to the size they are
// shown at.
#pragma once
#include "Document/Pdf/Reader/PdfCanvas.hpp"
#include "Document/Pdf/Reader/PdfColor.hpp"

namespace document::pdf {

// A picture ready to be painted: pixels multiplied by their alpha. A stencil has only alpha, and is painted with a colour from elsewhere.
struct Bitmap {
  explicit Bitmap(allocators::IAllocator& allocator) : pixels(allocator) {}
  uint32_t width = 0, height = 0;
  bool stencil = false, interpolate = false;
  uint32_t full_width = 0, full_height = 0;   // in the file
  List<uint32_t> pixels;
};

// The picture of an image XObject, or of an inline image (`raw` is then its data, and `object` its dictionary), no bigger than `width` by `height` unless it is
// that in the file already smaller. Null if it cannot be shown, or memory ran out (*no_memory).
SharedPointer<Bitmap> load_image(File& file, const Object& object, const ConstByteView* raw, const Dictionary* resources, uint32_t width, uint32_t height, bool* no_memory);

// Paints a bitmap that is not a stencil. `to_device` takes the unit square (the picture's bottom left corner at 0, 0) to pixels.
[[nodiscard]] bool draw_bitmap(Canvas& canvas, const Bitmap& bitmap, const Matrix& to_device, const PaintState& state, allocators::IAllocator& allocator);
// Where a stencil lets the colour through, as far as `clip` lets it be seen.
[[nodiscard]] bool stencil_mask(Canvas& canvas, const Bitmap& bitmap, const Matrix& to_device, const Clip& clip, Mask* out, allocators::IAllocator& allocator);
// The size in pixels it is painted at.
void size_on_device(const Matrix& to_device, uint32_t* width, uint32_t* height);

}  // namespace document::pdf
