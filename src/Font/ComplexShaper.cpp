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
#include "Script/UnicodeText.hpp"

namespace font {

namespace {

constexpr Fixed clamp_fixed(int64_t v) { return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : static_cast<Fixed>(v); }

constexpr bool is_lam(uint32_t cp) { return cp == 0x644; }
constexpr bool is_alef(uint32_t cp) { return cp == 0x622 || cp == 0x623 || cp == 0x625 || cp == 0x627; }
// Marks that stand on top of each other, over or under the middle of their letter: those of Arabic, and by their combining class the ones of most other scripts.
MarkPlace stacked_mark_place(uint32_t cp) {
  const MarkPlace arabic = arabic_mark_place(cp);
  if (arabic != MarkPlace::None || cp < 0x300 || hebrew_mark_place(cp) != MarkPlace::None) return arabic;
  const uint32_t c = combining_class(cp);
  return c == 230 ? MarkPlace::Above : c == 220 || c == 202 ? MarkPlace::Below : MarkPlace::None;
}
MarkPlace mark_place(uint32_t cp) {
  const MarkPlace stacked = stacked_mark_place(cp);
  return stacked != MarkPlace::None ? stacked : hebrew_mark_place(cp);
}

// The joining feature of a letter, by kJoinsPrevious | kJoinsNext.
constexpr uint32_t form_mask(uint8_t links) {
  constexpr uint32_t kForms[4] = {OpenTypeLayout::kMaskIsolated, OpenTypeLayout::kMaskFinal, OpenTypeLayout::kMaskInitial, OpenTypeLayout::kMaskMedial};
  return kForms[links & 3];
}

constexpr uint32_t kZeroWidthNonJoiner = 0x200C, kZeroWidthJoiner = 0x200D, kFractionSlash = 0x2044;
bool is_space(uint32_t cp) { return cp == ' ' || cp == 0xA0; }
bool is_mark(uint32_t cp) { return cp >= 0x300 && (combining_class(cp) != 0 || bidi::class_of(cp) == bidi::Class::NSM); }

bool belongs_to_arabic_letter(uint32_t cp) {
  return cp == 0x654 || cp == 0x655 || cp == 0x658 || cp == 0x6DC || cp == 0x6E3 || cp == 0x6E7 || cp == 0x6E8 || (cp >= 0x8CA && cp <= 0x8CF) || cp == 0x8D3 || cp == 0x8F3;
}

// The order several marks of one letter are dealt with in: their combining class, changed as HarfBuzz does to the order the fonts of Hebrew and Arabic are made for.
uint32_t mark_order(uint32_t cp) {
  constexpr uint8_t kOrder[27] = {22, 15, 16, 17, 23, 18, 19, 20, 21, 14, 24, 12, 25, 13, 10, 11, 26, 28, 29, 30, 31, 32, 33, 27, 34, 35, 36};   // from 10 on
  const uint32_t c = combining_class(cp);
  return c >= 10 && c <= 36 ? kOrder[c - 10] : c;
}

}  // namespace

// The glyph of a letter in the form its links ask for, in a font without a table of forms: the code point of the form, or else the letter as it is.
uint32_t FontSet::joined_glyph(uint32_t face, uint32_t glyph, uint32_t codepoint, uint8_t links) {
  const TrueTypeFont* tt = load(face);
  if (!tt) return glyph;
  const bidi::PresentationForms* forms = links ? bidi::presentation_forms(codepoint) : nullptr;
  if (!forms) return glyph;
  const uint32_t character = links == bidi::kJoinsPrevious ? forms->final : links == bidi::kJoinsNext ? forms->initial : forms->medial;
  const uint32_t found = character ? tt->glyph_for_codepoint(character) : 0;
  return found ? found : glyph;
}

// The glyph that shows a lam and the alef behind it; 0 if the font has none.
uint32_t FontSet::lam_alef_glyph(uint32_t face, uint32_t alef, bool joins_previous) {
  const TrueTypeFont* tt = load(face);
  if (!tt) return 0;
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
      const MarkPlace arabic = stacked_mark_place(g.codepoint);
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

bool FontSet::split_character(const TrueTypeFont& font, uint32_t cp, uint32_t item, bool shortest, bool* done) {
  *done = false;
  List<uint32_t> parts(allocator_);
  if (!script::unicode_text::decompose_into(cp, false, &parts)) [[unlikely]] return false;
  // The character is its first `n` parts in one, followed by the others: for the most (shortest) or the fewest of them that the font has.
  uint64_t taken = 0;
  uint32_t whole = 0, head = parts[0];
  for (uint64_t n = 1; n <= parts.count() && (shortest || taken == 0); ++n) {
    if (n > 1 && !script::unicode_text::compose_pair(head, parts[n - 1], &head)) break;
    bool has = head != cp && font.has_codepoint(head);
    for (uint64_t k = n; k < parts.count() && has; ++k) has = font.has_codepoint(parts[k]);
    if (has) taken = n, whole = head;
  }
  if (taken == 0) return true;
  *done = true;
  const auto add = [&](uint32_t c) { return complex_.characters.push_back({c, item, static_cast<uint8_t>(mark_order(c)), is_mark(c)}); };
  bool ok = add(whole);
  for (uint64_t k = taken; k < parts.count(); ++k) ok = ok && add(parts[k]);
  return ok;
}

bool FontSet::add_character(const TrueTypeFont& font, uint32_t cp, uint32_t item, bool split) {
  constexpr uint32_t kHyphen = 0x2010, kNoBreakHyphen = 0x2011;
  const bool has = font.has_codepoint(cp);
  bool done = false;
  if ((split || !has) && !split_character(font, cp, item, !split, &done)) [[unlikely]] return false;
  if (done) return true;
  if (!has && cp == kNoBreakHyphen && font.has_codepoint(kHyphen)) cp = kHyphen;
  return complex_.characters.push_back({cp, item, static_cast<uint8_t>(mark_order(cp)), is_mark(cp)});
}

// Unicode's canonical order and composition, the latter as far as the font has the characters.
void FontSet::order_and_compose(const TrueTypeFont& font, bool arabic) {
  List<LayoutCharacter>& all = complex_.characters;
  for (uint64_t i = 1; i < all.count(); ++i) {
    const LayoutCharacter c = all[i];
    uint64_t place = i;
    for (; c.order != 0 && place > 0 && all[place - 1].order > c.order; --place) all[place] = all[place - 1];
    all[place] = c;
  }
  // Hamzas and small letters that belong to an Arabic letter go before the vowels (Unicode's report 53).
  constexpr uint8_t kBelow = 25, kAbove = 26;   // what their order is then
  for (uint64_t start = 0, end; arabic && start < all.count(); start = end) {
    for (end = start + 1; end < all.count() && all[end].order != 0; ++end) {}
    uint64_t front = start + (all[start].order == 0), i = front;
    for (uint32_t order = 220; order <= 230; order += 10) {
      while (i < end && all[i].order < order) ++i;
      uint64_t after = i;
      while (after < end && all[after].order == order && belongs_to_arabic_letter(all[after].codepoint)) ++after;
      for (; i < after; ++i, ++front) {
        LayoutCharacter c = all[i];
        c.order = order == 220 ? kBelow : kAbove;
        for (uint64_t k = i; k > front; --k) all[k] = all[k - 1];
        all[front] = c;
      }
    }
  }
  uint64_t kept = 0, starter = 0;
  for (uint64_t i = 0; i < all.count(); ++i) {
    const LayoutCharacter c = all[i];
    uint32_t composed = 0;
    if (kept > 0 && c.mark && (starter == kept - 1 || all[kept - 1].order < c.order) && script::unicode_text::compose_pair(all[starter].codepoint, c.codepoint, &composed) &&
        font.has_codepoint(composed)) {
      all[starter].codepoint = composed;
      continue;
    }
    if (c.order == 0) starter = kept;
    all[kept++] = c;
  }
  (void)all.resize(kept);   // (fewer: nothing is allocated)
}

uint64_t FontSet::shape_open_type(Instance& instance, Fixed size, uint64_t begin, uint64_t end, bool rtl, const ShapeOptions& options) {
  constexpr uint64_t kMostItems = 1024;   // a longer word (a script without spaces) is shaped in parts
  const ArrayView<const Item> items = static_cast<const List<Item>&>(complex_.items).view();
  const auto shown = [rtl](uint32_t cp) { return rtl ? bidi::mirrored(cp) : cp; };
  const uint32_t first = items[begin].codepoint;
  if (is_space(first)) return begin;
  uint32_t glyph = 0;
  const uint32_t base_face = resolve(instance, shown(first), &glyph);
  if (base_face >= faces_.count() || faces_[base_face]->loaded->layout.empty()) return begin;
  const TrueTypeFont& base_font = faces_[base_face]->loaded->font;

  // As far as the font and the script reach. (Spaces are on their own: a line may end there, and text is measured word by word.)
  ArrayView<const uint32_t> scripts = script_tags_of(first);
  uint64_t stop = begin + 1;
  for (; stop < end; ++stop) {
    const uint32_t cp = items[stop].codepoint;
    if (is_invisible(cp)) continue;
    if (is_space(cp)) break;
    if (is_mark(cp)) {
      if (!base_font.has_codepoint(cp)) break;
      continue;
    }
    const ArrayView<const uint32_t> own = script_tags_of(cp);
    if ((!own.empty() && !scripts.empty() && own[0] != scripts[0]) || resolve(instance, shown(cp), &glyph) != base_face) break;
    if (scripts.empty()) scripts = own;
    if (stop - begin >= kMostItems) break;
  }

  if (scripts.empty()) scripts = script_tags_of(rtl ? 0x627 : 'a');   // (nothing but digits or signs, whose neighbours are not known: most often letters of this kind)
  const uint32_t face = varied_face(instance, base_face, size);
  LoadedFont* const loaded = loaded_font(face);
  const OpenTypeLayout::Plan* const plan = loaded ? plan_for(*loaded, *faces_[base_face], instance, options.letter_spacing != 0, scripts, rtl) : nullptr;
  if (!plan) [[unlikely]] return end + 1;
  bool joins = false;
  for (uint64_t i = begin; i < stop && !plan->joins; ++i) joins = joins || bidi::joining_of(items[i].codepoint) == bidi::Joining::Dual || bidi::joining_of(items[i].codepoint) == bidi::Joining::Right;
  if (joins) return begin;   // (letters that join, in a font that does not say how: the characters of their forms are tried)
  const TrueTypeFont& f = loaded->font;
  const OpenTypeLayout& layout = loaded->layout;

  GlyphBuffer& buffer = complex_.buffer;
  buffer.clear();
  List<LayoutCharacter>& characters = complex_.characters;
  characters.clear();
  bool marks = false;
  for (uint64_t i = begin, next; i < stop; i = next) {
    for (next = i + 1; next < stop && is_invisible(items[next].codepoint) && items[next].codepoint != kZeroWidthJoiner && items[next].codepoint != kZeroWidthNonJoiner; ++next) {}
    const uint32_t cp = items[i].codepoint;
    if (is_invisible(cp) && cp != kZeroWidthJoiner && cp != kZeroWidthNonJoiner) continue;
    const bool part = is_mark(cp) || (next < stop && is_mark(items[next].codepoint));
    marks = marks || part;
    if (!add_character(f, shown(cp), static_cast<uint32_t>(i), part)) [[unlikely]] return end + 1;
  }
  if (marks || characters.count() > stop - begin) order_and_compose(f, !scripts.empty() && (scripts[0] == ot::tag('a', 'r', 'a', 'b') || scripts[0] == ot::tag('s', 'y', 'r', 'c')));
  for (uint64_t i = 0; i < characters.count(); ++i) {
    const LayoutCharacter& c = characters[i];
    LayoutGlyph g;
    g.item = static_cast<uint32_t>(i);
    g.ignorable = c.codepoint == kZeroWidthJoiner ? LayoutGlyph::kJoiner : c.codepoint == kZeroWidthNonJoiner ? LayoutGlyph::kNonJoiner : uint8_t{0};
    g.cluster = (c.mark || g.ignorable) && !buffer.empty() ? buffer[buffer.count() - 1].cluster : c.item;
    g.glyph = f.glyph_for_codepoint(c.codepoint);
    if (g.ignorable && g.glyph == 0) g.glyph = f.glyph_for_codepoint(' ');
    g.mask = OpenTypeLayout::kMaskAll;
    if (plan->joins && !c.mark && bidi::joining_of(items[c.item].codepoint) != bidi::Joining::None) g.mask |= form_mask(complex_.links[c.item]);
    layout.classify(&g, c.mark);
    if (!buffer.push_back(g)) [[unlikely]] return end + 1;
  }
  if (plan->fractions) {
    const auto digit = [&](uint64_t i) { return characters[buffer[i].item].codepoint - '0' < 10; };
    for (uint64_t i = 0; i < buffer.count(); ++i) {
      if (characters[buffer[i].item].codepoint != kFractionSlash) continue;
      const uint32_t before = rtl ? OpenTypeLayout::kMaskDenominator : OpenTypeLayout::kMaskNumerator, after = rtl ? OpenTypeLayout::kMaskNumerator : OpenTypeLayout::kMaskDenominator;
      for (uint64_t k = i; k > 0 && digit(k - 1); --k) buffer[k - 1].mask |= before | OpenTypeLayout::kMaskFraction;
      buffer[i].mask |= OpenTypeLayout::kMaskFraction;
      for (++i; i < buffer.count() && digit(i); ++i) buffer[i].mask |= after | OpenTypeLayout::kMaskFraction;
      --i;
    }
  }
  if (!layout.substitute(*plan, &buffer)) [[unlikely]] return end + 1;

  const uint64_t count = buffer.count();
  const auto hidden = [](const LayoutGlyph& g) { return g.ignorable != 0 && !(g.marks & LayoutGlyph::kSubstituted); };
  for (LayoutGlyph& g : buffer.view()) g.advance = hidden(g) ? 0 : static_cast<int32_t>(f.advance_units(g.glyph));
  if (!layout.position(*plan, &buffer)) [[unlikely]] return end + 1;
  for (LayoutGlyph& g : buffer.view()) {   // a mark takes no room
    if (!g.is_mark()) continue;
    if (!layout.has_positions() && !rtl) g.x -= g.advance;
    g.advance = 0;
  }
  if (!plan->kerns && options.kerning && instance.kerning != FontKerning::None && f.has_kerning()) {
    uint64_t before = count;
    for (uint64_t i = 0; i < count; ++i) {
      if (buffer[i].is_mark() || hidden(buffer[i])) continue;
      if (before < count) buffer[rtl ? i : before].advance += rtl ? f.kerning_units(buffer[i].glyph, buffer[before].glyph) : f.kerning_units(buffer[before].glyph, buffer[i].glyph);
      before = i;
    }
  }

  // Where each glyph is drawn, from the left end of the piece.
  const uint32_t upem = f.units_per_em();
  List<Fixed>& pens = complex_.pens;
  pens.clear();
  if (!pens.resize(count)) [[unlikely]] return end + 1;
  int64_t pen = 0;
  for (uint64_t k = 0; k < count; ++k) {
    const uint64_t i = rtl ? count - 1 - k : k;
    pens[i] = clamp_fixed(pen);
    pen += scale_units(buffer[i].advance, size, upem);
  }
  const auto place_of_glyph = [&](uint64_t i, Fixed* x, Fixed* y) {
    int64_t dx = buffer[i].x, dy = buffer[i].y;
    uint64_t at = i;
    bool on_mark = buffer[i].attachment == LayoutGlyph::kAttachedMark;   // (letters in one stroke only carry each other's height)
    uint64_t origin = i;
    for (uint64_t steps = 0; steps < count && buffer[at].parent != 0; ++steps) {
      const uint64_t parent = at + static_cast<uint64_t>(int64_t{buffer[at].parent});
      if (parent >= count) [[unlikely]] break;
      at = parent;
      dy += buffer[at].y;
      if (on_mark) dx += buffer[at].x, origin = at;
      on_mark = on_mark && buffer[at].attachment == LayoutGlyph::kAttachedMark;
    }
    const auto units = [](int64_t v) { return static_cast<int32_t>(v < -(1 << 26) ? -(1 << 26) : v > (1 << 26) ? (1 << 26) : v); };
    *x = clamp_fixed(int64_t{pens[origin]} + scale_units(units(dx), size, upem));
    *y = scale_units(units(dy), size, upem);
  };

  // Each character gets its share of the glyphs it is part of.
  List<ShapedGlyph>& out = complex_.piece;
  const uint8_t direction = rtl ? ShapedGlyph::kRightToLeft : uint8_t{0};
  for (uint64_t a = 0, b; a < count; a = b) {
    const uint64_t from = buffer[a].cluster;
    int64_t width = 0;
    for (b = a; b < count && buffer[b].cluster == from; ++b) width += scale_units(buffer[b].advance, size, upem);
    const uint64_t to = b < count ? buffer[b].cluster : stop, left = rtl ? b - 1 : a;
    int64_t letters = 0;
    uint64_t last = from;
    for (uint64_t i = from; i < to; ++i) {
      if (is_invisible(items[i].codepoint) || is_mark(items[i].codepoint)) continue;
      ++letters;
      last = i;
    }
    letters = letters ? letters : 1;
    // Letters that join stay together whatever the letter-spacing says. The space is behind a letter: to the left of it when text runs that way.
    const int64_t space = (complex_.links[last] & bidi::kJoinsNext) ? 0 : options.letter_spacing, share = width / letters;
    const int64_t first_advance = letters == 1 ? width + space : share, first_pen = rtl ? width + space - first_advance : 0, shift = rtl ? space : 0;
    const uint64_t cell = out.count();
    bool unplaced = false, later = false;
    // Which letter of a ligature a mark stands on; the marks behind all of it are the last one's.
    const auto letter_of = [&](const LayoutGlyph& mark) { return mark.ligature != 0 && mark.ligature == buffer[a].ligature && mark.component != 0 && mark.component <= letters ? int64_t{mark.component} : letters; };
    for (uint64_t i = a; i < b; ++i) {
      if (hidden(buffer[i])) continue;
      if (!plan->places_marks && buffer[i].is_mark() && letter_of(buffer[i]) > 1) {   // (it stands on a later letter of the ligature)
        later = true;
        continue;
      }
      Fixed x = 0, y = 0;
      place_of_glyph(i, &x, &y);
      const bool follows = out.count() > cell;
      ShapedGlyph g;
      g.face = face;
      g.glyph = buffer[i].glyph;
      g.codepoint = characters[buffer[i].item].codepoint;
      g.cluster = items[characters[buffer[i].item].item].cluster;
      g.flags = static_cast<uint8_t>(direction | (follows ? ShapedGlyph::kMark : letters > 1 ? ShapedGlyph::kLigature : 0));
      g.advance = follows ? 0 : clamp_fixed(first_advance);
      g.x_offset = clamp_fixed(int64_t{x} - pens[left] + shift - first_pen - (follows ? first_advance : 0));
      g.y_offset = y;
      unplaced = unplaced || (follows && buffer[i].is_mark() && buffer[i].attachment == 0);
      if (!out.push_back(g)) [[unlikely]] return end + 1;
    }
    if (out.count() == cell) continue;
    if (unplaced && !plan->places_marks) place_marks(size, out.view().dropped(cell));
    int64_t left_over = width - share, letter = 1;
    for (uint64_t i = from; i < to && letter < letters; ++i) {
      const uint32_t cp = items[i].codepoint;
      if (is_invisible(cp) || is_mark(cp) || items[i].cluster == out[cell].cluster) continue;
      ShapedGlyph g;
      g.face = kFaceNone;
      g.codepoint = shown(cp);
      g.cluster = items[i].cluster;
      g.flags = direction;
      const bool is_last = ++letter == letters;
      g.advance = clamp_fixed(is_last ? left_over + space : share);
      left_over -= share;
      const uint64_t own = out.count();
      if (!out.push_back(g)) [[unlikely]] return end + 1;
      if (!later) continue;
      for (uint64_t k = a; k < b; ++k) {
        if (!buffer[k].is_mark() || hidden(buffer[k]) || letter_of(buffer[k]) != letter) continue;
        ShapedGlyph m;
        m.face = face;
        m.glyph = buffer[k].glyph;
        m.codepoint = characters[buffer[k].item].codepoint;
        m.cluster = items[characters[buffer[k].item].item].cluster;
        m.flags = static_cast<uint8_t>(direction | ShapedGlyph::kMark);
        if (!out.push_back(m)) [[unlikely]] return end + 1;
      }
      place_marks(size, out.view().dropped(own));
    }
  }
  return stop;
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
    if (i != alef_at) {
      const uint64_t had = out.count(), done = shape_open_type(instance, size, i, end, rtl, options);
      if (done > end) [[unlikely]] return false;
      if (done > i) {
        if (had > cell) place_marks(size, out.view().subview(cell, had - cell));
        cell = out.count();
        previous_face = kUnresolved;
        i = done - 1;
        continue;
      }
    }
    const MarkPlace place = mark_place(cp);
    ShapedGlyph g;
    g.cluster = items[i].cluster;
    g.flags = direction;
    if (place != MarkPlace::None || (rtl && bidi::class_of(cp) == bidi::Class::NSM)) {
      g.codepoint = cp;
      g.flags |= ShapedGlyph::kMark;
      // (from the letter's own font if it can, whatever comes first in the list)
      const TrueTypeFont* own = out.count() > cell ? load(out[cell].face == kFaceNone && cell > 0 ? previous_face : out[cell].face) : nullptr;
      g.glyph = own ? own->glyph_for_codepoint(cp) : 0;
      g.face = g.glyph ? (out[cell].face == kFaceNone ? previous_face : out[cell].face) : varied_face(instance, resolve(instance, cp, &g.glyph), size);
      if (g.face == kFaceTofu && out.count()) continue;   // no font has it: the letter is worth more than a box over it
      if (place == MarkPlace::None) g.advance = advance_of(g.face, g.glyph, size);
      if (!out.push_back(g)) [[unlikely]] return false;
      continue;
    }
    if (out.count() > cell) place_marks(size, out.view().dropped(cell));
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
    g.face = varied_face(instance, resolve(instance, cp, &g.glyph), size);
    const uint8_t links = complex_.links[i];
    if (bidi::joining_of(cp) != bidi::Joining::None && g.face < kFaceNone) {
      const uint32_t letter = g.glyph;
      g.glyph = joined_glyph(g.face, letter, cp, links);
      if (is_lam(cp) && (links & bidi::kJoinsNext)) {
        uint64_t next = i + 1;
        while (next < end && mark_place(items[next].codepoint) != MarkPlace::None) ++next;
        if (next < end && is_alef(items[next].codepoint)) {
          uint32_t alef = 0;
          const uint32_t alef_face = varied_face(instance, resolve(instance, items[next].codepoint, &alef), size);
          const uint32_t pair = alef_face == g.face ? lam_alef_glyph(g.face, items[next].codepoint, (links & bidi::kJoinsPrevious) != 0) : 0;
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
    if (!rtl && options.kerning && instance.kerning != FontKerning::None && cell > 0 && g.face == previous_face && g.face < kFaceNone) {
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
  if (out.count() > cell) place_marks(size, out.view().dropped(cell));
  return true;
}

bool FontSet::shape_complex(FontHandle font, StringView text, const ShapeOptions& options, GlyphRun* run) {
  if (varied_.count() >= kMaxVariedFaces) forget_varied();
  Instance* instance = instance_at(font.instance);
  ComplexText& c = complex_;
  c.items.clear();
  c.codepoints.clear();
  uint64_t letter = UINT64_MAX;   // where the last character that stands by itself is
  for (uint64_t pos = 0; pos < text.size();) {
    const uint32_t cluster = static_cast<uint32_t>(pos);
    uint32_t cp = decode_utf8(text, &pos);
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f') cp = ' ';
    // A letter and a mark for which there is one character: that one, if the font the letter comes from has it.
    // (shape_open_type does this for a font with tables of its own.) (Only marks that do not stand in its way are between.)
    if (cp >= 0x300 && letter < c.items.count()) {
      const uint32_t order = combining_class(cp);
      uint32_t composed = 0, glyph = 0;
      if ((order != 0 || is_mark(cp)) && (c.items.count() == letter + 1 || combining_class(c.items[c.items.count() - 1].codepoint) < order) &&
          script::unicode_text::compose_pair(c.items[letter].codepoint, cp, &composed)) {
        const LoadedFont* own = loaded_font(resolve(*instance, c.items[letter].codepoint, &glyph));
        if (own && own->layout.empty() && own->font.glyph_for_codepoint(composed)) {
          c.items[letter].codepoint = c.codepoints[letter] = composed;
          continue;
        }
      }
    }
    if (!is_mark(cp)) letter = c.items.count();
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
  if (options.order == TextOrder::LeftToRight || options.order == TextOrder::RightToLeft || (options.order != TextOrder::LineRightToLeft && !bidi::may_run_right_to_left(text))) {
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
