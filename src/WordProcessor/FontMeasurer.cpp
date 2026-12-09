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

#include "WordProcessor/FontMeasurer.hpp"

namespace wordprocessor {

font::FontHandle FontMeasurer::font(const TextStyle& style, uint32_t zoom_percent) {
  // (the system's fonts are read when text is first set, not when a window that may never show any is made)
  (void)fonts_.add_bundled_fonts();
  constexpr StringView families[] = {"TCOS Sans, sans-serif", "TCOS Serif, serif", "TCOS Mono, monospace"};
  constexpr font::GenericFamily generics[] = {font::GenericFamily::SansSerif, font::GenericFamily::Serif, font::GenericFamily::Monospace};
  const uint32_t family = static_cast<uint32_t>(style.family) % 3;
  font::FontQuery query;
  query.families = families[family];
  query.default_generic = generics[family];
  query.weight = style.bold() ? 700 : 400;
  query.style = style.italic() ? font::FontStyle::Italic : font::FontStyle::Normal;
  // Half points to pixels at 96 to the inch (a point is 1/72 inch), in 1/64 pixel, times the zoom.
  const int64_t size = int64_t{style.size} * 128 * zoom_percent / 300;
  query.size = static_cast<font::Fixed>(size < 64 ? 64 : size);
  return fonts_.match(query);
}

FontMetrics FontMeasurer::metrics(const TextStyle& style, uint32_t zoom_percent) {
  const font::ScaledMetrics scaled = fonts_.metrics(font(style, zoom_percent));
  return FontMetrics{scaled.ascent, scaled.descent, scaled.line_gap};
}

bool FontMeasurer::measure(const TextStyle& style, uint32_t zoom_percent, StringView text, ArrayView<int32_t> advances) {
  advances.fill(0);
  if (!fonts_.shape(font(style, zoom_percent), text, shape_options(), &run_)) [[unlikely]] return false;
  for (const font::ShapedGlyph& glyph : run_.glyphs.view()) {
    if (glyph.cluster < advances.size()) advances[glyph.cluster] += glyph.advance;
  }
  return true;
}

}  // namespace wordprocessor
