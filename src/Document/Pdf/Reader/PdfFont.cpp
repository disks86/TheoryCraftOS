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

#include "Document/Pdf/Reader/PdfFont.hpp"

#include "Document/Pdf/Reader/FontNames.hpp"

namespace document::pdf {

namespace {

constexpr uint32_t kNoGlyph = IOutlineFont::kNoGlyph;

uint32_t be16(ConstByteView v, uint64_t at) { return at < v.size() && v.size() - at >= 2 ? uint32_t{v[at]} << 8 | v[at + 1] : 0; }
uint32_t be32(ConstByteView v, uint64_t at) { return be16(v, at) << 16 | be16(v, at + 2); }

bool contains_word(StringView text, StringView word) {
  for (uint64_t i = 0; i + word.size() <= text.size(); ++i) {
    uint64_t k = 0;
    while (k < word.size() && (text[i + k] | 0x20) == word[k]) ++k;
    if (k == word.size()) return true;
  }
  return false;
}

// The outline of a glyf table's glyph: contours of quadratic curves whose middle points may be left out.
[[nodiscard]] bool quadratic_path(const font::Outline& o, double scale, xps::PathData* out) {
  uint64_t first = 0;
  for (const uint32_t end : o.contour_ends) {
    if (end < first || end >= o.points.count()) return true;
    const uint64_t n = end - first + 1;
    const auto at = [&](uint64_t i) { return o.points[first + i % n]; };
    const auto point = [&](const font::OutlinePoint& p) { return xps::Point{p.x * scale, p.y * scale}; };
    const auto middle = [&](const font::OutlinePoint& a, const font::OutlinePoint& b) { return xps::Point{(a.x + b.x) * 0.5 * scale, (a.y + b.y) * 0.5 * scale}; };
    if (n >= 2) {
      uint64_t begin = 0;
      while (begin < n && !at(begin).on_curve) ++begin;
      const bool none_on = begin == n;
      if (none_on) begin = 0;
      const xps::Point start = none_on ? middle(at(0), at(n - 1)) : point(at(begin));
      if (!out->move_to(start)) [[unlikely]] return false;
      for (uint64_t i = none_on ? 0 : 1; i < n + (none_on ? 0 : 1);) {
        const font::OutlinePoint p = at(begin + i);
        if (p.on_curve) {
          if (i < n && !out->line_to(point(p))) [[unlikely]] return false;
          ++i;
          continue;
        }
        const bool last = i + 1 >= n + (none_on ? 0 : 1);
        const font::OutlinePoint q = at(begin + i + 1);
        const xps::Point to = last ? start : q.on_curve ? point(q) : middle(p, q);
        if (!out->quad_to(point(p), to)) [[unlikely]] return false;
        i += q.on_curve && !last ? 2 : 1;
      }
      if (!out->close()) [[unlikely]] return false;
    }
    first = uint64_t{end} + 1;
  }
  return true;
}

}  // namespace

// ---- The system's fonts

SubstituteFonts::Glyph SubstituteFonts::find(Family family, bool bold, bool italic, uint32_t code_point) {
  if (!added_) added_ = fonts_.add_bundled_fonts();
  const uint32_t which = static_cast<uint32_t>(family) * 4 + bold * 2 + italic;
  if (!ready_[which]) {
    font::FontQuery q;
    q.families = family == Family::Sans ? "\"TCOS Sans\"" : family == Family::Serif ? "\"TCOS Serif\"" : "\"TCOS Mono\"";
    q.default_generic = family == Family::Sans ? font::GenericFamily::SansSerif : family == Family::Serif ? font::GenericFamily::Serif : font::GenericFamily::Monospace;
    q.weight = bold ? 700 : 400;
    q.style = italic ? font::FontStyle::Italic : font::FontStyle::Normal;
    handles_[which] = fonts_.match(q);
    ready_[which] = true;
  }
  Glyph g;
  String text(allocator_);
  if (!append_code_point(&text, code_point) || !fonts_.shape(handles_[which], text.view(), font::ShapeOptions(), &run_) || run_.glyphs.count() == 0) return g;
  g.face = run_.glyphs[0].face;
  g.glyph = run_.glyphs[0].glyph;
  const font::TrueTypeFont* f = fonts_.font_of(g.face);
  if (!f) return g;
  g.advance = static_cast<double>(f->advance_units(g.glyph)) / f->units_per_em();
  g.found = true;
  return g;
}

bool SubstituteFonts::outline(const Glyph& glyph, xps::PathData* out) {
  const font::TrueTypeFont* f = fonts_.font_of(glyph.face);
  if (!f) return true;
  font::Outline o(allocator_);
  return !f->load_outline(glyph.glyph, &o) || quadratic_path(o, 1.0 / f->units_per_em(), out);
}

// ---- The names in an sfnt file

ConstByteView SfntNames::table(ConstByteView file, const char (&tag)[5]) {
  uint64_t base = 0;
  if (StringView(file.at_most(4)).equals("ttcf")) base = be32(file, 12);
  const uint32_t count = be16(file, base + 4);
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t at = base + 12 + uint64_t{i} * 16;
    if (at + 16 > file.size()) break;
    if (!StringView(file.subview(at, 4)).equals(StringView(tag, 4))) continue;
    const uint64_t offset = be32(file, at + 8);
    return offset < file.size() ? file.dropped(offset).at_most(be32(file, at + 12)) : ConstByteView();
  }
  return {};
}

void SfntNames::parse(ConstByteView file) {
  post_ = table(file, "post");
  const ConstByteView cmap = table(file, "cmap");
  const uint32_t count = be16(cmap, 2);
  uint32_t best = 0;
  for (uint32_t i = 0; i < count && 4 + uint64_t{i} * 8 + 8 <= cmap.size(); ++i) {
    const uint32_t platform = be16(cmap, 4 + i * 8), encoding = be16(cmap, 6 + i * 8), offset = be32(cmap, 8 + i * 8);
    if (offset >= cmap.size()) continue;
    const ConstByteView map = cmap.dropped(offset);
    if (platform == 3 && encoding == 0) symbol_ = map;
    if (platform == 1 && encoding == 0) mac_ = map;
    const uint32_t rank = platform == 3 && encoding == 10 ? 4 : platform == 0 && encoding != 5 ? (encoding == 4 || encoding == 6 ? 3 : 1) : platform == 3 && encoding == 1 ? 2 : 0;
    if (rank > best) {
      best = rank;
      unicode_ = map;
    }
  }
}

uint32_t SfntNames::lookup(ConstByteView m, uint32_t code) {
  switch (be16(m, 0)) {
    case 0: return code < 256 && 6 + code < m.size() ? m[6 + code] : 0;
    case 4: {
      const uint32_t segments = be16(m, 6) / 2;
      if (code > 0xFFFF) return 0;
      uint32_t low = 0, high = segments;
      while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        if (be16(m, 14 + uint64_t{middle} * 2) < code) low = middle + 1;
        else high = middle;
      }
      if (low >= segments) return 0;
      const uint64_t starts = 16 + uint64_t{segments} * 2, deltas = starts + uint64_t{segments} * 2, offsets = deltas + uint64_t{segments} * 2;
      const uint32_t start = be16(m, starts + low * 2), delta = be16(m, deltas + low * 2), offset = be16(m, offsets + low * 2);
      if (code < start) return 0;
      if (offset == 0 || offset == 0xFFFF) return (code + delta) & 0xFFFF;
      const uint32_t g = be16(m, offsets + low * 2 + offset + uint64_t{code - start} * 2);
      return g ? (g + delta) & 0xFFFF : 0;
    }
    case 6: {
      const uint32_t first = be16(m, 6), n = be16(m, 8);
      return code >= first && code - first < n ? be16(m, 10 + uint64_t{code - first} * 2) : 0;
    }
    case 10: {
      const uint32_t first = be32(m, 12), n = be32(m, 16);
      return code >= first && code - first < n ? be16(m, 20 + uint64_t{code - first} * 2) : 0;
    }
    case 12: case 13: {
      uint32_t low = 0, high = be32(m, 12);
      if (high > m.size() / 12) high = static_cast<uint32_t>(m.size() / 12);
      while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        if (be32(m, 16 + uint64_t{middle} * 12 + 4) < code) low = middle + 1;
        else high = middle;
      }
      const uint64_t at = 16 + uint64_t{low} * 12;
      if (at + 12 > m.size() || be32(m, at) > code || be32(m, at + 4) < code) return 0;
      return be32(m, at + 8) + (be16(m, 0) == 12 ? code - be32(m, at) : 0);
    }
    default: return 0;
  }
}

uint32_t SfntNames::symbol(uint32_t code) const {
  constexpr uint32_t kPages[] = {0xF000, 0, 0xF100, 0xF200};
  for (const uint32_t page : kPages)
    if (const uint32_t g = lookup(symbol_, page + code)) return g;
  return 0;
}

uint32_t SfntNames::named(StringView name) const {
  if (be32(post_, 0) != 0x00020000) return 0;
  const uint32_t count = be16(post_, 32);
  uint64_t strings = 34 + uint64_t{count} * 2, at = strings;
  // Which of the font's own names it is; the 258 standard ones are found by Unicode too and are not looked for.
  for (uint32_t i = 0; at < post_.size(); ++i) {
    const ConstByteView text = post_.dropped(at + 1).at_most(post_[at]);
    if (StringView(text).equals(name)) {
      for (uint32_t g = 0; g < count; ++g)
        if (be16(post_, 34 + uint64_t{g} * 2) == 258 + i) return g;
      return 0;
    }
    at += 1 + text.size();
  }
  return 0;
}

// ---- Fonts

SharedPointer<Font> Font::load(File& file, SubstituteFonts& substitutes, const Object& object) {
  SharedPointer<Font> font = SharedPointer<Font>::make(file.allocator(), file, substitutes);
  if (!font) [[unlikely]] return {};
  const Object whole = file.resolve(object);
  const Dictionary* d = whole.as_dictionary();
  if (!d) return font;
  if (const Object map = file.get(d, "ToUnicode"); map.is_stream()) {
    ByteBuffer text(file.allocator());
    if (!file.decode(map, &text) || !font->to_unicode_.parse(text.view())) [[unlikely]] return {};
  }
  const bool ok = file.get(d, "Subtype").is_name("Type0") ? font->load_composite(d) : font->load_simple(d);
  return ok ? font : SharedPointer<Font>();
}

bool Font::load_descriptor(const Dictionary* d) {
  const Object descriptor_object = file_.get(d, "FontDescriptor");
  const Dictionary* descriptor = descriptor_object.as_dictionary();
  const Object base = file_.get(d, "BaseFont");
  StringView name = base.text_view();
  if (name.size() > 7 && name[6] == '+') name = name.without_prefix(7);
  const int64_t flags = file_.get(descriptor, "Flags").as_int();
  const double weight = file_.get(descriptor, "FontWeight").as_number(400), angle = file_.get(descriptor, "ItalicAngle").as_number();
  symbolic_ = (flags & 4) != 0 && (flags & 32) == 0;
  bold_ = contains_word(name, "bold") || contains_word(name, "black") || contains_word(name, "heavy") || (flags & 1 << 18) || weight >= 600;
  italic_ = contains_word(name, "italic") || contains_word(name, "oblique") || (flags & 64) || angle < -1 || angle > 1;
  using Family = SubstituteFonts::Family;
  if (contains_word(name, "courier") || contains_word(name, "mono") || contains_word(name, "consol") || (flags & 1)) family_ = Family::Mono;
  else if (contains_word(name, "arial") || contains_word(name, "helvetica") || contains_word(name, "sans") || contains_word(name, "verdana") || contains_word(name, "calibri")) family_ = Family::Sans;
  else if (contains_word(name, "times") || contains_word(name, "serif") || contains_word(name, "roman") || contains_word(name, "georgia") || contains_word(name, "garamond") || contains_word(name, "palatino") ||
           contains_word(name, "bookman") || contains_word(name, "schlbk") || contains_word(name, "cambria") || (flags & 2)) family_ = Family::Serif;
  if (descriptor) {
    const double up = file_.get(descriptor, "Ascent").as_number() / 1000, down = file_.get(descriptor, "Descent").as_number() / 1000;
    if (up > 0.3 && up < 2) ascent_ = up;
    if (down < 0 && down > -1) descent_ = down;
    if (down > 0 && down < 1) descent_ = -down;   // (a common mistake)
    if (const Object missing = file_.get(descriptor, "MissingWidth"); missing.is_number() && !composite_) default_width_ = static_cast<float>(missing.as_number() / 1000);
    return load_program(descriptor);
  }
  return true;
}

// What kind of font a file is says the file: the keys are wrong too often.
bool Font::load_program(const Dictionary* descriptor) {
  Object stream = file_.get(descriptor, "FontFile");
  if (!stream.is_stream()) stream = file_.get(descriptor, "FontFile2");
  if (!stream.is_stream()) stream = file_.get(descriptor, "FontFile3");
  if (!stream.is_stream()) return true;
  if (!file_.decode(stream, &program_)) [[unlikely]] return false;
  const ConstByteView all = program_.view();
  ConstByteView cff;
  if (StringView(all.at_most(4)).equals("OTTO")) {
    cff = SfntNames::table(all, "CFF ");
    sfnt_.parse(all);
  } else if (all.size() > 4 && all[0] == 1 && all[1] == 0 && all[2] <= 16 && all[3] >= 1 && all[3] <= 4) {
    cff = all;
  }
  if (!cff.empty()) {
    cff_ = UniquePointer<CffFont>::make(allocator_, allocator_);
    if (!cff_) [[unlikely]] return false;
    if (cff_->parse(cff)) program_kind_ = Program::Cff;
    return true;
  }
  const uint32_t magic = be32(all, 0);
  if (magic == 0x00010000 || magic == 0x74727565 || magic == 0x74746366 || magic == 0x00020000) {
    true_type_ = UniquePointer<font::TrueTypeFont>::make(allocator_, allocator_);
    if (!true_type_) [[unlikely]] return false;
    if (true_type_->parse(all, 0, true)) {
      program_kind_ = Program::TrueType;
      sfnt_.parse(all);
    }
    return true;
  }
  type1_ = UniquePointer<Type1Font>::make(allocator_, allocator_);
  if (!type1_) [[unlikely]] return false;
  if (type1_->parse(all)) program_kind_ = Program::Type1;
  return true;
}

bool Font::load_encoding(const Dictionary* d) {
  const Object encoding = file_.get(d, "Encoding");
  const Dictionary* e = encoding.as_dictionary();
  const Object base = e ? file_.get(e, "BaseEncoding") : encoding;
  const char* const* table = nullptr;
  if (base.is_name("WinAnsiEncoding")) table = font_names::kWinAnsi;
  else if (base.is_name("MacRomanEncoding")) table = font_names::kMacRoman;
  else if (base.is_name("MacExpertEncoding")) table = font_names::kMacExpert;
  else if (base.is_name("StandardEncoding")) table = font_names::kStandard;
  const IOutlineFont* own = program_kind_ == Program::Cff ? static_cast<const IOutlineFont*>(cff_.get()) : program_kind_ == Program::Type1 ? type1_.get() : nullptr;
  if (!table && !own) {
    const Object name = file_.get(d, "BaseFont");
    if (contains_word(name.text_view(), "dingbats")) table = font_names::kZapfDingbats;
    else if (contains_word(name.text_view(), "symbol") && program_kind_ == Program::None) table = font_names::kSymbol;
    // A symbolic TrueType font's codes lead to glyphs on their own; names would only mislead.
    else if (program_kind_ != Program::TrueType || !symbolic_ || e) table = font_names::kStandard;
  }
  for (uint32_t code = 0; code < 256; ++code) {
    StringView name;
    if (table) name = table[code] ? StringView(table[code]) : StringView();
    else if (own) name = own->name_encoded(static_cast<uint8_t>(code));
    if (name.empty()) continue;
    names_[code] = Object::text(allocator_, Object::Kind::Name, name.bytes());
    if (names_[code].is_null()) [[unlikely]] return false;
  }
  if (e) {
    const Object differences = file_.get(e, "Differences");
    int64_t code = 0;
    if (const Array* a = differences.as_array())
      for (uint64_t i = 0; i < a->count(); ++i) {
        const Object item = file_.get(a, i);
        if (item.is_number()) code = item.as_int();
        else if (item.is_name()) {
          if (code >= 0 && code < 256) names_[code] = item;
          ++code;
        }
      }
  }
  return true;
}

uint32_t Font::true_type_glyph(uint32_t code, bool encoded) const {
  uint32_t g = 0;
  const StringView name = name_of(code);
  if (symbolic_ || !encoded) {
    if (sfnt_.has_symbol()) g = sfnt_.symbol(code);
    if (g == 0 && sfnt_.has_mac() && (!encoded || !sfnt_.has_unicode())) g = sfnt_.mac(code);
  }
  if (g == 0 && !name.empty()) {
    if (const uint32_t unicode = unicode_for_glyph_name(name)) g = sfnt_.unicode(unicode);
    if (g == 0 && sfnt_.has_mac())
      for (uint32_t k = 0; k < 256 && g == 0; ++k)
        if (font_names::kMacRoman[k] && name.equals(font_names::kMacRoman[k])) g = sfnt_.mac(k);
    if (g == 0) g = sfnt_.named(name);
    if (g == 0 && name.size() > 1 && name[0] == 'g') {   // "g12", what some programs call the glyphs of a subset
      uint64_t number = 0;
      if (name.without_prefix(1).parse_uint(&number) && number < true_type_->glyph_count()) g = static_cast<uint32_t>(number);
    }
  }
  if (g == 0 && sfnt_.has_symbol()) g = sfnt_.symbol(code);
  if (g == 0 && sfnt_.has_mac()) g = sfnt_.mac(code);
  if (g == 0 && !encoded) g = sfnt_.unicode(code);
  if (g == 0 && !sfnt_.has_symbol() && !sfnt_.has_mac() && !sfnt_.has_unicode() && code < true_type_->glyph_count()) g = code;
  return g ? g : kNoGlyph;
}

void Font::map_simple_glyphs(bool encoded) {
  const IOutlineFont* own = program_kind_ == Program::Cff ? static_cast<const IOutlineFont*>(cff_.get()) : program_kind_ == Program::Type1 ? type1_.get() : nullptr;
  for (uint32_t code = 0; code < 256; ++code) {
    uint32_t g = kNoGlyph;
    if (program_kind_ == Program::TrueType) {
      g = true_type_glyph(code, encoded);
    } else if (own) {
      const StringView name = name_of(code);
      if (!name.empty()) g = own->glyph_named(name);
      if (g == kNoGlyph && (name.empty() || !encoded)) g = own->glyph_encoded(static_cast<uint8_t>(code));
      if (g == kNoGlyph && cff_ && cff_->is_cid() && code < cff_->glyph_count()) g = cff_->glyph_for_cid(code);
      if (g == kNoGlyph && !name.empty() && !name.equals(".notdef")) {   // the same character by another of its names
        if (const uint32_t wanted = unicode_for_glyph_name(name)) {
          for (uint32_t k = 0; k < font_names::kGlyphNameCount && g == kNoGlyph; ++k)
            if (font_names::kGlyphNames[k].unicode == wanted) g = own->glyph_named(font_names::kGlyphNames[k].name);
        }
      }
    }
    glyphs_[code] = g;
  }
}

bool Font::load_simple(const Dictionary* d) {
  const Object subtype = file_.get(d, "Subtype");
  if (!load_descriptor(d)) [[unlikely]] return false;
  if (subtype.is_name("Type3")) {
    kind_ = Kind::Type3;
    procedures_[0] = file_.get(d, "CharProcs");
    resources_ = file_.get(d, "Resources");
    const Object m = file_.get(d, "FontMatrix");
    if (const Array* a = m.as_array(); a && a->count() >= 6)
      for (uint32_t i = 0; i < 6; ++i) matrix_[i] = file_.get(a, i).as_number();
    const Object box = file_.get(d, "FontBBox");
    if (const Array* b = box.as_array(); b && b->count() >= 4) {
      const double low = file_.get(b, 1).as_number() * matrix_[3], high = file_.get(b, 3).as_number() * matrix_[3];
      if (high > low && high - low < 10) ascent_ = high, descent_ = low;
    }
  }
  if (!load_encoding(d)) [[unlikely]] return false;
  const Object encoding = file_.get(d, "Encoding");
  if (kind_ != Kind::Type3) map_simple_glyphs(encoding.is_name() || encoding.is_dictionary());
  if (!widths_.resize(256)) [[unlikely]] return false;
  for (float& w : widths_) w = -1;
  const Object widths = file_.get(d, "Widths");
  const int64_t first = file_.get(d, "FirstChar").as_int();
  if (const Array* a = widths.as_array()) {
    const double unit = kind_ == Kind::Type3 ? matrix_[0] : 0.001;
    for (uint64_t i = 0; i < a->count() && i < 256; ++i)
      if (first >= 0 && first + static_cast<int64_t>(i) < 256) widths_[static_cast<uint64_t>(first) + i] = static_cast<float>(file_.get(a, i).as_number() * unit);
    if (default_width_ < 0) default_width_ = 0;
    return true;
  }
  // One of the 14 standard fonts may leave its widths out: they are those of the fonts that take their place.
  standard14_ = true;
  if (kind_ == Kind::Type3 || program_kind_ != Program::None) return true;
  const Object name = file_.get(d, "BaseFont");
  const uint16_t* known = contains_word(name.text_view(), "dingbats") ? font_names::kZapfDingbatsWidths : contains_word(name.text_view(), "symbol") ? font_names::kSymbolWidths : nullptr;
  if (known)
    for (uint32_t i = 0; i < 256; ++i) widths_[i] = known[i] / 1000.0f;
  return true;
}

bool Font::load_composite(const Dictionary* d) {
  composite_ = true;
  kind_ = Kind::Cid;
  const Object descendants = file_.get(d, "DescendantFonts");
  const Object descendant = descendants.is_array() ? file_.get(descendants.as_array(), 0) : descendants;
  const Dictionary* c = descendant.as_dictionary();
  // The character map. One in the file may add to a predefined one, or to another in the file.
  const Object encoding = file_.get(d, "Encoding");
  Object chain[8];
  uint32_t depth = 0;
  Object map = encoding;
  while (map.is_stream() && depth < 8) {
    chain[depth++] = map;
    map = file_.get(map.as_dictionary(), "UseCMap");
  }
  if (map.is_name() && !cmap_.load_predefined(map.text_view()) && depth == 0 && !cmap_.load_predefined("Identity-H")) [[unlikely]] return false;
  while (depth != 0) {
    const Object& stream = chain[--depth];
    ByteBuffer text(allocator_);
    if (!file_.decode(stream, &text) || !cmap_.parse(text.view())) [[unlikely]] return false;
    const Object mode = file_.get(stream.as_dictionary(), "WMode");
    if (mode.is_number()) cmap_.set_vertical(mode.as_int() == 1);
  }
  if (encoding.is_null() && !cmap_.load_predefined("Identity-H")) [[unlikely]] return false;
  if (!c) return true;
  if (!load_descriptor(c)) [[unlikely]] return false;
  const Object info = file_.get(c, "CIDSystemInfo");
  Collection collection = collection_named(file_.get(info.as_dictionary(), "Ordering").text_view());
  if (collection == Collection::None) collection = cmap_.collection();
  if (collection != Collection::None) has_collection_ = collection_unicode_.load_unicode(collection);
  const Object gids = file_.get(c, "CIDToGIDMap");
  if (gids.is_stream()) {
    if (!file_.decode(gids, &gids_)) [[unlikely]] return false;
    has_gids_ = true;
  }
  return load_cid_widths(c);
}

bool Font::load_cid_widths(const Dictionary* d) {
  default_width_ = static_cast<float>(file_.get(d, "DW").as_number(1000) / 1000);
  const Object widths = file_.get(d, "W");
  const auto width = [&](int64_t cid, double w) {
    if (cid < 0 || cid > 0xFFFF) return true;
    const uint64_t i = static_cast<uint64_t>(cid), had = widths_.count();
    if (i >= had) {
      if (!widths_.resize(i + 1)) [[unlikely]] return false;
      for (uint64_t k = had; k < i; ++k) widths_[k] = -1;
    }
    widths_[i] = static_cast<float>(w / 1000);
    return true;
  };
  if (const Array* a = widths.as_array())
    for (uint64_t i = 0; i + 1 < a->count();) {
      const int64_t first = file_.get(a, i).as_int(-1);
      const Object second = file_.get(a, i + 1);
      if (const Array* each = second.as_array()) {
        for (uint64_t k = 0; k < each->count() && k < 0x10000; ++k)
          if (!width(first + static_cast<int64_t>(k), file_.get(each, k).as_number())) [[unlikely]] return false;
        i += 2;
      } else {
        const int64_t last = second.as_int(-1);
        const double w = file_.get(a, i + 2).as_number();
        for (int64_t cid = first < 0 ? 0 : first; cid <= last && cid <= 0xFFFF; ++cid)
          if (!width(cid, w)) [[unlikely]] return false;
        i += 3;
      }
    }
  if (!cmap_.vertical()) return true;
  const Object standard = file_.get(d, "DW2");
  if (const Array* a = standard.as_array(); a && a->count() >= 2) {
    vertical_origin_ = file_.get(a, 0).as_number() / 1000;
    vertical_advance_ = file_.get(a, 1).as_number() / 1000;
  }
  const Object vertical = file_.get(d, "W2");
  const auto metrics = [&](int64_t cid, double w, double x, double y) {
    if (cid < 0 || cid > 0xFFFF) return true;
    if (static_cast<uint64_t>(cid) >= vertical_.count() && !vertical_.resize(static_cast<uint64_t>(cid) + 1)) [[unlikely]] return false;
    vertical_[static_cast<uint64_t>(cid)] = {static_cast<float>(w / 1000), static_cast<float>(x / 1000), static_cast<float>(y / 1000), true};
    return true;
  };
  if (const Array* a = vertical.as_array())
    for (uint64_t i = 0; i + 1 < a->count();) {
      const int64_t first = file_.get(a, i).as_int(-1);
      const Object second = file_.get(a, i + 1);
      if (const Array* each = second.as_array()) {
        for (uint64_t k = 0; k + 2 < each->count() && k < 0x30000; k += 3)
          if (!metrics(first + static_cast<int64_t>(k / 3), file_.get(each, k).as_number(), file_.get(each, k + 1).as_number(), file_.get(each, k + 2).as_number())) [[unlikely]] return false;
        i += 2;
      } else {
        const int64_t last = second.as_int(-1);
        for (int64_t cid = first < 0 ? 0 : first; cid <= last && cid <= 0xFFFF; ++cid)
          if (!metrics(cid, file_.get(a, i + 2).as_number(), file_.get(a, i + 3).as_number(), file_.get(a, i + 4).as_number())) [[unlikely]] return false;
        i += 5;
      }
    }
  return true;
}

uint32_t Font::glyph_of(const Char& c) const {
  if (!composite_) return c.code < 256 ? glyphs_[c.code] : kNoGlyph;
  switch (program_kind_) {
    case Program::Cff:
      if (has_gids_ && !cff_->is_cid()) break;
      return cff_->glyph_for_cid(c.cid);
    case Program::Type1: return c.cid;
    case Program::TrueType:
      if (has_gids_) break;
      // Without a map glyphs are CIDs, unless the codes say which characters they are and the font can find them.
      if (cmap_.collection() != Collection::None && sfnt_.has_unicode()) {
        if (const uint32_t unicode = code_point_of(c))
          if (const uint32_t g = sfnt_.unicode(unicode)) return g;
      }
      return c.cid;
    case Program::None: return kNoGlyph;
  }
  return be16(gids_.view(), uint64_t{c.cid} * 2);
}

bool Font::next(ConstByteView* text, Char* out) const {
  if (text->empty()) return false;
  Char c;
  if (!composite_) {
    c.code = c.cid = (*text)[0];
    c.bytes = 1;
    *text = text->dropped(1);
  } else {
    if (!cmap_.next(text, &c.code, &c.bytes)) return false;
    c.cid = cmap_.cid(c.code, c.bytes);
  }
  const float said = c.cid < widths_.count() ? widths_[c.cid] : -1;
  double w = said >= 0 || (kind_ == Kind::Type3 && said != -1) ? said : default_width_;
  if (w < 0 && kind_ != Kind::Type3) {   // nobody said: the font does
    const uint32_t g = glyph_of(c);
    if (program_kind_ == Program::None) w = substitute(c).advance;
    else if (g == kNoGlyph) w = 0;
    else if (program_kind_ == Program::TrueType) w = static_cast<double>(true_type_->advance_units(g)) / true_type_->units_per_em();
    else w = program_kind_ == Program::Cff ? cff_->advance(g) : type1_->advance(g);
    if (w < 0) w = 0;
  }
  c.advance = w;
  if (vertical()) {
    const Vertical v = c.cid < vertical_.count() ? vertical_[c.cid] : Vertical();
    c.origin_x = v.set ? v.x : w / 2;
    c.origin_y = v.set ? v.y : vertical_origin_;
    c.advance = v.set ? v.advance : vertical_advance_;
  }
  *out = c;
  return true;
}

uint32_t Font::code_point_of(const Char& c) const {
  if (!composite_) {
    if (const uint32_t u = unicode_for_glyph_name(name_of(c.code))) return u;
  } else {
    if (cmap_.unicode_codes()) return c.bytes == 4 ? 0x10000 + ((c.code >> 16 & 0x3FF) << 10 | (c.code & 0x3FF)) : c.code;
    if (has_collection_)
      if (const uint32_t u = collection_unicode_.cid(c.cid, 2)) return u;
  }
  String text(allocator_);
  if (to_unicode_.append(c.code, &text) && !text.empty()) {
    uint64_t at = 0;
    return font::decode_utf8(text.view(), &at);
  }
  return 0;
}

SubstituteFonts::Glyph Font::substitute(const Char& c) const {
  const uint32_t u = code_point_of(c);
  return u > 0x20 || u == 0x20 ? substitutes_.find(family_, bold_, italic_, u) : SubstituteFonts::Glyph();
}

bool Font::outline(const Char& c, xps::PathData* out) const {
  out->clear();
  out->nonzero = true;
  const uint32_t g = glyph_of(c);
  switch (program_kind_) {
    case Program::Cff: return g == kNoGlyph || cff_->outline(g, out);
    case Program::Type1: return g == kNoGlyph || type1_->outline(g, out);
    case Program::TrueType: {
      if (g == kNoGlyph) return true;
      font::Outline o(allocator_);
      return !true_type_->load_outline(g, &o) || quadratic_path(o, 1.0 / true_type_->units_per_em(), out);
    }
    case Program::None: break;
  }
  const SubstituteFonts::Glyph s = substitute(c);
  if (!s.found) return true;
  if (!substitutes_.outline(s, out)) [[unlikely]] return false;
  out->nonzero = true;
  // As wide as the page expects the glyph to be, or letters run into each other.
  const float said = c.cid < widths_.count() ? widths_[c.cid] : default_width_;
  if (said > 0 && s.advance > 0 && !standard14_) {
    double by = said / s.advance;
    by = by < 0.4 ? 0.4 : by > 1.6 ? 1.6 : by;
    if (by < 0.98 || by > 1.02) out->transform(xps::Matrix::scale(by, 1));
  }
  return true;
}

bool Font::append_text(const Char& c, String* out) const {
  const uint64_t before = out->size();
  if (to_unicode_.append(c.code, out) && out->size() != before) return true;
  if (!composite_) {
    const StringView name = name_of(c.code);
    if (!name.empty()) {
      if (!append_glyph_text(name, out)) [[unlikely]] return false;
      if (out->size() != before) return true;
    }
    // A font without names whose codes are most likely characters.
    if (name.empty() && c.code >= 0x20 && c.code < 0x7F && kind_ != Kind::Type3) return append_code_point(out, c.code);
    return true;
  }
  const uint32_t u = code_point_of(c);
  return u < 0x20 || append_code_point(out, u);
}

Object Font::char_procedure(uint32_t code) const { return file_.get(procedures_[0].as_dictionary(), name_of(code)); }

}  // namespace document::pdf
