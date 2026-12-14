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

#include "WordProcessor/Odt.hpp"

#include "Media/Zip.hpp"
#include "ObjectContainer/List.hpp"
#include "Presentation/Xml.hpp"
#include "Utility/ByteStream.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace {

namespace xml = presentation::xml;
using xml::Event;

constexpr StringView kTextMime = "application/vnd.oasis.opendocument.text";
constexpr StringView kTemplateMime = "application/vnd.oasis.opendocument.text-template";

// Passes requests on and notes whether one was refused: what the reader and the writer build on the way is allocated through it, so that
// "a part could not be read" and "memory ran out" are told apart at the end, whichever container met the failure.
class NotingAllocator final : public allocators::IAllocator {
 public:
  explicit NotingAllocator(allocators::IAllocator& inner) : inner_(inner) {}
  void* allocate(uint64_t size) override { return noted(inner_.allocate(size), size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return noted(inner_.allocate_aligned(size, alignment), size); }
  void deallocate(void* pointer) override { inner_.deallocate(pointer); }
  bool failed() const { return failed_; }

 private:
  void* noted(void* pointer, uint64_t size) {
    failed_ |= pointer == nullptr && size != 0;
    return pointer;
  }
  allocators::IAllocator& inner_;
  bool failed_ = false;
};

bool is_mime(StringView value) {
  value = value.trimmed();
  return value.equals(kTextMime) || value.equals(kTemplateMime);
}

template <class T>
constexpr T clamp(T value, T low, T high) {
  return value < low ? low : value > high ? high : value;
}

// --- numbers and lengths -----------------------------------------------------------------------------------------------------------------

constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }

// A decimal number at the start of `text`: [+-]digits[.digits], as mantissa / 10^scale. The whole part saturates at 10^7 and at most four
// fractional digits count, so that mantissa * 144000 (the largest unit factor) stays far inside 64 bits. `*rest` is what follows it.
bool parse_decimal(StringView text, int64_t* mantissa, int64_t* scale, StringView* rest) {
  uint64_t at = 0;
  bool negative = false;
  if (at < text.size() && (text[at] == '-' || text[at] == '+')) negative = text[at++] == '-';
  int64_t value = 0, divisor = 1;
  bool any = false;
  for (; at < text.size() && is_digit(text[at]); ++at) {
    value = value < 10000000 ? value * 10 + (text[at] - '0') : value;
    any = true;
  }
  value = value > 10000000 ? 10000000 : value;
  if (at < text.size() && text[at] == '.') {
    for (++at; at < text.size() && is_digit(text[at]); ++at) {
      if (divisor < 10000) {
        value = value * 10 + (text[at] - '0');
        divisor *= 10;
      }
      any = true;
    }
  }
  if (!any) [[unlikely]] return false;
  *mantissa = negative ? -value : value;
  *scale = divisor;
  *rest = text.substr(at);
  return true;
}

// mantissa * numerator / (denominator * scale), rounded half away from zero.
constexpr int64_t scaled(int64_t mantissa, int64_t numerator, int64_t denominator) {
  const int64_t product = mantissa * numerator;
  const int64_t half = denominator / 2;
  return product < 0 ? -((-product + half) / denominator) : (product + half) / denominator;
}

// A length in any unit ODF allows (in, cm, mm, pt, pc, px) as twips. A bare "0" is taken too.
bool parse_length(StringView text, int64_t* twips) {
  int64_t mantissa = 0, scale = 1;
  StringView unit;
  if (!parse_decimal(text.trimmed(), &mantissa, &scale, &unit)) [[unlikely]] return false;
  unit = unit.trimmed();
  struct Unit {
    StringView name;
    int64_t numerator, denominator;
  };
  // twips per unit: 1440 per inch, 1440 / 2.54 per cm, 20 per point, 240 per pica, 15 per CSS pixel (1/96 in).
  constexpr Unit kUnits[] = {{"in", 1440, 1}, {"cm", 144000, 254}, {"mm", 14400, 254}, {"pt", 20, 1}, {"pc", 240, 1}, {"px", 15, 1}, {"inch", 1440, 1}};
  for (const Unit& known : kUnits) {
    if (unit.equals_ignore_case(known.name)) {
      *twips = scaled(mantissa, known.numerator, known.denominator * scale);
      return true;
    }
  }
  if (unit.empty() && mantissa == 0) {
    *twips = 0;
    return true;
  }
  return false;
}

// "150%" as 150.
bool parse_percent(StringView text, int64_t* percent) {
  int64_t mantissa = 0, scale = 1;
  StringView rest;
  if (!parse_decimal(text.trimmed(), &mantissa, &scale, &rest) || !rest.trimmed().equals("%")) return false;
  *percent = scaled(mantissa, 1, scale);
  return true;
}

// --- styles ------------------------------------------------------------------------------------------------------------------------------

namespace has {
inline constexpr uint32_t kFamily = 1 << 0, kSize = 1 << 1, kSizePercent = 1 << 2, kBold = 1 << 3, kItalic = 1 << 4, kUnderline = 1 << 5,
                          kStrike = 1 << 6, kColor = 1 << 7, kHidden = 1 << 8, kAlign = 1 << 9, kLeft = 1 << 10, kFirst = 1 << 11, kLine = 1 << 12,
                          kSpaceAfter = 1 << 13, kBreakBefore = 1 << 14, kBreakAfter = 1 << 15;
inline constexpr uint32_t kAnySize = kSize | kSizePercent;
}  // namespace has

enum class LineKind : uint8_t { Percent, Fixed, AtLeast, Leading };

// What one style (or default style) says itself, before inheritance.
struct Props {
  uint32_t has = 0;
  uint32_t color = 0xFF000000;
  int32_t left = 0, first = 0, space_after = 0, line = 100;
  uint32_t size = 0;            // half points, or percent with has::kSizePercent
  FontFamily family = FontFamily::Sans;
  Alignment align = Alignment::Left;
  LineKind line_kind = LineKind::Percent;
  bool bold = false, italic = false, underline = false, strike = false, hidden = false, break_before = false, break_after = false;
};

enum class Family : uint8_t { Paragraph, Text, List };
// Where a style was defined: what a name in the body means is looked up in this order (and a parent among the common styles first).
enum class Origin : uint8_t { ContentAutomatic, Common, StylesAutomatic };

constexpr uint32_t kListLevels = 10;
constexpr uint32_t kMaxFonts = 1024;   // font faces declared; the rest are not seen (their fonts are judged by name)

// A level of a list style: its label, and where a paragraph's own indent puts the label. ODF 1.2's label-alignment mode places the label at
// the paragraph's margin plus its first-line indent; the older label-width-and-position mode (the default) at the margin plus space-before.
struct ListLevel {
  int32_t space_before = 0;   // twips
  int32_t indent = 0;         // label-alignment: the level's fo:text-indent
  ListKind kind = ListKind::Bullet;
  bool aligned = false;
};

struct Style {
  explicit Style(allocators::IAllocator& allocator) : name(allocator), parent_name(allocator), list_style(allocator) {}
  Style(Style&&) = default;
  Style& operator=(Style&&) = default;
  String name, parent_name, list_style;
  Props props;
  ListLevel levels[kListLevels];   // a list style's
  int32_t parent = -1;          // index, once linked
  Family family = Family::Paragraph;
  Origin origin = Origin::Common;
  bool has_list_style = false;  // style:list-style-name was given (an empty one says "no list")
};

struct FontFace {
  explicit FontFace(allocators::IAllocator& allocator) : name(allocator) {}
  FontFace(FontFace&&) = default;
  FontFace& operator=(FontFace&&) = default;
  String name;
  FontFamily family = FontFamily::Sans;
};

constexpr uint64_t hash_of(StringView text, Family family) {
  uint64_t hash = 0xCBF29CE484222325ull ^ static_cast<uint8_t>(family);
  for (const char c : text) hash = (hash ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
  return hash;
}

// The first family name of a CSS-like list ("'Times New Roman', serif"), without quotes.
StringView first_font_name(StringView list) {
  StringView name = list;
  const uint64_t comma = list.find(',');
  if (comma != StringView::npos) name = list.first(comma);
  name = name.trimmed();
  if (name.size() >= 2 && (name[0] == '\'' || name[0] == '"') && name.back() == name[0]) name = name.substr(1, name.size() - 2);
  return name.trimmed();
}

// The model's family for a font, helped by what the declaration says of its kind.
FontFamily family_of_face(StringView name, StringView generic, StringView pitch) {
  if (pitch.equals("fixed") || generic.equals("modern")) return FontFamily::Mono;
  const FontFamily family = family_for_font_name(name);
  if (family == FontFamily::Sans && generic.equals("roman")) return FontFamily::Serif;
  return family;
}

// The style sheet of a document: font faces, default styles, common and automatic paragraph and text styles, and list styles.
class StyleSheet {
 public:
  explicit StyleSheet(allocators::IAllocator& allocator) : allocator_(allocator), styles_(allocator), slots_(allocator), fonts_(allocator), name_(allocator) {}

  // Reads the styles of one part (styles.xml, content.xml or a flat document); the body is passed over.
  void read_part(StringView document, Origin automatic_origin);
  // Builds the index and links parents. Call once, after the last part.
  void finish();

  int32_t find(StringView name, Family family, bool parent) const;
  const Style& style(int32_t index) const { return styles_[static_cast<uint64_t>(index)]; }
  const Props& default_paragraph() const { return default_paragraph_; }
  const Props& default_text() const { return default_text_; }
  FontFamily font(StringView name) const;
  // The name decoded into a buffer of the sheet's (valid until the next call).
  StringView decoded(StringView raw);

 private:
  void read_style(xml::Reader& reader, Origin origin);
  void read_list_style(xml::Reader& reader, Origin origin);
  void read_properties(xml::Reader& reader, Props* props);
  void read_paragraph_properties(xml::Reader& reader, Props* props);
  void read_text_properties(xml::Reader& reader, Props* props);
  void read_font_face(xml::Reader& reader);
  bool attribute(xml::Reader& reader, StringView local, String* out);

  allocators::IAllocator& allocator_;
  List<Style> styles_;
  List<uint32_t> slots_;   // open addressing: index + 1 of a style, 0 for none
  List<FontFace> fonts_;
  String name_;
  Props default_paragraph_, default_text_;
};

bool StyleSheet::attribute(xml::Reader& reader, StringView local, String* out) {
  out->clear();
  StringView raw;
  if (!reader.attribute_local(local, &raw)) return false;
  return xml::append_decoded(out, raw);
}

StringView StyleSheet::decoded(StringView raw) {
  name_.clear();
  if (!xml::append_decoded(&name_, raw)) [[unlikely]] return StringView();
  return name_.view();
}

FontFamily StyleSheet::font(StringView name) const {
  for (const FontFace& face : fonts_.view())
    if (face.name.view().equals(name)) return face.family;
  return family_for_font_name(name);
}

void StyleSheet::read_font_face(xml::Reader& reader) {
  if (fonts_.count() >= kMaxFonts) return;
  FontFace face(allocator_);
  String family(allocator_), generic(allocator_), pitch(allocator_);
  if (!attribute(reader, "name", &face.name)) return;
  (void)attribute(reader, "font-family", &family);
  (void)attribute(reader, "font-family-generic", &generic);
  (void)attribute(reader, "font-pitch", &pitch);
  const StringView name = family.empty() ? face.name.view() : first_font_name(family.view());
  face.family = family_of_face(name, generic.view(), pitch.view());
  (void)fonts_.push_back(static_cast<FontFace&&>(face));   // (a refusal is noted by the allocator)
}

void StyleSheet::read_paragraph_properties(xml::Reader& reader, Props* props) {
  uint64_t cursor = 0;
  StringView qualified, value;
  bool specific_left = false, specific_bottom = false;
  while (reader.next_attribute(&cursor, &qualified, &value)) {
    const StringView name = xml::local_name(qualified);
    int64_t number = 0;
    if (name.equals("text-align")) {
      props->has |= has::kAlign;
      props->align = value.equals("center") ? Alignment::Center
                     : value.equals("end") || value.equals("right") ? Alignment::Right
                     : value.equals("justify") ? Alignment::Justify
                     : Alignment::Left;
    } else if (name.equals("margin-left") && parse_length(value, &number)) {
      props->has |= has::kLeft;
      props->left = static_cast<int32_t>(clamp<int64_t>(number, -100000, 100000));
      specific_left = true;
    } else if (name.equals("margin") && !specific_left && parse_length(value, &number)) {
      // (fo:margin sets all four; a specific one wins whichever comes first)
      props->has |= has::kLeft;
      props->left = static_cast<int32_t>(clamp<int64_t>(number, -100000, 100000));
      if (!specific_bottom) {
        props->has |= has::kSpaceAfter;
        props->space_after = static_cast<int32_t>(clamp<int64_t>(number, -100000, 100000));
      }
    } else if (name.equals("text-indent") && parse_length(value, &number)) {
      props->has |= has::kFirst;
      props->first = static_cast<int32_t>(clamp<int64_t>(number, -100000, 100000));
    } else if (name.equals("margin-bottom") && parse_length(value, &number)) {
      props->has |= has::kSpaceAfter;
      props->space_after = static_cast<int32_t>(clamp<int64_t>(number, -100000, 100000));
      specific_bottom = true;
    } else if (name.equals("line-height")) {
      if (value.trimmed().equals("normal")) {
        props->has |= has::kLine;
        props->line_kind = LineKind::Percent;
        props->line = 100;
      } else if (parse_percent(value, &number)) {
        props->has |= has::kLine;
        props->line_kind = LineKind::Percent;
        props->line = static_cast<int32_t>(clamp<int64_t>(number, 0, 100000));
      } else if (parse_length(value, &number)) {
        props->has |= has::kLine;
        props->line_kind = LineKind::Fixed;
        props->line = static_cast<int32_t>(clamp<int64_t>(number, 0, 100000));
      }
    } else if (name.equals("line-height-at-least") && parse_length(value, &number)) {
      props->has |= has::kLine;
      props->line_kind = LineKind::AtLeast;
      props->line = static_cast<int32_t>(clamp<int64_t>(number, 0, 100000));
    } else if (name.equals("line-spacing") && parse_length(value, &number)) {
      props->has |= has::kLine;
      props->line_kind = LineKind::Leading;
      props->line = static_cast<int32_t>(clamp<int64_t>(number, -100000, 100000));
    } else if (name.equals("break-before")) {
      props->has |= has::kBreakBefore;
      props->break_before = value.equals("page");
    } else if (name.equals("break-after")) {
      props->has |= has::kBreakAfter;
      props->break_after = value.equals("page");
    }
  }
}

void StyleSheet::read_text_properties(xml::Reader& reader, Props* props) {
  uint64_t cursor = 0;
  StringView qualified, value;
  StringView underline_style, underline_type, strike_style, strike_type, family_list, generic;
  bool has_underline_style = false, has_underline_type = false, has_strike_style = false, has_strike_type = false, has_family = false;
  while (reader.next_attribute(&cursor, &qualified, &value)) {
    const StringView name = xml::local_name(qualified);
    int64_t number = 0;
    if (name.equals("font-name")) {
      const StringView font = decoded(value);
      props->has |= has::kFamily;
      props->family = this->font(font);
    } else if (name.equals("font-family")) {
      family_list = value;
      has_family = true;
    } else if (name.equals("font-family-generic")) {
      generic = value;
    } else if (name.equals("font-size")) {
      if (parse_percent(value, &number)) {
        props->has = (props->has & ~has::kSize) | has::kSizePercent;
        props->size = static_cast<uint32_t>(clamp<int64_t>(number, 1, 10000));
      } else if (parse_length(value, &number)) {
        props->has = (props->has & ~has::kSizePercent) | has::kSize;
        props->size = static_cast<uint32_t>(clamp<int64_t>((number + 5) / 10, TextStyle::kMinSize, TextStyle::kMaxSize));
      }
    } else if (name.equals("font-weight")) {
      int64_t weight = 0;
      StringView rest;
      int64_t scale = 1;
      props->has |= has::kBold;
      props->bold = value.equals("bold") || (parse_decimal(value, &weight, &scale, &rest) && weight / scale >= 600);
    } else if (name.equals("font-style")) {
      props->has |= has::kItalic;
      props->italic = value.equals("italic") || value.equals("oblique");
    } else if (name.equals("text-underline-style")) {
      underline_style = value;
      has_underline_style = true;
    } else if (name.equals("text-underline-type")) {
      underline_type = value;
      has_underline_type = true;
    } else if (name.equals("text-line-through-style")) {
      strike_style = value;
      has_strike_style = true;
    } else if (name.equals("text-line-through-type")) {
      strike_type = value;
      has_strike_type = true;
    } else if (name.equals("color")) {
      uint32_t color = 0;
      if (parse_hex_color(value.trimmed(), &color)) {
        props->has |= has::kColor;
        props->color = color;
      }
    } else if (name.equals("use-window-font-color") && value.equals("true") && (props->has & has::kColor) == 0) {
      props->has |= has::kColor;
      props->color = 0xFF000000;
    } else if (name.equals("display")) {
      props->has |= has::kHidden;
      props->hidden = value.equals("none");
    }
  }
  if (has_family && (props->has & has::kFamily) == 0) {
    props->has |= has::kFamily;
    props->family = family_of_face(first_font_name(family_list), generic, StringView());
  }
  // A line's style says whether there is one; without a style its type does ("single" alone draws a solid line).
  if (has_underline_style || has_underline_type) {
    props->has |= has::kUnderline;
    props->underline = has_underline_style ? !underline_style.equals("none") : !underline_type.equals("none");
    if (has_underline_type && underline_type.equals("none")) props->underline = false;
  }
  if (has_strike_style || has_strike_type) {
    props->has |= has::kStrike;
    props->strike = has_strike_style ? !strike_style.equals("none") : !strike_type.equals("none");
    if (has_strike_type && strike_type.equals("none")) props->strike = false;
  }
}

void StyleSheet::read_properties(xml::Reader& reader, Props* props) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    if (reader.is("paragraph-properties")) read_paragraph_properties(reader, props);
    else if (reader.is("text-properties")) read_text_properties(reader, props);
  }
}

void StyleSheet::read_style(xml::Reader& reader, Origin origin) {
  String family(allocator_);
  (void)attribute(reader, "family", &family);
  const bool paragraph = family.view().equals("paragraph"), text = family.view().equals("text");
  if ((!paragraph && !text) || styles_.count() >= kOdtMaxStyles) {
    reader.skip_element();
    return;
  }
  Style style(allocator_);
  style.family = paragraph ? Family::Paragraph : Family::Text;
  style.origin = origin;
  if (!attribute(reader, "name", &style.name)) {
    reader.skip_element();
    return;
  }
  (void)attribute(reader, "parent-style-name", &style.parent_name);
  style.has_list_style = attribute(reader, "list-style-name", &style.list_style);
  read_properties(reader, &style.props);
  (void)styles_.push_back(static_cast<Style&&>(style));
}

void StyleSheet::read_list_style(xml::Reader& reader, Origin origin) {
  if (styles_.count() >= kOdtMaxStyles) {
    reader.skip_element();
    return;
  }
  Style style(allocator_);
  style.family = Family::List;
  style.origin = origin;
  if (!attribute(reader, "name", &style.name)) {
    reader.skip_element();
    return;
  }
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    const bool bullet = reader.is("list-level-style-bullet") || reader.is("list-level-style-image");
    const bool number = reader.is("list-level-style-number") || reader.is("outline-level-style");
    if (!bullet && !number) continue;
    int64_t level = 0;
    if (!reader.attribute_int("level", &level) || level < 1 || level > static_cast<int64_t>(kListLevels)) continue;
    ListLevel& at = style.levels[level - 1];
    at.kind = bullet ? ListKind::Bullet : ListKind::Number;
    StringView value;
    // (num-format="" numbers the items without showing a number: no label at all)
    if (number && reader.attribute_local("num-format", &value) && value.empty()) at.kind = ListKind::None;
    const uint32_t level_depth = reader.depth();
    while (reader.next_child(level_depth)) {
      if (!reader.is("list-level-properties")) continue;
      int64_t length = 0;
      at.aligned = reader.attribute_local("list-level-position-and-space-mode", &value) && value.equals("label-alignment");
      if (reader.attribute_local("space-before", &value) && parse_length(value, &length)) at.space_before = static_cast<int32_t>(clamp<int64_t>(length, -100000, 100000));
      const uint32_t properties_depth = reader.depth();
      while (reader.next_child(properties_depth)) {
        if (reader.is("list-level-label-alignment") && reader.attribute_local("text-indent", &value) && parse_length(value, &length))
          at.indent = static_cast<int32_t>(clamp<int64_t>(length, -100000, 100000));
      }
    }
  }
  (void)styles_.push_back(static_cast<Style&&>(style));
}

void StyleSheet::read_part(StringView document, Origin automatic_origin) {
  xml::Reader reader(document);
  uint32_t common_depth = 0, automatic_depth = 0;   // of the office:styles / office:automatic-styles being read (0: none)
  for (Event event = reader.next(); event != Event::Eof; event = reader.next()) {
    if (event == Event::End) {
      if (reader.depth() == common_depth) common_depth = 0;
      if (reader.depth() == automatic_depth) automatic_depth = 0;
      continue;
    }
    if (event != Event::Start) continue;
    if (reader.is("body")) {
      reader.skip_element();
    } else if (reader.is("styles") && !reader.self_closing()) {
      common_depth = reader.depth();
    } else if (reader.is("automatic-styles") && !reader.self_closing()) {
      automatic_depth = reader.depth();
    } else if (reader.is("font-face")) {
      read_font_face(reader);
      reader.skip_element();
    } else if (common_depth != 0 || automatic_depth != 0) {
      const Origin origin = common_depth != 0 ? Origin::Common : automatic_origin;
      if (reader.is("default-style")) {
        StringView family;
        if (!reader.attribute_local("family", &family)) {
          reader.skip_element();
        } else if (family.equals("paragraph")) {
          read_properties(reader, &default_paragraph_);
        } else if (family.equals("text")) {
          read_properties(reader, &default_text_);
        } else {
          reader.skip_element();
        }
      } else if (reader.is("style")) {
        read_style(reader, origin);
      } else if (reader.is("list-style") || reader.is("outline-style")) {
        read_list_style(reader, origin);
      } else {
        reader.skip_element();
      }
    }
  }
}

void StyleSheet::finish() {
  uint64_t size = 16;
  while (size < styles_.count() * 2) size <<= 1;
  if (!slots_.resize(size)) [[unlikely]] return;   // (noted: the read ends with OutOfMemory)
  for (uint32_t& slot : slots_.view()) slot = 0;
  for (uint64_t i = 0; i < styles_.count(); ++i) {
    uint64_t at = hash_of(styles_[i].name.view(), styles_[i].family) & (size - 1);
    while (slots_[at] != 0) at = (at + 1) & (size - 1);
    slots_[at] = static_cast<uint32_t>(i + 1);
  }
  for (Style& style : styles_.view()) {
    if (style.family != Family::List && !style.parent_name.empty()) style.parent = find(style.parent_name.view(), style.family, true);
  }
}

int32_t StyleSheet::find(StringView name, Family family, bool parent) const {
  const uint64_t size = slots_.count();
  if (size == 0 || name.empty()) return -1;
  // A body's reference prefers the content's automatic styles; a parent is a common style.
  constexpr uint8_t kBodyRank[] = {0, 1, 2}, kParentRank[] = {1, 0, 2};
  int32_t best = -1;
  uint8_t best_rank = 255;
  for (uint64_t at = hash_of(name, family) & (size - 1); slots_[at] != 0; at = (at + 1) & (size - 1)) {
    const Style& style = styles_[slots_[at] - 1];
    if (style.family != family || !style.name.view().equals(name)) continue;
    const uint8_t rank = (parent ? kParentRank : kBodyRank)[static_cast<uint32_t>(style.origin) % 3];
    if (rank < best_rank) {
      best_rank = rank;
      best = static_cast<int32_t>(slots_[at] - 1);
    }
  }
  return best;
}

// Inheritance: what a chain of styles makes of a paragraph or a span.
struct Resolved {
  TextStyle text;
  ParagraphStyle paragraph;
  LineKind line_kind = LineKind::Percent;
  int32_t line = 100;
  int32_t left = 0, first = 0, space_after = 0;
  uint32_t given = 0;          // has:: bits set by the chain itself (not by the default styles)
  bool hidden = false, break_after = false;
};

void apply_text(const Props& props, Resolved* out) {
  TextStyle& text = out->text;
  if (props.has & has::kFamily) text.family = props.family;
  if (props.has & has::kSize) text.size = static_cast<uint16_t>(props.size);
  if (props.has & has::kSizePercent) {
    const uint64_t size = (uint64_t{text.size} * props.size + 50) / 100;
    text.size = static_cast<uint16_t>(clamp<uint64_t>(size, TextStyle::kMinSize, TextStyle::kMaxSize));
  }
  const auto set = [&](uint32_t bit, bool on, uint8_t flag) {
    if (props.has & bit) text.flags = static_cast<uint8_t>(on ? text.flags | flag : text.flags & ~flag);
  };
  set(has::kBold, props.bold, TextStyle::kBold);
  set(has::kItalic, props.italic, TextStyle::kItalic);
  set(has::kUnderline, props.underline, TextStyle::kUnderline);
  set(has::kStrike, props.strike, TextStyle::kStrike);
  if (props.has & has::kColor) text.color = props.color;
  if (props.has & has::kHidden) out->hidden = props.hidden;
}

void apply_paragraph(const Props& props, Resolved* out) {
  if (props.has & has::kAlign) out->paragraph.alignment = props.align;
  if (props.has & has::kLeft) out->left = props.left;
  if (props.has & has::kFirst) out->first = props.first;
  if (props.has & has::kSpaceAfter) out->space_after = props.space_after;
  if (props.has & has::kLine) {
    out->line_kind = props.line_kind;
    out->line = props.line;
  }
  if (props.has & has::kBreakBefore) out->paragraph.page_break_before = props.break_before;
  if (props.has & has::kBreakAfter) out->break_after = props.break_after;
}

// Applies the style and its ancestors (the farthest first). `*list_style` (if given) gets the nearest style:list-style-name of the chain.
void apply_chain(const StyleSheet& sheet, int32_t index, bool paragraph, Resolved* out, const Style** list_style) {
  int32_t chain[kOdtMaxStyleDepth];
  uint32_t count = 0;
  for (int32_t at = index; at >= 0 && count < kOdtMaxStyleDepth; at = sheet.style(at).parent) {
    bool seen = false;   // (a loop of parents ends where it closes)
    for (uint32_t i = 0; i < count; ++i) seen |= chain[i] == at;
    if (seen) break;
    chain[count++] = at;
  }
  if (list_style) {
    for (uint32_t i = 0; i < count && !*list_style; ++i)
      if (sheet.style(chain[i]).has_list_style) *list_style = &sheet.style(chain[i]);
  }
  for (uint32_t i = count; i-- > 0;) {
    const Props& props = sheet.style(chain[i]).props;
    out->given |= props.has;
    apply_text(props, out);
    if (paragraph) apply_paragraph(props, out);
  }
}

// The paragraph style the model gets from what the chain gave.
ParagraphStyle finish_paragraph(const Resolved& resolved) {
  ParagraphStyle style = resolved.paragraph;
  style.left_indent = static_cast<uint16_t>(clamp<int32_t>(resolved.left, 0, ParagraphStyle::kMaxIndent));
  style.first_indent = static_cast<int16_t>(clamp<int32_t>(resolved.first, -ParagraphStyle::kMaxIndent, ParagraphStyle::kMaxIndent));
  style.space_after = static_cast<uint16_t>(clamp<int32_t>(resolved.space_after, 0, ParagraphStyle::kMaxSpace));
  // A line height given as a length is taken against the font's own line, about 1.17 times its size.
  const int64_t line_twips = int64_t{resolved.text.size} * 10 * 117 / 100;
  int64_t percent = resolved.line;
  switch (resolved.line_kind) {
    case LineKind::Percent: break;
    case LineKind::Fixed: percent = resolved.line * 100 / line_twips; break;
    case LineKind::AtLeast: percent = resolved.line * 100 / line_twips < 100 ? 100 : resolved.line * 100 / line_twips; break;
    case LineKind::Leading: percent = 100 + resolved.line * 100 / line_twips; break;
  }
  style.line_spacing = static_cast<uint16_t>(clamp<int64_t>(percent, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing));
  return style;
}

// --- reading the body ----------------------------------------------------------------------------------------------------------------------

enum class FrameKind : uint8_t { Container, Paragraph, Span, List, Item, Header };

struct Frame {
  TextStyle text;                // what text inside it looks like
  ParagraphStyle paragraph;      // Paragraph: its style
  uint32_t depth = 0;            // the reader's depth at its Start
  int32_t list_style = -1;       // List: its list style (its own or its parent list's); Item: the item's
  uint16_t list_depth = 0;       // List, Item, Header: how deep in lists (1: a list at the top)
  FrameKind kind = FrameKind::Container;
  bool text_ok = false;          // character data inside is the paragraph's text
  bool hidden = false;
  bool labelled = false;         // Item: its first paragraph took the label
  bool opened = false;           // Paragraph: it stands in the document (what comes now goes into it)
  bool emitted = false;          // Paragraph: a part of it was put into the document
  bool interrupted = false;      // Paragraph: a paragraph inside it (a text box's) came in between
  bool break_after = false;      // Paragraph: fo:break-after="page"
};

class BodyReader {
 public:
  BodyReader(NotingAllocator& scratch, const StyleSheet& sheet, Document& out)
      : scratch_(scratch), sheet_(sheet), out_(out), frames_(scratch), pending_(scratch), text_(scratch), name_(scratch) {}

  // Reads the office:text of the document. InvalidData if it has none.
  Status run(StringView document);

 private:
  bool ok() const { return status_ == Status::Ok && !scratch_.failed(); }
  void fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
  }
  void read_text(xml::Reader& reader, uint32_t body_depth);
  void start(xml::Reader& reader);
  void end();
  void start_paragraph(xml::Reader& reader, bool heading);
  void end_paragraph();
  void characters(StringView text);
  void emit(StringView bytes);
  void ensure_open();
  void flush();
  Frame* top() { return frames_.count() ? &frames_[frames_.count() - 1] : nullptr; }
  Frame* current_paragraph() { return paragraph_ >= 0 ? &frames_[static_cast<uint64_t>(paragraph_)] : nullptr; }
  void push(const Frame& frame) {
    if (!frames_.push_back(frame)) [[unlikely]] return;   // (noted)
    if (frame.kind == FrameKind::Paragraph) paragraph_ = static_cast<int32_t>(frames_.count() - 1);
  }
  int32_t find_style(StringView raw, Family family) {
    name_.clear();
    if (!xml::append_decoded(&name_, raw)) [[unlikely]] return -1;
    return sheet_.find(name_.view(), family, false);
  }
  Resolved base() const {
    Resolved resolved;
    apply_text(sheet_.default_text(), &resolved);
    apply_text(sheet_.default_paragraph(), &resolved);
    apply_paragraph(sheet_.default_paragraph(), &resolved);
    resolved.given = 0;
    return resolved;
  }

  NotingAllocator& scratch_;
  const StyleSheet& sheet_;
  Document& out_;
  List<Frame> frames_;
  String pending_;               // text not yet in the document, in pending_style_
  TextStyle pending_style_;
  String text_, name_;
  int32_t paragraph_ = -1;       // the innermost paragraph frame
  Status status_ = Status::Ok;
  bool ignore_space_ = true;     // a white-space character here is collapsed away (ODF 1.3 part 3, 6.1.2)
  bool started_ = false;         // the document has its first paragraph
  bool break_pending_ = false;   // the paragraph before asked for a page break after it
  bool found_text_ = false;
};

// Elements passed over with all they hold: notes, annotations, tracked deletions, pictures, the templates of indexes, forms and scripts.
bool passed_over(StringView local) {
  constexpr StringView kNames[] = {"note", "annotation", "annotation-end", "tracked-changes", "image", "title", "desc", "object", "object-ole",
                                   "ruby-text", "forms", "scripts", "event-listeners", "sequence-decls", "variable-decls", "user-field-decls",
                                   "dde-connection-decls", "soft-page-break", "binary-data", "deletion", "index-title-template", "applet", "plugin",
                                   "floating-frame", "chart", "contour-polygon", "contour-path", "image-map"};
  for (const StringView& name : kNames)
    if (local.equals(name)) return true;
  return local.ends_with("-source");   // text:table-of-content-source and its kind: the templates, not the text
}

// Elements that hold paragraphs or shapes rather than text: character data directly inside them is not a paragraph's.
bool is_container(StringView local) {
  constexpr StringView kNames[] = {"frame", "text-box", "g", "custom-shape", "rect", "ellipse", "circle", "line", "polyline", "polygon", "path", "connector",
                                   "caption", "measure", "regular-polygon", "control", "table", "table-row", "table-cell", "covered-table-cell",
                                   "table-header-rows", "table-rows", "table-row-group", "table-column", "table-columns", "table-header-columns",
                                   "table-column-group", "list", "list-item", "list-header", "section", "index-body", "table-of-content",
                                   "alphabetical-index", "illustration-index", "table-index", "object-index", "user-index", "bibliography",
                                   "numbered-paragraph", "enhanced-geometry", "index-title", "a3d", "scene"};
  for (const StringView& name : kNames)
    if (local.equals(name)) return true;
  return false;
}

void BodyReader::flush() {
  if (pending_.empty() || status_ != Status::Ok) return;
  const Status status = out_.append_text(pending_.view(), pending_style_);
  pending_.clear();
  if (status != Status::Ok) [[unlikely]] fail(status);
}

void BodyReader::ensure_open() {
  Frame* paragraph = current_paragraph();
  if (!paragraph || paragraph->opened || status_ != Status::Ok) return;
  ParagraphStyle style = paragraph->paragraph;
  style.page_break_before |= break_pending_;
  break_pending_ = false;
  const Status status = started_ ? out_.append_paragraph(paragraph->text, style) : out_.reset(paragraph->text, style);
  if (status != Status::Ok) [[unlikely]] {
    fail(status);
    return;
  }
  started_ = true;
  paragraph->opened = paragraph->emitted = true;
  // What follows a text box inside this paragraph continues it as a paragraph of its own: no second break, no second label.
  paragraph->paragraph.page_break_before = false;
  if (paragraph->paragraph.list != ListKind::None) {
    paragraph->paragraph.list = ListKind::None;
    paragraph->paragraph.left_indent = static_cast<uint16_t>(clamp<uint32_t>(paragraph->paragraph.left_indent + kListHang, 0, ParagraphStyle::kMaxIndent));
  }
}

void BodyReader::emit(StringView bytes) {
  const Frame* at = top();
  if (!at) return;
  const TextStyle style = at->text;
  ensure_open();
  if (!ok()) return;
  if (!pending_.empty() && !(style == pending_style_)) flush();
  pending_style_ = style;
  if (!pending_.append(bytes)) [[unlikely]] return;   // (noted)
  if (pending_.size() >= (64u << 10)) flush();
}

void BodyReader::characters(StringView text) {
  // Tab, line feed and carriage return count as spaces, and a space at the start of the paragraph or after another is collapsed away.
  uint64_t from = 0;
  for (uint64_t at = 0; at < text.size(); ++at) {
    const char c = text[at];
    const bool blank = c == ' ' || c == '\t' || c == '\n' || c == '\r';
    if (!blank) {
      ignore_space_ = false;
      continue;
    }
    if (at > from) emit(text.substr(from, at - from));
    from = at + 1;
    if (!ignore_space_) emit(" ");
    ignore_space_ = true;
  }
  if (text.size() > from) emit(text.substr(from));
}

void BodyReader::start_paragraph(xml::Reader& reader, bool heading) {
  Frame* parent = top();
  const bool listed = parent && (parent->kind == FrameKind::Item || parent->kind == FrameKind::Header);
  // A paragraph inside a paragraph (a text box's): what came before is a paragraph of its own.
  if (Frame* outer = current_paragraph()) {
    flush();
    outer->opened = false;
    outer->interrupted = true;
  }
  Resolved resolved = base();
  const Style* list_style = nullptr;
  StringView raw;
  if (reader.attribute_local("style-name", &raw)) {
    const int32_t index = find_style(raw, Family::Paragraph);
    if (index >= 0) apply_chain(sheet_, index, true, &resolved, &list_style);
  }
  if (heading && (resolved.given & has::kAnySize) == 0) {
    int64_t level = 1;
    if (!reader.attribute_int("outline-level", &level)) level = 1;
    resolved.text.size = heading_size(static_cast<uint32_t>(clamp<int64_t>(level, 1, 10)));
    resolved.text.flags |= TextStyle::kBold;
  }
  ParagraphStyle style = finish_paragraph(resolved);
  if (listed) {
    const uint32_t level = clamp<uint32_t>(parent->list_depth, 1, 13) - 1;
    // The paragraph's own list style, else the list's; with neither, a bullet (a heading: none).
    int32_t list = -1;
    if (list_style) list = list_style->list_style.empty() ? -2 : sheet_.find(list_style->list_style.view(), Family::List, false);
    if (list == -1) list = parent->list_style;
    const ListLevel none;
    const ListLevel& at = list >= 0 ? sheet_.style(list).levels[level < kListLevels ? level : kListLevels - 1] : none;
    ListKind kind = ListKind::None;
    if (parent->kind == FrameKind::Item && !parent->labelled) {
      kind = list >= 0 ? at.kind : list == -2 || heading ? ListKind::None : ListKind::Bullet;
      parent->labelled = true;
    }
    style.list = kind;
    style.first_indent = 0;
    if (kind != ListKind::None && (resolved.given & has::kLeft)) {
      // An indent of its own: the label stands where its level's mode puts it.
      const int32_t label = at.aligned ? resolved.left + ((resolved.given & has::kFirst) ? resolved.first : at.indent) : resolved.left + at.space_before;
      style.left_indent = static_cast<uint16_t>(clamp<int32_t>(label, 0, ParagraphStyle::kMaxIndent));
    } else {
      const uint32_t left = level * ParagraphStyle::kIndentStep + (kind == ListKind::None ? kListHang : 0);
      style.left_indent = static_cast<uint16_t>(clamp<uint32_t>(left, 0, ParagraphStyle::kMaxIndent));
    }
  }
  Frame frame;
  frame.kind = FrameKind::Paragraph;
  frame.depth = reader.depth();
  frame.text = resolved.text;
  frame.paragraph = style;
  frame.text_ok = true;
  frame.hidden = resolved.hidden;
  frame.break_after = resolved.break_after;
  push(frame);
  ignore_space_ = true;
}

void BodyReader::end_paragraph() {
  flush();
  Frame* paragraph = current_paragraph();
  if (!paragraph) return;
  if (!paragraph->opened && !(paragraph->interrupted && paragraph->emitted)) ensure_open();
  break_pending_ |= paragraph->break_after;
  (void)frames_.remove_at(frames_.count() - 1);
  paragraph_ = -1;
  for (uint64_t i = frames_.count(); i-- > 0;) {
    if (frames_[i].kind == FrameKind::Paragraph) {
      paragraph_ = static_cast<int32_t>(i);
      frames_[i].opened = false;
      frames_[i].interrupted = true;
      break;
    }
  }
  ignore_space_ = true;
}

void BodyReader::start(xml::Reader& reader) {
  const StringView local = reader.local();
  Frame* parent = top();
  if (passed_over(local)) {
    reader.skip_element();
    return;
  }
  if (local.equals("p") || local.equals("h")) {
    start_paragraph(reader, local.equals("h"));
    return;
  }
  Frame frame;
  frame.depth = reader.depth();
  if (parent) {
    frame.text = parent->text;
    frame.hidden = parent->hidden;
  }
  if (parent && parent->text_ok && !is_container(local)) {
    if (local.equals("s")) {
      int64_t count = 1;
      if (!reader.attribute_int("c", &count)) count = 1;
      count = clamp<int64_t>(count, 1, 1 << 16);
      if (!parent->hidden) {
        constexpr char kSpaces[] = "                                ";
        for (int64_t left = count; left > 0 && ok(); left -= 32) emit(StringView(kSpaces, left < 32 ? static_cast<uint64_t>(left) : 32));
        ignore_space_ = false;
      }
      reader.skip_element();
      return;
    }
    if (local.equals("tab") || local.equals("line-break")) {
      if (!parent->hidden) {
        emit(local.equals("tab") ? StringView("\t") : StringView(kLineBreak));
        ignore_space_ = false;
      }
      reader.skip_element();
      return;
    }
    // A span, a link, a field, a bookmark, a change mark...: its text belongs to the paragraph.
    frame.kind = FrameKind::Span;
    frame.text_ok = true;
    StringView raw;
    if ((local.equals("span") || local.equals("a")) && reader.attribute_local("style-name", &raw)) {
      const int32_t index = find_style(raw, Family::Text);
      if (index >= 0) {
        Resolved resolved;
        resolved.text = frame.text;
        resolved.hidden = frame.hidden;
        apply_chain(sheet_, index, false, &resolved, nullptr);
        frame.text = resolved.text;
        frame.hidden = resolved.hidden;
      }
    }
    push(frame);
    return;
  }
  // Lists. A list directly inside an item nests one level deeper and takes its parent's style unless it names its own.
  const bool in_item = parent && (parent->kind == FrameKind::Item || parent->kind == FrameKind::Header);
  StringView raw;
  if (local.equals("list")) {
    frame.kind = FrameKind::List;
    const Frame* outer = nullptr;
    if (in_item && frames_.count() >= 2) outer = &frames_[frames_.count() - 2];
    frame.list_depth = static_cast<uint16_t>(outer && outer->kind == FrameKind::List ? clamp<uint32_t>(outer->list_depth + 1u, 1, 1000) : 1);
    frame.list_style = outer && outer->kind == FrameKind::List ? outer->list_style : -1;
    if (reader.attribute_local("style-name", &raw)) {
      const int32_t own = find_style(raw, Family::List);
      if (own >= 0) frame.list_style = own;
    }
  } else if ((local.equals("list-item") || local.equals("list-header")) && parent && parent->kind == FrameKind::List) {
    frame.kind = local.equals("list-item") ? FrameKind::Item : FrameKind::Header;
    frame.list_depth = parent->list_depth;
    frame.list_style = parent->list_style;
    if (reader.attribute_local("style-override", &raw)) {
      const int32_t own = find_style(raw, Family::List);
      if (own >= 0) frame.list_style = own;
    }
  } else if (local.equals("numbered-paragraph")) {
    // ODF 1.2's paragraph with a number of its own: an item at text:level of its list style.
    frame.kind = FrameKind::Item;
    int64_t level = 1;
    if (!reader.attribute_int("level", &level)) level = 1;
    frame.list_depth = static_cast<uint16_t>(clamp<int64_t>(level, 1, 1000));
    if (reader.attribute_local("style-name", &raw)) frame.list_style = find_style(raw, Family::List);
  }
  push(frame);
}

void BodyReader::end() {
  const Frame* frame = top();
  if (frame->kind == FrameKind::Paragraph) {
    end_paragraph();
    return;
  }
  (void)frames_.remove_at(frames_.count() - 1);
}

void BodyReader::read_text(xml::Reader& reader, uint32_t body_depth) {
  for (Event event = reader.next(); event != Event::Eof && ok(); event = reader.next()) {
    if (event == Event::End) {
      if (reader.depth() <= body_depth) break;
      const Frame* frame = top();
      if (frame && frame->depth == reader.depth()) end();
    } else if (event == Event::Start) {
      start(reader);
    } else if (event == Event::Text) {
      const Frame* frame = top();
      if (!frame || !frame->text_ok || frame->hidden || paragraph_ < 0) continue;
      text_.clear();
      if (!reader.append_text(&text_)) [[unlikely]] return;   // (noted)
      characters(text_.view());
    }
  }
  // A document cut short: what was read of the paragraph it ends in stays.
  flush();
}

Status BodyReader::run(StringView document) {
  xml::Reader reader(document);
  for (Event event = reader.next(); event != Event::Eof && ok(); event = reader.next()) {
    if (event != Event::Start) continue;
    if (reader.is("body")) {
      const uint32_t depth = reader.depth();
      while (reader.next_child(depth)) {
        if (reader.is("text") && !reader.self_closing()) {
          found_text_ = true;
          read_text(reader, reader.depth());
          break;
        }
        if (reader.is("text")) found_text_ = true;
      }
      break;
    }
    if (!reader.is("document") && !reader.is("document-content")) reader.skip_element();
  }
  if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;
  if (status_ != Status::Ok) [[unlikely]] return status_;
  return found_text_ ? Status::Ok : Status::InvalidData;
}

// --- the package ---------------------------------------------------------------------------------------------------------------------------

uint32_t le16_at(ConstByteView data, uint64_t at) {
  ByteReader reader(data);
  if (!reader.seek(at)) return 0;
  const uint32_t value = reader.le16();
  return reader.ok() ? value : 0;
}
uint32_t le32_at(ConstByteView data, uint64_t at) {
  ByteReader reader(data);
  if (!reader.seek(at)) return 0;
  const uint32_t value = reader.le32();
  return reader.ok() ? value : 0;
}

constexpr uint32_t kLocalSignature = 0x04034B50, kCentralSignature = 0x02014B50, kEndSignature = 0x06054B50;

// The data of a stored member whose local header is at `offset` (empty if it is not there or not stored).
ConstByteView stored_member(ConstByteView data, uint64_t offset, uint64_t size) {
  if (le32_at(data, offset) != kLocalSignature || le16_at(data, offset + 8) != 0) return ConstByteView();
  const uint64_t start = offset + 30 + le16_at(data, offset + 26) + le16_at(data, offset + 28);
  ConstByteView member;
  if (!data.try_subview(start, size, &member)) return ConstByteView();
  return member;
}

// What the archive's directory says without unpacking anything: 1 if its stored "mimetype" names a text document or template, 0 if it
// names something else, -1 if there is none (or it is compressed), with `*content` set if a content.xml is there.
int32_t package_kind(ConstByteView data, bool* content) {
  *content = false;
  // The first member, which a package has as its mimetype (even where the directory at the end is missing).
  if (le32_at(data, 0) == kLocalSignature && le16_at(data, 26) == 8) {
    ConstByteView name;
    if (data.try_subview(30, 8, &name) && StringView(name).equals("mimetype")) {
      const ConstByteView value = stored_member(data, 0, le32_at(data, 18));
      if (!value.empty()) return is_mime(StringView(value)) ? 1 : 0;
    }
  }
  // The end record is in the last 64 KiB + 22 bytes.
  if (data.size() < 22) return -1;
  uint64_t end = data.size() - 22;
  const uint64_t lowest = data.size() > 0xFFFF + 22 ? data.size() - 0xFFFF - 22 : 0;
  for (;; --end) {
    if (le32_at(data, end) == kEndSignature) break;
    if (end == lowest) return -1;
  }
  const uint64_t count = le16_at(data, end + 10);
  uint64_t at = le32_at(data, end + 16);
  int32_t kind = -1;
  for (uint64_t i = 0; i < count; ++i) {
    if (le32_at(data, at) != kCentralSignature) break;
    const uint64_t name_size = le16_at(data, at + 28), extra = le16_at(data, at + 30), comment = le16_at(data, at + 32);
    ConstByteView name;
    if (!data.try_subview(at + 46, name_size, &name)) break;
    const StringView member(name);
    if (member.equals("content.xml")) *content = true;
    if (member.equals("mimetype") && le16_at(data, at + 10) == 0) {
      const ConstByteView value = stored_member(data, le32_at(data, at + 42), le32_at(data, at + 20));
      kind = is_mime(StringView(value)) ? 1 : 0;
    }
    at += 46 + name_size + extra + comment;
  }
  return kind;
}

Status read_body_into(NotingAllocator& scratch, StyleSheet& sheet, StringView document, Document* out) {
  sheet.finish();
  if (scratch.failed()) [[unlikely]] return Status::OutOfMemory;
  BodyReader body(scratch, sheet, *out);
  return body.run(document);
}

Status read_package(NotingAllocator& scratch, ConstByteView data, Document* out) {
  media::MemoryZipSource source(data);
  media::ZipReader zip(scratch, source);
  if (!zip.open()) return scratch.failed() ? Status::OutOfMemory : Status::InvalidData;
  if (const media::ZipEntry* mimetype = zip.find("mimetype")) {
    ByteBuffer value(scratch);
    if (!zip.extract(*mimetype, 256, &value) || !is_mime(StringView(value.view()))) return scratch.failed() ? Status::OutOfMemory : Status::InvalidData;
  }
  const media::ZipEntry* content_entry = zip.find("content.xml");
  if (!content_entry) return Status::InvalidData;
  if (content_entry->size > kOdtMaxPartBytes) return Status::TooLarge;
  StyleSheet sheet(scratch);
  ByteBuffer styles(scratch), content(scratch);
  if (const media::ZipEntry* styles_entry = zip.find("styles.xml")) {
    if (styles_entry->size > kOdtMaxPartBytes) return Status::TooLarge;
    // (a damaged styles.xml leaves the text in the default look)
    if (zip.extract(*styles_entry, kOdtMaxPartBytes, &styles)) sheet.read_part(StringView(styles.view()), Origin::StylesAutomatic);
    if (scratch.failed()) [[unlikely]] return Status::OutOfMemory;
  }
  if (!zip.extract(*content_entry, kOdtMaxPartBytes, &content)) return scratch.failed() ? Status::OutOfMemory : Status::InvalidData;
  sheet.read_part(StringView(content.view()), Origin::ContentAutomatic);
  return read_body_into(scratch, sheet, StringView(content.view()), out);
}

// --- writing -------------------------------------------------------------------------------------------------------------------------------

class Part {
 public:
  explicit Part(String& text) : text_(text) {}
  Part& raw(StringView text) {
    ok_ = ok_ && text_.append(text);
    return *this;
  }
  Part& num(int64_t value) {
    ok_ = ok_ && text_.append_int(value);
    return *this;
  }
  Part& esc(StringView text) {
    ok_ = ok_ && xml::append_escaped(&text_, text, false);
    return *this;
  }
  // A length in points (twips / 20, exactly: at most two decimals).
  Part& pt(int64_t twips) {
    if (twips < 0) raw("-");
    const uint64_t magnitude = static_cast<uint64_t>(twips < 0 ? -twips : twips);
    ok_ = ok_ && text_.append_uint(magnitude / 20);
    const uint64_t hundredths = magnitude % 20 * 5;
    if (hundredths != 0) {
      const char digits[3] = {'.', static_cast<char>('0' + hundredths / 10), static_cast<char>('0' + hundredths % 10)};
      raw(StringView(digits, hundredths % 10 == 0 ? 2 : 3));
    }
    return raw("pt");
  }
  // A size in half points as points.
  Part& half_points(uint32_t size) {
    num(size / 2);
    return raw(size & 1 ? ".5pt" : "pt");
  }
  Part& color(uint32_t argb) {
    raw("#");
    ok_ = ok_ && append_hex_color(&text_, argb);
    return *this;
  }
  bool ok() const { return ok_; }

 private:
  String& text_;
  bool ok_ = true;
};

constexpr StringView kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
constexpr StringView kNamespaces =
    " xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\""
    " xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\""
    " xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\""
    " xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\""
    " xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\""
    " xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\""
    " xmlns:xlink=\"http://www.w3.org/1999/xlink\""
    " xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
    " xmlns:meta=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\""
    " xmlns:number=\"urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0\""
    " xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\""
    " xmlns:config=\"urn:oasis:names:tc:opendocument:xmlns:config:1.0\"";
constexpr StringView kGenerator = "TheoryCraftOS Word Processor";

// A paragraph look: its paragraph style and the style of its first character (which the paragraph's own style carries).
struct ParagraphLook {
  ParagraphStyle paragraph;
  TextStyle text;
  bool operator==(const ParagraphLook&) const = default;
};

uint64_t hash_text(const TextStyle& style, uint64_t hash = 0xCBF29CE484222325ull) {
  const uint64_t words[] = {style.color, style.size, static_cast<uint64_t>(style.family), style.flags};
  for (const uint64_t word : words) hash = (hash ^ word) * 0x100000001B3ull;
  return hash;
}
uint64_t hash_look(const TextStyle& style) { return hash_text(style); }
uint64_t hash_look(const ParagraphLook& look) {
  const ParagraphStyle& p = look.paragraph;
  const uint64_t words[] = {p.left_indent, static_cast<uint16_t>(p.first_indent), p.line_spacing, p.space_after, static_cast<uint64_t>(p.alignment),
                            static_cast<uint64_t>(p.list), p.page_break_before};
  uint64_t hash = hash_text(look.text);
  for (const uint64_t word : words) hash = (hash ^ word) * 0x100000001B3ull;
  return hash;
}

// Distinct looks in the order they were first met; each is one automatic style.
template <class T>
class Looks {
 public:
  explicit Looks(allocators::IAllocator& allocator) : items_(allocator), slots_(allocator) {}
  // The look's number (from 1), added if it is new; 0 if memory ran out.
  uint32_t intern(const T& look) {
    if (slots_.count() < (items_.count() + 1) * 2 && !grow()) [[unlikely]] return 0;
    const uint64_t mask = slots_.count() - 1;
    uint64_t at = hash_look(look) & mask;
    for (; slots_[at] != 0; at = (at + 1) & mask)
      if (items_[slots_[at] - 1] == look) return slots_[at];
    if (!items_.push_back(look)) [[unlikely]] return 0;
    slots_[at] = static_cast<uint32_t>(items_.count());
    return slots_[at];
  }
  uint32_t find(const T& look) const {
    const uint64_t mask = slots_.count() - 1;
    for (uint64_t at = hash_look(look) & mask; slots_[at] != 0; at = (at + 1) & mask)
      if (items_[slots_[at] - 1] == look) return slots_[at];
    return 0;
  }
  ArrayView<const T> items() const { return items_.view(); }

 private:
  bool grow() {
    const uint64_t size = slots_.count() ? slots_.count() * 2 : 16;
    if (!slots_.resize(size)) [[unlikely]] return false;
    for (uint32_t& slot : slots_.view()) slot = 0;
    for (uint64_t i = 0; i < items_.count(); ++i) {
      uint64_t at = hash_look(items_[i]) & (size - 1);
      while (slots_[at] != 0) at = (at + 1) & (size - 1);
      slots_[at] = static_cast<uint32_t>(i + 1);
    }
    return true;
  }
  List<T> items_;
  List<uint32_t> slots_;
};

void put_font_faces(Part& part) {
  part.raw("<office:font-face-decls>");
  for (uint32_t family = 0; family < 3; ++family) {
    const FontFamily f = static_cast<FontFamily>(family);
    const StringView name = font_name_for(f);
    part.raw("<style:font-face style:name=\"").raw(name).raw("\" svg:font-family=\"");
    if (name.contains(' ')) part.raw("&apos;").raw(name).raw("&apos;");
    else part.raw(name);
    part.raw("\" style:font-family-generic=\"").raw(font_class_for(f)).raw("\" style:font-pitch=\"").raw(f == FontFamily::Mono ? "fixed" : "variable")
        .raw("\"/>");
  }
  part.raw("</office:font-face-decls>");
}

void put_text_properties(Part& part, const TextStyle& style) {
  const StringView font = font_name_for(style.family);
  const StringView weight = style.bold() ? "bold" : "normal", posture = style.italic() ? "italic" : "normal";
  part.raw("<style:text-properties style:font-name=\"").raw(font).raw("\" style:font-name-asian=\"").raw(font).raw("\" style:font-name-complex=\"").raw(font);
  part.raw("\" fo:font-size=\"").half_points(style.size).raw("\" style:font-size-asian=\"").half_points(style.size).raw("\" style:font-size-complex=\"")
      .half_points(style.size);
  part.raw("\" fo:font-weight=\"").raw(weight).raw("\" style:font-weight-asian=\"").raw(weight).raw("\" style:font-weight-complex=\"").raw(weight);
  part.raw("\" fo:font-style=\"").raw(posture).raw("\" style:font-style-asian=\"").raw(posture).raw("\" style:font-style-complex=\"").raw(posture);
  if (style.underline()) part.raw("\" style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color");
  else part.raw("\" style:text-underline-style=\"none");
  part.raw("\" style:text-line-through-style=\"").raw(style.strike() ? "solid" : "none");
  part.raw("\" fo:color=\"").color(style.color).raw("\"/>");
}

constexpr StringView kAlignments[] = {"start", "center", "end", "justify"};

void put_paragraph_style(Part& part, uint32_t number, const ParagraphLook& look) {
  const ParagraphStyle& p = look.paragraph;
  part.raw("<style:style style:name=\"P").num(number).raw("\" style:family=\"paragraph\" style:parent-style-name=\"Standard\"");
  if (p.list != ListKind::None) part.raw(" style:list-style-name=\"").raw(p.list == ListKind::Bullet ? "L1" : "L2").raw("\"");
  part.raw("><style:paragraph-properties fo:text-align=\"").raw(kAlignments[static_cast<uint32_t>(p.alignment) & 3]).raw("\"");
  if (p.list == ListKind::None) {
    part.raw(" fo:margin-left=\"").pt(p.left_indent).raw("\" fo:text-indent=\"").pt(p.first_indent).raw("\"");
  } else if (p.left_indent % ParagraphStyle::kIndentStep != 0) {
    // (an indent the list's levels do not have: the paragraph says it, the label hanging before the text as the levels have it)
    part.raw(" fo:margin-left=\"").pt(int64_t{p.left_indent} + kListHang).raw("\" fo:text-indent=\"").pt(-int64_t{kListHang}).raw("\"");
  }
  part.raw(" fo:margin-top=\"0pt\" fo:margin-bottom=\"").pt(p.space_after).raw("\" fo:line-height=\"").num(p.line_spacing).raw("%\"");
  if (p.page_break_before) part.raw(" fo:break-before=\"page\"");
  part.raw("/>");
  put_text_properties(part, look.text);
  part.raw("</style:style>");
}

void put_list_styles(Part& part) {
  for (uint32_t list = 0; list < 2; ++list) {
    part.raw("<text:list-style style:name=\"").raw(list == 0 ? "L1" : "L2").raw("\">");
    for (uint32_t level = 1; level <= kListLevels; ++level) {
      const int64_t text_at = int64_t{level - 1} * ParagraphStyle::kIndentStep + kListHang;
      if (list == 0) part.raw("<text:list-level-style-bullet text:level=\"").num(level).raw("\" text:bullet-char=\"\xE2\x80\xA2\">");
      else part.raw("<text:list-level-style-number text:level=\"").num(level).raw("\" style:num-suffix=\".\" style:num-format=\"1\">");
      part.raw("<style:list-level-properties text:list-level-position-and-space-mode=\"label-alignment\">"
               "<style:list-level-label-alignment text:label-followed-by=\"listtab\" text:list-tab-stop-position=\"")
          .pt(text_at).raw("\" fo:text-indent=\"").pt(-int64_t{kListHang}).raw("\" fo:margin-left=\"").pt(text_at).raw("\"/></style:list-level-properties>");
      part.raw(list == 0 ? "</text:list-level-style-bullet>" : "</text:list-level-style-number>");
    }
    part.raw("</text:list-style>");
  }
}

// The text of a run. White space is written so that the ODF rules give it back: a space stands as itself only after a character that is
// not white space and not at the paragraph's end; others are text:s.
void put_run_text(Part& part, StringView text, bool last_run, bool* after_plain) {
  uint64_t from = 0, spaces = 0;
  const auto put_spaces = [&]() {
    if (spaces == 0) return;
    if (spaces == 1) part.raw("<text:s/>");
    else part.raw("<text:s text:c=\"").num(static_cast<int64_t>(spaces)).raw("\"/>");
    spaces = 0;
  };
  for (uint64_t at = 0; at < text.size();) {
    const uint64_t here = at;
    const uint32_t c = next_code_point(text, &at);
    if (c != ' ' && c != '\t' && c != kLineBreakCodePoint) continue;
    if (here > from) {
      put_spaces();
      part.esc(text.substr(from, here - from));
      *after_plain = true;
    }
    from = at;
    if (c == ' ') {
      const bool at_end = last_run && at == text.size();
      if (*after_plain && !at_end) {
        put_spaces();
        part.raw(" ");
      } else {
        ++spaces;
      }
      *after_plain = false;
      continue;
    }
    put_spaces();
    part.raw(c == '\t' ? StringView("<text:tab/>") : StringView("<text:line-break/>"));
    *after_plain = false;
  }
  if (text.size() > from) {
    put_spaces();
    part.esc(text.substr(from));
    *after_plain = true;
  }
  put_spaces();
}

constexpr uint32_t kMaxLevels = ParagraphStyle::kMaxIndent / ParagraphStyle::kIndentStep + 1;   // 13

// The automatic styles and the body of a document, shared by the package's content.xml and the flat document.
class BodyWriter {
 public:
  BodyWriter(allocators::IAllocator& scratch, const Document& document) : document_(document), paragraphs_(scratch), runs_(scratch) {}

  [[nodiscard]] bool collect();
  void put_automatic_styles(Part& part) const;
  void put_body(Part& part) const;

 private:
  const Document& document_;
  Looks<ParagraphLook> paragraphs_;
  Looks<TextStyle> runs_;
};

bool BodyWriter::collect() {
  for (uint32_t p = 0; p < document_.paragraph_count(); ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    const TextStyle first = paragraph.runs()[0].style;
    if (paragraphs_.intern(ParagraphLook{paragraph.style(), first}) == 0) [[unlikely]] return false;
    for (const Run& run : paragraph.runs())
      if (!(run.style == first) && runs_.intern(run.style) == 0) [[unlikely]] return false;
  }
  return true;
}

void BodyWriter::put_automatic_styles(Part& part) const {
  uint32_t number = 0;
  for (const ParagraphLook& look : paragraphs_.items()) put_paragraph_style(part, ++number, look);
  number = 0;
  for (const TextStyle& style : runs_.items()) {
    part.raw("<style:style style:name=\"T").num(++number).raw("\" style:family=\"text\">");
    put_text_properties(part, style);
    part.raw("</style:style>");
  }
  put_list_styles(part);
}

void BodyWriter::put_body(Part& part) const {
  part.raw("<office:body><office:text>");
  // The lists open at each level: their kind (None: no list open there) and whether an item is open in them.
  ListKind open[kMaxLevels];
  bool item[kMaxLevels];
  for (uint32_t i = 0; i < kMaxLevels; ++i) {
    open[i] = ListKind::None;
    item[i] = false;
  }
  uint32_t depth = 0;   // lists open
  const auto close_to = [&](uint32_t levels) {
    while (depth > levels) {
      --depth;
      if (item[depth]) part.raw("</text:list-item>");
      part.raw("</text:list>");
      open[depth] = ListKind::None;
      item[depth] = false;
    }
  };
  const auto open_list = [&](ListKind kind) {
    part.raw("<text:list text:style-name=\"").raw(kind == ListKind::Number ? "L2" : "L1").raw("\">");
    open[depth] = kind;
    item[depth] = false;
    ++depth;
  };
  uint32_t number = 0;   // as the layout numbers the paragraphs
  uint16_t number_indent = 0;
  for (uint32_t p = 0; p < document_.paragraph_count() && part.ok(); ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    const ParagraphStyle& style = paragraph.style();
    number = style.list == ListKind::Number ? (number != 0 && number_indent == style.left_indent ? number + 1 : 1) : 0;
    number_indent = style.left_indent;
    if (style.list == ListKind::None) {
      close_to(0);
    } else {
      const uint32_t level = style.left_indent / ParagraphStyle::kIndentStep < kMaxLevels ? style.left_indent / ParagraphStyle::kIndentStep : kMaxLevels - 1;
      close_to(level + 1);
      if (depth == level + 1 && open[level] != style.list) close_to(level);   // (a list of the other kind at this level: a list of its own)
      if (depth == level + 1) {
        part.raw("</text:list-item>");
        item[level] = false;
      }
      // Levels above that have no item yet get an empty one to hold the deeper list.
      while (depth <= level) {
        if (depth > 0 && !item[depth - 1]) {
          part.raw("<text:list-item>");
          item[depth - 1] = true;
        }
        open_list(style.list);
      }
      if (depth > 1 && !item[depth - 2]) {
        part.raw("<text:list-item>");
        item[depth - 2] = true;
      }
      part.raw("<text:list-item");
      if (number == 1) part.raw(" text:start-value=\"1\"");   // (the layout starts this list afresh; ODF might go on counting)
      part.raw(">");
      item[level] = true;
    }
    const TextStyle first = paragraph.runs()[0].style;
    part.raw("<text:p text:style-name=\"P").num(paragraphs_.find(ParagraphLook{style, first})).raw("\">");
    uint32_t start = 0;
    bool after_plain = false;
    const ArrayView<const Run> runs = paragraph.runs();
    for (uint64_t r = 0; r < runs.size(); ++r) {
      const Run& run = runs[r];
      const StringView text = paragraph.text().substr(start, run.end - start);
      const bool spanned = !(run.style == first);
      if (spanned) part.raw("<text:span text:style-name=\"T").num(runs_.find(run.style)).raw("\">");
      put_run_text(part, text, r + 1 == runs.size(), &after_plain);
      if (spanned) part.raw("</text:span>");
      start = run.end;
    }
    part.raw("</text:p>");
  }
  close_to(0);
  part.raw("</office:text></office:body>");
}

void put_common_styles(Part& part) {
  part.raw("<office:styles><style:default-style style:family=\"paragraph\"><style:paragraph-properties style:tab-stop-distance=\"36pt\"/>");
  put_text_properties(part, TextStyle());
  part.raw("</style:default-style><style:style style:name=\"Standard\" style:family=\"paragraph\" style:class=\"text\"/></office:styles>");
}

constexpr StringView kPageLayout =
    "<style:page-layout style:name=\"pm1\"><style:page-layout-properties fo:page-width=\"8.5in\" fo:page-height=\"11in\""
    " style:print-orientation=\"portrait\" fo:margin-top=\"1in\" fo:margin-bottom=\"1in\" fo:margin-left=\"1in\" fo:margin-right=\"1in\"/>"
    "</style:page-layout>";
constexpr StringView kMasterStyles = "<office:master-styles><style:master-page style:name=\"Standard\" style:page-layout-name=\"pm1\"/></office:master-styles>";
constexpr StringView kSettings =
    "<office:settings><config:config-item-set config:name=\"ooo:view-settings\">"
    "<config:config-item config:name=\"ViewAreaTop\" config:type=\"long\">0</config:config-item>"
    "<config:config-item config:name=\"ViewAreaLeft\" config:type=\"long\">0</config:config-item>"
    "</config:config-item-set></office:settings>";

Status write_package(allocators::IAllocator& scratch, const Document& document, bool is_template, ByteBuffer* out) {
  BodyWriter body(scratch, document);
  if (!body.collect()) [[unlikely]] return Status::OutOfMemory;
  media::ZipWriter zip(scratch, out);
  String text(scratch);
  const StringView mime = is_template ? kTemplateMime : kTextMime;
  if (!zip.add("mimetype", mime.bytes(), true)) [[unlikely]] return Status::OutOfMemory;

  Part content(text);
  content.raw(kXmlHead).raw("<office:document-content").raw(kNamespaces).raw(" office:version=\"1.3\">");
  put_font_faces(content);
  content.raw("<office:automatic-styles>");
  body.put_automatic_styles(content);
  content.raw("</office:automatic-styles>");
  body.put_body(content);
  content.raw("</office:document-content>\n");
  if (!content.ok() || !zip.add("content.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;

  text.clear();
  Part styles(text);
  styles.raw(kXmlHead).raw("<office:document-styles").raw(kNamespaces).raw(" office:version=\"1.3\">");
  put_font_faces(styles);
  put_common_styles(styles);
  styles.raw("<office:automatic-styles>").raw(kPageLayout).raw("</office:automatic-styles>").raw(kMasterStyles).raw("</office:document-styles>\n");
  if (!styles.ok() || !zip.add("styles.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;

  text.clear();
  Part meta(text);
  meta.raw(kXmlHead).raw("<office:document-meta").raw(kNamespaces).raw(" office:version=\"1.3\"><office:meta><meta:generator>").raw(kGenerator)
      .raw("</meta:generator></office:meta></office:document-meta>\n");
  if (!meta.ok() || !zip.add("meta.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;

  text.clear();
  Part settings(text);
  settings.raw(kXmlHead).raw("<office:document-settings").raw(kNamespaces).raw(" office:version=\"1.3\">").raw(kSettings).raw("</office:document-settings>\n");
  if (!settings.ok() || !zip.add("settings.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;

  text.clear();
  Part manifest(text);
  manifest.raw(kXmlHead).raw("<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.3\">")
      .raw("<manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.3\" manifest:media-type=\"").raw(mime).raw("\"/>");
  constexpr StringView kParts[] = {"content.xml", "styles.xml", "meta.xml", "settings.xml"};
  for (const StringView& name : kParts) manifest.raw("<manifest:file-entry manifest:full-path=\"").raw(name).raw("\" manifest:media-type=\"text/xml\"/>");
  manifest.raw("</manifest:manifest>\n");
  if (!manifest.ok() || !zip.add("META-INF/manifest.xml", text.view().bytes()) || !zip.finish()) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

}  // namespace

bool looks_like_odt(ConstByteView data) {
  bool content = false;
  const int32_t kind = package_kind(data, &content);
  return kind == 1 || (kind == -1 && content);
}

bool looks_like_fodt(ConstByteView data) {
  xml::Reader reader(data);
  for (Event event = reader.next(); event != Event::Eof; event = reader.next()) {
    if (event == Event::Start) {
      StringView mime;
      return reader.is("document") && reader.attribute_local("mimetype", &mime) && is_mime(mime);
    }
    // (only white space may stand before the root)
    if (!reader.raw_text().trimmed().empty()) return false;
  }
  return false;
}

Status read_odt(ConstByteView data, Document* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    status = out->reset();
    if (status == Status::Ok) status = read_package(scratch, data, out);
    if (scratch.failed()) status = Status::OutOfMemory;
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status read_fodt(ConstByteView data, Document* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    status = out->reset();
    if (status == Status::Ok && data.size() > kOdtMaxPartBytes) status = Status::TooLarge;
    if (status == Status::Ok && !looks_like_fodt(data)) status = Status::InvalidData;
    if (status == Status::Ok) {
      StyleSheet sheet(scratch);
      sheet.read_part(StringView(data), Origin::ContentAutomatic);
      status = read_body_into(scratch, sheet, StringView(data), out);
    }
    if (scratch.failed()) status = Status::OutOfMemory;
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status write_odt(const Document& document, bool is_template, ByteBuffer* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    status = write_package(scratch, document, is_template, out);
    if (scratch.failed()) status = Status::OutOfMemory;
  }
  if (status != Status::Ok) out->clear();
  return status;
}

Status write_fodt(const Document& document, String* out) {
  out->clear();
  NotingAllocator scratch(out->allocator());
  BodyWriter body(scratch, document);
  bool ok = body.collect();
  Part part(*out);
  part.raw(kXmlHead).raw("<office:document").raw(kNamespaces).raw(" office:version=\"1.3\" office:mimetype=\"").raw(kTextMime).raw("\">");
  part.raw("<office:meta><meta:generator>").raw(kGenerator).raw("</meta:generator></office:meta>").raw(kSettings);
  put_font_faces(part);
  put_common_styles(part);
  part.raw("<office:automatic-styles>");
  if (ok) body.put_automatic_styles(part);
  part.raw(kPageLayout).raw("</office:automatic-styles>").raw(kMasterStyles);
  if (ok) body.put_body(part);
  part.raw("</office:document>\n");
  if (!ok || !part.ok() || scratch.failed()) [[unlikely]] {
    out->clear();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

}  // namespace wordprocessor
