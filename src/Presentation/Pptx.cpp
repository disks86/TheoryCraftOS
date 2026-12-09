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

#include "Presentation/Pptx.hpp"

#include "Media/ImageCodecs.hpp"
#include "Media/Zip.hpp"
#include "Proofing/TextScanner.hpp"
#include "Utility/Move.hpp"

namespace presentation {

using wordprocessor::Alignment;
using wordprocessor::FontFamily;
using wordprocessor::ListKind;
using wordprocessor::ParagraphStyle;
using wordprocessor::TextStyle;

namespace {

// English Metric Units, the lengths of the format: 914400 to the inch, so 635 to the twip.
constexpr int64_t kEmuPerTwip = 635;
// Lengths read from a file are held to this (1174 inches), so that scaling one by another cannot overflow.
constexpr int64_t kEmuLimit = int64_t{1} << 30;

constexpr int64_t clamp(int64_t value, int64_t low, int64_t high) { return value < low ? low : value > high ? high : value; }
constexpr int64_t emu_to_twips(int64_t emu) { return (emu >= 0 ? emu + kEmuPerTwip / 2 : emu - kEmuPerTwip / 2) / kEmuPerTwip; }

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

constexpr char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

// True if `text` holds `word` (which is in lower case), whatever the case of its letters.
bool contains_word(StringView text, StringView word) {
  if (word.size() > text.size()) return false;
  for (uint64_t at = 0; at + word.size() <= text.size(); ++at) {
    uint64_t i = 0;
    while (i < word.size() && lower(text[at + i]) == word[i]) ++i;
    if (i == word.size()) return true;
  }
  return false;
}

template <uint64_t N>
bool contains_any(StringView text, const StringView (&words)[N]) {
  for (const StringView& word : words)
    if (contains_word(text, word)) return true;
  return false;
}

// Which of the system's three families stands in for a font of that name.
FontFamily family_of_name(StringView name) {
  constexpr StringView kMono[] = {"courier", "consolas", "menlo", "monaco", "mono", "lucida console", "fixed", "terminal", "typewriter", "source code"};
  constexpr StringView kSerif[] = {"times",    "georgia",  "cambria", "garamond", "palatino",   "book antiqua", "serif",    "bookman", "baskerville",
                                   "century",  "didot",    "bodoni",  "minion",   "constantia", "caslon",       "charter",  "roman",   "rockwell",
                                   "playfair", "merriweather", "lora", "cochin",  "hoefler",    "perpetua",     "sylfaen"};
  if (contains_any(name, kMono)) return FontFamily::Mono;
  if (contains_word(name, "sans")) return FontFamily::Sans;
  if (contains_any(name, kSerif)) return FontFamily::Serif;
  return FontFamily::Sans;
}

bool is_true(StringView value) { return value.equals("1") || value.equals("true") || value.equals("on"); }

// --- colours ----------------------------------------------------------------------------------------------------------------------------

// The slots of a theme's colour scheme, then the names a colour map gives them.
enum SchemeSlot : uint8_t { kDark1, kLight1, kDark2, kLight2, kAccent1, kAccent2, kAccent3, kAccent4, kAccent5, kAccent6, kHyperlink, kFollowed, kThemeColors,
                            kBackground1 = kThemeColors, kText1, kBackground2, kText2, kSlotCount };
constexpr StringView kSlotNames[kSlotCount] = {"dk1", "lt1", "dk2", "lt2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink",
                                               "bg1", "tx1", "bg2",  "tx2"};
// What a colour map maps, in the order ClrMap holds them.
constexpr StringView kMappedNames[12] = {"bg1", "tx1", "bg2", "tx2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink"};

// A colour as a part states it: red, green and blue or a slot of the scheme, and the changes to make to it. What a slot stands for is
// known only on the slide that uses it (its master's theme through its colour map), so it is resolved there.
struct ColorSpec {
  enum Kind : uint8_t { None, Rgb, Scheme };
  enum Op : uint8_t { Alpha, LumMod, LumOff, SatMod, Tint, Shade };
  static constexpr uint32_t kMaxOps = 6;
  uint32_t value = 0;            // 0xRRGGBB, or the SchemeSlot
  int32_t amount[kMaxOps] = {};  // thousandths of a percent
  uint8_t op[kMaxOps] = {};
  uint8_t kind = None;
  uint8_t count = 0;
};

struct Theme {
  explicit Theme(allocators::IAllocator& allocator) : name(allocator) {}
  String name;   // of the part
  // (the Office theme, until the part says otherwise)
  uint32_t colors[kThemeColors] = {0x000000, 0xFFFFFF, 0x44546A, 0xE7E6E6, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72};
  FontFamily major = FontFamily::Sans, minor = FontFamily::Sans;
};

struct ClrMap {
  uint8_t to[12] = {kLight1, kDark1, kLight2, kDark2, kAccent1, kAccent2, kAccent3, kAccent4, kAccent5, kAccent6, kHyperlink, kFollowed};
  bool given = false;
};

struct ColorContext {
  const Theme* theme = nullptr;
  const ClrMap* map = nullptr;
};

bool parse_hex_color(StringView text, uint32_t* rgb) {
  text = text.trimmed();
  if (text.size() != 6) return false;
  uint32_t value = 0;
  for (const char c : text) {
    const uint8_t low = static_cast<uint8_t>(c | 0x20);
    const uint32_t digit = static_cast<uint8_t>(c - '0') < 10 ? static_cast<uint32_t>(c - '0') : static_cast<uint8_t>(low - 'a') < 6 ? low - 'a' + 10u : 16u;
    if (digit > 15) return false;
    value = value << 4 | digit;
  }
  *rgb = value;
  return true;
}

struct NamedColor {
  StringView name;
  uint32_t rgb;
};
constexpr NamedColor kPresetColors[] = {
    {"black", 0x000000},   {"white", 0xFFFFFF},  {"red", 0xFF0000},      {"green", 0x008000},    {"blue", 0x0000FF},     {"yellow", 0xFFFF00},
    {"gray", 0x808080},    {"grey", 0x808080},   {"cyan", 0x00FFFF},     {"aqua", 0x00FFFF},     {"magenta", 0xFF00FF},  {"fuchsia", 0xFF00FF},
    {"orange", 0xFFA500},  {"purple", 0x800080}, {"silver", 0xC0C0C0},   {"navy", 0x000080},     {"maroon", 0x800000},   {"olive", 0x808000},
    {"teal", 0x008080},    {"lime", 0x00FF00},   {"brown", 0xA52A2A},    {"pink", 0xFFC0CB},     {"gold", 0xFFD700},     {"ltGray", 0xD3D3D3},
    {"dkGray", 0xA9A9A9},  {"darkGray", 0xA9A9A9}, {"lightGray", 0xD3D3D3}, {"dkBlue", 0x00008B}, {"dkGreen", 0x006400},  {"dkRed", 0x8B0000},
    {"ltBlue", 0xADD8E6},  {"ltGreen", 0x90EE90}, {"ltYellow", 0xFFFFE0}, {"indigo", 0x4B0082},  {"violet", 0xEE82EE},   {"tan", 0xD2B48C},
    {"beige", 0xF5F5DC},   {"ivory", 0xFFFFF0},  {"khaki", 0xF0E68C},    {"coral", 0xFF7F50},    {"crimson", 0xDC143C},  {"turquoise", 0x40E0D0},
};

// Hue (thousandths of a degree), saturation and lightness (thousandths of a percent) of a colour, and back. Whole numbers: the kernel
// keeps no floating point state.
struct Hsl {
  int64_t h = 0, s = 0, l = 0;
};
Hsl rgb_to_hsl(uint32_t rgb) {
  const int64_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
  const int64_t high = r > g ? (r > b ? r : b) : (g > b ? g : b), low = r < g ? (r < b ? r : b) : (g < b ? g : b);
  const int64_t sum = high + low, spread = high - low;
  Hsl out;
  out.l = (sum * 100000 + 255) / 510;
  if (spread == 0) return out;
  out.s = spread * 100000 / (sum <= 255 ? sum : 510 - sum);
  if (high == r) out.h = ((g - b) * 60000 / spread + 360000) % 360000;
  else if (high == g) out.h = (b - r) * 60000 / spread + 120000;
  else out.h = (r - g) * 60000 / spread + 240000;
  return out;
}
uint32_t hsl_to_rgb(const Hsl& hsl) {
  const int64_t l = clamp(hsl.l, 0, 100000), s = clamp(hsl.s, 0, 100000), h = ((hsl.h % 360000) + 360000) % 360000;
  int64_t t = 2 * l - 100000;
  if (t < 0) t = -t;
  const int64_t c = (100000 - t) * s / 100000;
  int64_t k = h % 120000 - 60000;
  if (k < 0) k = -k;
  const int64_t x = c * (60000 - k) / 60000, m = l - c / 2;
  constexpr uint8_t kOrder[6][3] = {{0, 1, 2}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}, {1, 2, 0}, {0, 2, 1}};   // where c, x and 0 go, for each sixth of the circle
  const int64_t parts[3] = {c, x, 0};
  const uint8_t* order = kOrder[h / 60000 % 6];
  uint32_t rgb = 0;
  for (uint32_t i = 0; i < 3; ++i) rgb = rgb << 8 | static_cast<uint32_t>(clamp(((parts[order[i]] + m) * 255 + 50000) / 100000, 0, 255));
  return rgb;
}

// The colour as 0xAARRGGBB. False if it names nothing (no colour was read, or a slot this reader has no value for).
bool resolve_color(const ColorSpec& spec, const ColorContext& context, uint32_t* argb) {
  uint32_t rgb = spec.value & 0xFFFFFF;
  if (spec.kind == ColorSpec::None) return false;
  if (spec.kind == ColorSpec::Scheme) {
    uint32_t slot = spec.value;
    if (slot >= kSlotCount) return false;
    constexpr ClrMap kPlainMap;
    const ClrMap& map = context.map ? *context.map : kPlainMap;
    if (slot >= kThemeColors) slot = map.to[slot - kThemeColors];
    else if (slot >= kAccent1) slot = map.to[slot];
    if (slot >= kThemeColors) return false;
    constexpr uint32_t kOffice[kThemeColors] = {0x000000, 0xFFFFFF, 0x44546A, 0xE7E6E6, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72};
    rgb = context.theme ? context.theme->colors[slot] : kOffice[slot];
  }
  int64_t alpha = 255;
  for (uint32_t i = 0; i < spec.count; ++i) {
    const int64_t amount = spec.amount[i];
    switch (spec.op[i]) {
      case ColorSpec::Alpha: alpha = clamp((amount * 255 + 50000) / 100000, 0, 255); break;
      case ColorSpec::Tint:
      case ColorSpec::Shade: {
        const int64_t keep = clamp(amount, 0, 100000), toward = spec.op[i] == ColorSpec::Tint ? 255 : 0;
        uint32_t mixed = 0;
        for (int32_t shift = 16; shift >= 0; shift -= 8) {
          const int64_t channel = (rgb >> shift) & 0xFF;
          mixed = mixed << 8 | static_cast<uint32_t>(clamp((channel * keep + toward * (100000 - keep) + 50000) / 100000, 0, 255));
        }
        rgb = mixed;
        break;
      }
      default: {
        Hsl hsl = rgb_to_hsl(rgb);
        if (spec.op[i] == ColorSpec::LumMod) hsl.l = hsl.l * clamp(amount, 0, 10000000) / 100000;
        else if (spec.op[i] == ColorSpec::LumOff) hsl.l += clamp(amount, -100000, 100000);
        else hsl.s = hsl.s * clamp(amount, 0, 10000000) / 100000;
        rgb = hsl_to_rgb(hsl);
        break;
      }
    }
  }
  *argb = static_cast<uint32_t>(alpha) << 24 | rgb;
  return true;
}

// A percentage attribute: thousandths of a percent ("75000"), or in the strict form of the format a number with a percent sign ("75%").
bool percent_attribute(const xml::Reader& reader, StringView name, int64_t* value) {
  if (reader.attribute_int(name, value)) return true;
  StringView raw;
  if (!reader.attribute_local(name, &raw)) return false;
  raw = raw.trimmed();
  if (!raw.ends_with('%')) return false;
  raw = raw.without_suffix(1);
  const bool negative = raw.starts_with('-');
  if (negative) raw = raw.substr(1);
  int64_t whole = 0, fraction = 0, scale = 1000;
  bool after_point = false, any = false;
  for (const char c : raw) {
    if (c == '.' && !after_point) {
      after_point = true;
      continue;
    }
    if (static_cast<uint8_t>(c - '0') >= 10) return false;
    any = true;
    if (!after_point) whole = whole < 100000000 ? whole * 10 + (c - '0') : whole;
    else if (scale > 1) fraction += (c - '0') * (scale /= 10);
  }
  if (!any) return false;
  *value = (whole * 1000 + fraction) * (negative ? -1 : 1);
  return true;
}

// At the Start of a colour element (a:srgbClr, a:schemeClr ...): reads it with the changes inside it. False (the reader has not moved) if the
// element is not a colour.
bool parse_color_element(xml::Reader& reader, ColorSpec* out) {
  const StringView name = reader.local();
  ColorSpec spec;
  StringView value;
  if (name.equals("srgbClr")) {
    if (reader.attribute_local("val", &value) && parse_hex_color(value, &spec.value)) spec.kind = ColorSpec::Rgb;
  } else if (name.equals("sysClr")) {
    if (reader.attribute_local("lastClr", &value) && parse_hex_color(value, &spec.value)) {
      spec.kind = ColorSpec::Rgb;
    } else if (reader.attribute_local("val", &value)) {   // (without the colour it last was: the two every theme uses)
      spec.kind = ColorSpec::Rgb;
      spec.value = value.equals("window") || value.equals("background") || value.equals("btnFace") || value.equals("menu") ? 0xFFFFFF : 0x000000;
    }
  } else if (name.equals("schemeClr")) {
    if (reader.attribute_local("val", &value)) {
      for (uint32_t slot = 0; slot < kSlotCount; ++slot) {
        if (value.equals(kSlotNames[slot])) {
          spec.kind = ColorSpec::Scheme;
          spec.value = slot;
        }
      }
    }
  } else if (name.equals("prstClr")) {
    if (reader.attribute_local("val", &value)) {
      for (const NamedColor& named : kPresetColors) {
        if (value.equals(named.name)) {
          spec.kind = ColorSpec::Rgb;
          spec.value = named.rgb;
        }
      }
    }
  } else if (name.equals("scrgbClr")) {
    int64_t r = 0, g = 0, b = 0;
    if (percent_attribute(reader, "r", &r) && percent_attribute(reader, "g", &g) && percent_attribute(reader, "b", &b)) {
      spec.kind = ColorSpec::Rgb;
      spec.value = static_cast<uint32_t>(clamp(r * 255 / 100000, 0, 255) << 16 | clamp(g * 255 / 100000, 0, 255) << 8 | clamp(b * 255 / 100000, 0, 255));
    }
  } else if (name.equals("hslClr")) {
    int64_t hue = 0, saturation = 0, lightness = 0;
    if (reader.attribute_int("hue", &hue) && percent_attribute(reader, "sat", &saturation) && percent_attribute(reader, "lum", &lightness)) {
      Hsl hsl;
      hsl.h = clamp(hue, 0, 21600000) / 60;   // (sixty-thousandths of a degree)
      hsl.s = saturation;
      hsl.l = lightness;
      spec.kind = ColorSpec::Rgb;
      spec.value = hsl_to_rgb(hsl);
    }
  } else {
    return false;
  }
  struct Change {
    StringView name;
    uint8_t op;
  };
  constexpr Change kChanges[] = {{"alpha", ColorSpec::Alpha}, {"lumMod", ColorSpec::LumMod}, {"lumOff", ColorSpec::LumOff},
                                 {"satMod", ColorSpec::SatMod}, {"tint", ColorSpec::Tint},   {"shade", ColorSpec::Shade}};
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    for (const Change& change : kChanges) {
      int64_t amount = 0;
      if (reader.is(change.name) && spec.count < ColorSpec::kMaxOps && percent_attribute(reader, "val", &amount)) {
        spec.op[spec.count] = change.op;
        spec.amount[spec.count++] = static_cast<int32_t>(clamp(amount, -100000000, 100000000));
      }
    }
  }
  *out = spec;
  return true;
}

// At the Start of an element that holds a colour (a:solidFill, a:lnRef, a:gs ...): the first colour inside it. False if there is none.
bool parse_color_child(xml::Reader& reader, ColorSpec* out) {
  const uint32_t depth = reader.depth();
  bool found = false;
  while (reader.next_child(depth)) {
    if (!found && parse_color_element(reader, out)) found = out->kind != ColorSpec::None;
  }
  return found;
}

enum class FillKind : uint8_t { Unset, None, Color };

// At the Start of an element that may be a fill (a:solidFill, a:noFill, a:gradFill, a:pattFill, a:blipFill, a:grpFill): reads it. A
// gradient counts as its first stop, a pattern as its foreground; a picture or a group's fill as none. False if it is no fill.
bool parse_fill(xml::Reader& reader, FillKind* kind, ColorSpec* color) {
  if (reader.is("solidFill")) {
    *kind = parse_color_child(reader, color) ? FillKind::Color : FillKind::None;
    return true;
  }
  if (reader.is("noFill") || reader.is("blipFill") || reader.is("grpFill")) {
    *kind = FillKind::None;
    return true;
  }
  if (reader.is("gradFill")) {
    *kind = FillKind::None;
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth)) {
      if (!reader.is("gsLst") || *kind == FillKind::Color) continue;
      const uint32_t list = reader.depth();
      while (reader.next_child(list)) {
        if (*kind != FillKind::Color && reader.is("gs") && parse_color_child(reader, color)) *kind = FillKind::Color;
      }
    }
    return true;
  }
  if (reader.is("pattFill")) {
    *kind = FillKind::None;
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth)) {
      if (reader.is("fgClr") && parse_color_child(reader, color)) *kind = FillKind::Color;
    }
    return true;
  }
  return false;
}

// --- text properties --------------------------------------------------------------------------------------------------------------------

// The font a part names: one of the three families, or the theme's font for headings or for body text.
enum class FontRef : uint8_t { Sans, Serif, Mono, Major, Minor };

// What a:rPr, a:defRPr and a:endParaRPr say, and which of it they say.
struct CharProps {
  enum : uint8_t { kSize = 1, kColor = 2, kFont = 4, kBold = 8, kItalic = 16, kUnderline = 32, kStrike = 64 };
  ColorSpec color;
  int32_t size = 1800;          // hundredths of a point
  FontRef font = FontRef::Minor;
  uint8_t flags = 0;            // TextStyle's
  uint8_t has = 0;
  // Takes from `from` what is not said here.
  void inherit(const CharProps& from) {
    const uint8_t take = from.has & static_cast<uint8_t>(~has);
    if (take & kSize) size = from.size;
    if (take & kColor) color = from.color;
    if (take & kFont) font = from.font;
    constexpr uint8_t kPairs[4][2] = {{kBold, TextStyle::kBold}, {kItalic, TextStyle::kItalic}, {kUnderline, TextStyle::kUnderline}, {kStrike, TextStyle::kStrike}};
    for (const auto& pair : kPairs)
      if (take & pair[0]) flags = static_cast<uint8_t>((flags & ~pair[1]) | (from.flags & pair[1]));
    has |= take;
  }
};

// What a:pPr and a:lvlNpPr say.
struct ParaProps {
  enum : uint8_t { kAlignment = 1, kList = 2, kMargin = 4, kIndent = 8, kLineSpacing = 16, kSpaceAfter = 32 };
  int32_t margin = 0, indent = 0;   // EMU
  uint16_t line_spacing = 100;      // percent
  uint16_t space_after = 0;         // twips
  Alignment alignment = Alignment::Left;
  ListKind list = ListKind::None;
  uint8_t has = 0;
  void inherit(const ParaProps& from) {
    const uint8_t take = from.has & static_cast<uint8_t>(~has);
    if (take & kAlignment) alignment = from.alignment;
    if (take & kList) list = from.list;
    if (take & kMargin) margin = from.margin;
    if (take & kIndent) indent = from.indent;
    if (take & kLineSpacing) line_spacing = from.line_spacing;
    if (take & kSpaceAfter) space_after = from.space_after;
    has |= take;
  }
};

struct LevelStyle {
  ParaProps paragraph;
  CharProps character;
  void inherit(const LevelStyle& from) {
    paragraph.inherit(from.paragraph);
    character.inherit(from.character);
  }
};

constexpr uint32_t kLevels = 9;
// An a:lstStyle, or one of a master's text styles: what each paragraph level says.
struct ListStyle {
  LevelStyle level[kLevels];
};

// At the Start of a:rPr, a:defRPr or a:endParaRPr. `scratch` is room for a font name with references in it.
void parse_char_props(xml::Reader& reader, CharProps* out, String* scratch) {
  int64_t number = 0;
  StringView value;
  if (reader.attribute_int("sz", &number) && number > 0) {
    out->size = static_cast<int32_t>(clamp(number, 100, 400000));
    out->has |= CharProps::kSize;
  }
  const auto flag = [&](bool on, uint8_t which, uint8_t style) {
    out->flags = static_cast<uint8_t>(on ? out->flags | style : out->flags & ~style);
    out->has |= which;
  };
  if (reader.attribute_local("b", &value)) flag(is_true(value), CharProps::kBold, TextStyle::kBold);
  if (reader.attribute_local("i", &value)) flag(is_true(value), CharProps::kItalic, TextStyle::kItalic);
  if (reader.attribute_local("u", &value)) flag(!value.equals("none"), CharProps::kUnderline, TextStyle::kUnderline);
  if (reader.attribute_local("strike", &value)) flag(!value.equals("noStrike"), CharProps::kStrike, TextStyle::kStrike);
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    FillKind kind = FillKind::Unset;
    ColorSpec color;
    if (reader.is("latin")) {
      if (!reader.attribute_local("typeface", &value)) continue;
      if (value.contains('&')) {
        scratch->clear();
        if (!xml::append_decoded(scratch, value)) [[unlikely]] continue;
        value = scratch->view();
      }
      if (value.empty()) continue;
      out->font = value.starts_with("+mj") ? FontRef::Major : value.starts_with("+mn") ? FontRef::Minor : static_cast<FontRef>(family_of_name(value));
      out->has |= CharProps::kFont;
    } else if (parse_fill(reader, &kind, &color) && kind == FillKind::Color) {
      out->color = color;
      out->has |= CharProps::kColor;
    }
  }
}

// At the Start of a:pPr or a:lvlNpPr. `character` (may be null) gets the a:defRPr inside.
void parse_para_props(xml::Reader& reader, ParaProps* out, CharProps* character, String* scratch) {
  StringView value;
  int64_t number = 0;
  if (reader.attribute_local("algn", &value)) {
    out->alignment = value.equals("ctr") ? Alignment::Center : value.equals("r") ? Alignment::Right : value.equals("just") || value.equals("dist") ? Alignment::Justify
                                                                                                                                                  : Alignment::Left;
    out->has |= ParaProps::kAlignment;
  }
  if (reader.attribute_int("marL", &number)) {
    out->margin = static_cast<int32_t>(clamp(number, 0, kEmuLimit));
    out->has |= ParaProps::kMargin;
  }
  if (reader.attribute_int("indent", &number)) {
    out->indent = static_cast<int32_t>(clamp(number, -kEmuLimit, kEmuLimit));
    out->has |= ParaProps::kIndent;
  }
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    if (reader.is("buNone")) {
      out->list = ListKind::None;
      out->has |= ParaProps::kList;
    } else if (reader.is("buChar") || reader.is("buBlip")) {
      out->list = ListKind::Bullet;
      out->has |= ParaProps::kList;
    } else if (reader.is("buAutoNum")) {
      out->list = ListKind::Number;
      out->has |= ParaProps::kList;
    } else if (reader.is("lnSpc") || reader.is("spcAft")) {
      const bool line = reader.is("lnSpc");
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        // (line spacing in points and space after in percent have no place in the model: the level's own stays)
        if (line && reader.is("spcPct") && percent_attribute(reader, "val", &number)) {
          out->line_spacing = static_cast<uint16_t>(clamp((number + 500) / 1000, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing));
          out->has |= ParaProps::kLineSpacing;
        } else if (!line && reader.is("spcPts") && reader.attribute_int("val", &number)) {
          out->space_after = static_cast<uint16_t>(clamp((number + 2) / 5, 0, ParagraphStyle::kMaxSpace));   // hundredths of a point
          out->has |= ParaProps::kSpaceAfter;
        }
      }
    } else if (reader.is("defRPr") && character) {
      parse_char_props(reader, character, scratch);
    }
  }
}

// At the Start of a:lstStyle, p:titleStyle, p:bodyStyle, p:otherStyle or p:defaultTextStyle.
void parse_list_style(xml::Reader& reader, ListStyle* out, String* scratch) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    const StringView name = reader.local();   // "lvl1pPr" .. "lvl9pPr"
    if (name.size() != 7 || !name.starts_with("lvl") || !name.ends_with("pPr")) continue;
    const uint32_t level = static_cast<uint8_t>(name[3] - '1');
    if (level >= kLevels) continue;
    parse_para_props(reader, &out->level[level].paragraph, &out->level[level].character, scratch);
  }
}

// --- shapes as a part states them -------------------------------------------------------------------------------------------------------

struct EmuBox {
  int64_t x = 0, y = 0, cx = 0, cy = 0;
};

// A group's a:xfrm: its children's rectangle (ch*) stands in the group's (off, ext). `outer` is the group this one is in.
struct Transform {
  EmuBox to, from;
  const Transform* outer = nullptr;
};

void map_axis(int64_t* start, int64_t* length, int64_t to, int64_t to_length, int64_t from, int64_t from_length) {
  if (from_length > 0) {
    *start = to + (*start - from) * to_length / from_length;
    *length = *length * to_length / from_length;
  } else {
    *start += to - from;
  }
  *start = clamp(*start, -kEmuLimit, kEmuLimit);
  *length = clamp(*length, 0, kEmuLimit);
}

void map_box(const Transform* transform, EmuBox* box) {
  for (; transform; transform = transform->outer) {
    map_axis(&box->x, &box->cx, transform->to.x, transform->to.cx, transform->from.x, transform->from.cx);
    map_axis(&box->y, &box->cy, transform->to.y, transform->to.cy, transform->from.y, transform->from.cy);
  }
}

enum class PhType : uint8_t { None, Title, CenteredTitle, Subtitle, Body, Dropped };
enum class Geometry : uint8_t { Rectangle, Ellipse, Line };

// What p:sp, p:cxnSp, p:pic and p:graphicFrame say about a shape, before it is one of the model's.
struct ShapeDraft {
  EmuBox box;
  ColorSpec fill, line, style_fill, style_line, font_color;
  int64_t line_width = 9525;   // EMU: three quarters of a point, the format's default
  StringView embed;            // the relationship of a picture's file
  uint32_t idx = 0;
  PhType placeholder = PhType::None;
  Geometry geometry = Geometry::Rectangle;
  FillKind fill_kind = FillKind::Unset, line_kind = FillKind::Unset;
  Anchor anchor = Anchor::Top;
  bool has_box = false, has_anchor = false, text_box = false, flip_h = false, flip_v = false;
  int64_t font_scale = 100000;   // a:normAutofit: thousandths of a percent
};

// At the Start of a:xfrm (p:xfrm of a graphic frame). `children` (may be null) gets a group's a:chOff and a:chExt.
void parse_xfrm(xml::Reader& reader, EmuBox* box, bool* has_box, bool* flip_h, bool* flip_v, EmuBox* children) {
  StringView value;
  if (flip_h) *flip_h = reader.attribute_local("flipH", &value) && is_true(value);
  if (flip_v) *flip_v = reader.attribute_local("flipV", &value) && is_true(value);
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    const bool child = reader.is("chOff") || reader.is("chExt");
    EmuBox* target = child ? children : box;
    if (!target) continue;
    int64_t a = 0, b = 0;
    if (reader.is("off") || reader.is("chOff")) {
      if (!reader.attribute_int("x", &a) || !reader.attribute_int("y", &b)) continue;
      target->x = clamp(a, -kEmuLimit, kEmuLimit);
      target->y = clamp(b, -kEmuLimit, kEmuLimit);
    } else if (reader.is("ext") || reader.is("chExt")) {
      if (!reader.attribute_int("cx", &a) || !reader.attribute_int("cy", &b)) continue;
      target->cx = clamp(a, 0, kEmuLimit);
      target->cy = clamp(b, 0, kEmuLimit);
      if (!child && has_box) *has_box = true;
    }
  }
}

// At the Start of p:nvSpPr, p:nvCxnSpPr, p:nvPicPr or p:nvGraphicFramePr.
void parse_non_visual(xml::Reader& reader, ShapeDraft* draft) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    StringView value;
    if (reader.is("cNvSpPr")) {
      draft->text_box = reader.attribute_local("txBox", &value) && is_true(value);
    } else if (reader.is("nvPr")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        if (!reader.is("ph")) continue;
        draft->placeholder = PhType::Body;
        if (reader.attribute_local("type", &value)) {
          constexpr StringView kDropped[] = {"dt", "ftr", "sldNum", "hdr", "sldImg"};
          for (const StringView& dropped : kDropped)
            if (value.equals(dropped)) draft->placeholder = PhType::Dropped;
          if (value.equals("title")) draft->placeholder = PhType::Title;
          else if (value.equals("ctrTitle")) draft->placeholder = PhType::CenteredTitle;
          else if (value.equals("subTitle")) draft->placeholder = PhType::Subtitle;
        }
        int64_t idx = 0;
        if (reader.attribute_int("idx", &idx)) draft->idx = static_cast<uint32_t>(clamp(idx, 0, 0xFFFFFFFFll));
      }
    }
  }
}

// At the Start of p:spPr.
void parse_shape_properties(xml::Reader& reader, ShapeDraft* draft) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    StringView value;
    if (reader.is("xfrm")) {
      parse_xfrm(reader, &draft->box, &draft->has_box, &draft->flip_h, &draft->flip_v, nullptr);
    } else if (reader.is("prstGeom")) {
      draft->geometry = Geometry::Rectangle;
      if (reader.attribute_local("prst", &value)) {
        if (value.equals("ellipse")) draft->geometry = Geometry::Ellipse;
        else if (value.equals("line") || contains_word(value, "connector")) draft->geometry = Geometry::Line;
      }
    } else if (reader.is("ln")) {
      int64_t width = 0;
      if (reader.attribute_int("w", &width)) draft->line_width = clamp(width, 0, kEmuLimit);
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) (void)parse_fill(reader, &draft->line_kind, &draft->line);
    } else {
      (void)parse_fill(reader, &draft->fill_kind, &draft->fill);
    }
  }
}

// At the Start of p:style: the colours of the theme's line, fill and font the shape refers to.
void parse_shape_style(xml::Reader& reader, ShapeDraft* draft) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    ColorSpec* target = reader.is("lnRef") ? &draft->style_line : reader.is("fillRef") ? &draft->style_fill : reader.is("fontRef") ? &draft->font_color : nullptr;
    if (!target) continue;
    int64_t index = 1;
    const bool none = !reader.is("fontRef") && reader.attribute_int("idx", &index) && index == 0;   // (the reference to "no style")
    ColorSpec color;
    if (parse_color_child(reader, &color) && !none) *target = color;
  }
}

// At the Start of a:bodyPr.
void parse_body_properties(xml::Reader& reader, ShapeDraft* draft) {
  StringView value;
  if (reader.attribute_local("anchor", &value)) {
    draft->anchor = value.equals("ctr") ? Anchor::Middle : value.equals("b") ? Anchor::Bottom : Anchor::Top;
    draft->has_anchor = true;
  }
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    int64_t scale = 0;
    if (reader.is("normAutofit") && percent_attribute(reader, "fontScale", &scale)) draft->font_scale = clamp(scale, 1000, 100000);
  }
}

// A placeholder of a layout or a master: what the slide's placeholder takes from it.
struct PlaceholderDef {
  ListStyle style;
  EmuBox box;
  uint32_t idx = 0;
  PhType type = PhType::Body;
  Anchor anchor = Anchor::Top;
  bool has_box = false, has_anchor = false;
};

// A layout or a master.
struct Sheet {
  explicit Sheet(allocators::IAllocator& allocator) : name(allocator), placeholders(allocator) {}
  String name;   // of the part
  List<PlaceholderDef> placeholders;
  ListStyle title, body, other;       // a master's p:txStyles
  ColorSpec background;
  ClrMap map;                         // a master's p:clrMap; a layout's own, if it has one
  const Sheet* master = nullptr;      // of a layout
  const Theme* theme = nullptr;       // of a master
};

constexpr bool is_title(PhType type) { return type == PhType::Title || type == PhType::CenteredTitle; }

// The placeholder of a layout that a slide's placeholder stands for: the title for a title; else the one of the same index, else of the
// same type.
const PlaceholderDef* find_in_layout(const Sheet* sheet, PhType type, uint32_t idx) {
  if (!sheet) return nullptr;
  const PlaceholderDef* same_type = nullptr;
  for (const PlaceholderDef& def : sheet->placeholders.view()) {
    if (is_title(type)) {
      if (is_title(def.type)) return &def;
      continue;
    }
    if (is_title(def.type) || def.type == PhType::Dropped) continue;
    if (def.idx == idx) return &def;
    if (def.type == type && !same_type) same_type = &def;
  }
  return same_type;
}

// The placeholder of a master: its title for a title, its body for everything else.
const PlaceholderDef* find_in_master(const Sheet* sheet, PhType type) {
  if (!sheet) return nullptr;
  for (const PlaceholderDef& def : sheet->placeholders.view())
    if (is_title(type) ? is_title(def.type) : def.type == PhType::Body) return &def;
  return nullptr;
}

// --- the package ------------------------------------------------------------------------------------------------------------------------

enum class RelKind : uint8_t { Other, OfficeDocument, Slide, Layout, Master, Theme, Notes, Image };

struct Relationship {
  explicit Relationship(allocators::IAllocator& allocator) : id(allocator), target(allocator) {}
  Relationship(Relationship&&) = default;
  Relationship& operator=(Relationship&&) = default;
  String id;
  String target;   // the part's name in the archive
  RelKind kind = RelKind::Other;
};

struct Relationships {
  explicit Relationships(allocators::IAllocator& allocator) : items(allocator) {}
  List<Relationship> items;
  const Relationship* by_id(StringView id) const {
    for (const Relationship& item : items.view())
      if (item.id.view().equals(id)) return &item;
    return nullptr;
  }
  const Relationship* first(RelKind kind) const {
    for (const Relationship& item : items.view())
      if (item.kind == kind) return &item;
    return nullptr;
  }
};

// The name of the part a relationship of `base` (a part's name; empty for the package itself) points at: `target` is relative to the
// part's folder, or with a leading '/' to the package. False if memory ran out.
[[nodiscard]] bool resolve_target(StringView base, StringView target, String* out) {
  out->clear();
  if (!target.starts_with('/')) {
    const uint64_t slash = base.rfind('/');
    if (slash != StringView::npos && !out->append(base.first(slash))) [[unlikely]] return false;
  }
  while (!target.empty()) {
    StringView segment;
    if (!target.next_token('/', &segment)) break;
    if (segment.empty() || segment.equals(".")) continue;
    if (segment.equals("..")) {
      const uint64_t slash = out->view().rfind('/');
      out->truncate(slash == StringView::npos ? 0 : slash);
      continue;
    }
    if (!out->empty() && !out->push_back('/')) [[unlikely]] return false;
    // (%20 and the like: a part's name is written as a URI)
    for (uint64_t i = 0; i < segment.size(); ++i) {
      char c = segment[i];
      if (c == '%' && segment.size() - i >= 3) {
        const auto hex = [](char d) -> int32_t {
          const uint8_t low = static_cast<uint8_t>(d | 0x20);
          return static_cast<uint8_t>(d - '0') < 10 ? d - '0' : static_cast<uint8_t>(low - 'a') < 6 ? low - 'a' + 10 : -1;
        };
        const int32_t high = hex(segment[i + 1]), low = hex(segment[i + 2]);
        if (high >= 0 && low >= 0 && (high | low) != 0) {
          c = static_cast<char>(high << 4 | low);
          i += 2;
        }
      }
      if (!out->push_back(c)) [[unlikely]] return false;
    }
  }
  return true;
}

// The name of the part that holds the relationships of `part` ("ppt/slides/slide1.xml" -> "ppt/slides/_rels/slide1.xml.rels").
[[nodiscard]] bool relationships_name(StringView part, String* out) {
  out->clear();
  const uint64_t slash = part.rfind('/');
  const StringView folder = slash == StringView::npos ? StringView() : part.first(slash + 1);
  const StringView file = slash == StringView::npos ? part : part.substr(slash + 1);
  return out->append(folder) && out->append("_rels/") && out->append(file) && out->append(".rels");
}

// Valid UTF-8 without control characters (but tab and, if `lines`, line feed), at most `limit` bytes: what the model's plain text is.
[[nodiscard]] bool append_clean(String* out, StringView text, uint64_t limit, bool lines) {
  for (uint64_t at = 0; at < text.size();) {
    const proofing::CodePoint c = proofing::decode_utf8(text, at);
    const StringView piece = c.valid ? text.substr(at, c.length) : StringView("\xEF\xBF\xBD");
    at += c.length;
    if (c.valid && ((c.value < 0x20 && c.value != '\t' && !(lines && c.value == '\n')) || c.value == 0x7F)) continue;
    if (piece.size() > limit - out->size()) break;
    if (!out->append(piece)) [[unlikely]] return false;
  }
  return true;
}

// --- reading ----------------------------------------------------------------------------------------------------------------------------

class PptxReader {
 public:
  PptxReader(NotingAllocator& scratch, ConstByteView data, Deck* out)
      : scratch_(scratch), deck_(*out), source_(data), zip_(scratch, source_), presentation_(scratch), slide_ids_(scratch), sheets_(scratch), themes_(scratch),
        pictures_(scratch), text_(scratch), name_(scratch) {}

  Status run();

 private:
  struct PictureEntry {
    explicit PictureEntry(allocators::IAllocator& allocator) : name(allocator) {}
    PictureEntry(PictureEntry&&) = default;
    PictureEntry& operator=(PictureEntry&&) = default;
    String name;
    SharedPointer<const Picture> picture;   // null: it did not decode
  };

  bool ok() const { return fatal_ == Status::Ok && !scratch_.failed(); }
  void fail(Status status) {
    if (fatal_ == Status::Ok) fatal_ = status;
  }
  // The status of a call into the model: what is not Ok ends the read.
  bool model(Status status) {
    if (status != Status::Ok) [[unlikely]] fail(status);
    return status == Status::Ok;
  }

  const media::ZipEntry* find_part(StringView name) const;
  [[nodiscard]] bool load_part(StringView name, uint64_t limit, ByteBuffer* out);
  void load_relationships(StringView part, Relationships* out);
  void read_presentation(xml::Reader& reader);
  const Theme* theme_for(StringView part);
  const Sheet* sheet_for(StringView part, bool master);
  void read_sheet(xml::Reader& reader, Sheet* sheet);
  void read_sheet_placeholder(xml::Reader& reader, Sheet* sheet);
  void read_background(xml::Reader& reader, ColorSpec* out);
  SharedPointer<const Picture> picture_for(StringView part);

  void read_slide(StringView part);
  void read_shapes(xml::Reader& reader, const Transform* transform, uint32_t nesting, bool group);
  void read_shape(xml::Reader& reader, const Transform* transform, bool connector);
  void read_picture(xml::Reader& reader, const Transform* transform);
  void read_frame(xml::Reader& reader, const Transform* transform);
  void read_table(xml::Reader& reader, Shape* shape);
  void read_text_body(xml::Reader& reader, ShapeDraft* draft, Shape** shape);
  void read_paragraph(xml::Reader& reader, const ShapeDraft& draft, const ListStyle& own, Shape* shape, bool first);
  void read_transition(xml::Reader& reader);
  void read_notes(StringView part);
  // At the Start of a:p: appends the paragraph's text, a line break as `line_break`.
  void append_plain_paragraph(xml::Reader& reader, String* out, char line_break);

  // What a paragraph of that level says by itself in this shape: the shape's own list style, then what its placeholder inherits.
  LevelStyle level_style(const ShapeDraft& draft, const ListStyle* own, uint32_t level) const;
  TextStyle text_style(const CharProps& props, int64_t font_scale) const;
  ParagraphStyle paragraph_style(const ParaProps& props, uint8_t own, uint32_t level) const;
  Shape* add_shape(const ShapeDraft& draft);
  // The draft's place, fill and outline go to the shape. False if the shape has no place: it is taken off the slide.
  bool finish_shape(const ShapeDraft& draft, const Transform* transform, ShapeKind kind, Shape* shape);
  bool color(const ColorSpec& spec, uint32_t* argb) const { return resolve_color(spec, context_, argb); }

  NotingAllocator& scratch_;
  Deck& deck_;
  media::MemoryZipSource source_;
  media::ZipReader zip_;
  ByteBuffer presentation_;         // the presentation part: slide_ids_ point into it
  List<StringView> slide_ids_;
  ListStyle default_style_;         // p:defaultTextStyle
  List<UniquePointer<Sheet>> sheets_;
  List<UniquePointer<Theme>> themes_;
  List<PictureEntry> pictures_;
  String text_, name_;              // room for a run's text and for a name
  uint64_t total_ = 0;              // bytes inflated so far
  uint64_t pixels_ = 0;             // of the pictures so far
  int64_t width_ = 0, height_ = 0;  // p:sldSz, EMU
  Status fatal_ = Status::Ok;
  bool is_presentation_ = false;

  // The slide being read.
  Slide* slide_ = nullptr;
  const Relationships* relationships_ = nullptr;
  const Sheet* layout_ = nullptr;
  const Sheet* master_ = nullptr;
  ColorContext context_;
  ClrMap slide_map_;
  bool has_transition_ = false;
};

const media::ZipEntry* PptxReader::find_part(StringView name) const {
  if (const media::ZipEntry* entry = zip_.find(name)) return entry;
  for (const media::ZipEntry& entry : zip_.entries())   // (some writers do not keep the case of a name)
    if (entry.name.view().equals_ignore_case(name)) return &entry;
  return nullptr;
}

bool PptxReader::load_part(StringView name, uint64_t limit, ByteBuffer* out) {
  out->clear();
  const media::ZipEntry* entry = find_part(name);
  if (!entry || entry->size > limit) return false;
  if (entry->size > kPptxMaxTotalBytes - total_) [[unlikely]] {
    fail(Status::TooLarge);
    return false;
  }
  if (!zip_.extract(*entry, limit, out)) {
    out->clear();
    return false;
  }
  total_ += entry->size;
  return true;
}

void PptxReader::load_relationships(StringView part, Relationships* out) {
  String name(scratch_);
  ByteBuffer bytes(scratch_);
  if (!relationships_name(part, &name) || !load_part(name.view(), kPptxMaxPartBytes, &bytes)) return;
  xml::Reader reader(bytes.view());
  String type(scratch_), raw(scratch_);
  while (reader.next() != xml::Event::Eof && ok()) {
    if (reader.event() != xml::Event::Start || !reader.is("Relationship")) continue;
    if (out->items.count() >= kPptxMaxRelationships) break;
    StringView id, target, kind, mode;
    if (!reader.attribute("Id", &id) || !reader.attribute("Target", &target) || !reader.attribute("Type", &kind)) continue;
    if (reader.attribute("TargetMode", &mode) && mode.equals("External")) continue;
    Relationship made(scratch_);
    type.clear();
    raw.clear();
    if (!xml::append_decoded(&made.id, id) || !xml::append_decoded(&type, kind) || !xml::append_decoded(&raw, target) ||
        !resolve_target(part, raw.view(), &made.target)) [[unlikely]]
      return;
    const uint64_t slash = type.view().rfind('/');
    const StringView last = slash == StringView::npos ? type.view() : type.view().substr(slash + 1);
    struct Known {
      StringView name;
      RelKind kind;
    };
    constexpr Known kKnown[] = {{"officeDocument", RelKind::OfficeDocument}, {"slide", RelKind::Slide},   {"slideLayout", RelKind::Layout}, {"slideMaster", RelKind::Master},
                                {"theme", RelKind::Theme},                   {"notesSlide", RelKind::Notes}, {"image", RelKind::Image}};
    for (const Known& known : kKnown)
      if (last.equals(known.name)) made.kind = known.kind;
    if (!out->items.push_back(util::move(made))) [[unlikely]] return;
  }
}

Status PptxReader::run() {
  if (!zip_.open()) return scratch_.failed() ? Status::OutOfMemory : Status::InvalidData;
  // The presentation part: the one the package's relationships name, or where it always is.
  String part(scratch_);
  {
    Relationships package(scratch_);
    load_relationships(StringView(), &package);
    const Relationship* document = package.first(RelKind::OfficeDocument);
    if (!(document && find_part(document->target.view()) ? part.assign(document->target.view()) : part.assign("ppt/presentation.xml"))) [[unlikely]]
      return Status::OutOfMemory;
  }
  if (!ok()) return scratch_.failed() ? Status::OutOfMemory : fatal_;
  const media::ZipEntry* entry = find_part(part.view());
  if (!entry) return Status::InvalidData;
  if (entry->size > kPptxMaxPartBytes) return Status::TooLarge;
  if (!load_part(part.view(), kPptxMaxPartBytes, &presentation_)) return scratch_.failed() ? Status::OutOfMemory : fatal_ != Status::Ok ? fatal_ : Status::InvalidData;
  {
    xml::Reader reader(presentation_.view());
    read_presentation(reader);
  }
  if (scratch_.failed()) return Status::OutOfMemory;
  if (!is_presentation_) return Status::InvalidData;
  if (slide_ids_.count() > Deck::kMaxSlides) return Status::TooLarge;

  Relationships relationships(scratch_);
  load_relationships(part.view(), &relationships);
  deck_.start(width_ > 0 ? static_cast<uint32_t>(emu_to_twips(width_)) : Deck::kDefaultWidth, height_ > 0 ? static_cast<uint32_t>(emu_to_twips(height_)) : Deck::kDefaultHeight);
  for (const StringView& id : slide_ids_.view()) {
    if (!ok()) break;
    name_.clear();
    if (!xml::append_decoded(&name_, id)) [[unlikely]] break;
    const Relationship* slide = relationships.by_id(name_.view());
    if (slide) read_slide(slide->target.view());
  }
  if (scratch_.failed()) return Status::OutOfMemory;
  if (fatal_ != Status::Ok) return fatal_;
  return deck_.finish() ? Status::Ok : Status::OutOfMemory;
}

void PptxReader::read_presentation(xml::Reader& reader) {
  // The root element, whatever comes before it.
  while (reader.next() != xml::Event::Eof && reader.event() != xml::Event::Start) {}
  if (reader.event() != xml::Event::Start || !reader.is("presentation")) return;
  is_presentation_ = true;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("sldIdLst")) {
      const uint32_t list = reader.depth();
      while (reader.next_child(list)) {
        StringView id;
        if (!reader.is("sldId") || !reader.attribute_local("id", &id)) continue;
        // (r:id, not the slide's own number "id": the one with a prefix)
        uint64_t cursor = 0;
        StringView name, value;
        bool found = false;
        while (reader.next_attribute(&cursor, &name, &value)) {
          if (name.contains(':') && xml::local_name(name).equals("id")) {
            found = true;
            break;
          }
        }
        if (!found) continue;
        if (slide_ids_.count() > Deck::kMaxSlides) return;   // (one too many is enough to know)
        if (!slide_ids_.push_back(value)) [[unlikely]] return;
      }
    } else if (reader.is("sldSz")) {
      int64_t cx = 0, cy = 0;
      if (reader.attribute_int("cx", &cx) && reader.attribute_int("cy", &cy)) {
        width_ = clamp(cx, 0, kEmuLimit);
        height_ = clamp(cy, 0, kEmuLimit);
      }
    } else if (reader.is("defaultTextStyle")) {
      parse_list_style(reader, &default_style_, &text_);
    }
  }
}

const Theme* PptxReader::theme_for(StringView part) {
  for (const UniquePointer<Theme>& theme : themes_.view())
    if (theme->name.view().equals(part)) return theme.get();
  if (themes_.count() >= kPptxMaxSheets) return nullptr;
  UniquePointer<Theme> made = UniquePointer<Theme>::make(scratch_, scratch_);
  if (!made || !made->name.assign(part) || !themes_.reserve(themes_.count() + 1)) [[unlikely]] return nullptr;
  Theme* theme = made.get();
  (void)themes_.push_back(util::move(made));   // (reserved)
  ByteBuffer bytes(scratch_);
  if (!load_part(part, kPptxMaxPartBytes, &bytes)) return theme;   // (the Office theme stands in for one that cannot be read)
  xml::Reader reader(bytes.view());
  while (reader.next() != xml::Event::Eof && ok()) {
    if (reader.event() != xml::Event::Start) continue;
    if (reader.is("clrScheme")) {
      const uint32_t depth = reader.depth();
      while (reader.next_child(depth)) {
        for (uint32_t slot = 0; slot < kThemeColors; ++slot) {
          ColorSpec spec;
          if (reader.is(kSlotNames[slot]) && parse_color_child(reader, &spec) && spec.kind == ColorSpec::Rgb) theme->colors[slot] = spec.value & 0xFFFFFF;
        }
      }
    } else if (reader.is("majorFont") || reader.is("minorFont")) {
      FontFamily* family = reader.is("majorFont") ? &theme->major : &theme->minor;
      const uint32_t depth = reader.depth();
      while (reader.next_child(depth)) {
        StringView value;
        if (!reader.is("latin") || !reader.attribute_local("typeface", &value)) continue;
        text_.clear();
        if (xml::append_decoded(&text_, value)) *family = family_of_name(text_.view());
      }
    } else if (reader.is("fmtScheme") || reader.is("objectDefaults") || reader.is("extraClrSchemeLst") || reader.is("extLst")) {
      reader.skip_element();
    }
  }
  return theme;
}

void PptxReader::read_background(xml::Reader& reader, ColorSpec* out) {
  // p:bg holds p:bgPr with a fill, or p:bgRef with the colour of the theme's fill it refers to.
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    if (reader.is("bgRef")) {
      ColorSpec spec;
      if (parse_color_child(reader, &spec)) *out = spec;
    } else if (reader.is("bgPr")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        FillKind kind = FillKind::Unset;
        ColorSpec spec;
        if (!parse_fill(reader, &kind, &spec)) continue;
        if (kind != FillKind::Color) {   // (a picture, a pattern without a colour, nothing: white)
          spec = ColorSpec();
          spec.kind = ColorSpec::Rgb;
          spec.value = 0xFFFFFF;
        }
        *out = spec;
      }
    }
  }
}

void PptxReader::read_sheet_placeholder(xml::Reader& reader, Sheet* sheet) {
  ShapeDraft draft;
  PlaceholderDef def;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    if (reader.is("nvSpPr")) {
      parse_non_visual(reader, &draft);
      if (draft.placeholder == PhType::None) return;
    } else if (reader.is("spPr")) {
      parse_shape_properties(reader, &draft);
    } else if (reader.is("txBody")) {
      const uint32_t body = reader.depth();
      while (reader.next_child(body)) {
        if (reader.is("bodyPr")) parse_body_properties(reader, &draft);
        else if (reader.is("lstStyle")) parse_list_style(reader, &def.style, &text_);
      }
    }
  }
  if (draft.placeholder == PhType::None || sheet->placeholders.count() >= kPptxMaxPlaceholders) return;
  def.box = draft.box;
  def.has_box = draft.has_box;
  def.idx = draft.idx;
  def.type = draft.placeholder;
  def.anchor = draft.anchor;
  def.has_anchor = draft.has_anchor;
  (void)sheet->placeholders.push_back(def);   // (a failure is noted by the allocator)
}

void PptxReader::read_sheet(xml::Reader& reader, Sheet* sheet) {
  while (reader.next() != xml::Event::Eof && reader.event() != xml::Event::Start) {}
  if (reader.event() != xml::Event::Start) return;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("cSld")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner) && ok()) {
        if (reader.is("bg")) {
          read_background(reader, &sheet->background);
        } else if (reader.is("spTree")) {
          const uint32_t tree = reader.depth();
          while (reader.next_child(tree) && ok())
            if (reader.is("sp")) read_sheet_placeholder(reader, sheet);
        }
      }
    } else if (reader.is("clrMap") || reader.is("clrMapOvr")) {
      // p:clrMap says the map in its attributes; p:clrMapOvr holds a:overrideClrMapping that does (or a:masterClrMapping: none).
      const bool direct = reader.is("clrMap");
      const uint32_t inner = reader.depth();
      for (bool more = direct || reader.next_child(inner); more; more = !direct && reader.next_child(inner)) {
        if (!direct && !reader.is("overrideClrMapping")) continue;
        for (uint32_t i = 0; i < 12; ++i) {
          StringView value;
          if (!reader.attribute_local(kMappedNames[i], &value)) continue;
          for (uint8_t slot = 0; slot < kThemeColors; ++slot)
            if (value.equals(kSlotNames[slot])) sheet->map.to[i] = slot;
        }
        sheet->map.given = true;
        if (direct) break;
      }
    } else if (reader.is("txStyles")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        ListStyle* style = reader.is("titleStyle") ? &sheet->title : reader.is("bodyStyle") ? &sheet->body : reader.is("otherStyle") ? &sheet->other : nullptr;
        if (style) parse_list_style(reader, style, &text_);
      }
    }
  }
}

const Sheet* PptxReader::sheet_for(StringView part, bool master) {
  for (const UniquePointer<Sheet>& sheet : sheets_.view())
    if (sheet->name.view().equals(part)) return sheet.get();
  if (sheets_.count() >= kPptxMaxSheets) return nullptr;
  UniquePointer<Sheet> made = UniquePointer<Sheet>::make(scratch_, scratch_);
  if (!made || !made->name.assign(part) || !sheets_.reserve(sheets_.count() + 1)) [[unlikely]] return nullptr;
  Sheet* sheet = made.get();
  (void)sheets_.push_back(util::move(made));   // (reserved)
  {
    ByteBuffer bytes(scratch_);
    if (!load_part(part, kPptxMaxPartBytes, &bytes)) return sheet;
    xml::Reader reader(bytes.view());
    read_sheet(reader, sheet);
  }
  Relationships relationships(scratch_);
  load_relationships(part, &relationships);
  if (master) {
    if (const Relationship* theme = relationships.first(RelKind::Theme)) sheet->theme = theme_for(theme->target.view());
  } else if (const Relationship* above = relationships.first(RelKind::Master)) {
    const Sheet* found = sheet_for(above->target.view(), true);
    if (found != sheet) sheet->master = found;
  }
  return sheet;
}

SharedPointer<const Picture> PptxReader::picture_for(StringView part) {
  for (const PictureEntry& entry : pictures_.view())
    if (entry.name.view().equals(part)) return entry.picture;
  if (pictures_.count() >= kPptxMaxPictures) return nullptr;
  PictureEntry made(scratch_);
  if (!made.name.assign(part)) [[unlikely]] return nullptr;
  {
    ByteBuffer bytes(scratch_);
    // (the pixels are the model's: they are allocated as the presentation is)
    if (load_part(part, kMaxPictureBytes, &bytes)) made.picture = load_picture(deck_.allocator(), bytes.view());
  }
  if (made.picture) {
    const uint64_t pixels = uint64_t{made.picture->image.width()} * made.picture->image.height();
    if (pixels > kPptxMaxPicturePixels - pixels_) made.picture = nullptr;
    else pixels_ += pixels;
  }
  SharedPointer<const Picture> result = made.picture;
  if (!pictures_.push_back(util::move(made))) [[unlikely]] return nullptr;
  return result;
}

// --- reading: a slide -------------------------------------------------------------------------------------------------------------------

void PptxReader::read_slide(StringView part) {
  ByteBuffer bytes(scratch_);
  if (!load_part(part, kPptxMaxPartBytes, &bytes)) return;   // (missing or damaged: the presentation opens without it)
  Relationships relationships(scratch_);
  load_relationships(part, &relationships);
  if (!ok()) return;

  layout_ = master_ = nullptr;
  if (const Relationship* layout = relationships.first(RelKind::Layout)) layout_ = sheet_for(layout->target.view(), false);
  if (layout_) master_ = layout_->master;
  relationships_ = &relationships;
  context_.theme = master_ ? master_->theme : nullptr;
  context_.map = layout_ && layout_->map.given ? &layout_->map : master_ && master_->map.given ? &master_->map : nullptr;
  has_transition_ = false;
  if (!ok()) return;

  slide_ = deck_.append_slide();
  if (!slide_) [[unlikely]] {
    fail(deck_.slide_count() >= Deck::kMaxSlides ? Status::TooLarge : Status::OutOfMemory);
    return;
  }
  ColorSpec background;
  // The slide's own colour map, if it has one, is said after the shapes that need it: it is looked for first.
  if (StringView(bytes.view()).contains("overrideClrMapping")) {
    xml::Reader reader(bytes.view());
    Sheet probe(scratch_);
    read_sheet(reader, &probe);   // (only its map is wanted; a slide's shapes that are placeholders cost a little work here)
    if (probe.map.given) {
      slide_map_ = probe.map;
      context_.map = &slide_map_;
    }
  }
  xml::Reader reader(bytes.view());
  while (reader.next() != xml::Event::Eof && reader.event() != xml::Event::Start) {}
  if (reader.event() == xml::Event::Start) {
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth) && ok()) {
      if (reader.is("cSld")) {
        const uint32_t inner = reader.depth();
        while (reader.next_child(inner) && ok()) {
          if (reader.is("bg")) read_background(reader, &background);
          else if (reader.is("spTree")) read_shapes(reader, nullptr, 0, false);
        }
      } else if (reader.is("transition")) {
        read_transition(reader);
      } else if (reader.is("AlternateContent")) {   // (a transition newer than the format's first edition, with an older one to fall back to)
        const uint32_t inner = reader.depth();
        while (reader.next_child(inner)) {
          const uint32_t choice = reader.depth();
          while (reader.next_child(choice))
            if (reader.is("transition")) read_transition(reader);
        }
      }
    }
  }
  if (!ok()) return;
  uint32_t argb = 0;
  if (color(background, &argb) || (layout_ && color(layout_->background, &argb)) || (master_ && color(master_->background, &argb))) slide_->background = argb | 0xFF000000u;
  if (const Relationship* notes = relationships.first(RelKind::Notes)) read_notes(notes->target.view());
  relationships_ = nullptr;
}

void PptxReader::read_transition(xml::Reader& reader) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    if (has_transition_ || reader.is("extLst") || reader.is("sndAc")) continue;
    struct Effect {
      StringView name;
      Transition transition;
    };
    constexpr Effect kEffects[] = {{"fade", Transition::Fade},   {"dissolve", Transition::Fade}, {"push", Transition::Push},  {"cover", Transition::Push},
                                   {"pull", Transition::Push},   {"wipe", Transition::Wipe},     {"split", Transition::Wipe}, {"blinds", Transition::Wipe},
                                   {"strips", Transition::Wipe}};
    slide_->transition = Transition::Fade;   // (an effect the model has no like of)
    for (const Effect& effect : kEffects)
      if (reader.is(effect.name)) slide_->transition = effect.transition;
    has_transition_ = true;
  }
}

void PptxReader::append_plain_paragraph(xml::Reader& reader, String* out, char line_break) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("br")) {
      (void)out->push_back(line_break);
    } else if (reader.is("r") || reader.is("fld")) {
      const uint32_t run = reader.depth();
      while (reader.next_child(run))
        if (reader.is("t")) (void)reader.read_text(out);
    }
  }
}

void PptxReader::read_notes(StringView part) {
  ByteBuffer bytes(scratch_);
  if (!load_part(part, kPptxMaxPartBytes, &bytes)) return;
  xml::Reader reader(bytes.view());
  String notes(scratch_);
  bool found = false;
  // The text of the first shape that is the body placeholder, wherever in the part it stands.
  while (!found && ok() && reader.next() != xml::Event::Eof) {
    if (reader.event() != xml::Event::Start || !reader.is("sp")) continue;
    bool body = false;
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth) && ok()) {
      if (reader.is("nvSpPr")) {
        // (the body, not the picture of the slide, the date, the page number)
        const uint32_t inner = reader.depth();
        while (reader.next_child(inner)) {
          if (!reader.is("nvPr")) continue;
          const uint32_t properties = reader.depth();
          while (reader.next_child(properties)) {
            StringView type;
            body |= reader.is("ph") && reader.attribute_local("type", &type) && type.equals("body");
          }
        }
      } else if (reader.is("txBody") && body) {
        found = true;
        bool first = true;
        const uint32_t inner = reader.depth();
        while (reader.next_child(inner) && ok() && notes.size() <= Slide::kMaxNotesBytes) {
          if (!reader.is("p")) continue;
          if (!first) (void)notes.push_back('\n');
          first = false;
          append_plain_paragraph(reader, &notes, '\n');
        }
      }
    }
  }
  if (!ok()) return;
  slide_->notes.clear();
  if (!append_clean(&slide_->notes, notes.view(), Slide::kMaxNotesBytes, true)) [[unlikely]] fail(Status::OutOfMemory);
}

// --- reading: shapes --------------------------------------------------------------------------------------------------------------------

void PptxReader::read_shapes(xml::Reader& reader, const Transform* transform, uint32_t nesting, bool group) {
  Transform own;   // of this group, once its p:grpSpPr is read
  own.outer = transform;
  const Transform* inside = transform;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("sp")) {
      read_shape(reader, inside, false);
    } else if (reader.is("cxnSp")) {
      read_shape(reader, inside, true);
    } else if (reader.is("pic")) {
      read_picture(reader, inside);
    } else if (reader.is("graphicFrame")) {
      read_frame(reader, inside);
    } else if (reader.is("grpSp")) {
      if (nesting < kPptxMaxGroupDepth) read_shapes(reader, inside, nesting + 1, true);
    } else if (reader.is("grpSpPr") && group) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        if (!reader.is("xfrm")) continue;
        bool has_box = false;
        parse_xfrm(reader, &own.to, &has_box, nullptr, nullptr, &own.from);
        if (has_box) inside = &own;
      }
    } else if (reader.is("AlternateContent") && nesting < kPptxMaxGroupDepth) {
      // The first of mc:Choice and mc:Fallback that gives a shape: the newer form if this reader can take it, else what stands in for it.
      const uint32_t before = slide_->shape_count();
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner) && ok())
        if (slide_->shape_count() == before) read_shapes(reader, inside, nesting + 1, false);
    }
  }
}

LevelStyle PptxReader::level_style(const ShapeDraft& draft, const ListStyle* own, uint32_t level) const {
  LevelStyle style;
  if (own) style = own->level[level];
  const bool placeholder = draft.placeholder != PhType::None && draft.placeholder != PhType::Dropped;
  if (placeholder) {
    if (const PlaceholderDef* def = find_in_layout(layout_, draft.placeholder, draft.idx)) style.inherit(def->style.level[level]);
    if (const PlaceholderDef* def = find_in_master(master_, draft.placeholder)) style.inherit(def->style.level[level]);
  } else if (draft.font_color.kind != ColorSpec::None && !(style.character.has & CharProps::kColor)) {
    style.character.color = draft.font_color;   // (the font colour of the shape's style)
    style.character.has |= CharProps::kColor;
  }
  if (master_) style.inherit(!placeholder ? master_->other.level[level] : is_title(draft.placeholder) ? master_->title.level[level] : master_->body.level[level]);
  style.inherit(default_style_.level[level]);
  if (!(style.character.has & CharProps::kFont)) style.character.font = is_title(draft.placeholder) ? FontRef::Major : FontRef::Minor;
  return style;
}

TextStyle PptxReader::text_style(const CharProps& props, int64_t font_scale) const {
  TextStyle style;
  // (hundredths of a point, scaled, to half points)
  style.size = static_cast<uint16_t>(clamp((int64_t{props.size} * font_scale / 100000 + 25) / 50, TextStyle::kMinSize, TextStyle::kMaxSize));
  uint32_t argb = 0;
  if ((props.has & CharProps::kColor) && color(props.color, &argb)) style.color = argb | 0xFF000000u;
  switch (props.font) {
    case FontRef::Major: style.family = context_.theme ? context_.theme->major : FontFamily::Sans; break;
    case FontRef::Minor: style.family = context_.theme ? context_.theme->minor : FontFamily::Sans; break;
    default: style.family = static_cast<FontFamily>(props.font); break;
  }
  style.flags = props.flags;
  return style;
}

ParagraphStyle PptxReader::paragraph_style(const ParaProps& props, uint8_t own, uint32_t level) const {
  ParagraphStyle style;
  style.alignment = props.alignment;
  style.list = props.list;
  style.line_spacing = props.line_spacing;
  style.space_after = props.space_after;
  const bool listed = props.list != ListKind::None;
  if (own & ParaProps::kMargin) {
    // The paragraph says its own margin: that is where it stands. A list's bullet hangs before its text, so its indent is part of the margin.
    const int64_t indent = emu_to_twips(props.indent), margin = emu_to_twips(props.margin);
    style.left_indent = static_cast<uint16_t>(clamp(listed && indent < 0 ? margin + indent : margin, 0, ParagraphStyle::kMaxIndent));
    if (!listed) style.first_indent = static_cast<int16_t>(clamp(indent, -int64_t{style.left_indent}, ParagraphStyle::kMaxIndent));
  } else {
    // Its level's margin is the template's: the level is what the paragraph means.
    const uint32_t indent = level * ParagraphStyle::kIndentStep;
    style.left_indent = static_cast<uint16_t>(indent < ParagraphStyle::kMaxIndent ? indent : ParagraphStyle::kMaxIndent);
    if (!listed && (own & ParaProps::kIndent)) style.first_indent = static_cast<int16_t>(clamp(emu_to_twips(props.indent), -int64_t{style.left_indent}, ParagraphStyle::kMaxIndent));
  }
  return style;
}

Shape* PptxReader::add_shape(const ShapeDraft& draft) {
  if (slide_->shape_count() >= Slide::kMaxShapes) [[unlikely]] {
    fail(Status::TooLarge);
    return nullptr;
  }
  // (what is typed into a shape that has no text yet: what its first level says)
  const LevelStyle level = level_style(draft, nullptr, 0);
  Shape* shape = slide_->add_shape(ShapeKind::TextBox, Box(), text_style(level.character, draft.font_scale), paragraph_style(level.paragraph, 0, 0));
  if (!shape) [[unlikely]] fail(Status::OutOfMemory);
  return shape;
}

bool PptxReader::finish_shape(const ShapeDraft& draft, const Transform* transform, ShapeKind kind, Shape* shape) {
  EmuBox box = draft.box;
  bool has_box = draft.has_box;
  Anchor anchor = draft.anchor;
  bool has_anchor = draft.has_anchor;
  if (draft.placeholder != PhType::None) {
    // What the placeholder does not say itself is what its layout's says, and then its master's.
    const PlaceholderDef* defs[2] = {find_in_layout(layout_, draft.placeholder, draft.idx), find_in_master(master_, draft.placeholder)};
    for (const PlaceholderDef* def : defs) {
      if (!def) continue;
      if (!has_box && def->has_box) {
        box = def->box;
        has_box = true;
      }
      if (!has_anchor && def->has_anchor) {
        anchor = def->anchor;
        has_anchor = true;
      }
    }
  }
  if (!has_box) {
    (void)slide_->remove_shape(shape->id);
    return false;
  }
  map_box(transform, &box);
  shape->kind = kind;
  shape->box.x = static_cast<int32_t>(emu_to_twips(box.x));
  shape->box.y = static_cast<int32_t>(emu_to_twips(box.y));
  shape->box.width = static_cast<uint32_t>(emu_to_twips(box.cx));
  shape->box.height = static_cast<uint32_t>(emu_to_twips(box.cy));
  if (kind != ShapeKind::Line) {
    if (shape->box.width < Shape::kMinSize) shape->box.width = Shape::kMinSize;
    if (shape->box.height < Shape::kMinSize) shape->box.height = Shape::kMinSize;
  }
  shape->flip_h = kind == ShapeKind::Line && draft.flip_h;
  shape->flip_v = kind == ShapeKind::Line && draft.flip_v;
  shape->anchor = shape->has_text_body() ? anchor : Anchor::Top;
  shape->placeholder = kind != ShapeKind::TextBox                  ? Placeholder::None
                       : is_title(draft.placeholder)               ? Placeholder::Title
                       : draft.placeholder == PhType::Subtitle     ? Placeholder::Subtitle
                       : draft.placeholder == PhType::Body         ? Placeholder::Body
                                                                   : Placeholder::None;
  // The fill and the outline: the shape's own, else those its style refers to.
  uint32_t argb = 0;
  shape->fill = 0;
  if (kind != ShapeKind::Line && kind != ShapeKind::Picture) {
    if (draft.fill_kind == FillKind::Color ? color(draft.fill, &argb) : draft.fill_kind == FillKind::Unset && color(draft.style_fill, &argb)) shape->fill = argb;
  }
  shape->line = 0;
  if (draft.line_kind == FillKind::Color ? color(draft.line, &argb) : draft.line_kind == FillKind::Unset && color(draft.style_line, &argb)) shape->line = argb;
  if ((shape->fill >> 24) == 0) shape->fill = 0;
  if ((shape->line >> 24) == 0) shape->line = 0;
  shape->line_width = static_cast<uint16_t>(clamp(emu_to_twips(draft.line_width), 1, Shape::kMaxLineWidth));
  shape->text.mark_saved();
  return true;
}

void PptxReader::read_shape(xml::Reader& reader, const Transform* transform, bool connector) {
  ShapeDraft draft;
  Shape* shape = nullptr;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("nvSpPr") || reader.is("nvCxnSpPr")) {
      parse_non_visual(reader, &draft);
      if (draft.placeholder == PhType::Dropped) {   // (the date, the footer, the slide number: not the slide's content)
        if (shape) (void)slide_->remove_shape(shape->id);
        return;
      }
    } else if (reader.is("spPr")) {
      parse_shape_properties(reader, &draft);
    } else if (reader.is("style")) {
      parse_shape_style(reader, &draft);
    } else if (reader.is("txBody") && !connector && draft.geometry != Geometry::Line) {
      read_text_body(reader, &draft, &shape);
    }
  }
  if (!ok()) return;
  const bool line = connector || draft.geometry == Geometry::Line;
  const ShapeKind kind = line                                                       ? ShapeKind::Line
                         : draft.geometry == Geometry::Ellipse                      ? ShapeKind::Ellipse
                         : draft.text_box || draft.placeholder != PhType::None      ? ShapeKind::TextBox
                                                                                    : ShapeKind::Rectangle;
  if (!shape) shape = add_shape(draft);
  if (shape) (void)finish_shape(draft, transform, kind, shape);
}

void PptxReader::read_picture(xml::Reader& reader, const Transform* transform) {
  ShapeDraft draft;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("nvPicPr")) {
      parse_non_visual(reader, &draft);
    } else if (reader.is("spPr")) {
      parse_shape_properties(reader, &draft);
    } else if (reader.is("style")) {
      parse_shape_style(reader, &draft);
    } else if (reader.is("blipFill")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner))
        if (reader.is("blip")) (void)reader.attribute_local("embed", &draft.embed);
    }
  }
  if (!ok() || draft.embed.empty() || !relationships_) return;
  name_.clear();
  if (!xml::append_decoded(&name_, draft.embed)) [[unlikely]] return;
  const Relationship* relationship = relationships_->by_id(name_.view());
  if (!relationship) return;
  SharedPointer<const Picture> picture = picture_for(relationship->target.view());
  if (!picture || !ok()) return;   // (a picture that does not decode is left out)
  draft.fill_kind = FillKind::None;
  if (draft.placeholder == PhType::Dropped) draft.placeholder = PhType::None;
  Shape* shape = add_shape(draft);
  if (shape && finish_shape(draft, transform, ShapeKind::Picture, shape)) shape->picture = picture;
}

void PptxReader::read_table(xml::Reader& reader, Shape* shape) {
  const ShapeDraft plain;
  const TextStyle style = text_style(level_style(plain, nullptr, 0).character, 100000);
  bool first_row = true;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (!reader.is("tr")) continue;
    // A row is a paragraph, its cells stand a tab apart; the paragraphs of a cell stand a space apart.
    text_.clear();
    bool first_cell = true;
    const uint32_t row = reader.depth();
    while (reader.next_child(row) && ok()) {
      if (!reader.is("tc")) continue;
      if (!first_cell) (void)text_.push_back('\t');
      first_cell = false;
      bool first_paragraph = true;
      const uint32_t cell = reader.depth();
      while (reader.next_child(cell) && ok()) {
        if (!reader.is("txBody")) continue;
        const uint32_t body = reader.depth();
        while (reader.next_child(body) && ok()) {
          if (!reader.is("p")) continue;
          if (!first_paragraph) (void)text_.push_back(' ');
          first_paragraph = false;
          append_plain_paragraph(reader, &text_, ' ');
        }
      }
    }
    if (!ok()) return;
    if (!first_row && !model(shape->text.append_paragraph(style, ParagraphStyle()))) [[unlikely]] return;
    first_row = false;
    if (!model(shape->text.append_text(text_.view(), style))) [[unlikely]] return;
  }
}

void PptxReader::read_frame(xml::Reader& reader, const Transform* transform) {
  ShapeDraft draft;
  Shape* shape = nullptr;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("xfrm")) {
      parse_xfrm(reader, &draft.box, &draft.has_box, nullptr, nullptr, nullptr);
    } else if (reader.is("graphic")) {
      const uint32_t graphic = reader.depth();
      while (reader.next_child(graphic) && ok()) {
        if (!reader.is("graphicData")) continue;
        const uint32_t data = reader.depth();
        while (reader.next_child(data) && ok()) {
          if (!reader.is("tbl") || shape) continue;   // (a chart, a diagram, an embedded object: passed over)
          shape = add_shape(draft);
          if (shape) read_table(reader, shape);
        }
      }
    }
  }
  if (shape && ok()) (void)finish_shape(draft, transform, ShapeKind::TextBox, shape);
}

void PptxReader::read_text_body(xml::Reader& reader, ShapeDraft* draft, Shape** shape) {
  ListStyle own;
  bool first = true;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("bodyPr")) {
      parse_body_properties(reader, draft);
    } else if (reader.is("lstStyle")) {
      parse_list_style(reader, &own, &text_);
    } else if (reader.is("p")) {
      if (!*shape) *shape = add_shape(*draft);
      if (!*shape) return;
      read_paragraph(reader, *draft, own, *shape, first);
      first = false;
    }
  }
}

void PptxReader::read_paragraph(xml::Reader& reader, const ShapeDraft& draft, const ListStyle& own, Shape* shape, bool first) {
  wordprocessor::Document& text = shape->text;
  ParaProps paragraph;
  CharProps end;
  LevelStyle level;
  uint32_t level_number = 0;
  bool started = false, empty = true;
  // The paragraph starts in the document when its first content comes (its a:pPr stands before it), or at its end.
  const auto start = [&]() {
    if (started) return true;
    started = true;
    const uint8_t said = paragraph.has;
    level = level_style(draft, &own, level_number);
    paragraph.inherit(level.paragraph);
    const ParagraphStyle style = paragraph_style(paragraph, said, level_number);
    if (first) {
      text.set_last_paragraph_style(style);
      return true;
    }
    return model(text.append_paragraph(text_style(level.character, draft.font_scale), style));
  };
  const auto run_style = [&](CharProps props) {
    props.inherit(level.character);
    return text_style(props, draft.font_scale);
  };
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("pPr") && !started) {
      int64_t number = 0;
      if (reader.attribute_int("lvl", &number)) level_number = static_cast<uint32_t>(clamp(number, 0, kLevels - 1));
      parse_para_props(reader, &paragraph, nullptr, &text_);
    } else if (reader.is("r") || reader.is("fld") || reader.is("br")) {
      if (!start()) [[unlikely]] return;
      const bool line_break = reader.is("br");
      CharProps props;
      text_.clear();
      const uint32_t run = reader.depth();
      while (reader.next_child(run) && ok()) {
        if (reader.is("rPr")) parse_char_props(reader, &props, &name_);
        else if (reader.is("t") && !line_break) (void)reader.read_text(&text_);
      }
      if (!ok()) return;
      const StringView content = line_break ? StringView(wordprocessor::kLineBreak) : text_.view();
      if (content.empty()) continue;
      if (!model(text.append_text(content, run_style(props)))) [[unlikely]] return;
      empty = false;
    } else if (reader.is("endParaRPr")) {
      parse_char_props(reader, &end, &name_);
    }
  }
  if (!ok() || !start()) return;
  if (empty) text.set_last_empty_style(run_style(end));
}

// --- writing ----------------------------------------------------------------------------------------------------------------------------

constexpr StringView kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n";
constexpr StringView kNamespaces =
    " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
    " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
constexpr StringView kRelationshipsHead = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
constexpr StringView kOfficeRelationship = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";
constexpr StringView kPresentationType = "application/vnd.openxmlformats-officedocument.presentationml.";
// The group every shape tree starts with (it stands for the tree itself).
constexpr StringView kTreeHead =
    "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/>"
    "<a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";
constexpr StringView kColorMap =
    "<p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\""
    " accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>";
constexpr StringView kMasterColorMap = "<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>";
constexpr StringView kThemeBackground = "<p:bg><p:bgRef idx=\"1001\"><a:schemeClr val=\"bg1\"/></p:bgRef></p:bg>";
constexpr StringView kRectangle = "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>";

// A whole theme: the colours of the Office theme, the system's sans serif font for headings and text, and the three fills, lines, effects
// and background fills a theme must have (plain ones).
constexpr StringView kTheme =
    "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"Office Theme\"><a:themeElements><a:clrScheme name=\"Office\">"
    "<a:dk1><a:sysClr val=\"windowText\" lastClr=\"000000\"/></a:dk1><a:lt1><a:sysClr val=\"window\" lastClr=\"FFFFFF\"/></a:lt1>"
    "<a:dk2><a:srgbClr val=\"44546A\"/></a:dk2><a:lt2><a:srgbClr val=\"E7E6E6\"/></a:lt2><a:accent1><a:srgbClr val=\"4472C4\"/></a:accent1>"
    "<a:accent2><a:srgbClr val=\"ED7D31\"/></a:accent2><a:accent3><a:srgbClr val=\"A5A5A5\"/></a:accent3><a:accent4><a:srgbClr val=\"FFC000\"/></a:accent4>"
    "<a:accent5><a:srgbClr val=\"5B9BD5\"/></a:accent5><a:accent6><a:srgbClr val=\"70AD47\"/></a:accent6><a:hlink><a:srgbClr val=\"0563C1\"/></a:hlink>"
    "<a:folHlink><a:srgbClr val=\"954F72\"/></a:folHlink></a:clrScheme><a:fontScheme name=\"Office\">"
    "<a:majorFont><a:latin typeface=\"Arial\" panose=\"020B0604020202020204\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:majorFont>"
    "<a:minorFont><a:latin typeface=\"Arial\" panose=\"020B0604020202020204\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:minorFont></a:fontScheme>"
    "<a:fmtScheme name=\"Office\"><a:fillStyleLst><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
    "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:fillStyleLst><a:lnStyleLst>"
    "<a:ln w=\"6350\" cap=\"flat\" cmpd=\"sng\" algn=\"ctr\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:prstDash val=\"solid\"/><a:miter lim=\"800000\"/></a:ln>"
    "<a:ln w=\"12700\" cap=\"flat\" cmpd=\"sng\" algn=\"ctr\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:prstDash val=\"solid\"/><a:miter lim=\"800000\"/></a:ln>"
    "<a:ln w=\"19050\" cap=\"flat\" cmpd=\"sng\" algn=\"ctr\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:prstDash val=\"solid\"/><a:miter lim=\"800000\"/></a:ln>"
    "</a:lnStyleLst><a:effectStyleLst><a:effectStyle><a:effectLst/></a:effectStyle><a:effectStyle><a:effectLst/></a:effectStyle>"
    "<a:effectStyle><a:effectLst/></a:effectStyle></a:effectStyleLst><a:bgFillStyleLst><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
    "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:bgFillStyleLst></a:fmtScheme>"
    "</a:themeElements><a:objectDefaults/><a:extraClrSchemeLst/></a:theme>";

// The fonts written for the three families: ones every program that opens the file has, or has a like of.
constexpr StringView kFontNames[3] = {"Arial", "Times New Roman", "Courier New"};

// An XML part as it is written: appending goes on after a failure and does nothing, so only the end needs a look.
class Part {
 public:
  explicit Part(allocators::IAllocator& allocator) : text_(allocator) {}
  Part& raw(StringView text) {
    ok_ = ok_ && text_.append(text);
    return *this;
  }
  Part& num(int64_t value) {
    ok_ = ok_ && text_.append_int(value);
    return *this;
  }
  // Text between tags, and an attribute's value: what comes from the model goes through these.
  Part& esc(StringView text) {
    ok_ = ok_ && xml::append_escaped(&text_, text, false);
    return *this;
  }
  Part& att(StringView text) {
    ok_ = ok_ && xml::append_escaped(&text_, text, true);
    return *this;
  }
  // A colour's "RRGGBB".
  Part& hex(uint32_t rgb) {
    constexpr char kDigits[] = "0123456789ABCDEF";
    char digits[6];
    for (uint32_t i = 0; i < 6; ++i) digits[i] = kDigits[(rgb >> (20 - 4 * i)) & 0xF];
    return raw(StringView(digits, 6));
  }
  void clear() { text_.clear(); }
  bool ok() const { return ok_; }
  ConstByteView bytes() const { return text_.view().bytes(); }

 private:
  String text_;
  bool ok_ = true;
};

constexpr int64_t emu(int64_t twips) { return twips * kEmuPerTwip; }

void put_fill(Part& part, uint32_t argb) {
  const uint32_t alpha = argb >> 24;
  if (alpha == 0) {
    part.raw("<a:noFill/>");
    return;
  }
  part.raw("<a:solidFill><a:srgbClr val=\"").hex(argb);
  if (alpha == 255) part.raw("\"/>");
  else part.raw("\"><a:alpha val=\"").num((int64_t{alpha} * 100000 + 127) / 255).raw("\"/></a:srgbClr>");
  part.raw("</a:solidFill>");
}

void put_xfrm(Part& part, const Box& box, bool flip_h, bool flip_v) {
  part.raw("<a:xfrm");
  if (flip_h) part.raw(" flipH=\"1\"");
  if (flip_v) part.raw(" flipV=\"1\"");
  part.raw("><a:off x=\"").num(emu(box.x)).raw("\" y=\"").num(emu(box.y)).raw("\"/><a:ext cx=\"").num(emu(box.width)).raw("\" cy=\"").num(emu(box.height)).raw("\"/></a:xfrm>");
}

void put_outline(Part& part, const Shape& shape) {
  part.raw("<a:ln w=\"").num(emu(shape.line_width)).raw("\">");
  put_fill(part, shape.line);
  part.raw("</a:ln>");
}

// a:rPr or a:endParaRPr: everything the style holds, said outright.
void put_run_properties(Part& part, StringView tag, const TextStyle& style) {
  part.raw("<").raw(tag).raw(" lang=\"en-US\" sz=\"").num(int64_t{style.size} * 50).raw(style.bold() ? "\" b=\"1\"" : "\" b=\"0\"").raw(style.italic() ? " i=\"1\"" : " i=\"0\"");
  part.raw(style.underline() ? " u=\"sng\"" : " u=\"none\"").raw(style.strike() ? " strike=\"sngStrike\"" : " strike=\"noStrike\"").raw(" dirty=\"0\"><a:solidFill><a:srgbClr val=\"");
  const StringView font = kFontNames[static_cast<uint32_t>(style.family) % 3];
  part.hex(style.color).raw("\"/></a:solidFill><a:latin typeface=\"").raw(font).raw("\"/><a:cs typeface=\"").raw(font).raw("\"/></").raw(tag).raw(">");
}

void put_paragraph(Part& part, const wordprocessor::Paragraph& paragraph) {
  const ParagraphStyle& style = paragraph.style();
  const bool listed = style.list != ListKind::None;
  // (a list's bullet hangs in a quarter inch before its text)
  constexpr int64_t kHanging = 360;
  const int64_t margin = style.left_indent + (listed ? kHanging : 0);
  const int64_t indent = listed ? -kHanging : clamp(style.first_indent, -margin, ParagraphStyle::kMaxIndent);
  constexpr StringView kAlignments[] = {"l", "ctr", "r", "just"};
  const int64_t level = style.left_indent / ParagraphStyle::kIndentStep;
  part.raw("<a:p><a:pPr marL=\"").num(emu(margin)).raw("\" indent=\"").num(emu(indent)).raw("\" lvl=\"").num(level < 8 ? level : 8);
  part.raw("\" algn=\"").raw(kAlignments[static_cast<uint32_t>(style.alignment) & 3]).raw("\"><a:lnSpc><a:spcPct val=\"").num(int64_t{style.line_spacing} * 1000);
  part.raw("\"/></a:lnSpc><a:spcBef><a:spcPts val=\"0\"/></a:spcBef><a:spcAft><a:spcPts val=\"").num(int64_t{style.space_after} * 5).raw("\"/></a:spcAft>");
  part.raw(style.list == ListKind::Bullet   ? "<a:buFont typeface=\"Arial\"/><a:buChar char=\"&#8226;\"/>"
           : style.list == ListKind::Number ? "<a:buFont typeface=\"+mj-lt\"/><a:buAutoNum type=\"arabicPeriod\"/>"
                                            : "<a:buNone/>");
  part.raw("</a:pPr>");
  const StringView text = paragraph.text();
  if (text.empty()) {
    put_run_properties(part, "a:endParaRPr", paragraph.style_at(0));
  } else {
    uint32_t start = 0;
    for (const wordprocessor::Run& run : paragraph.runs()) {
      StringView rest = text.substr(start, run.end - start);
      start = run.end;
      // A soft line break is an element of its own between the runs.
      while (!rest.empty()) {
        const uint64_t at = rest.find(StringView(wordprocessor::kLineBreak));
        const StringView piece = at == StringView::npos ? rest : rest.first(at);
        if (!piece.empty()) {
          part.raw("<a:r>");
          put_run_properties(part, "a:rPr", run.style);
          part.raw("<a:t>").esc(piece).raw("</a:t></a:r>");
        }
        if (at == StringView::npos) break;
        part.raw("<a:br>");
        put_run_properties(part, "a:rPr", run.style);
        part.raw("</a:br>");
        rest = rest.substr(at + 3);
      }
    }
  }
  part.raw("</a:p>");
}

void put_text_body(Part& part, const Shape& shape) {
  constexpr StringView kAnchors[] = {"t", "ctr", "b"};
  part.raw("<p:txBody><a:bodyPr wrap=\"square\" lIns=\"").num(emu(Shape::kTextInsetX)).raw("\" tIns=\"").num(emu(Shape::kTextInsetY)).raw("\" rIns=\"").num(emu(Shape::kTextInsetX));
  part.raw("\" bIns=\"").num(emu(Shape::kTextInsetY)).raw("\" rtlCol=\"0\" anchor=\"").raw(kAnchors[static_cast<uint32_t>(shape.anchor) % 3]).raw("\"><a:noAutofit/></a:bodyPr><a:lstStyle/>");
  for (uint32_t i = 0; i < shape.text.paragraph_count(); ++i) put_paragraph(part, shape.text.paragraph(i));
  if (shape.text.paragraph_count() == 0) part.raw("<a:p/>");
  part.raw("</p:txBody>");
}

// The layout whose placeholders a slide's are: the one that has a body if the slide has; the title slide for a subtitle.
SlideLayout layout_of(const Slide& slide) {
  bool title = false, subtitle = false, body = false;
  for (uint32_t i = 0; i < slide.shape_count(); ++i) {
    const Shape& shape = slide.shape(i);
    if (shape.kind != ShapeKind::TextBox) continue;
    title |= shape.placeholder == Placeholder::Title;
    subtitle |= shape.placeholder == Placeholder::Subtitle;
    body |= shape.placeholder == Placeholder::Body;
  }
  return body ? SlideLayout::TitleAndContent : subtitle ? SlideLayout::Title : title ? SlideLayout::TitleOnly : SlideLayout::Blank;
}

// What a layout holds for each kind of placeholder (null: it has none; the shape is then written as a plain text box).
constexpr const char* kPlaceholderTags[4][4] = {
    // None, Title, Subtitle, Body
    {nullptr, "<p:ph type=\"ctrTitle\"/>", "<p:ph type=\"subTitle\" idx=\"1\"/>", nullptr},   // Title
    {nullptr, "<p:ph type=\"title\"/>", nullptr, "<p:ph idx=\"1\"/>"},                       // TitleAndContent
    {nullptr, "<p:ph type=\"title\"/>", nullptr, nullptr},                                     // TitleOnly
    {nullptr, nullptr, nullptr, nullptr},                                                      // Blank
};

// A picture as it goes into the package.
struct PictureOut {
  const Picture* picture = nullptr;
  StringView extension;
  bool convert = false;   // to PNG: its own file is of a kind the format's readers do not know (or it has none)
};

constexpr StringView picture_extension(media::ImageFormat format) {
  switch (format) {
    case media::ImageFormat::Png: return "png";
    case media::ImageFormat::Jpeg: return "jpeg";
    case media::ImageFormat::Gif: return "gif";
    case media::ImageFormat::Bmp: return "bmp";
    case media::ImageFormat::Tiff: return "tiff";
    default: return StringView();
  }
}

class PptxWriter {
 public:
  PptxWriter(NotingAllocator& scratch, const Deck& deck, ByteBuffer* out) : scratch_(scratch), deck_(deck), zip_(scratch, out), pictures_(scratch), part_(scratch), name_(scratch) {}
  Status run();

 private:
  // Adds the part that was built (and empties it for the next).
  [[nodiscard]] bool add(StringView name);
  [[nodiscard]] bool add_bytes(StringView name, ConstByteView bytes);
  Part& begin() {
    part_.clear();
    return part_.raw(kXmlHead);
  }
  // A part's name with a number in it: "ppt/slides/slide" 3 ".xml".
  StringView numbered(StringView before, uint64_t number, StringView after);
  Part& relationship(uint32_t id, StringView type, StringView target, uint64_t number = 0, StringView after = StringView());
  [[nodiscard]] bool collect_pictures();
  int32_t picture_index(const Picture* picture) const;
  Box place(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const;
  void put_sheet_placeholder(uint32_t id, StringView name, StringView tag, const Box* box, StringView anchor, StringView list_style, StringView prompt);
  void put_levels(bool bullets, StringView fonts, int64_t first_size, int64_t other_size);
  [[nodiscard]] bool write_fixed_parts();
  [[nodiscard]] bool write_master_and_layouts();
  [[nodiscard]] bool write_slide(uint32_t index);
  [[nodiscard]] bool write_notes(uint32_t index, uint32_t number);
  [[nodiscard]] bool write_notes_master();
  [[nodiscard]] bool write_pictures();

  NotingAllocator& scratch_;
  const Deck& deck_;
  media::ZipWriter zip_;
  List<PictureOut> pictures_;
  Part part_;
  String name_;
  uint64_t bytes_ = 0;       // an upper bound of the archive's size so far
  bool too_large_ = false;
  bool any_notes_ = false;
};

bool PptxWriter::add_bytes(StringView name, ConstByteView bytes) {
  // (a member is at most as large as its data, and the directory repeats its header and name)
  constexpr uint64_t kOverhead = 30 + 46 + 22;
  const uint64_t needed = kOverhead + 2 * name.size();
  if (bytes.size() > media::ZipWriter::kMaxBytes || needed > media::ZipWriter::kMaxBytes - bytes.size() || bytes_ > media::ZipWriter::kMaxBytes - bytes.size() - needed) [[unlikely]] {
    too_large_ = true;
    return false;
  }
  bytes_ += bytes.size() + needed;
  return zip_.add(name, bytes);
}

bool PptxWriter::add(StringView name) {
  const bool ok = part_.ok() && add_bytes(name, part_.bytes());
  part_.clear();
  return ok;
}

StringView PptxWriter::numbered(StringView before, uint64_t number, StringView after) {
  name_.clear();
  (void)(name_.append(before) && name_.append_uint(number) && name_.append(after));   // (a failure is noted by the allocator)
  return name_.view();
}

Part& PptxWriter::relationship(uint32_t id, StringView type, StringView target, uint64_t number, StringView after) {
  part_.raw("<Relationship Id=\"rId").num(id).raw("\" Type=\"").raw(type.contains(':') ? StringView() : kOfficeRelationship).raw(type).raw("\" Target=\"").att(target);
  if (!after.empty()) part_.num(static_cast<int64_t>(number)).att(after);
  return part_.raw("\"/>");
}

bool PptxWriter::collect_pictures() {
  for (uint32_t s = 0; s < deck_.slide_count(); ++s) {
    const Slide& slide = deck_.slide(s);
    any_notes_ |= !slide.notes.empty();
    for (uint32_t i = 0; i < slide.shape_count(); ++i) {
      const Shape& shape = slide.shape(i);
      const Picture* picture = shape.picture.get();
      if (shape.kind != ShapeKind::Picture || !picture || picture_index(picture) >= 0) continue;
      PictureOut entry;
      entry.picture = picture;
      entry.extension = picture->file.size() != 0 ? picture_extension(picture->format) : StringView();
      if (entry.extension.empty()) {
        if (picture->image.empty()) continue;   // (nothing to write: the shape is left out)
        entry.extension = "png";
        entry.convert = true;
      }
      if (!pictures_.push_back(entry)) [[unlikely]] return false;
    }
  }
  return true;
}

int32_t PptxWriter::picture_index(const Picture* picture) const {
  for (uint32_t i = 0; i < pictures_.count(); ++i)
    if (pictures_[i].picture == picture) return static_cast<int32_t>(i);
  return -1;
}

// The places of the model's own layouts (Deck::apply_layout), which are those of a slide of the default size.
Box PptxWriter::place(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const {
  const auto scaled = [](uint32_t value, uint32_t to, uint32_t from) { return static_cast<uint32_t>(uint64_t{value} * to / from); };
  return Box{static_cast<int32_t>(scaled(x, deck_.width(), Deck::kDefaultWidth)), static_cast<int32_t>(scaled(y, deck_.height(), Deck::kDefaultHeight)),
             scaled(width, deck_.width(), Deck::kDefaultWidth), scaled(height, deck_.height(), Deck::kDefaultHeight)};
}

void PptxWriter::put_sheet_placeholder(uint32_t id, StringView name, StringView tag, const Box* box, StringView anchor, StringView list_style, StringView prompt) {
  part_.raw("<p:sp><p:nvSpPr><p:cNvPr id=\"").num(id).raw("\" name=\"").raw(name).raw("\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr>").raw(tag).raw("</p:nvPr></p:nvSpPr>");
  if (box) {
    part_.raw("<p:spPr>");
    put_xfrm(part_, *box, false, false);
    part_.raw(kRectangle).raw("</p:spPr>");
  } else {
    part_.raw("<p:spPr/>");
  }
  part_.raw("<p:txBody>");
  if (anchor.empty()) part_.raw("<a:bodyPr/>");
  else part_.raw("<a:bodyPr vert=\"horz\" lIns=\"91440\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" rtlCol=\"0\" anchor=\"").raw(anchor).raw("\"><a:normAutofit/></a:bodyPr>");
  if (list_style.empty()) part_.raw("<a:lstStyle/>");
  else part_.raw("<a:lstStyle>").raw(list_style).raw("</a:lstStyle>");
  part_.raw("<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>").raw(prompt).raw("</a:t></a:r></a:p></p:txBody></p:sp>");
}

// The nine paragraph levels of a text style: each a half inch further in; with bullets, each hanging a quarter inch.
void PptxWriter::put_levels(bool bullets, StringView fonts, int64_t first_size, int64_t other_size) {
  for (int64_t level = 0; level < 9; ++level) {
    part_.raw("<a:lvl").num(level + 1).raw("pPr marL=\"").num(457200 * level + (bullets ? 228600 : 0)).raw(bullets ? "\" indent=\"-228600" : "\" indent=\"0");
    part_.raw("\" algn=\"l\" defTabSz=\"914400\" rtl=\"0\" eaLnBrk=\"1\" latinLnBrk=\"0\" hangingPunct=\"1\">");
    if (bullets) part_.raw("<a:lnSpc><a:spcPct val=\"100000\"/></a:lnSpc><a:spcBef><a:spcPts val=\"0\"/></a:spcBef><a:buFont typeface=\"Arial\"/><a:buChar char=\"&#8226;\"/>");
    part_.raw("<a:defRPr sz=\"").num(level == 0 ? first_size : level == 1 && bullets ? first_size - 400 : other_size).raw("\" kern=\"1200\"><a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill>");
    part_.raw("<a:latin typeface=\"+").raw(fonts).raw("-lt\"/><a:ea typeface=\"+").raw(fonts).raw("-ea\"/><a:cs typeface=\"+").raw(fonts).raw("-cs\"/></a:defRPr></a:lvl").num(level + 1).raw("pPr>");
  }
}

bool PptxWriter::write_fixed_parts() {
  const uint32_t slides = deck_.slide_count();
  // [Content_Types].xml: what every part is.
  begin().raw("<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
              "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
  constexpr StringView kExtensions[] = {"png", "jpeg", "gif", "bmp", "tiff"};
  for (const StringView& extension : kExtensions) {
    bool used = false;
    for (const PictureOut& picture : pictures_.view()) used |= picture.extension.equals(extension);
    if (used) part_.raw("<Default Extension=\"").raw(extension).raw("\" ContentType=\"image/").raw(extension).raw("\"/>");
  }
  const auto override_type = [&](StringView before, uint64_t number, StringView after, StringView type) {
    part_.raw("<Override PartName=\"").raw(before);
    if (number != 0) part_.num(static_cast<int64_t>(number));
    part_.raw(after).raw("\" ContentType=\"").raw(type.starts_with("application/") ? StringView() : kPresentationType).raw(type).raw("\"/>");
  };
  override_type("/ppt/presentation.xml", 0, "", "presentation.main+xml");
  override_type("/ppt/slideMasters/slideMaster1.xml", 0, "", "slideMaster+xml");
  for (uint32_t i = 1; i <= 4; ++i) override_type("/ppt/slideLayouts/slideLayout", i, ".xml", "slideLayout+xml");
  for (uint32_t i = 1; i <= slides; ++i) override_type("/ppt/slides/slide", i, ".xml", "slide+xml");
  override_type("/ppt/theme/theme1.xml", 0, "", "application/vnd.openxmlformats-officedocument.theme+xml");
  if (any_notes_) {
    override_type("/ppt/notesMasters/notesMaster1.xml", 0, "", "notesMaster+xml");
    override_type("/ppt/theme/theme2.xml", 0, "", "application/vnd.openxmlformats-officedocument.theme+xml");
    uint32_t number = 0;
    for (uint32_t i = 0; i < slides; ++i)
      if (!deck_.slide(i).notes.empty()) override_type("/ppt/notesSlides/notesSlide", ++number, ".xml", "notesSlide+xml");
  }
  override_type("/docProps/core.xml", 0, "", "application/vnd.openxmlformats-package.core-properties+xml");
  override_type("/docProps/app.xml", 0, "", "application/vnd.openxmlformats-officedocument.extended-properties+xml");
  part_.raw("</Types>");
  if (!add("[Content_Types].xml")) [[unlikely]] return false;

  begin().raw(kRelationshipsHead);
  relationship(1, "officeDocument", "ppt/presentation.xml");
  relationship(2, "http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties", "docProps/core.xml");
  relationship(3, "extended-properties", "docProps/app.xml").raw("</Relationships>");
  if (!add("_rels/.rels")) [[unlikely]] return false;

  begin().raw("<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\" xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\">"
              "<TotalTime>0</TotalTime><Application>TheoryCraftOS Presenter</Application><Slides>").num(slides).raw("</Slides></Properties>");
  if (!add("docProps/app.xml")) [[unlikely]] return false;
  begin().raw("<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
              " xmlns:dcterms=\"http://purl.org/dc/terms/\" xmlns:dcmitype=\"http://purl.org/dc/dcmitype/\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">"
              "<cp:revision>1</cp:revision></cp:coreProperties>");
  if (!add("docProps/core.xml")) [[unlikely]] return false;

  // ppt/presentation.xml: the master, the slides in order, their size, and the text style of what says nothing else.
  const uint32_t first_slide = any_notes_ ? 4 : 3;   // (rId1 the master, rId2 the theme, rId3 the notes master)
  begin().raw("<p:presentation").raw(kNamespaces).raw(" saveSubsetFonts=\"1\"><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst>");
  if (any_notes_) part_.raw("<p:notesMasterIdLst><p:notesMasterId r:id=\"rId3\"/></p:notesMasterIdLst>");
  part_.raw("<p:sldIdLst>");
  for (uint32_t i = 0; i < slides; ++i) part_.raw("<p:sldId id=\"").num(256 + int64_t{i}).raw("\" r:id=\"rId").num(first_slide + int64_t{i}).raw("\"/>");
  part_.raw("</p:sldIdLst><p:sldSz cx=\"").num(emu(deck_.width())).raw("\" cy=\"").num(emu(deck_.height())).raw("\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/><p:defaultTextStyle>"
            "<a:defPPr><a:defRPr lang=\"en-US\"/></a:defPPr>");
  put_levels(false, "mn", 1800, 1800);
  part_.raw("</p:defaultTextStyle></p:presentation>");
  if (!add("ppt/presentation.xml")) [[unlikely]] return false;

  begin().raw(kRelationshipsHead);
  relationship(1, "slideMaster", "slideMasters/slideMaster1.xml");
  relationship(2, "theme", "theme/theme1.xml");
  if (any_notes_) relationship(3, "notesMaster", "notesMasters/notesMaster1.xml");
  for (uint32_t i = 0; i < slides; ++i) relationship(first_slide + i, "slide", "slides/slide", i + 1, ".xml");
  part_.raw("</Relationships>");
  if (!add("ppt/_rels/presentation.xml.rels")) [[unlikely]] return false;

  begin().raw(kTheme);
  return add("ppt/theme/theme1.xml");
}

bool PptxWriter::write_master_and_layouts() {
  const Box title = place(1200, 500, 16800, 1900), body = place(1200, 2600, 16800, 7400);
  begin().raw("<p:sldMaster").raw(kNamespaces).raw("><p:cSld>").raw(kThemeBackground).raw(kTreeHead);
  put_sheet_placeholder(2, "Title Placeholder 1", "<p:ph type=\"title\"/>", &title, "ctr", "", "Click to edit Master title style");
  put_sheet_placeholder(3, "Text Placeholder 2", "<p:ph type=\"body\" idx=\"1\"/>", &body, "t", "", "Click to edit Master text styles");
  part_.raw("</p:spTree></p:cSld>").raw(kColorMap).raw("<p:sldLayoutIdLst>");
  for (int64_t i = 1; i <= 4; ++i) part_.raw("<p:sldLayoutId id=\"").num(2147483648ll + i).raw("\" r:id=\"rId").num(i).raw("\"/>");
  part_.raw("</p:sldLayoutIdLst><p:txStyles><p:titleStyle><a:lvl1pPr algn=\"l\" defTabSz=\"914400\" rtl=\"0\" eaLnBrk=\"1\" latinLnBrk=\"0\" hangingPunct=\"1\">"
            "<a:lnSpc><a:spcPct val=\"100000\"/></a:lnSpc><a:spcBef><a:spcPct val=\"0\"/></a:spcBef><a:buNone/><a:defRPr sz=\"4000\" kern=\"1200\">"
            "<a:solidFill><a:schemeClr val=\"tx1\"/></a:solidFill><a:latin typeface=\"+mj-lt\"/><a:ea typeface=\"+mj-ea\"/><a:cs typeface=\"+mj-cs\"/></a:defRPr></a:lvl1pPr>"
            "</p:titleStyle><p:bodyStyle>");
  put_levels(true, "mn", 2400, 1800);
  part_.raw("</p:bodyStyle><p:otherStyle><a:defPPr><a:defRPr lang=\"en-US\"/></a:defPPr>");
  put_levels(false, "mn", 1800, 1800);
  part_.raw("</p:otherStyle></p:txStyles></p:sldMaster>");
  if (!add("ppt/slideMasters/slideMaster1.xml")) [[unlikely]] return false;

  begin().raw(kRelationshipsHead);
  for (uint32_t i = 1; i <= 4; ++i) relationship(i, "slideLayout", "../slideLayouts/slideLayout", i, ".xml");
  relationship(5, "theme", "../theme/theme1.xml").raw("</Relationships>");
  if (!add("ppt/slideMasters/_rels/slideMaster1.xml.rels")) [[unlikely]] return false;

  constexpr StringView kTypes[4] = {"title", "obj", "titleOnly", "blank"};
  constexpr StringView kNames[4] = {"Title Slide", "Title and Content", "Title Only", "Blank"};
  for (uint32_t i = 0; i < 4; ++i) {
    begin().raw("<p:sldLayout").raw(kNamespaces).raw(" type=\"").raw(kTypes[i]).raw("\" preserve=\"1\"><p:cSld name=\"").raw(kNames[i]).raw("\">").raw(kTreeHead);
    if (i == 0) {
      const Box center = place(1440, 2600, 16320, 2600), below = place(2400, 5400, 14400, 2000);
      put_sheet_placeholder(2, "Title 1", "<p:ph type=\"ctrTitle\"/>", &center, "b", "<a:lvl1pPr algn=\"ctr\"><a:defRPr sz=\"5400\"/></a:lvl1pPr>", "Click to edit Master title style");
      put_sheet_placeholder(3, "Subtitle 2", "<p:ph type=\"subTitle\" idx=\"1\"/>", &below, "t",
                            "<a:lvl1pPr marL=\"0\" indent=\"0\" algn=\"ctr\"><a:buNone/><a:defRPr sz=\"2400\"/></a:lvl1pPr>", "Click to edit Master subtitle style");
    } else if (i != 3) {
      put_sheet_placeholder(2, "Title 1", "<p:ph type=\"title\"/>", nullptr, "", "", "Click to edit Master title style");
      if (i == 1) put_sheet_placeholder(3, "Content Placeholder 2", "<p:ph idx=\"1\"/>", nullptr, "", "", "Click to edit Master text styles");
    }
    part_.raw("</p:spTree></p:cSld>").raw(kMasterColorMap).raw("</p:sldLayout>");
    String name(scratch_);
    if (!name.assign(numbered("ppt/slideLayouts/slideLayout", i + 1, ".xml")) || !add(name.view())) [[unlikely]] return false;
    begin().raw(kRelationshipsHead);
    relationship(1, "slideMaster", "../slideMasters/slideMaster1.xml").raw("</Relationships>");
    if (!name.assign(numbered("ppt/slideLayouts/_rels/slideLayout", i + 1, ".xml.rels")) || !add(name.view())) [[unlikely]] return false;
  }
  return true;
}

bool PptxWriter::write_slide(uint32_t index) {
  const Slide& slide = deck_.slide(index);
  const SlideLayout layout = layout_of(slide);
  List<uint32_t> used(scratch_);   // the pictures of this slide, in the order of their relationships (rId2 on)
  bool placed[4] = {};             // the placeholders written so far: a layout has one of each kind
  begin().raw("<p:sld").raw(kNamespaces).raw("><p:cSld>");
  if ((slide.background & 0xFFFFFF) != 0xFFFFFF) part_.raw("<p:bg><p:bgPr><a:solidFill><a:srgbClr val=\"").hex(slide.background).raw("\"/></a:solidFill><a:effectLst/></p:bgPr></p:bg>");
  part_.raw(kTreeHead);
  for (uint32_t i = 0; i < slide.shape_count(); ++i) {
    const Shape& shape = slide.shape(i);
    const int64_t id = int64_t{i} + 2;
    const auto names = [&](StringView element, StringView name) -> Part& {
      return part_.raw("<p:").raw(element).raw("><p:cNvPr id=\"").num(id).raw("\" name=\"").raw(name).raw(" ").num(id - 1).raw("\"/>");
    };
    switch (shape.kind) {
      case ShapeKind::Line:
        names("cxnSp><p:nvCxnSpPr", "Straight Connector").raw("<p:cNvCxnSpPr/><p:nvPr/></p:nvCxnSpPr><p:spPr>");
        put_xfrm(part_, shape.box, shape.flip_h, shape.flip_v);
        part_.raw("<a:prstGeom prst=\"line\"><a:avLst/></a:prstGeom>");
        put_outline(part_, shape);
        part_.raw("</p:spPr></p:cxnSp>");
        break;
      case ShapeKind::Picture: {
        const int32_t picture = picture_index(shape.picture.get());
        if (picture < 0) break;   // (a picture shape without a picture)
        uint32_t position = 0;
        while (position < used.count() && used[position] != static_cast<uint32_t>(picture)) ++position;
        if (position == used.count() && !used.push_back(static_cast<uint32_t>(picture))) [[unlikely]] return false;
        names("pic><p:nvPicPr", "Picture").raw("<p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr><p:blipFill><a:blip r:embed=\"rId").num(int64_t{position} + 2);
        part_.raw("\"/><a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr>");
        put_xfrm(part_, shape.box, false, false);
        part_.raw(kRectangle);
        put_outline(part_, shape);
        part_.raw("</p:spPr></p:pic>");
        break;
      }
      default: {
        const uint32_t kind = static_cast<uint32_t>(shape.placeholder) & 3;
        const char* tag = shape.kind == ShapeKind::TextBox && !placed[kind] ? kPlaceholderTags[static_cast<uint32_t>(layout) & 3][kind] : nullptr;
        if (tag) placed[kind] = true;
        constexpr StringView kPlaceholderNames[4] = {"", "Title", "Subtitle", "Content Placeholder"};
        names("sp><p:nvSpPr", tag ? kPlaceholderNames[kind] : shape.kind == ShapeKind::TextBox ? StringView("TextBox") : shape.kind == ShapeKind::Ellipse ? StringView("Oval") : StringView("Rectangle"));
        if (tag) part_.raw("<p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr>").raw(tag).raw("</p:nvPr>");
        else part_.raw(shape.kind == ShapeKind::TextBox ? "<p:cNvSpPr txBox=\"1\"/><p:nvPr/>" : "<p:cNvSpPr/><p:nvPr/>");
        part_.raw("</p:nvSpPr><p:spPr>");
        put_xfrm(part_, shape.box, false, false);
        part_.raw(shape.kind == ShapeKind::Ellipse ? StringView("<a:prstGeom prst=\"ellipse\"><a:avLst/></a:prstGeom>") : kRectangle);
        put_fill(part_, shape.fill);
        put_outline(part_, shape);
        part_.raw("</p:spPr>");
        put_text_body(part_, shape);
        part_.raw("</p:sp>");
        break;
      }
    }
  }
  part_.raw("</p:spTree></p:cSld>").raw(kMasterColorMap);
  switch (slide.transition) {
    case Transition::Fade: part_.raw("<p:transition spd=\"med\"><p:fade/></p:transition>"); break;
    case Transition::Push: part_.raw("<p:transition spd=\"med\"><p:push dir=\"l\"/></p:transition>"); break;
    case Transition::Wipe: part_.raw("<p:transition spd=\"med\"><p:wipe dir=\"r\"/></p:transition>"); break;
    default: break;
  }
  part_.raw("</p:sld>");
  String name(scratch_);
  if (!name.assign(numbered("ppt/slides/slide", index + 1, ".xml")) || !add(name.view())) [[unlikely]] return false;

  begin().raw(kRelationshipsHead);
  relationship(1, "slideLayout", "../slideLayouts/slideLayout", static_cast<uint32_t>(layout) + 1, ".xml");
  for (uint32_t i = 0; i < used.count(); ++i) {
    part_.raw("<Relationship Id=\"rId").num(int64_t{i} + 2).raw("\" Type=\"").raw(kOfficeRelationship).raw("image\" Target=\"../media/image").num(int64_t{used[i]} + 1);
    part_.raw(".").raw(pictures_[used[i]].extension).raw("\"/>");
  }
  if (!slide.notes.empty()) {
    uint32_t number = 0;   // of this slide's notes among the notes
    for (uint32_t i = 0; i <= index; ++i) number += !deck_.slide(i).notes.empty();
    relationship(static_cast<uint32_t>(used.count()) + 2, "notesSlide", "../notesSlides/notesSlide", number, ".xml");
    part_.raw("</Relationships>");
    if (!name.assign(numbered("ppt/slides/_rels/slide", index + 1, ".xml.rels")) || !add(name.view())) [[unlikely]] return false;
    return write_notes(index, number);
  }
  part_.raw("</Relationships>");
  return name.assign(numbered("ppt/slides/_rels/slide", index + 1, ".xml.rels")) && add(name.view());
}

bool PptxWriter::write_notes(uint32_t index, uint32_t number) {
  String notes(scratch_);   // (what the model holds is text; it is made sure of, so that the part is XML whatever it holds)
  if (!append_clean(&notes, deck_.slide(index).notes.view(), ~uint64_t{0}, true)) [[unlikely]] return false;
  begin().raw("<p:notes").raw(kNamespaces).raw("><p:cSld>").raw(kTreeHead);
  part_.raw("<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
            "<p:nvPr><p:ph type=\"sldImg\"/></p:nvPr></p:nvSpPr><p:spPr/></p:sp><p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes Placeholder 2\"/>"
            "<p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"body\" idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/><a:lstStyle/>");
  StringView rest = notes.view();
  for (;;) {   // a line is a paragraph
    const uint64_t end = rest.find('\n');
    const StringView line = end == StringView::npos ? rest : rest.first(end);
    if (line.empty()) part_.raw("<a:p><a:endParaRPr lang=\"en-US\"/></a:p>");
    else part_.raw("<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>").esc(line).raw("</a:t></a:r></a:p>");
    if (end == StringView::npos) break;
    rest = rest.substr(end + 1);
  }
  part_.raw("</p:txBody></p:sp></p:spTree></p:cSld>").raw(kMasterColorMap).raw("</p:notes>");
  String name(scratch_);
  if (!name.assign(numbered("ppt/notesSlides/notesSlide", number, ".xml")) || !add(name.view())) [[unlikely]] return false;
  begin().raw(kRelationshipsHead);
  relationship(1, "notesMaster", "../notesMasters/notesMaster1.xml");
  relationship(2, "slide", "../slides/slide", index + 1, ".xml").raw("</Relationships>");
  return name.assign(numbered("ppt/notesSlides/_rels/notesSlide", number, ".xml.rels")) && add(name.view());
}

bool PptxWriter::write_notes_master() {
  begin().raw("<p:notesMaster").raw(kNamespaces).raw("><p:cSld>").raw(kThemeBackground).raw(kTreeHead);
  part_.raw("<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image Placeholder 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
            "<p:nvPr><p:ph type=\"sldImg\" idx=\"2\"/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"685800\" y=\"1143000\"/><a:ext cx=\"5486400\" cy=\"3086100\"/></a:xfrm>"
            "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:noFill/><a:ln w=\"12700\"><a:solidFill><a:prstClr val=\"black\"/></a:solidFill></a:ln></p:spPr></p:sp>"
            "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes Placeholder 2\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"body\" sz=\"quarter\" idx=\"3\"/></p:nvPr>"
            "</p:nvSpPr><p:spPr><a:xfrm><a:off x=\"685800\" y=\"4400550\"/><a:ext cx=\"5486400\" cy=\"3600450\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr>"
            "<p:txBody><a:bodyPr vert=\"horz\" lIns=\"91440\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" rtlCol=\"0\"/><a:lstStyle/><a:p><a:pPr lvl=\"0\"/><a:r><a:rPr lang=\"en-US\"/>"
            "<a:t>Click to edit Master text styles</a:t></a:r></a:p></p:txBody></p:sp></p:spTree></p:cSld>").raw(kColorMap).raw("<p:notesStyle>");
  put_levels(false, "mn", 1200, 1200);
  part_.raw("</p:notesStyle></p:notesMaster>");
  if (!add("ppt/notesMasters/notesMaster1.xml")) [[unlikely]] return false;
  begin().raw(kRelationshipsHead);
  relationship(1, "theme", "../theme/theme2.xml").raw("</Relationships>");
  if (!add("ppt/notesMasters/_rels/notesMaster1.xml.rels")) [[unlikely]] return false;
  begin().raw(kTheme);
  return add("ppt/theme/theme2.xml");
}

bool PptxWriter::write_pictures() {
  ByteBuffer encoded(scratch_);
  String name(scratch_);
  for (uint32_t i = 0; i < pictures_.count(); ++i) {
    const PictureOut& picture = pictures_[i];
    name.clear();
    if (!name.append("ppt/media/image") || !name.append_uint(uint64_t{i} + 1) || !name.push_back('.') || !name.append(picture.extension)) [[unlikely]] return false;
    ConstByteView bytes = picture.picture->file.view();
    if (picture.convert) {
      encoded.clear();
      if (!media::encode_png(picture.picture->image, 6, &encoded)) [[unlikely]] return false;
      bytes = encoded.view();
    }
    if (!add_bytes(name.view(), bytes)) [[unlikely]] return false;
  }
  return true;
}

Status PptxWriter::run() {
  bool ok = collect_pictures() && write_fixed_parts() && write_master_and_layouts();
  for (uint32_t i = 0; ok && i < deck_.slide_count(); ++i) ok = write_slide(i);
  ok = ok && (!any_notes_ || write_notes_master()) && write_pictures() && zip_.finish();
  return ok ? Status::Ok : too_large_ ? Status::TooLarge : Status::OutOfMemory;
}

}  // namespace

bool looks_like_pptx(ConstByteView data) {
  const StringView text(data);
  return text.starts_with("PK\x03\x04") || text.starts_with("PK\x05\x06");
}

Status read_pptx(ConstByteView data, Deck* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    PptxReader reader(scratch, data, out);
    status = reader.run();
    if (scratch.failed()) status = Status::OutOfMemory;
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status write_pptx(const Deck& deck, ByteBuffer* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    PptxWriter writer(scratch, deck, out);
    status = writer.run();
  }
  if (status != Status::Ok) out->clear();
  return status;
}

}  // namespace presentation
