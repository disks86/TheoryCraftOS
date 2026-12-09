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

// Measures text for the word processor's layout with the system's fonts (Font/FontSet.hpp): the bundled sans-serif, serif and fixed-pitch
// families in regular, bold, italic and bold italic. Kerning is off, so a character is as wide wherever it stands: what the layout
// measured for a whole run is what the view draws piece by piece.
#pragma once
#include "Font/FontSet.hpp"
#include "WordProcessor/DocumentLayout.hpp"

namespace wordprocessor {

class FontMeasurer final : public ITextMeasurer {
 public:
  FontMeasurer(allocators::IAllocator& allocator, font::FontSet& fonts) : fonts_(fonts), run_(allocator) {}

  font::FontSet& fonts() { return fonts_; }
  // The font a style is drawn in at a zoom.
  font::FontHandle font(const TextStyle& style, uint32_t zoom_percent);
  static font::ShapeOptions shape_options() {
    font::ShapeOptions options;
    options.kerning = false;
    return options;
  }

  FontMetrics metrics(const TextStyle& style, uint32_t zoom_percent) override;
  [[nodiscard]] bool measure(const TextStyle& style, uint32_t zoom_percent, StringView text, ArrayView<int32_t> advances) override;

 private:
  font::FontSet& fonts_;
  font::GlyphRun run_;
};

}  // namespace wordprocessor
