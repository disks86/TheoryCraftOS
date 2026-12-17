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

#include "Layout/FontMeasurer.hpp"

namespace layout {

namespace {

// The angle of an oblique style in whole degrees.
int16_t slant_of(const browser::Style& style) { return static_cast<int16_t>(style.oblique_x10 < 0 ? 14 : style.oblique_x10 / 10); }
bool same_text(const browser::TextRef& a, const browser::TextRef& b) { return a.offset == b.offset && a.length == b.length; }

font::Fixed fixed_from_px100(int32_t px100) {
  const int64_t v = static_cast<int64_t>(px100) * font::kFixedOne;
  return static_cast<font::Fixed>(v >= 0 ? (v + 50) / 100 : -((-v + 50) / 100));
}

}  // namespace

font::FontQuery FontMeasurer::query_for(const browser::Style& style) const {
  font::FontQuery query;
  StringView families = sheet_ ? sheet_->text(style.font_family) : StringView();
  if (families.empty() && style.code) families = StringView("monospace");   // (code, pre, kbd and samp use the monospace font unless the page says otherwise)
  query.families = families;
  query.weight = style.font_weight ? style.font_weight : (style.bold ? 700 : 400);
  query.style = style.italic ? font::FontStyle::Italic : font::FontStyle::Normal;
  const uint16_t stretch = static_cast<uint16_t>(style.font_stretch_x10 / 10);
  query.stretch = stretch ? stretch : 100;
  query.size = font::fixed_from_px(style.font_px ? style.font_px : 16);
  query.kerning = style.font_kerning;
  query.optical_sizing = style.font_optical_sizing;
  query.slant = slant_of(style);
  query.variant = style.font_variant;
  if (sheet_) query.features = sheet_->text(style.font_features), query.variations = sheet_->text(style.font_variations);
  query.default_generic = style.control_font ? font::GenericFamily::SansSerif : font::GenericFamily::Serif;
  return query;
}

font::FontHandle FontMeasurer::handle_for(const browser::Style& style) {
  const uint16_t stretch = static_cast<uint16_t>(style.font_stretch_x10 / 10);
  // a direct-mapped cache keyed by what picks a font: where the family text is, weight, stretch, size, italic, and the monospace default of <code>
  const uint32_t key = (style.font_family.offset * 31u + style.font_family.length * 17u + style.font_weight * 7u + style.font_px * 13u + (style.italic ? 5u : 0u) +
                        (style.code ? 3u : 0u) + (style.control_font ? 11u : 0u) + stretch + style.font_variant * 13u + style.font_features.offset * 5u + style.font_variations.offset * 23u) % kCacheSize;
  CacheEntry& e = cache_[key];
  if (e.used && same_text(e.family, style.font_family) && same_text(e.features, style.font_features) && same_text(e.variations, style.font_variations) &&
      e.variant == style.font_variant && e.slant == slant_of(style) && e.kerning == style.font_kerning && e.optical_sizing == style.font_optical_sizing && e.weight == style.font_weight &&
      e.stretch == stretch && e.size == style.font_px && e.italic == style.italic && e.code == style.code && e.control == style.control_font)
    return e.handle;
  e.handle = fonts_.match(query_for(style));
  e.used = true;
  e.family = style.font_family;
  e.features = style.font_features;
  e.variations = style.font_variations;
  e.variant = style.font_variant;
  e.slant = slant_of(style);
  e.kerning = style.font_kerning;
  e.optical_sizing = style.font_optical_sizing;
  e.weight = style.font_weight;
  e.stretch = stretch;
  e.size = style.font_px;
  e.italic = style.italic;
  e.code = style.code;
  e.control = style.control_font;
  return e.handle;
}

font::ShapeOptions FontMeasurer::shape_options(const browser::Style& style) const {
  font::ShapeOptions options;
  options.letter_spacing = fixed_from_px100(style.letter_spacing_px100);
  options.word_spacing = fixed_from_px100(style.word_spacing_px100);
  return options;
}

TextMetrics FontMeasurer::metrics(const browser::Style& style) {
  const font::ScaledMetrics m = fonts_.metrics(handle_for(style));
  TextMetrics out;
  out.ascent = LayoutUnit::from_raw(m.ascent);
  out.descent = LayoutUnit::from_raw(m.descent);
  out.line_gap = LayoutUnit::from_raw(m.line_gap);
  return out;
}

LayoutUnit FontMeasurer::width(const browser::Style& style, StringView text) {
  return LayoutUnit::from_raw(fonts_.measure(handle_for(style), text, shape_options(style)));
}

bool FontMeasurer::shape_line(const browser::Style& style, StringView text, font::GlyphRun* run) {
  font::ShapeOptions options = shape_options(style);
  options.order = line_order(style);
  return fonts_.shape(handle_for(style), text, options, run);
}

LayoutUnit FontMeasurer::run_width(const browser::Style& style, StringView text, TextRun run) {
  font::ShapeOptions options = shape_options(style);
  options.order = run.right_to_left ? font::TextOrder::RightToLeft : font::TextOrder::LeftToRight;
  options.join_before = run.join_before;
  options.join_after = run.join_after;
  return LayoutUnit::from_raw(fonts_.measure(handle_for(style), text, options));
}

}  // namespace layout
