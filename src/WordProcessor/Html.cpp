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

#include "WordProcessor/Html.hpp"

#include "Dom/Dom.hpp"
#include "Dom/HtmlBuilder.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace {

// --- common ---------------------------------------------------------------------------------------------------------------------------

// Passes requests on and notes whether one was refused: the page's tree, its text and the reader's own lists are allocated through it, so
// that memory running out anywhere in the parser (which reports it only as "could not build") is told apart from a page cut short.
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

constexpr bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr bool is_letter(char c) { return static_cast<uint8_t>((c | 0x20) - 'a') < 26; }

template <class T>
constexpr T clamp_to(int64_t value, int64_t low, int64_t high) {
  return static_cast<T>(value < low ? low : value > high ? high : value);
}

// The pages this reader takes in at most (the tree of a page takes several times its size).
constexpr uint64_t kMaxPageBytes = 64ull << 20;
// The width of the text on a page (6.5 inches, twips): what a percentage of a width is taken of.
constexpr int32_t kTextWidth = 9360;
// What a frame stack deeper than this does not push: those elements are read as if they were not there (their text is kept).
constexpr uint32_t kMaxDepth = 1024;
// The style sheet rules (simple selectors) kept from the page's <style> elements.
constexpr uint32_t kMaxRules = 512;

// --- CSS values -----------------------------------------------------------------------------------------------------------------------

// A number as CSS writes it ("12", "-0.25", ".5", "+3") in millionths, and what follows it (the unit). False if there is no number.
bool parse_number_micro(StringView text, int64_t* micro, StringView* unit) {
  uint64_t at = 0;
  bool negative = false;
  if (at < text.size() && (text[at] == '-' || text[at] == '+')) negative = text[at++] == '-';
  int64_t whole = 0, fraction = 0, scale = 1000000;   // (the fraction in millionths)
  bool digits = false;
  while (at < text.size() && is_digit(text[at])) {
    if (whole < 100000000) whole = whole * 10 + (text[at] - '0');
    digits = true;
    ++at;
  }
  if (at < text.size() && text[at] == '.') {
    ++at;
    while (at < text.size() && is_digit(text[at])) {
      if (scale > 1) {
        scale /= 10;
        fraction += (text[at] - '0') * scale;
      }
      digits = true;
      ++at;
    }
  }
  if (!digits) [[unlikely]] return false;
  const int64_t value = whole * 1000000 + fraction;
  *micro = negative ? -value : value;
  *unit = text.substr(at).trimmed();
  return true;
}

// The same in thousandths (rounded).
bool parse_number(StringView text, int64_t* milli, StringView* unit) {
  int64_t micro;
  if (!parse_number_micro(text, &micro, unit)) [[unlikely]] return false;
  *milli = micro >= 0 ? (micro + 500) / 1000 : -((-micro + 500) / 1000);
  return true;
}

constexpr int64_t round_milli(int64_t value) { return value >= 0 ? (value + 500) / 1000 : -((-value + 500) / 1000); }

// A length in twips. `font` is the font size (half points) that em means; `percent_base` what 100% is.
bool parse_length(StringView text, uint16_t font, int64_t percent_base, int64_t* twips) {
  text = text.trimmed();
  if (text.equals_ignore_case("auto") || text.equals_ignore_case("normal")) {
    *twips = 0;
    return true;
  }
  int64_t micro;
  StringView unit;
  if (!parse_number_micro(text, &micro, &unit)) [[unlikely]] return false;
  int64_t per;   // twips per unit (times divisor / 1000 for the fractional units)
  int64_t divisor = 1000;
  if (unit.empty() || unit.equals_ignore_case("px")) per = 15;   // (a number without a unit: pixels, as old pages mean it)
  else if (unit.equals_ignore_case("pt")) per = 20;
  else if (unit.equals_ignore_case("in")) per = 1440;
  else if (unit.equals_ignore_case("pc")) per = 240;
  else if (unit.equals_ignore_case("cm")) per = 567;
  else if (unit.equals_ignore_case("mm")) { per = 5669; divisor = 100000; }
  else if (unit.equals_ignore_case("q")) { per = 5669; divisor = 400000; }
  else if (unit.equals_ignore_case("em")) per = int64_t{font} * 10;
  else if (unit.equals_ignore_case("ex") || unit.equals_ignore_case("ch")) per = int64_t{font} * 5;
  else if (unit.equals_ignore_case("rem")) per = 240;
  else if (unit == "%") { per = percent_base; divisor = 100000; }
  else return false;
  // (whole < 10^8 in millionths, times at most 16000 twips: no overflow)
  const int64_t value = micro * per;
  divisor *= 1000;
  *twips = value >= 0 ? (value + divisor / 2) / divisor : -((-value + divisor / 2) / divisor);
  return true;
}

// The font size keywords, xx-small .. xxx-large, in half points (9, 10, 13, 16, 18, 24, 32, 48 pixels).
constexpr uint16_t kKeywordSizes[8] = {14, 15, 20, 24, 27, 36, 48, 72};

uint16_t clamp_size(int64_t half_points) { return clamp_to<uint16_t>(half_points, TextStyle::kMinSize, TextStyle::kMaxSize); }

// A font-size value, against the parent's size (half points).
bool parse_font_size(StringView text, uint16_t parent, uint16_t* size) {
  text = text.trimmed();
  constexpr StringView keywords[8] = {"xx-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
  for (uint32_t i = 0; i < 8; ++i) {
    if (text.equals_ignore_case(keywords[i])) {
      *size = kKeywordSizes[i];
      return true;
    }
  }
  if (text.equals_ignore_case("smaller")) {
    *size = clamp_size(int64_t{parent} * 5 / 6);
    return true;
  }
  if (text.equals_ignore_case("larger")) {
    *size = clamp_size(int64_t{parent} * 6 / 5);
    return true;
  }
  int64_t milli;
  StringView unit;
  if (!parse_number(text, &milli, &unit) || milli < 0) [[unlikely]] return false;
  int64_t per;   // half points x1000 per unit, over `divisor`
  int64_t divisor = 1000;
  if (unit.equals_ignore_case("pt")) per = 2;
  else if (unit.empty() || unit.equals_ignore_case("px")) { per = 3; divisor = 2000; }
  else if (unit.equals_ignore_case("in")) per = 144;
  else if (unit.equals_ignore_case("pc")) per = 24;
  else if (unit.equals_ignore_case("cm")) { per = 5669; divisor = 100000; }
  else if (unit.equals_ignore_case("mm")) { per = 5669; divisor = 1000000; }
  else if (unit.equals_ignore_case("em")) per = parent;
  else if (unit.equals_ignore_case("ex") || unit.equals_ignore_case("ch")) { per = parent; divisor = 2000; }
  else if (unit.equals_ignore_case("rem")) per = 24;
  else if (unit == "%") { per = parent; divisor = 100000; }
  else return false;
  *size = clamp_size((milli * per + divisor / 2) / divisor);
  return true;
}

// <font size="1".."7"> (or "+1", "-2": from 3).
bool parse_font_element_size(StringView text, uint16_t* size) {
  text = text.trimmed();
  int64_t milli;
  StringView unit;
  if (!parse_number(text, &milli, &unit)) [[unlikely]] return false;
  int64_t level = milli / 1000;
  if (text.starts_with('+') || text.starts_with('-')) level += 3;
  level = level < 1 ? 1 : level > 7 ? 7 : level;
  constexpr uint16_t sizes[7] = {15, 20, 24, 27, 36, 48, 72};
  *size = sizes[level - 1];
  return true;
}

// The colours CSS names (CSS Color 4: the 148 named colours).
struct NamedColor {
  const char* name;
  uint32_t rgb;
};
constexpr NamedColor kNamedColors[] = {
    {"aliceblue", 0xF0F8FF}, {"antiquewhite", 0xFAEBD7}, {"aqua", 0x00FFFF}, {"aquamarine", 0x7FFFD4}, {"azure", 0xF0FFFF}, {"beige", 0xF5F5DC}, {"bisque", 0xFFE4C4},
    {"black", 0x000000}, {"blanchedalmond", 0xFFEBCD}, {"blue", 0x0000FF}, {"blueviolet", 0x8A2BE2}, {"brown", 0xA52A2A}, {"burlywood", 0xDEB887}, {"cadetblue", 0x5F9EA0},
    {"chartreuse", 0x7FFF00}, {"chocolate", 0xD2691E}, {"coral", 0xFF7F50}, {"cornflowerblue", 0x6495ED}, {"cornsilk", 0xFFF8DC}, {"crimson", 0xDC143C}, {"cyan", 0x00FFFF},
    {"darkblue", 0x00008B}, {"darkcyan", 0x008B8B}, {"darkgoldenrod", 0xB8860B}, {"darkgray", 0xA9A9A9}, {"darkgreen", 0x006400}, {"darkgrey", 0xA9A9A9},
    {"darkkhaki", 0xBDB76B}, {"darkmagenta", 0x8B008B}, {"darkolivegreen", 0x556B2F}, {"darkorange", 0xFF8C00}, {"darkorchid", 0x9932CC}, {"darkred", 0x8B0000},
    {"darksalmon", 0xE9967A}, {"darkseagreen", 0x8FBC8F}, {"darkslateblue", 0x483D8B}, {"darkslategray", 0x2F4F4F}, {"darkslategrey", 0x2F4F4F},
    {"darkturquoise", 0x00CED1}, {"darkviolet", 0x9400D3}, {"deeppink", 0xFF1493}, {"deepskyblue", 0x00BFFF}, {"dimgray", 0x696969}, {"dimgrey", 0x696969},
    {"dodgerblue", 0x1E90FF}, {"firebrick", 0xB22222}, {"floralwhite", 0xFFFAF0}, {"forestgreen", 0x228B22}, {"fuchsia", 0xFF00FF}, {"gainsboro", 0xDCDCDC},
    {"ghostwhite", 0xF8F8FF}, {"gold", 0xFFD700}, {"goldenrod", 0xDAA520}, {"gray", 0x808080}, {"green", 0x008000}, {"greenyellow", 0xADFF2F}, {"grey", 0x808080},
    {"honeydew", 0xF0FFF0}, {"hotpink", 0xFF69B4}, {"indianred", 0xCD5C5C}, {"indigo", 0x4B0082}, {"ivory", 0xFFFFF0}, {"khaki", 0xF0E68C}, {"lavender", 0xE6E6FA},
    {"lavenderblush", 0xFFF0F5}, {"lawngreen", 0x7CFC00}, {"lemonchiffon", 0xFFFACD}, {"lightblue", 0xADD8E6}, {"lightcoral", 0xF08080}, {"lightcyan", 0xE0FFFF},
    {"lightgoldenrodyellow", 0xFAFAD2}, {"lightgray", 0xD3D3D3}, {"lightgreen", 0x90EE90}, {"lightgrey", 0xD3D3D3}, {"lightpink", 0xFFB6C1}, {"lightsalmon", 0xFFA07A},
    {"lightseagreen", 0x20B2AA}, {"lightskyblue", 0x87CEFA}, {"lightslategray", 0x778899}, {"lightslategrey", 0x778899}, {"lightsteelblue", 0xB0C4DE},
    {"lightyellow", 0xFFFFE0}, {"lime", 0x00FF00}, {"limegreen", 0x32CD32}, {"linen", 0xFAF0E6}, {"magenta", 0xFF00FF}, {"maroon", 0x800000},
    {"mediumaquamarine", 0x66CDAA}, {"mediumblue", 0x0000CD}, {"mediumorchid", 0xBA55D3}, {"mediumpurple", 0x9370DB}, {"mediumseagreen", 0x3CB371},
    {"mediumslateblue", 0x7B68EE}, {"mediumspringgreen", 0x00FA9A}, {"mediumturquoise", 0x48D1CC}, {"mediumvioletred", 0xC71585}, {"midnightblue", 0x191970},
    {"mintcream", 0xF5FFFA}, {"mistyrose", 0xFFE4E1}, {"moccasin", 0xFFE4B5}, {"navajowhite", 0xFFDEAD}, {"navy", 0x000080}, {"oldlace", 0xFDF5E6}, {"olive", 0x808000},
    {"olivedrab", 0x6B8E23}, {"orange", 0xFFA500}, {"orangered", 0xFF4500}, {"orchid", 0xDA70D6}, {"palegoldenrod", 0xEEE8AA}, {"palegreen", 0x98FB98},
    {"paleturquoise", 0xAFEEEE}, {"palevioletred", 0xDB7093}, {"papayawhip", 0xFFEFD5}, {"peachpuff", 0xFFDAB9}, {"peru", 0xCD853F}, {"pink", 0xFFC0CB},
    {"plum", 0xDDA0DD}, {"powderblue", 0xB0E0E6}, {"purple", 0x800080}, {"rebeccapurple", 0x663399}, {"red", 0xFF0000}, {"rosybrown", 0xBC8F8F},
    {"royalblue", 0x4169E1}, {"saddlebrown", 0x8B4513}, {"salmon", 0xFA8072}, {"sandybrown", 0xF4A460}, {"seagreen", 0x2E8B57}, {"seashell", 0xFFF5EE},
    {"sienna", 0xA0522D}, {"silver", 0xC0C0C0}, {"skyblue", 0x87CEEB}, {"slateblue", 0x6A5ACD}, {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xFFFAFA},
    {"springgreen", 0x00FF7F}, {"steelblue", 0x4682B4}, {"tan", 0xD2B48C}, {"teal", 0x008080}, {"thistle", 0xD8BFD8}, {"tomato", 0xFF6347}, {"turquoise", 0x40E0D0},
    {"violet", 0xEE82EE}, {"wheat", 0xF5DEB3}, {"white", 0xFFFFFF}, {"whitesmoke", 0xF5F5F5}, {"yellow", 0xFFFF00}, {"yellowgreen", 0x9ACD32},
};

constexpr int32_t hex_digit(char c) {
  const uint8_t u = static_cast<uint8_t>(c);
  return static_cast<uint8_t>(u - '0') < 10 ? u - '0' : static_cast<uint8_t>((u | 0x20) - 'a') < 6 ? (u | 0x20) - 'a' + 10 : -1;
}

// A channel of rgb(): a number 0..255 or a percentage, in thousandths.
uint32_t channel(int64_t milli, bool percent) {
  const int64_t value = percent ? milli * 255 / 100 : milli;
  return clamp_to<uint32_t>(round_milli(value), 0, 255);
}

// HSL (hue in degrees, saturation and lightness 0..1000) to 0xRRGGBB, as CSS Color 4 converts it.
uint32_t hsl_to_rgb(int64_t hue, int64_t saturation, int64_t lightness) {
  hue %= 360;
  if (hue < 0) hue += 360;
  const int64_t a = saturation * (lightness < 1000 - lightness ? lightness : 1000 - lightness) / 1000;   // (thousandths)
  uint32_t rgb = 0;
  constexpr int64_t offsets[3] = {0, 8, 4};
  for (int64_t n : offsets) {
    // k = (n + hue / 30) mod 12, in thousandths
    int64_t k = (n * 1000 + hue * 1000 / 30) % 12000;
    int64_t m = k - 3000;
    const int64_t m2 = 9000 - k;
    m = m < m2 ? m : m2;
    m = m < 1000 ? m : 1000;
    m = m > -1000 ? m : -1000;
    const int64_t value = lightness - a * m / 1000;   // thousandths
    rgb = (rgb << 8) | clamp_to<uint32_t>((value * 255 + 500) / 1000, 0, 255);
  }
  return rgb;
}

// A CSS colour: a name, #rgb, #rgba, #rrggbb, #rrggbbaa, rgb()/rgba(), hsl()/hsla() (the alpha is passed over: the model's colours are
// opaque). False for anything else, and for transparent (the text keeps its colour), currentcolor and the system colours.
bool parse_color(StringView text, uint32_t* color) {
  text = text.trimmed();
  bool bare_hex = text.size() == 6;
  for (uint64_t i = 0; bare_hex && i < 6; ++i) bare_hex = hex_digit(text[i]) >= 0;
  if (text.starts_with('#') || bare_hex) {
    // (old pages write <font color="ff0000"> without the '#')
    const StringView digits = text.starts_with('#') ? text.substr(1) : text;
    uint32_t value = 0;
    for (char c : digits) {
      const int32_t digit = hex_digit(c);
      if (digit < 0) [[unlikely]] return false;
      value = (value << 4) | static_cast<uint32_t>(digit);
    }
    if (digits.size() == 3 || digits.size() == 4) {
      const uint32_t v = digits.size() == 4 ? value >> 4 : value;
      *color = 0xFF000000u | (((v >> 8) & 0xF) * 0x110000u) | (((v >> 4) & 0xF) * 0x1100u) | ((v & 0xF) * 0x11u);
      return true;
    }
    if (digits.size() == 6 || digits.size() == 8) {
      *color = 0xFF000000u | (digits.size() == 8 ? value >> 8 : value);
      return true;
    }
    return false;
  }
  const uint64_t open = text.find('(');
  if (open != StringView::npos && text.ends_with(')')) {
    const StringView function = text.first(open).trimmed();
    const bool rgb = function.equals_ignore_case("rgb") || function.equals_ignore_case("rgba");
    const bool hsl = function.equals_ignore_case("hsl") || function.equals_ignore_case("hsla");
    if (!rgb && !hsl) return false;
    // Three numbers separated by commas or spaces, then perhaps "/ alpha" or ", alpha".
    int64_t values[3];
    bool percent[3];
    uint32_t count = 0;
    StringView rest = text.substr(open + 1, text.size() - open - 2);
    while (count < 3) {
      rest = rest.trimmed();
      if (rest.starts_with(',')) rest = rest.substr(1).trimmed();
      int64_t milli;
      StringView unit;
      if (!parse_number(rest, &milli, &unit)) [[unlikely]] return false;
      // (parse_number gives what follows as the unit: take the unit's letters off it)
      uint64_t length = 0;
      while (length < unit.size() && (is_letter(unit[length]) || unit[length] == '%')) ++length;
      const StringView own = unit.first(length);
      if (hsl && count == 0) {
        if (own.equals_ignore_case("turn")) milli *= 360;
        else if (own.equals_ignore_case("rad")) milli = milli * 180000 / 3141593;
        else if (own.equals_ignore_case("grad")) milli = milli * 9 / 10;
      }
      values[count] = milli;
      percent[count] = own == "%";
      ++count;
      rest = unit.substr(length);
    }
    if (rgb) {
      *color = 0xFF000000u | (channel(values[0], percent[0]) << 16) | (channel(values[1], percent[1]) << 8) | channel(values[2], percent[2]);
      return true;
    }
    const int64_t saturation = clamp_to<int64_t>(values[1] / 100, 0, 1000), lightness = clamp_to<int64_t>(values[2] / 100, 0, 1000);
    *color = 0xFF000000u | hsl_to_rgb(values[0] / 1000, saturation, lightness);
    return true;
  }
  for (const NamedColor& named : kNamedColors) {
    if (text.equals_ignore_case(named.name)) {
      *color = 0xFF000000u | named.rgb;
      return true;
    }
  }
  return false;
}

// The first family of a font-family list, without its quotes.
FontFamily parse_family(StringView text) {
  StringView first, rest;
  if (!text.split_once(',', &first, &rest)) first = text;
  first = first.trimmed();
  if (first.size() >= 2 && (first[0] == '"' || first[0] == '\'') && first.back() == first[0]) first = first.substr(1, first.size() - 2).trimmed();
  return family_for_font_name(first);
}

// Calls fn(name, value) for each declaration of a style attribute or a rule's body ("!important" taken off; quotes and brackets kept whole).
template <class F>
void for_each_declaration(StringView text, F&& fn) {
  uint64_t at = 0;
  while (at < text.size()) {
    const uint64_t start = at;
    char quote = 0;
    uint32_t depth = 0;
    while (at < text.size()) {
      const char c = text[at];
      if (quote != 0) {
        if (c == '\\' && at + 1 < text.size()) ++at;
        else if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '(') {
        ++depth;
      } else if (c == ')') {
        depth -= depth != 0;
      } else if (c == ';' && depth == 0) {
        break;
      }
      ++at;
    }
    const StringView declaration = text.substr(start, at - start);
    at += at < text.size();
    StringView name, value;
    if (!declaration.split_once(':', &name, &value)) continue;
    name = name.trimmed();
    while (name.starts_with("/*")) {
      const uint64_t end = name.find("*/");
      name = end == StringView::npos ? StringView() : name.substr(end + 2).trimmed();
    }
    value = value.trimmed();
    const uint64_t bang = value.rfind('!');
    if (bang != StringView::npos && value.substr(bang + 1).trimmed().equals_ignore_case("important")) value = value.first(bang).trimmed();
    if (!name.empty()) fn(name, value);
  }
}

// The words of a value separated by white space (quoted strings and brackets kept whole): calls fn(word) for each until it returns false.
template <class F>
void for_each_word(StringView text, F&& fn) {
  uint64_t at = 0;
  while (at < text.size()) {
    while (at < text.size() && is_space(text[at])) ++at;
    if (at >= text.size()) break;
    const uint64_t start = at;
    char quote = 0;
    uint32_t depth = 0;
    while (at < text.size()) {
      const char c = text[at];
      if (quote != 0) {
        if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '(') {
        ++depth;
      } else if (c == ')') {
        depth -= depth != 0;
      } else if (is_space(c) && depth == 0) {
        break;
      }
      ++at;
    }
    if (!fn(text.substr(start, at - start), text.substr(start))) break;
  }
}

ListKind list_kind_of(StringView value, ListKind current) {
  ListKind kind = current;
  for_each_word(value, [&](StringView word, StringView) {
    if (word.equals_ignore_case("none")) kind = ListKind::None;
    else if (word.equals_ignore_case("disc") || word.equals_ignore_case("circle") || word.equals_ignore_case("square") || word.starts_with('"') ||
             word.starts_with('\'') || word.equals_ignore_case("disclosure-open") || word.equals_ignore_case("disclosure-closed"))
      kind = ListKind::Bullet;
    else if (word.equals_ignore_case("inside") || word.equals_ignore_case("outside") || word.starts_with("url(") || word.equals_ignore_case("initial") ||
             word.equals_ignore_case("inherit"))
      return true;
    else kind = ListKind::Number;   // decimal, lower-roman, upper-alpha, ...
    return true;
  });
  return kind;
}

// --- reading --------------------------------------------------------------------------------------------------------------------------

enum class WhiteSpace : uint8_t { Normal, Pre, PreWrap, PreLine };
enum class Display : uint8_t { Unset, Inline, Block, ListItem, None };

// What the walk carries down the tree: the inherited styles and where the element stands.
struct Frame {
  const dom::Node* element = nullptr;
  TextStyle text;
  int32_t margin_left = 0;      // twips, of all the blocks this is in
  int32_t text_indent = 0;
  int32_t space_after = 0;      // of the innermost block
  uint16_t line_spacing = 100;
  Alignment alignment = Alignment::Left;
  WhiteSpace white_space = WhiteSpace::Normal;
  ListKind list_kind = ListKind::Bullet;   // what an item of the innermost list is
  uint8_t list_depth = 0;       // ul / ol around this
  uint8_t item_level = 0;       // of the list item this is in
  ListKind item_kind = ListKind::None;
  bool item = false;            // in a list item (or a paragraph Word marks as one)
  bool pre_element = false;     // in a <pre>: its lines are paragraphs
  bool block = false;           // the element is a block: leaving it ends the paragraph
  bool break_after = false;     // a page break comes after the element
};

// What an element says of itself that only a block takes (or that has to wait for the element's own font size).
struct Own {
  Display display = Display::Unset;
  StringView margin_left, margin_bottom, text_indent, line_height;
  bool align_given = false;
  Alignment align = Alignment::Left;
  bool break_before = false, break_after = false;
  bool list_given = false;
  ListKind list = ListKind::Bullet;
  uint8_t mso_level = 0;   // Word's "mso-list: l0 level2 lfo1" (a list paragraph of the level)
  bool mso_ignore = false; // Word's "mso-list: Ignore": the bullet it wrote out as text
  bool family_given = false;
  StringView font_size;
};

struct SheetRule {
  StringView tag, klass, body;
  uint32_t specificity = 0;
};

enum class PendingBreak : uint8_t { None, Line, Paragraph };

class HtmlReader {
 public:
  HtmlReader(NotingAllocator& scratch, Document& out) : scratch_(scratch), out_(out), frames_(scratch), rules_(scratch), pending_(scratch) {}

  Status run(StringView html);

 private:
  bool ok() const { return status_ == Status::Ok; }
  void fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
  }
  void model(Status status) {
    if (status != Status::Ok) [[unlikely]] fail(status);
  }

  void collect_sheets(const dom::Node* root);
  void parse_sheet(StringView css);
  void add_rule(StringView selector, StringView body);
  bool enter(const dom::Node* element);
  void leave(const dom::Node* element);
  void apply_declarations(StringView text, const Frame& parent, Frame* frame, Own* own) const;
  void apply_declaration(StringView name, StringView value, const Frame& parent, Frame* frame, Own* own) const;
  void element_defaults(const dom::Node* element, const Frame& parent, Frame* frame, Own* own) const;
  void text(StringView data);
  void line_break();
  [[nodiscard]] bool open_paragraph();
  void end_paragraph();
  void flush_pending_break();
  void flush_space();
  void put(StringView text, const TextStyle& style);
  void flush();
  const Frame& top() const { return frames_[frames_.count() - 1]; }

  NotingAllocator& scratch_;
  Document& out_;
  List<Frame> frames_;
  List<SheetRule> rules_;
  Status status_ = Status::Ok;
  // The paragraph being read.
  bool open_ = false;           // the last paragraph of the document is being filled
  bool any_ = false;            // a paragraph has been made (the first one is the document's own)
  ParagraphStyle paragraph_;
  String pending_;              // text not yet in the document, all in pending_style_
  TextStyle pending_style_;
  bool line_start_ = true;      // nothing (but collapsed white space) since the paragraph or line began
  bool pending_space_ = false;  // a collapsed space that is kept if more text follows on the line
  TextStyle space_style_;
  PendingBreak pending_break_ = PendingBreak::None;   // a <br> or a <pre> line end that counts only if text follows it
  TextStyle break_style_;
  TextStyle empty_style_;       // what the paragraph holds while it is empty (that of its first <br>)
  bool page_break_ = false;     // the next paragraph starts a page
  bool marker_pending_ = false; // a list item began and its first paragraph has not: that one gets the bullet
};

void HtmlReader::flush() {
  if (pending_.empty() || !ok()) return;
  model(out_.append_text(pending_.view(), pending_style_));
  pending_.clear();
}

void HtmlReader::put(StringView text, const TextStyle& style) {
  if (!pending_.empty() && !(style == pending_style_)) flush();
  pending_style_ = style;
  if (!pending_.append(text)) [[unlikely]] fail(Status::OutOfMemory);
}

bool HtmlReader::open_paragraph() {
  if (open_) return ok();
  const Frame& frame = top();
  ParagraphStyle style;
  style.alignment = frame.alignment;
  style.line_spacing = clamp_to<uint16_t>(frame.line_spacing, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing);
  style.space_after = clamp_to<uint16_t>(frame.space_after, 0, ParagraphStyle::kMaxSpace);
  int64_t left = frame.margin_left, first = frame.text_indent;
  if (frame.item) {
    left += int64_t{frame.item_level} * ParagraphStyle::kIndentStep;
    if (marker_pending_) {
      // (the item's bullet hangs before its text: a hanging first line says where the bullet is)
      style.list = frame.item_kind;
      if (first < 0) left += first;
      first = 0;
      marker_pending_ = false;
    } else {
      left += kListHang;   // a second paragraph of an item stands under the text of the first
    }
  }
  style.left_indent = clamp_to<uint16_t>(left, 0, ParagraphStyle::kMaxIndent);
  style.first_indent = clamp_to<int16_t>(first, -int64_t{style.left_indent}, ParagraphStyle::kMaxIndent);
  style.page_break_before = page_break_;
  page_break_ = false;
  if (any_) model(out_.append_paragraph(frame.text, ParagraphStyle()));
  any_ = true;
  open_ = true;
  paragraph_ = style;
  line_start_ = true;
  pending_space_ = false;
  pending_break_ = PendingBreak::None;
  empty_style_ = frame.text;
  return ok();
}

void HtmlReader::end_paragraph() {
  if (!open_ || !ok()) return;
  flush();
  // (a <br> at the end of a block makes no line of its own; it does hold an empty block open)
  pending_space_ = false;
  pending_break_ = PendingBreak::None;
  out_.set_last_paragraph_style(paragraph_);
  out_.set_last_empty_style(empty_style_);   // (nothing for a paragraph with text)
  open_ = false;
  line_start_ = true;
}

void HtmlReader::flush_pending_break() {
  const PendingBreak kind = pending_break_;
  pending_break_ = PendingBreak::None;
  if (kind == PendingBreak::Line) {
    put(StringView(kLineBreak), break_style_);
  } else if (kind == PendingBreak::Paragraph) {
    // A line end in <pre>: the next line is a paragraph in the same style.
    const ParagraphStyle style = paragraph_;
    end_paragraph();
    if (!open_paragraph()) return;
    paragraph_ = style;
    paragraph_.page_break_before = false;
    if (paragraph_.list != ListKind::None) {
      paragraph_.list = ListKind::None;
      paragraph_.left_indent = clamp_to<uint16_t>(int64_t{paragraph_.left_indent} + kListHang, 0, ParagraphStyle::kMaxIndent);
    }
  }
}

void HtmlReader::flush_space() {
  if (!pending_space_) return;
  pending_space_ = false;
  put(" ", space_style_);
}

void HtmlReader::line_break() {
  if (!open_paragraph()) return;
  flush_pending_break();
  pending_space_ = false;
  pending_break_ = PendingBreak::Line;
  break_style_ = top().text;
  if (pending_.empty() && out_.paragraph(out_.paragraph_count() - 1).size() == 0) empty_style_ = break_style_;
  line_start_ = true;
}

void HtmlReader::text(StringView data) {
  const Frame& frame = top();
  const TextStyle style = frame.text;
  const bool keep_spaces = frame.white_space == WhiteSpace::Pre || frame.white_space == WhiteSpace::PreWrap;
  const bool keep_lines = frame.white_space != WhiteSpace::Normal;
  uint64_t at = 0;
  while (at < data.size() && ok()) {
    const char c = data[at];
    if (c == '\n' && keep_lines) {
      ++at;
      if (!open_paragraph()) return;
      flush_pending_break();
      pending_space_ = false;
      pending_break_ = frame.pre_element ? PendingBreak::Paragraph : PendingBreak::Line;
      break_style_ = style;
      if (pending_.empty() && out_.paragraph(out_.paragraph_count() - 1).size() == 0) empty_style_ = style;
      line_start_ = true;
      continue;
    }
    if (is_space(c) && !keep_spaces) {
      ++at;
      if (!line_start_ && !pending_space_) {
        pending_space_ = true;
        space_style_ = style;
      }
      continue;
    }
    // A stretch of text up to the next white space that collapses or line end that counts.
    const uint64_t start = at;
    while (at < data.size()) {
      const char d = data[at];
      if ((d == '\n' && keep_lines) || (is_space(d) && !keep_spaces)) break;
      ++at;
    }
    if (!open_paragraph()) return;
    flush_pending_break();
    flush_space();
    StringView piece = data.substr(start, at - start);
    // (a carriage return or form feed kept by white-space: pre is no character of the model; a kept tab is)
    if (keep_spaces) {
      uint64_t from = 0;
      for (uint64_t i = 0; i < piece.size(); ++i) {
        if (piece[i] == '\r' || piece[i] == '\f') {
          put(piece.substr(from, i - from), style);
          from = i + 1;
        }
      }
      piece = piece.substr(from);
    }
    put(piece, style);
    line_start_ = false;
  }
}

void HtmlReader::element_defaults(const dom::Node* element, const Frame& parent, Frame* frame, Own* own) const {
  const StringView tag = element->name.view();
  constexpr StringView blocks[] = {"p", "div", "li", "blockquote", "pre", "tr", "td", "th", "address", "article", "aside", "section", "header", "footer", "nav",
                                   "main", "figure", "figcaption", "dl", "dt", "dd", "ul", "ol", "menu", "dir", "table", "tbody", "thead", "tfoot", "caption",
                                   "form", "fieldset", "legend", "center", "hr", "details", "summary", "hgroup", "listing", "xmp", "plaintext", "body", "html",
                                   "h1", "h2", "h3", "h4", "h5", "h6", "search", "dialog", "noscript"};
  for (const StringView& block : blocks) {
    if (tag == block) {
      own->display = Display::Block;
      break;
    }
  }
  if (tag.size() == 2 && tag[0] == 'h' && static_cast<uint8_t>(tag[1] - '1') < 6) {
    frame->text.flags |= TextStyle::kBold;
    frame->text.size = heading_size(static_cast<uint32_t>(tag[1] - '0'));
  } else if (tag == "p") {
    own->margin_bottom = "1em";
  } else if (tag == "b" || tag == "strong") {
    frame->text.flags |= TextStyle::kBold;
  } else if (tag == "th") {
    frame->text.flags |= TextStyle::kBold;
    own->align_given = true;
    own->align = Alignment::Center;
  } else if (tag == "i" || tag == "em" || tag == "cite" || tag == "var" || tag == "dfn" || tag == "address") {
    frame->text.flags |= TextStyle::kItalic;
  } else if (tag == "u" || tag == "ins") {
    frame->text.flags |= TextStyle::kUnderline;
  } else if (tag == "s" || tag == "strike" || tag == "del") {
    frame->text.flags |= TextStyle::kStrike;
  } else if (tag == "code" || tag == "tt" || tag == "kbd" || tag == "samp") {
    frame->text.family = FontFamily::Mono;
  } else if (tag == "pre" || tag == "listing" || tag == "xmp" || tag == "plaintext") {
    frame->text.family = FontFamily::Mono;
    frame->white_space = WhiteSpace::Pre;
    frame->pre_element = true;
  } else if (tag == "small" || tag == "sub" || tag == "sup") {
    frame->text.size = clamp_size(int64_t{parent.text.size} * 5 / 6);
  } else if (tag == "big") {
    frame->text.size = clamp_size(int64_t{parent.text.size} * 6 / 5);
  } else if (tag == "center") {
    own->align_given = true;
    own->align = Alignment::Center;
  } else if (tag == "blockquote" || tag == "dd") {
    own->margin_left = "36pt";
  } else if (tag == "ul" || tag == "menu" || tag == "dir") {
    frame->list_kind = ListKind::Bullet;
  } else if (tag == "ol") {
    frame->list_kind = ListKind::Number;
  } else if (tag == "li") {
    own->display = Display::ListItem;
  } else if (tag == "font") {
    StringView value;
    if (dom::get_attribute(element, "face", &value)) frame->text.family = parse_family(value);
    uint16_t size;
    if (dom::get_attribute(element, "size", &value) && parse_font_element_size(value, &size)) frame->text.size = size;
    uint32_t color;
    if (dom::get_attribute(element, "color", &value) && parse_color(value, &color)) frame->text.color = color;
  }
  StringView value;
  if (dom::get_attribute(element, "align", &value)) {
    value = value.trimmed();
    constexpr StringView names[] = {"left", "center", "right", "justify"};
    for (uint32_t i = 0; i < 4; ++i) {
      if (value.equals_ignore_case(names[i])) {
        own->align_given = true;
        own->align = static_cast<Alignment>(i);
      }
    }
  }
  if ((tag == "ol" || tag == "ul" || tag == "li") && dom::get_attribute(element, "type", &value)) {
    value = value.trimmed();
    const bool bullet = value.equals_ignore_case("disc") || value.equals_ignore_case("circle") || value.equals_ignore_case("square");
    own->list_given = true;
    own->list = bullet ? ListKind::Bullet : ListKind::Number;
  }
}

void HtmlReader::apply_declaration(StringView name, StringView value, const Frame& parent, Frame* frame, Own* own) const {
  if (name.equals_ignore_case("font-family")) {
    frame->text.family = parse_family(value);
  } else if (name.equals_ignore_case("font-size")) {
    own->font_size = value;
  } else if (name.equals_ignore_case("font-weight")) {
    int64_t milli;
    StringView unit;
    const bool bold = value.equals_ignore_case("bold") || value.equals_ignore_case("bolder") || (parse_number(value, &milli, &unit) && milli >= 600000);
    const bool light = value.equals_ignore_case("normal") || value.equals_ignore_case("lighter") || (parse_number(value, &milli, &unit) && milli < 600000);
    if (bold) frame->text.flags |= TextStyle::kBold;
    if (light) frame->text.flags &= static_cast<uint8_t>(~TextStyle::kBold);
  } else if (name.equals_ignore_case("font-style")) {
    if (value.equals_ignore_case("italic") || value.starts_with("oblique")) frame->text.flags |= TextStyle::kItalic;
    else if (value.equals_ignore_case("normal")) frame->text.flags &= static_cast<uint8_t>(~TextStyle::kItalic);
  } else if (name.equals_ignore_case("font")) {
    // [style] [variant] [weight] size[/line-height] family, ...
    bool sized = false;
    for_each_word(value, [&](StringView word, StringView rest) {
      if (!sized) {
        if (word.equals_ignore_case("italic") || word.equals_ignore_case("oblique")) frame->text.flags |= TextStyle::kItalic;
        else if (word.equals_ignore_case("bold") || word.equals_ignore_case("bolder") || word == "600" || word == "700" || word == "800" || word == "900")
          frame->text.flags |= TextStyle::kBold;
        else if (is_digit(word[0]) || word[0] == '.' || word.contains('/') || word.ends_with("small") || word.ends_with("large") || word.equals_ignore_case("medium")) {
          StringView size = word, height;
          if (word.split_once('/', &size, &height)) own->line_height = height;
          own->font_size = size;
          sized = true;
        }
        return true;
      }
      frame->text.family = parse_family(rest);
      return false;
    });
  } else if (name.equals_ignore_case("color")) {
    uint32_t color;
    if (parse_color(value, &color)) frame->text.color = color;
  } else if (name.equals_ignore_case("text-decoration") || name.equals_ignore_case("text-decoration-line")) {
    for_each_word(value, [&](StringView word, StringView) {
      if (word.ends_with(',')) word = word.first(word.size() - 1);   // (AbiWord writes "underline, line-through")
      if (word.equals_ignore_case("underline")) frame->text.flags |= TextStyle::kUnderline;
      else if (word.equals_ignore_case("line-through")) frame->text.flags |= TextStyle::kStrike;
      else if (word.equals_ignore_case("none")) frame->text.flags &= static_cast<uint8_t>(~(TextStyle::kUnderline | TextStyle::kStrike));
      return true;
    });
  } else if (name.equals_ignore_case("text-align")) {
    constexpr StringView names[] = {"left", "center", "right", "justify", "start", "end", "-webkit-center", "-moz-center", "-webkit-left", "-webkit-right"};
    constexpr Alignment values[] = {Alignment::Left, Alignment::Center, Alignment::Right, Alignment::Justify, Alignment::Left,
                                    Alignment::Right, Alignment::Center, Alignment::Center, Alignment::Left, Alignment::Right};
    for (uint32_t i = 0; i < 10; ++i) {
      if (value.equals_ignore_case(names[i])) {
        own->align_given = true;
        own->align = values[i];
      }
    }
  } else if (name.equals_ignore_case("margin-left") || name.equals_ignore_case("margin-inline-start")) {
    own->margin_left = value;
  } else if (name.equals_ignore_case("margin-bottom") || name.equals_ignore_case("margin-block-end")) {
    own->margin_bottom = value;
  } else if (name.equals_ignore_case("margin")) {
    // One to four lengths: top, right, bottom, left (the missing ones repeat those given).
    StringView words[4];
    uint32_t count = 0;
    for_each_word(value, [&](StringView word, StringView) {
      if (count < 4) words[count++] = word;
      return count < 4;
    });
    if (count != 0) {
      own->margin_bottom = words[count >= 3 ? 2 : 0];
      own->margin_left = words[count == 4 ? 3 : count >= 2 ? 1 : 0];
    }
  } else if (name.equals_ignore_case("text-indent")) {
    own->text_indent = value;
  } else if (name.equals_ignore_case("line-height")) {
    own->line_height = value;
  } else if (name.equals_ignore_case("page-break-before") || name.equals_ignore_case("break-before")) {
    own->break_before = value.equals_ignore_case("always") || value.equals_ignore_case("page") || value.equals_ignore_case("left") ||
                        value.equals_ignore_case("right") || value.equals_ignore_case("recto") || value.equals_ignore_case("verso");
  } else if (name.equals_ignore_case("page-break-after") || name.equals_ignore_case("break-after")) {
    own->break_after = value.equals_ignore_case("always") || value.equals_ignore_case("page") || value.equals_ignore_case("left") ||
                       value.equals_ignore_case("right") || value.equals_ignore_case("recto") || value.equals_ignore_case("verso");
  } else if (name.equals_ignore_case("white-space") || name.equals_ignore_case("white-space-collapse")) {
    if (value.equals_ignore_case("pre") || value.equals_ignore_case("preserve") || value.equals_ignore_case("break-spaces")) frame->white_space = WhiteSpace::Pre;
    else if (value.equals_ignore_case("pre-wrap")) frame->white_space = WhiteSpace::PreWrap;
    else if (value.equals_ignore_case("pre-line") || value.equals_ignore_case("preserve-breaks")) frame->white_space = WhiteSpace::PreLine;
    else if (value.equals_ignore_case("normal") || value.equals_ignore_case("nowrap") || value.equals_ignore_case("collapse")) frame->white_space = WhiteSpace::Normal;
    // (a <pre> told to wrap or collapse keeps its lines as paragraphs only while they are kept)
    frame->pre_element = parent.pre_element || frame->pre_element;
  } else if (name.equals_ignore_case("display")) {
    if (value.equals_ignore_case("none")) own->display = Display::None;
    else if (value.equals_ignore_case("list-item")) own->display = Display::ListItem;
    else if (value.starts_with("inline") || value.equals_ignore_case("contents") || value.equals_ignore_case("ruby")) own->display = Display::Inline;
    else own->display = Display::Block;   // block, flex, grid, table, table-cell, ...
  } else if (name.equals_ignore_case("list-style-type") || name.equals_ignore_case("list-style")) {
    own->list_given = true;
    own->list = list_kind_of(value, frame->list_kind);
  } else if (name.equals_ignore_case("mso-list")) {
    if (value.equals_ignore_case("ignore")) {
      own->mso_ignore = true;
    } else {
      for_each_word(value, [&](StringView word, StringView) {
        uint64_t level;
        if (word.size() > 5 && word.first(5).equals_ignore_case("level") && word.substr(5).parse_uint(&level) && level >= 1 && level <= 12)
          own->mso_level = static_cast<uint8_t>(level);
        return true;
      });
    }
  }
}

void HtmlReader::apply_declarations(StringView text, const Frame& parent, Frame* frame, Own* own) const {
  for_each_declaration(text, [&](StringView name, StringView value) { apply_declaration(name, value, parent, frame, own); });
}

// The marker text Word writes for a list paragraph ("1.", "a)", "·") says whether the list is numbered.
ListKind kind_of_marker(const dom::Node* paragraph, NotingAllocator& scratch) {
  for (const dom::Node* node = paragraph->first_child; node != nullptr; node = dom::next_in_tree(node, paragraph)) {
    StringView style;
    if (!node->is_element() || !dom::get_attribute(node, "style", &style)) continue;
    bool ignore = false;
    for_each_declaration(style, [&](StringView name, StringView value) { ignore |= name.equals_ignore_case("mso-list") && value.equals_ignore_case("ignore"); });
    if (!ignore) continue;
    String text(scratch);
    dom::text_content(node, &text);
    const StringView marker = text.view().trimmed();
    uint64_t at = 0;
    while (at < marker.size() && (is_digit(marker[at]) || is_letter(marker[at]))) ++at;
    return at != 0 && at < marker.size() && (marker[at] == '.' || marker[at] == ')') ? ListKind::Number : ListKind::Bullet;
  }
  return ListKind::Bullet;
}

bool HtmlReader::enter(const dom::Node* element) {
  const StringView tag = element->name.view();
  constexpr StringView skipped[] = {"head", "script", "style", "template", "title", "meta", "link", "img", "input", "select", "textarea", "button", "option",
                                    "optgroup", "datalist", "iframe", "object", "embed", "video", "audio", "canvas", "svg", "math", "noembed", "noframes",
                                    "frameset", "frame", "map", "area", "picture", "source", "track", "param", "base", "basefont", "bgsound", "rp", "slot"};
  for (const StringView& name : skipped)
    if (tag == name) return false;
  if (dom::has_attribute(element, "hidden")) return false;
  if (tag == "br") {
    line_break();
    return false;
  }
  const Frame& parent = top();
  Frame frame = parent;
  frame.element = element;
  frame.block = false;
  frame.break_after = false;
  Own own;
  element_defaults(element, parent, &frame, &own);
  // The style sheet's rules by specificity (and in order within one), then the style attribute.
  constexpr uint32_t specificities[] = {0, 1, 10, 11};
  for (uint32_t specificity : specificities) {
    for (const SheetRule& rule : rules_.view()) {
      if (rule.specificity != specificity) continue;
      if (!rule.tag.empty() && !tag.equals_ignore_case(rule.tag)) continue;
      if (!rule.klass.empty() && !dom::has_class(element, rule.klass)) continue;
      apply_declarations(rule.body, parent, &frame, &own);
    }
  }
  StringView style;
  if (dom::get_attribute(element, "style", &style)) apply_declarations(style, parent, &frame, &own);
  if (own.display == Display::None || own.mso_ignore) return false;
  if (tag == "o:p") {
    // Word's paragraph end mark: "<o:p>&nbsp;</o:p>" is what an empty paragraph holds.
    String content(scratch_);
    dom::text_content(element, &content);
    bool blank = true;
    for (uint64_t at = 0; at < content.size();) {
      const uint32_t c = next_code_point(content.view(), &at);
      blank &= c == 0xA0 || c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }
    if (blank) {
      (void)open_paragraph();
      return false;
    }
  }

  // The element's own font size first: em in the other lengths means it.
  uint16_t size;
  if (!own.font_size.empty() && parse_font_size(own.font_size, parent.text.size, &size)) frame.text.size = size;
  const bool block = own.display == Display::Block || own.display == Display::ListItem;
  if (tag == "ul" || tag == "ol" || tag == "menu" || tag == "dir") {
    frame.list_depth = clamp_to<uint8_t>(int64_t{parent.list_depth} + 1, 0, 13);
    frame.item = false;
    if (own.list_given) frame.list_kind = own.list;
  }
  if (own.display == Display::ListItem) {
    if (own.list_given) frame.list_kind = own.list;
    frame.item = true;
    frame.item_level = static_cast<uint8_t>(frame.list_depth > 0 ? frame.list_depth - 1 : 0);
    frame.item_kind = frame.list_kind;
  }
  if (own.mso_level != 0) {
    frame.item = true;
    frame.item_level = static_cast<uint8_t>(own.mso_level - 1);
    frame.item_kind = kind_of_marker(element, scratch_);
    // (Word's indents say where the text and the bullet of its own list levels stand: the level says it here)
    own.margin_left = StringView();
    own.text_indent = StringView();
    frame.margin_left = 0;
    frame.text_indent = 0;
  }
  if (block) {
    end_paragraph();
    if (own.break_before) page_break_ = true;
    if (own.display == Display::ListItem || own.mso_level != 0) marker_pending_ = true;
    frame.block = true;
    frame.break_after = own.break_after;
    frame.space_after = 0;
    int64_t twips;
    if (!own.margin_left.empty() && parse_length(own.margin_left, frame.text.size, kTextWidth, &twips))
      frame.margin_left = clamp_to<int32_t>(int64_t{parent.margin_left} + twips, -ParagraphStyle::kMaxIndent, 2 * ParagraphStyle::kMaxIndent);
    if (!own.margin_bottom.empty() && parse_length(own.margin_bottom, frame.text.size, kTextWidth, &twips))
      frame.space_after = clamp_to<int32_t>(twips, 0, ParagraphStyle::kMaxSpace);
    if (!own.text_indent.empty() && parse_length(own.text_indent, frame.text.size, kTextWidth, &twips))
      frame.text_indent = clamp_to<int32_t>(twips, -ParagraphStyle::kMaxIndent, ParagraphStyle::kMaxIndent);
    if (own.align_given) frame.alignment = own.align;
  }
  if (!own.line_height.empty()) {
    // A number or a percentage multiplies the font's height; a length is taken against the font size.
    const StringView value = own.line_height.trimmed();
    int64_t milli, twips;
    StringView unit;
    if (value.equals_ignore_case("normal")) frame.line_spacing = 100;
    else if (parse_number(value, &milli, &unit) && unit.empty()) frame.line_spacing = clamp_to<uint16_t>(milli / 10, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing);
    else if (parse_number(value, &milli, &unit) && unit == "%") frame.line_spacing = clamp_to<uint16_t>(round_milli(milli), ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing);
    else if (parse_length(value, frame.text.size, 0, &twips) && frame.text.size != 0)
      frame.line_spacing = clamp_to<uint16_t>(twips * 100 / (int64_t{frame.text.size} * 10), ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing);
  }
  if (tag == "hr") {
    end_paragraph();
    return false;
  }
  if (frames_.count() >= kMaxDepth) {
    // Too deep to follow: the element's text is read in the style of what it is in.
    if (block) end_paragraph();
    return true;
  }
  if (!frames_.push_back(frame)) [[unlikely]] {
    fail(Status::OutOfMemory);
    return false;
  }
  return true;
}

void HtmlReader::leave(const dom::Node* element) {
  if (frames_.count() <= 1 || top().element != element) {
    // (an element past kMaxDepth: it pushed nothing)
    return;
  }
  const Frame frame = top();
  (void)frames_.remove_at(frames_.count() - 1);
  if (frame.block) {
    end_paragraph();
    if (frame.break_after) page_break_ = true;
  }
}

void HtmlReader::add_rule(StringView selector, StringView body) {
  selector = selector.trimmed();
  if (selector.starts_with('*')) selector = selector.substr(1);
  uint64_t at = 0;
  while (at < selector.size() && (is_letter(selector[at]) || is_digit(selector[at]) || selector[at] == '-' || selector[at] == '_' || selector[at] == ':')) ++at;
  // (a ':' after a tag name is a pseudo-class, which is not read; Word's "o:p" has no rules)
  SheetRule rule;
  rule.tag = selector.first(at);
  rule.body = body;
  if (rule.tag.contains(':')) return;
  StringView rest = selector.substr(at);
  if (rest.starts_with('.')) {
    uint64_t end = 1;
    while (end < rest.size() && (is_letter(rest[end]) || is_digit(rest[end]) || rest[end] == '-' || rest[end] == '_')) ++end;
    rule.klass = rest.substr(1, end - 1);
    if (rule.klass.empty()) return;
    rest = rest.substr(end);
  }
  if (!rest.empty() || (rule.tag.empty() && rule.klass.empty() && !selector.empty())) return;   // (combinators, ids, attributes, pseudo-classes)
  rule.specificity = (rule.tag.empty() ? 0u : 1u) + (rule.klass.empty() ? 0u : 10u);
  if (rules_.count() >= kMaxRules) return;
  if (!rules_.push_back(rule)) [[unlikely]] fail(Status::OutOfMemory);
}

void HtmlReader::parse_sheet(StringView css) {
  uint64_t at = 0;
  const uint64_t size = css.size();
  // The end of a block that opens at css[open] == '{' (the place after its '}', or the end).
  auto block_end = [&](uint64_t open) {
    uint32_t depth = 0;
    char quote = 0;
    for (uint64_t i = open; i < size; ++i) {
      const char c = css[i];
      if (quote != 0) {
        if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '{') {
        ++depth;
      } else if (c == '}' && --depth == 0) {
        return i + 1;
      }
    }
    return size;
  };
  while (at < size && ok()) {
    const StringView rest = css.substr(at);
    if (is_space(css[at])) {
      ++at;
    } else if (rest.starts_with("<!--")) {
      at += 4;
    } else if (rest.starts_with("-->")) {
      at += 3;
    } else if (rest.starts_with("/*")) {
      const uint64_t end = rest.find("*/", 2);
      at = end == StringView::npos ? size : at + end + 2;
    } else if (css[at] == '@') {
      // An at-rule: to its ';' or past its block (@media, @page and @font-face are not read).
      uint64_t i = at;
      while (i < size && css[i] != ';' && css[i] != '{') ++i;
      at = i >= size ? size : css[i] == ';' ? i + 1 : block_end(i);
    } else {
      const uint64_t open = css.find('{', at);
      if (open == StringView::npos) break;
      const uint64_t end = block_end(open);
      const StringView selectors = css.substr(at, open - at);
      const uint64_t body_end = end > open + 1 && css[end - 1] == '}' ? end - 1 : end;
      const StringView body = css.substr(open + 1, body_end - (open + 1));
      StringView list = selectors, one;
      while (list.next_token(',', &one)) add_rule(one, body);
      at = end;
    }
  }
}

void HtmlReader::collect_sheets(const dom::Node* root) {
  for (const dom::Node* node = root; node != nullptr && ok(); node = dom::next_in_tree(node, root)) {
    if (!node->is_tag("style")) continue;
    for (const dom::Node* child = node->first_child; child != nullptr; child = child->next)
      if (child->is_text()) parse_sheet(child->data.view());
  }
}

Status HtmlReader::run(StringView html) {
  dom::Document page(scratch_);
  const bool built = dom::build_document(page, html, nullptr);
  if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;
  (void)built;   // (a page past the node limit is read as far as it went)
  const dom::Node* root = page.document_element();
  if (root == nullptr) return Status::Ok;
  collect_sheets(root);
  // What a browser shows a page in when it says nothing: Times, 12 points.
  Frame base;
  base.text.family = FontFamily::Serif;
  base.text.size = 24;
  base.element = nullptr;
  if (!frames_.push_back(base)) [[unlikely]] return Status::OutOfMemory;
  const dom::Node* node = root;
  while (ok()) {
    bool into = false;
    if (node->is_element()) into = enter(node);
    else if (node->is_text()) text(node->data.view());
    if (into && node->first_child != nullptr) {
      node = node->first_child;
      continue;
    }
    if (into) leave(node);
    while (node != root && node->next == nullptr) {
      node = node->parent;
      leave(node);
    }
    if (node == root) break;
    node = node->next;
  }
  end_paragraph();
  if (scratch_.failed()) [[unlikely]] fail(Status::OutOfMemory);
  return status_;
}

// --- writing --------------------------------------------------------------------------------------------------------------------------

class HtmlWriter {
 public:
  HtmlWriter(const Document& document, String* out) : document_(document), out_(*out) {}
  bool run();

 private:
  // What an item's list items inherit from it (text-align, line-height and text-indent are inherited in CSS, and the reader adds up
  // margin-left from item to item).
  struct Inherited {
    Alignment alignment = Alignment::Left;
    uint16_t line_spacing = 100;
    int32_t text_indent = 0;
    int32_t margin_left = 0;
  };
  struct OpenList {
    ListKind kind = ListKind::Bullet;
    bool item_open = false;
    Inherited inherited;   // in the open item
  };

  void put(StringView text) { ok_ = ok_ && out_.append(text); }
  void put_char(char c) { ok_ = ok_ && out_.push_back(c); }
  void put_points(int64_t twips);
  void put_escaped(StringView text);
  void put_title();
  void paragraph_style(const ParagraphStyle& style);
  void item_style(const ParagraphStyle& style, int32_t rest, uint32_t level);
  void runs(const Paragraph& paragraph, const TextStyle& base);
  void open_list(ListKind kind);
  void close_list();

  const Document& document_;
  String& out_;
  bool ok_ = true;
  OpenList lists_[13];
  uint32_t depth_ = 0;
};

// Twips as points, with as many decimals (up to two) as it takes: 1 twip is 0.05 pt.
void HtmlWriter::put_points(int64_t twips) {
  if (twips < 0) {
    put_char('-');
    twips = -twips;
  }
  const int64_t hundredths = twips * 5;
  ok_ = ok_ && out_.append_int(hundredths / 100);
  const int64_t fraction = hundredths % 100;
  if (fraction != 0) {
    put_char('.');
    put_char(static_cast<char>('0' + fraction / 10));
    if (fraction % 10 != 0) put_char(static_cast<char>('0' + fraction % 10));
  }
  put("pt");
}

void HtmlWriter::put_escaped(StringView text) {
  uint64_t from = 0;
  for (uint64_t at = 0; at < text.size(); ++at) {
    const char c = text[at];
    const StringView entity = c == '&' ? StringView("&amp;") : c == '<' ? StringView("&lt;") : c == '>' ? StringView("&gt;") : c == '"' ? StringView("&quot;") : StringView();
    if (entity.empty()) continue;
    put(text.substr(from, at - from));
    put(entity);
    from = at + 1;
  }
  put(text.substr(from));
}

void HtmlWriter::put_title() {
  // The first paragraph that has text, its white space made single spaces, at most 80 characters.
  for (uint32_t p = 0; p < document_.paragraph_count(); ++p) {
    const StringView text = document_.paragraph(p).text();
    String title(document_.allocator());
    uint32_t characters = 0;
    bool space = false;
    for (uint64_t at = 0; at < text.size() && characters < 80;) {
      const uint32_t c = next_code_point(text, &at);
      if (c == ' ' || c == '\t' || c == kLineBreakCodePoint || c == 0xA0) {
        space = !title.empty();
        continue;
      }
      if (space) {
        ok_ = ok_ && title.push_back(' ');
        ++characters;
        space = false;
        if (characters >= 80) break;
      }
      ok_ = ok_ && append_code_point(&title, c);
      ++characters;
    }
    if (title.empty()) continue;
    put_escaped(title.view());
    return;
  }
  put("Document");
}

void HtmlWriter::paragraph_style(const ParagraphStyle& style) {
  constexpr StringView alignments[] = {"left", "center", "right", "justify"};
  bool any = false;
  auto start = [&](StringView property) {
    put(any ? StringView(";") : StringView(" style=\""));
    put(property);
    any = true;
  };
  if (style.alignment != Alignment::Left) {
    start("text-align:");
    put(alignments[static_cast<uint32_t>(style.alignment) & 3]);
  }
  if (style.left_indent != 0) {
    start("margin-left:");
    put_points(style.left_indent);
  }
  if (style.first_indent != 0) {
    start("text-indent:");
    put_points(style.first_indent);
  }
  if (style.line_spacing != 100) {
    start("line-height:");
    ok_ = ok_ && out_.append_uint(style.line_spacing);
    put("%");
  }
  if (style.space_after != 0) {
    start("margin-bottom:");
    put_points(style.space_after);
  }
  if (style.page_break_before) {
    start("page-break-before:always;break-before:page");
  }
  if (any) put("\"");
}

// A list item's style, against what it inherits from the item it is in: what differs is written, the default values included.
void HtmlWriter::item_style(const ParagraphStyle& style, int32_t rest, uint32_t level) {
  constexpr StringView alignments[] = {"left", "center", "right", "justify"};
  const Inherited inherited = level > 0 ? lists_[level - 1].inherited : Inherited();
  Inherited own;
  own.alignment = style.alignment;
  own.line_spacing = style.line_spacing;
  own.text_indent = style.first_indent > 0 ? style.first_indent : 0;   // (a hanging line is where the bullet goes)
  own.margin_left = rest;
  lists_[level].inherited = own;
  bool any = false;
  auto start = [&](StringView property) {
    put(any ? StringView(";") : StringView(" style=\""));
    put(property);
    any = true;
  };
  if (own.alignment != inherited.alignment) {
    start("text-align:");
    put(alignments[static_cast<uint32_t>(own.alignment) & 3]);
  }
  if (own.margin_left != inherited.margin_left) {
    start("margin-left:");
    put_points(int64_t{own.margin_left} - inherited.margin_left);
  }
  if (own.text_indent != inherited.text_indent) {
    start("text-indent:");
    put_points(own.text_indent);
  }
  if (own.line_spacing != inherited.line_spacing) {
    start("line-height:");
    ok_ = ok_ && out_.append_uint(own.line_spacing);
    put("%");
  }
  if (style.space_after != 0) {
    start("margin-bottom:");
    put_points(style.space_after);
  }
  if (style.page_break_before) start("page-break-before:always;break-before:page");
  if (any) put("\"");
}

void HtmlWriter::runs(const Paragraph& paragraph, const TextStyle& base) {
  const StringView text = paragraph.text();
  // (a <br> at the end of a block makes no line; one more does, and holds an empty block open: it goes in the last run, which gives an
  // empty paragraph its style)
  const bool ends_with_break = text.empty() || text.ends_with(StringView(kLineBreak));
  const ArrayView<const Run> all = paragraph.runs();
  uint32_t start = 0;
  for (uint64_t index = 0; index < all.size(); ++index) {
    const TextStyle& style = all[index].style;
    // A span for each stretch of runs in one font, size and colour: every one says them (a reader that takes no style sheet still gets
    // them), and its colour unless it is black. (In a heading, which is all bold, the bold comes from the heading.)
    const bool opens = index == 0 || style.family != all[index - 1].style.family || style.size != all[index - 1].style.size ||
                       style.color != all[index - 1].style.color;
    if (opens) {
      // (the name in quotes: AbiWord takes a family only so)
      put("<span style=\"font-family:'");
      put(font_name_for(style.family));
      put("', ");
      put(css_family_for(style.family));
      put(";font-size:");
      put_points(int64_t{style.size} * 10);
      if (style.color != 0xFF000000u) {
        put(";color:#");
        ok_ = ok_ && append_hex_color(&out_, style.color);
      }
      put("\">");
    }
    const bool bold = style.bold() && !base.bold();
    if (bold) put("<b>");
    if (style.italic()) put("<i>");
    // (both lines in one declaration: AbiWord keeps only the innermost of <u><s>)
    const bool both = style.underline() && style.strike();
    if (both) put("<span style=\"text-decoration:underline line-through\">");
    else if (style.underline()) put("<u>");
    else if (style.strike()) put("<s>");
    const StringView piece = text.substr(start, all[index].end - start);
    uint64_t from = 0;
    for (uint64_t at = 0; at < piece.size();) {
      const uint64_t here = at;
      if (next_code_point(piece, &at) != kLineBreakCodePoint) continue;
      put_escaped(piece.substr(from, here - from));
      put("<br>");
      from = at;
    }
    put_escaped(piece.substr(from));
    if (index + 1 == all.size() && ends_with_break) put("<br>");
    if (both) put("</span>");
    else if (style.strike()) put("</s>");
    else if (style.underline()) put("</u>");
    if (style.italic()) put("</i>");
    if (bold) put("</b>");
    const bool closes = index + 1 == all.size() || style.family != all[index + 1].style.family || style.size != all[index + 1].style.size ||
                        style.color != all[index + 1].style.color;
    if (closes) put("</span>");
    start = all[index].end;
  }
}

void HtmlWriter::open_list(ListKind kind) {
  put(kind == ListKind::Number ? StringView("<ol>\n") : StringView("<ul>\n"));
  lists_[depth_].kind = kind;
  lists_[depth_].item_open = false;
  ++depth_;
}

void HtmlWriter::close_list() {
  --depth_;
  if (lists_[depth_].item_open) put("</li>\n");
  put(lists_[depth_].kind == ListKind::Number ? StringView("</ol>") : StringView("</ul>"));
  // (inside an item, white space would be text: the item keeps its spaces)
  if (depth_ == 0) put("\n");
}

bool HtmlWriter::run() {
  out_.clear();
  put("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n<title>");
  put_title();
  put("</title>\n<style>\n"
      "p, li, h1, h2, h3 { margin-top: 0; margin-bottom: 0; white-space: pre-wrap }\n"
      "ul, ol { margin-top: 0; margin-bottom: 0; padding-left: 18pt; white-space: normal }\n"
      "li > ul, li > ol { padding-left: 36pt }\n"
      "</style>\n</head>\n<body>\n");
  const Paragraph* previous = nullptr;
  for (uint32_t p = 0; ok_ && p < document_.paragraph_count(); ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    const ParagraphStyle& style = paragraph.style();
    if (style.list == ListKind::None) {
      while (depth_ > 0) close_list();
      const uint32_t level = heading_level_of(paragraph);
      TextStyle base;
      if (level != 0) {
        base.flags = TextStyle::kBold;
        put("<h");
        put_char(static_cast<char>('0' + level));
      } else {
        put("<p");
      }
      paragraph_style(style);
      put(">");
      runs(paragraph, base);
      if (level != 0) {
        put("</h");
        put_char(static_cast<char>('0' + level));
        put(">\n");
      } else {
        put("</p>\n");
      }
      previous = &paragraph;
      continue;
    }
    uint32_t level = style.left_indent / ParagraphStyle::kIndentStep;
    if (level > 12) level = 12;
    const int32_t rest = style.left_indent - static_cast<int32_t>(level * ParagraphStyle::kIndentStep);
    // A numbered item that does not follow one at its indent starts its numbers again: a list of its own.
    const bool restart = style.list == ListKind::Number &&
                         !(previous != nullptr && previous->style().list == ListKind::Number && previous->style().left_indent == style.left_indent);
    while (depth_ > level + 1) close_list();
    if (depth_ == level + 1) {
      if (lists_[level].kind != style.list || restart) {
        close_list();
      } else if (lists_[level].item_open) {
        put("</li>\n");
        lists_[level].item_open = false;
      }
    }
    while (depth_ < level + 1) {
      const bool between = depth_ < level;
      open_list(style.list);
      if (between) {
        // A level with no item of its own: an item without a bullet holds the list below.
        put("<li style=\"list-style-type:none\">");
        lists_[depth_ - 1].item_open = true;
        lists_[depth_ - 1].inherited = depth_ >= 2 ? lists_[depth_ - 2].inherited : Inherited();
      }
    }
    put("<li");
    item_style(style, rest, level);
    put(">");
    runs(paragraph, TextStyle());
    lists_[level].item_open = true;
    previous = &paragraph;
  }
  while (depth_ > 0) close_list();
  put("</body>\n</html>\n");
  if (!ok_) [[unlikely]] out_.clear();
  return ok_;
}

// The bytes as ASCII after a byte order mark (UTF-16 is looked at a byte in two).
bool starts_html(ConstByteView data) {
  uint64_t at = 0, step = 1;
  if (data.size() >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
    at = 3;
  } else if (data.size() >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
    at = 2;
    step = 2;
  } else if (data.size() >= 2 && data[0] == 0xFE && data[1] == 0xFF) {
    at = 3;
    step = 2;
  }
  char head[64];
  uint32_t count = 0;
  for (; at < data.size() && count < 63; at += step) head[count++] = static_cast<char>(data[at]);
  StringView text(head, count);
  for (;;) {
    text = text.trimmed();
    if (text.starts_with("<?xml") || text.starts_with("<!--")) {
      const uint64_t end = text.find('>');
      if (end == StringView::npos) return false;
      text = text.substr(end + 1);
      continue;
    }
    break;
  }
  return (text.size() >= 14 && text.first(14).equals_ignore_case("<!doctype html")) ||
         (text.size() >= 5 && text.first(5).equals_ignore_case("<html") && (text.size() == 5 || !is_letter(text[5])));
}

}  // namespace

bool looks_like_html(ConstByteView data) { return starts_html(data); }

Status read_html(ConstByteView data, Document* out) {
  Status status = out->reset();
  if (status == Status::Ok && data.size() > kMaxPageBytes) [[unlikely]] status = Status::TooLarge;
  if (status == Status::Ok) {
    NotingAllocator scratch(out->allocator());
    {
      String text(scratch);
      dom::Encoding used;
      dom::decode_document(data, "text/html", &text, &used);
      if (scratch.failed()) [[unlikely]] {
        status = Status::OutOfMemory;
      } else {
        HtmlReader reader(scratch, *out);
        status = reader.run(text.view());
      }
    }
  }
  if (status != Status::Ok) [[unlikely]] (void)out->reset();
  return status;
}

Status write_html(const Document& document, String* out) {
  HtmlWriter writer(document, out);
  return writer.run() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace wordprocessor
