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

// Shaping of text with Arabic letters, or that runs from right to left (see Shaper.hpp).
#include "Font/FontSet.hpp"
#include "Font/MarkPlace.hpp"

namespace font {

namespace {

constexpr Fixed clamp_fixed(int64_t v) { return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : static_cast<Fixed>(v); }

constexpr bool is_lam(uint32_t cp) { return cp == 0x644; }
constexpr bool is_alef(uint32_t cp) { return cp == 0x622 || cp == 0x623 || cp == 0x625 || cp == 0x627; }
constexpr MarkPlace mark_place(uint32_t cp) {
  const MarkPlace arabic = arabic_mark_place(cp);
  return arabic != MarkPlace::None ? arabic : hebrew_mark_place(cp);
}

constexpr JoiningForm form_of(uint8_t links) {
  constexpr JoiningForm kForms[4] = {JoiningForm::Isolated, JoiningForm::Final, JoiningForm::Initial, JoiningForm::Medial};   // by kJoinsPrevious | kJoinsNext
  return kForms[links & 3];
}

}  // namespace

// The glyph of a letter in the form its links ask for: what the font's own table says, or else the code point of the form, or else the letter as it is.
uint32_t FontSet::joined_glyph(uint32_t face, uint32_t glyph, uint32_t codepoint, uint8_t links) {
  const TrueTypeFont* tt = load(face);
  if (!tt) return glyph;
  const JoiningForm form = form_of(links);
  if (const uint32_t own = faces_[face]->loaded->forms.form(form, glyph)) return own;
  const bidi::PresentationForms* forms = links ? bidi::presentation_forms(codepoint) : nullptr;
  if (!forms) return glyph;
  const uint32_t character = form == JoiningForm::Final ? forms->final : form == JoiningForm::Initial ? forms->initial : forms->medial;
  const uint32_t found = character ? tt->glyph_for_codepoint(character) : 0;
  return found ? found : glyph;
}

// The glyph that shows a lam and the alef behind it; 0 if the font has none. The glyphs given are the two in their joined forms.
uint32_t FontSet::lam_alef_glyph(uint32_t face, uint32_t lam_glyph, uint32_t alef_glyph, uint32_t alef, bool joins_previous) {
  const TrueTypeFont* tt = load(face);
  if (!tt) return 0;
  if (const uint32_t own = faces_[face]->loaded->forms.ligature(lam_glyph, alef_glyph)) return own;
  const uint32_t isolated = alef == 0x622 ? 0xFEF5 : alef == 0x623 ? 0xFEF7 : alef == 0x625 ? 0xFEF9 : 0xFEFB;
  return tt->glyph_for_codepoint(isolated + joins_previous);
}

// Puts the marks of a cell (a character and the marks behind it) over, under or in the character. A mark is drawn from the end of the character's advance.
void FontSet::place_marks(Fixed size, ArrayView<ShapedGlyph> cell) {
  const ShapedGlyph& base = cell[0];
  struct Box {
    Fixed left = 0, bottom = 0, right = 0, top = 0;
  };
  const auto box_of = [&](const ShapedGlyph& g, Box* out) {
    const TrueTypeFont* tt = load(g.face);
    GlyphBox units;
    if (!tt || !tt->glyph_box(g.glyph, &units)) return false;
    const uint32_t upem = tt->units_per_em();
    *out = Box{scale_units(units.left, size, upem), scale_units(units.bottom, size, upem), scale_units(units.right, size, upem), scale_units(units.top, size, upem)};
    return true;
  };
  Box body;
  const bool ligature = (base.flags & ShapedGlyph::kLigature) != 0, shown_by_other = base.face == kFaceNone;
  if (!box_of(base, &body)) body = Box{0, 0, base.advance, shown_by_other ? size * 3 / 4 : size / 4};   // (a space, or the alef of a lam-alef, which is tall)
  if (ligature) {   // half of the pair's place belongs to each of the two
    body.left = -base.x_offset;
    body.right = body.left + base.advance;
  } else if (shown_by_other) {
    body.right = base.advance - base.x_offset;
  }
  const int64_t back = int64_t{base.x_offset} - base.advance;   // from where a mark is drawn to the character's origin
  const Fixed gap = size / 16;
  uint32_t above = 0, below = 0;   // Hebrew marks that share a side stand next to each other
  for (const ShapedGlyph& g : cell.dropped(1)) {
    above += hebrew_mark_place(g.codepoint) == MarkPlace::Above;
    below += hebrew_mark_place(g.codepoint) == MarkPlace::Below;
  }
  uint32_t above_seen = 0, below_seen = 0;
  // Arabic marks stand on top of each other, shadda and hamza next to the letter whatever order they are written in.
  Fixed top = body.top, bottom = body.bottom;
  for (uint32_t round = 0; round < 2; ++round) {
    for (ShapedGlyph& g : cell.dropped(1)) {
      const bool near = g.codepoint == 0x651 || g.codepoint == 0x653 || g.codepoint == 0x654 || g.codepoint == 0x655;
      if (near != (round == 0)) continue;
      const MarkPlace arabic = arabic_mark_place(g.codepoint);
      Box mark;
      if (arabic != MarkPlace::None) {
        if (!box_of(g, &mark)) continue;
        g.x_offset = clamp_fixed(back + (int64_t{body.left} + body.right - mark.left - mark.right) / 2);
        if (arabic == MarkPlace::Above) {
          const int64_t lift = int64_t{top} + gap - mark.bottom;
          g.y_offset = lift > 0 ? clamp_fixed(lift) : 0;
          top = clamp_fixed(int64_t{mark.top} + g.y_offset);
        } else {
          const int64_t drop = int64_t{mark.top} + gap - bottom;
          g.y_offset = drop > 0 ? clamp_fixed(-drop) : 0;
          bottom = clamp_fixed(int64_t{mark.bottom} + g.y_offset);
        }
        continue;
      }
      const int64_t width = int64_t{base.advance} - base.x_offset;
      int64_t x = width;
      switch (hebrew_mark_place(g.codepoint)) {
        case MarkPlace::Centre: x = width / 2; break;
        case MarkPlace::Right: x = width * 7 / 8; break;
        case MarkPlace::Left: x = width / 8; break;
        case MarkPlace::Above: x = width * (above - above_seen++) / (above + 1); break;
        case MarkPlace::Below: x = width * (below - below_seen++) / (below + 1); break;
        case MarkPlace::None: continue;   // (drawn to reach back over the letter before it)
      }
      g.x_offset = clamp_fixed(back + x);
    }
  }
}

// Shapes the items [begin, end), one run of one direction, into complex_.piece, in reading order.
bool FontSet::shape_piece(Instance& instance, Fixed size, uint64_t begin, uint64_t end, bool rtl, const ShapeOptions& options) {
  List<ShapedGlyph>& out = complex_.piece;
  out.clear();
  const ArrayView<const Item> items = static_cast<const List<Item>&>(complex_.items).view();
  const uint8_t direction = rtl ? ShapedGlyph::kRightToLeft : uint8_t{0};
  uint64_t cell = 0;             // where the last character's glyph is in `out`; its marks follow it
  uint32_t previous_face = kUnresolved, previous_glyph = 0;
  uint64_t alef_at = items.size();   // the alef the last lam has taken in
  for (uint64_t i = begin; i < end; ++i) {
    uint32_t cp = items[i].codepoint;
    if (is_invisible(cp)) continue;
    const MarkPlace place = mark_place(cp);
    ShapedGlyph g;
    g.cluster = items[i].cluster;
    g.flags = direction;
    if (place != MarkPlace::None || (rtl && bidi::class_of(cp) == bidi::Class::NSM)) {
      g.codepoint = cp;
      g.flags |= ShapedGlyph::kMark;
      // (from the letter's own font if it can, whatever comes first in the list)
      const TrueTypeFont* own = out.count() ? load(out[cell].face == kFaceNone && cell > 0 ? previous_face : out[cell].face) : nullptr;
      g.glyph = own ? own->glyph_for_codepoint(cp) : 0;
      g.face = g.glyph ? (out[cell].face == kFaceNone ? previous_face : out[cell].face) : resolve(instance, cp, &g.glyph);
      if (g.face == kFaceTofu && out.count()) continue;   // no font has it: the letter is worth more than a box over it
      if (place == MarkPlace::None) g.advance = advance_of(g.face, g.glyph, size);
      if (!out.push_back(g)) [[unlikely]] return false;
      continue;
    }
    if (out.count()) place_marks(size, out.view().dropped(cell));
    const uint64_t previous_cell = cell;
    cell = out.count();
    if (i == alef_at) {   // the other half of the lam-alef before it (with its marks between)
      uint64_t lam = cell;
      while (lam > 0 && !(out[lam - 1].flags & ShapedGlyph::kLigature)) --lam;
      if (lam == 0) [[unlikely]] return false;
      ShapedGlyph& ligature = out[lam - 1];
      const Fixed whole = advance_of(ligature.face, ligature.glyph, size);
      g.face = kFaceNone;
      g.codepoint = cp;
      g.advance = whole - ligature.advance;
      if (rtl) ligature.x_offset = -g.advance;   // (it starts where the alef does)
      // (its marks were placed before the glyph had its place)
      if (lam < cell) place_marks(size, out.view().subview(lam - 1, cell - lam + 1));
      g.advance = clamp_fixed(int64_t{g.advance} + options.letter_spacing);
      if (rtl) g.x_offset = options.letter_spacing;
      if (!out.push_back(g)) [[unlikely]] return false;
      continue;
    }
    if (rtl) cp = bidi::mirrored(cp);
    g.codepoint = cp;
    g.face = resolve(instance, cp, &g.glyph);
    const uint8_t links = complex_.links[i];
    if (bidi::joining_of(cp) != bidi::Joining::None && g.face < faces_.count()) {
      const uint32_t letter = g.glyph;
      g.glyph = joined_glyph(g.face, letter, cp, links);
      if (is_lam(cp) && (links & bidi::kJoinsNext)) {
        uint64_t next = i + 1;
        while (next < end && mark_place(items[next].codepoint) != MarkPlace::None) ++next;
        if (next < end && is_alef(items[next].codepoint)) {
          uint32_t alef = 0;
          const uint32_t alef_face = resolve(instance, items[next].codepoint, &alef);
          const uint32_t pair = alef_face == g.face ? lam_alef_glyph(g.face, g.glyph, joined_glyph(g.face, alef, items[next].codepoint, bidi::kJoinsPrevious), items[next].codepoint,
                                                                     (links & bidi::kJoinsPrevious) != 0)
                                                    : 0;
          if (pair) {
            g.glyph = pair;
            g.flags |= ShapedGlyph::kLigature;
            alef_at = next;
          }
        }
      }
    }
    int64_t advance = advance_of(g.face, g.glyph, size);
    if (g.flags & ShapedGlyph::kLigature) advance /= 2;
    if (!rtl && options.kerning && cell > 0 && g.face == previous_face && g.face < faces_.count()) {
      if (const TrueTypeFont* tt = load(g.face)) out[previous_cell].advance = clamp_fixed(int64_t{out[previous_cell].advance} + tt->kerning(previous_glyph, g.glyph, size));
    }
    // Letters that join stay together whatever the letter-spacing says. The space is behind a letter: to the left of it when text runs that way.
    int64_t space = (links & bidi::kJoinsNext) ? 0 : options.letter_spacing;
    if (cp == ' ' || cp == 0xA0) space += options.word_spacing;
    g.advance = clamp_fixed(advance + space);
    if (rtl) g.x_offset = clamp_fixed(space);
    previous_face = g.face;
    previous_glyph = g.glyph;
    if (!out.push_back(g)) [[unlikely]] return false;
  }
  if (out.count()) place_marks(size, out.view().dropped(cell));
  return true;
}

bool FontSet::shape_complex(FontHandle font, StringView text, const ShapeOptions& options, GlyphRun* run) {
  Instance* instance = instance_at(font.instance);
  ComplexText& c = complex_;
  c.items.clear();
  c.codepoints.clear();
  for (uint64_t pos = 0; pos < text.size();) {
    const uint32_t cluster = static_cast<uint32_t>(pos);
    uint32_t cp = decode_utf8(text, &pos);
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f') cp = ' ';
    if (!c.items.push_back(Item{cp, cluster}) || !c.codepoints.push_back(cp)) [[unlikely]] return false;
  }
  const uint64_t count = c.items.count();
  const ArrayView<const uint32_t> codepoints = static_cast<const List<uint32_t>&>(c.codepoints).view();
  c.links.clear();
  if (!c.links.resize(count)) [[unlikely]] return false;
  bidi::joining_links(codepoints, options.join_before, options.join_after, c.links.view());

  // The pieces of one level, and the order they are seen in.
  c.piece_starts.clear();
  c.piece_levels.clear();
  if (options.order == TextOrder::LeftToRight || options.order == TextOrder::RightToLeft) {
    if (!c.piece_starts.push_back(0) || !c.piece_levels.push_back(options.order == TextOrder::RightToLeft)) [[unlikely]] return false;
  } else {
    const bidi::Direction direction = options.order == TextOrder::LineAuto ? bidi::Direction::Auto
                                      : options.order == TextOrder::LineRightToLeft ? bidi::Direction::RightToLeft
                                                                                     : bidi::Direction::LeftToRight;
    if (!c.paragraph.resolve(codepoints, direction)) [[unlikely]] return false;
    const ArrayView<const uint8_t> levels = c.paragraph.levels();
    for (uint64_t i = 0; i < count; ++i) {
      if (i > 0 && levels[i] == levels[i - 1]) continue;
      if (!c.piece_starts.push_back(static_cast<uint32_t>(i)) || !c.piece_levels.push_back(levels[i])) [[unlikely]] return false;
    }
  }
  c.piece_order.clear();
  if (!c.piece_order.resize(c.piece_starts.count())) [[unlikely]] return false;
  bidi::visual_order(static_cast<const List<uint8_t>&>(c.piece_levels).view(), c.piece_order.view());

  int64_t width = 0;
  for (const uint32_t piece : c.piece_order) {
    const bool rtl = (c.piece_levels[piece] & 1) != 0;
    const uint64_t end = uint64_t{piece} + 1 < c.piece_starts.count() ? c.piece_starts[piece + 1] : count;
    if (!shape_piece(*instance, font.size, c.piece_starts[piece], end, rtl, options)) [[unlikely]] return false;
    const ArrayView<const ShapedGlyph> glyphs = static_cast<const List<ShapedGlyph>&>(c.piece).view();
    for (const ShapedGlyph& g : glyphs) width += g.advance;
    if (!rtl) {
      for (const ShapedGlyph& g : glyphs)
        if (!run->glyphs.push_back(g)) [[unlikely]] return false;
      continue;
    }
    // From the last character to the first, each with its marks behind it (L3).
    for (uint64_t cell_end = glyphs.size(); cell_end > 0;) {
      uint64_t cell = cell_end - 1;
      while (cell > 0 && (glyphs[cell].flags & ShapedGlyph::kMark)) --cell;
      for (const ShapedGlyph& g : glyphs.subview(cell, cell_end - cell))
        if (!run->glyphs.push_back(g)) [[unlikely]] return false;
      cell_end = cell;
    }
  }
  run->width = clamp_fixed(width);
  return true;
}

}  // namespace font
