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

// Playing Windows metafiles: EMF (MS-EMF), EMF+ (MS-EMFPLUS) in its EMF+ only and dual forms, and WMF (MS-WMF, with or without the
// placeable header), into a Canvas. See docs/Metafiles.md.
//  - play_metafile() detects the format, maps the picture's frame to a parallelogram on the target and plays every record.
//  - metafile_size() is the picture's size in pixels of its reference device (what GDI+ reports as the size of a metafile image).
// A metafile drawn as an image inside another plays through the same functions, `depth` deep (at most kMaxMetafileDepth).
#pragma once
#include "Graphics/Metafile/Canvas.hpp"
#include "Utility/ArrayView.hpp"

namespace graphics::metafile {

class TextEngine;

enum class PlayStatus : uint8_t {
  Ok,
  Corrupt,       // a record (or the file) is not well formed; the records that could be played were
  OutOfMemory,
  Unsupported,   // a record that needs what this player does not have (the OpenGL records of EMF); the others were played
};

constexpr uint32_t kMaxMetafileDepth = 4;

// The frame of a metafile: its bounds in pixels of the reference device (left, top, width, height).
struct MetafileFrame {
  double x = 0, y = 0, width = 0, height = 0;
};
[[nodiscard]] bool metafile_size(ConstByteView data, MetafileFrame* frame);

// Plays `data` so that the point (x, y) of its frame lands on `to_device`(x, y) of the canvas, inside the canvas's clip (and `area`, a
// device-space polygon, unless null). `text` may be null (text is then not drawn: there is no font engine to draw it with).
[[nodiscard]] PlayStatus play_metafile(allocators::IAllocator& allocator, ConstByteView data, Canvas& canvas, TextEngine* text, const Matrix& to_device,
                                       const Polygons* area = nullptr, uint32_t depth = 0);

}  // namespace graphics::metafile
