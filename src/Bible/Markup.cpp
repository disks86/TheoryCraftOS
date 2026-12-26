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

#include "Bible/Markup.hpp"
#include "Dom/Entities.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace bible {

using wordprocessor::Alignment;
using wordprocessor::Document;
using wordprocessor::ListKind;
using wordprocessor::Status;
using wordprocessor::TextStyle;

namespace {

constexpr bool is_digit(char c) { return c >= '0' && c <= '9'; }
constexpr bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
constexpr bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }
constexpr int32_t hex_value(char c) { return is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// The colours \cf1 to \cf16 stand for: a piece has no colour table of its own, and e-Sword supplies the sixteen of Word's palette.
constexpr uint32_t kPalette[16] = {0xFF000000, 0xFF0000FF, 0xFF00FFFF, 0xFF00FF00, 0xFFFF00FF, 0xFFFF0000, 0xFFFFFF00, 0xFFFFFFFF,
                                   0xFF000080, 0xFF008080, 0xFF008000, 0xFF800080, 0xFF800000, 0xFF808000, 0xFF808080, 0xFFC0C0C0};

// "G2316", "H430", "H1254a": a Strong's number at text[at]; its length, or 0.
uint64_t strong_length(StringView text, uint64_t at) {
  if (at >= text.size() || (text[at] != 'G' && text[at] != 'H')) return 0;
  if (at > 0 && (is_letter(text[at - 1]) || is_digit(text[at - 1]))) return 0;
  uint64_t end = at + 1;
  while (end < text.size() && is_digit(text[end]) && end - at <= 5) ++end;
  if (end == at + 1) return 0;
  if (end < text.size() && text[end] >= 'a' && text[end] <= 'z' && (end + 1 == text.size() || !is_letter(text[end + 1]))) ++end;
  return end == text.size() || !(is_letter(text[end]) || is_digit(text[end])) ? end - at : 0;
}

// Between a reader and the sink: gathers the text that has one style, finds the links that are written as plain text in it (verses as
// "Gen_1:1" anywhere, Strong's numbers among raised characters), and hands it on.
class Gatherer {
 public:
  Gatherer(allocators::IAllocator& allocator, IMarkupSink& sink) : sink_(sink), pending_(allocator), shown_(allocator) {}

  bool add(StringView text, const MarkStyle& style) {
    if (text.empty() || style.hidden) return true;
    if (!pending_.empty() && !(style == style_) && !flush()) [[unlikely]] return false;
    style_ = style;
    return pending_.append(text);
  }
  bool add_code_point(uint32_t cp, const MarkStyle& style) {
    if (cp == 0xAD || cp == 0xFEFF || cp < 0x20) return true;   // (a soft hyphen and a byte order mark are nothing to show)
    char bytes[4];
    uint32_t n = 0;
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) cp = 0xFFFD;
    if (cp < 0x80) {
      bytes[n++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
      bytes[n++] = static_cast<char>(0xC0 | (cp >> 6));
    } else {
      if (cp < 0x10000) {
        bytes[n++] = static_cast<char>(0xE0 | (cp >> 12));
      } else {
        bytes[n++] = static_cast<char>(0xF0 | (cp >> 18));
        bytes[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      }
      bytes[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    }
    if (cp >= 0x80) bytes[n++] = static_cast<char>(0x80 | (cp & 0x3F));
    return add(StringView(bytes, n), style);
  }
  bool flush() {
    const StringView all = pending_.view();
    uint64_t at = 0;
    while (at < all.size()) {
      uint64_t start = 0, length = 0;
      Reference reference;
      LinkKind kind = LinkKind::Verse;
      bool found = find_link(all, at, &start, &length, &reference);
      if (style_.superscript) {
        const uint64_t limit = found ? start : all.size();
        for (uint64_t i = at; i < limit; ++i) {
          const uint64_t strong = strong_length(all, i);
          if (strong == 0) continue;
          found = true;
          kind = LinkKind::Strong;
          start = i;
          length = strong;
          break;
        }
      }
      if (!found) {
        if (!sink_.text(all.substr(at), style_)) [[unlikely]] return false;
        break;
      }
      if (start > at && !sink_.text(all.substr(at, start - at), style_)) [[unlikely]] return false;
      const StringView target = all.substr(start, length);
      StringView shown = target;
      if (kind == LinkKind::Verse) {   // (people write no underscore)
        shown_.clear();
        if (!shown_.append(target)) [[unlikely]] return false;
        shown_.set(target.find('_'), ' ');
        shown = shown_.view();
      }
      if (!sink_.link(shown, kind, target, reference, style_)) [[unlikely]] return false;
      at = start + length;
    }
    pending_.clear();
    return true;
  }
  bool line_break() { return flush() && sink_.line_break(); }
  bool paragraph(const BlockStyle& style, bool always) { return flush() && sink_.paragraph(style, always); }
  bool link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle& style) {
    return flush() && sink_.link(shown, kind, target, reference, style);
  }

 private:
  IMarkupSink& sink_;
  String pending_, shown_;
  MarkStyle style_;
};

// ---------------------------------------------------------------------------------------------------------------------------- RTF

class RtfReader {
 public:
  RtfReader(allocators::IAllocator& allocator, StringView text, IMarkupSink& sink)
      : text_(text), out_(allocator, sink), stack_(allocator), colors_(allocator), charsets_(allocator), bytes_(allocator), decoded_(allocator) {}

  bool run() {
    while (at_ < text_.size()) {
      const char c = text_[at_];
      bool ok = true;
      if (c == '{') {
        ++at_;
        ok = flush_bytes() && open_group();
      } else if (c == '}') {
        ++at_;
        ok = flush_bytes() && close_group();
      } else if (c == '\\') {
        ok = control();
      } else {
        ok = characters();
      }
      if (!ok) [[unlikely]] return false;
    }
    return flush_bytes() && out_.flush();
  }

 private:
  // Where the text of a group goes.
  enum class Destination : uint8_t { Body, Skip, Colors, Fonts, Numbering };
  struct State {
    MarkStyle style;
    BlockStyle block;
    Destination destination = Destination::Body;
    uint8_t fallback = 1;          // \uc: how many characters stand in for a \u
    dom::Encoding encoding = dom::Encoding::Windows1252;
  };
  static constexpr uint32_t kMaxDepth = 256;

  bool open_group() {
    skip_fallback_ = 0;
    fresh_group_ = true;
    if (stack_.count() >= kMaxDepth) {
      ++too_deep_;
      return true;
    }
    return stack_.push_back(state_);
  }
  bool close_group() {
    skip_fallback_ = 0;
    fresh_group_ = false;
    if (too_deep_ != 0) {
      --too_deep_;
      return true;
    }
    if (stack_.count() == 0) return true;   // (one closed more than was opened)
    const bool numbering = state_.destination == Destination::Numbering;
    const BlockStyle numbered = state_.block;
    state_ = stack_[stack_.count() - 1];
    (void)stack_.remove_at(stack_.count() - 1);
    if (numbering && state_.destination != Destination::Numbering) {   // \pn describes the paragraph it stands in
      state_.block.list = numbered.list;
      return restyle();
    }
    return true;
  }
  // The paragraph being filled takes the block style it now has.
  bool restyle() { return has_text_ || out_.paragraph(state_.block, false); }

  bool characters() {
    fresh_group_ = false;
    uint64_t end = at_;
    while (end < text_.size() && text_[end] != '{' && text_[end] != '}' && text_[end] != '\\') ++end;
    const StringView part = text_.substr(at_, end - at_);
    at_ = end;
    if (state_.destination == Destination::Colors) {
      for (const char c : part.chars()) {
        if (c != ';') continue;
        if (colors_.count() < 256 && !colors_.push_back(color_given_ ? color_ : 0)) [[unlikely]] return false;
        color_ = 0xFF000000;
        color_given_ = false;
      }
      return true;
    }
    if (state_.destination != Destination::Body) return true;
    // Line ends in the file are nothing; the characters are UTF-8 (SQLite's text), or bytes of the code page where they are not.
    uint64_t from = 0;
    while (from < part.size()) {
      const char c = part[from];
      if (skip_fallback_ != 0 && c != '\r' && c != '\n') {
        --skip_fallback_;
        (void)dom::next_code_point(part, &from);
        continue;
      }
      if (c == '\r' || c == '\n') {
        ++from;
        continue;
      }
      if (c == '\t') {
        ++from;
        if (!flush_bytes() || !add("\t")) [[unlikely]] return false;
        continue;
      }
      uint64_t next = from;
      const uint32_t cp = dom::next_code_point(part, &next);
      if (cp == 0xFFFD && next - from == 1) {
        if (!bytes_.push_back(c)) [[unlikely]] return false;
      } else {
        if (!flush_bytes() || !add_code_point(cp)) [[unlikely]] return false;
      }
      from = next;
    }
    return true;
  }

  // "\word-12 ", "\'e9", "\{"
  bool control() {
    ++at_;
    if (at_ >= text_.size()) return true;
    const char c = text_[at_];
    if (!is_letter(c)) {
      ++at_;
      return symbol(c);
    }
    const uint64_t start = at_;
    while (at_ < text_.size() && is_letter(text_[at_]) && at_ - start < 32) ++at_;
    const StringView word = text_.substr(start, at_ - start);
    bool negative = false, given = false;
    int64_t value = 0;
    if (at_ + 1 < text_.size() && text_[at_] == '-' && is_digit(text_[at_ + 1])) {
      negative = true;
      ++at_;
    }
    while (at_ < text_.size() && is_digit(text_[at_])) {
      given = true;
      if (value < 100000000) value = value * 10 + (text_[at_] - '0');
      ++at_;
    }
    if (at_ < text_.size() && text_[at_] == ' ') ++at_;   // (the blank ends the word)
    if (skip_fallback_ != 0) {                            // a control word counts as one character that stands in
      --skip_fallback_;
      return true;
    }
    const bool first = fresh_group_;
    fresh_group_ = false;
    return flush_bytes() && word_found(word, given, static_cast<int32_t>(negative ? -value : value), first);
  }

  bool symbol(char c) {
    if (c == '\'') {
      const int32_t high = at_ < text_.size() ? hex_value(text_[at_]) : -1;
      const int32_t low = high >= 0 && at_ + 1 < text_.size() ? hex_value(text_[at_ + 1]) : -1;
      if (low < 0) return true;
      at_ += 2;
      fresh_group_ = false;
      if (skip_fallback_ != 0) {
        --skip_fallback_;
        return true;
      }
      return state_.destination != Destination::Body || bytes_.push_back(static_cast<char>(high * 16 + low));
    }
    if (c == '*') {
      ignorable_ = true;   // (the next word names a destination that may be passed over)
      return true;
    }
    if (skip_fallback_ != 0) {
      --skip_fallback_;
      return true;
    }
    fresh_group_ = false;
    if (!flush_bytes()) [[unlikely]] return false;
    switch (c) {
      case '\\': return add("\\");
      case '{': return add("{");
      case '}': return add("}");
      case '~': return add("\xC2\xA0");
      case '_': return add("\xE2\x80\x91");
      case '\r':
      case '\n': return new_paragraph();
      default: return true;
    }
  }

  bool new_paragraph() {
    if (state_.destination != Destination::Body) return true;
    has_text_ = false;
    return out_.paragraph(state_.block, true);
  }
  bool add(StringView text) {
    if (state_.destination != Destination::Body) return true;
    has_text_ |= !state_.style.hidden;
    return out_.add(text, state_.style);
  }
  bool add_code_point(uint32_t cp) {
    if (state_.destination != Destination::Body) return true;
    has_text_ |= !state_.style.hidden;
    return out_.add_code_point(cp, state_.style);
  }
  // The bytes of \'xx, in the code page of their font.
  bool flush_bytes() {
    if (bytes_.empty()) return true;
    decoded_.clear();
    dom::DecoderState decoder;
    const bool ok = dom::decode_legacy(state_.encoding, &decoder, bytes_.view().bytes(), true, false, &decoded_);
    bytes_.clear();
    if (!ok) [[unlikely]] return false;
    for (uint64_t at = 0; at < decoded_.size();)
      if (!add_code_point(dom::next_code_point(decoded_.view(), &at))) [[unlikely]] return false;
    return true;
  }

  static dom::Encoding encoding_of_code_page(int32_t page) {
    switch (page) {
      case 874: return dom::Encoding::Windows874;
      case 932: return dom::Encoding::ShiftJis;
      case 936: return dom::Encoding::Gbk;
      case 949: return dom::Encoding::EucKr;
      case 950: return dom::Encoding::Big5;
      case 1250: return dom::Encoding::Windows1250;
      case 1251: return dom::Encoding::Windows1251;
      case 1253: return dom::Encoding::Windows1253;
      case 1254: return dom::Encoding::Windows1254;
      case 1255: return dom::Encoding::Windows1255;
      case 1256: return dom::Encoding::Windows1256;
      case 1257: return dom::Encoding::Windows1257;
      case 1258: return dom::Encoding::Windows1258;
      case 65001: return dom::Encoding::Utf8;
      default: return dom::Encoding::Windows1252;
    }
  }
  static int32_t code_page_of_charset(int32_t charset) {
    switch (charset) {
      case 128: return 932;
      case 129: return 949;
      case 134: return 936;
      case 136: return 950;
      case 161: return 1253;
      case 162: return 1254;
      case 163: return 1258;
      case 177: return 1255;
      case 178: return 1256;
      case 186: return 1257;
      case 204: return 1251;
      case 222: return 874;
      case 238: return 1250;
      default: return 1252;
    }
  }

  struct FontCharset {
    int32_t font;
    dom::Encoding encoding;
  };

  bool word_found(StringView word, bool given, int32_t value, bool first) {
    const bool ignorable = ignorable_;
    ignorable_ = false;
    MarkStyle& style = state_.style;
    const bool on = !given || value != 0;
    // --- Destinations
    if (first || ignorable) {
      if (word.equals("colortbl")) {
        state_.destination = Destination::Colors;
        colors_.clear();
        colors_given_ = true;
        color_ = 0xFF000000;
        color_given_ = false;
        return true;
      }
      if (word.equals("fonttbl")) {
        state_.destination = Destination::Fonts;
        return true;
      }
      if (word.equals("pn") && state_.destination == Destination::Body) {
        state_.destination = Destination::Numbering;
        return true;
      }
      constexpr StringView kSkipped[] = {"stylesheet", "info", "pict", "object", "header", "footer", "headerl", "headerr", "footerl", "footerr", "footnote", "annotation", "pntext",
                                         "listtext", "fldinst", "generator", "listtable", "listoverridetable", "themedata", "bkmkstart", "bkmkend", "xe", "tc", "pntxta", "pntxtb"};
      for (const StringView& skipped : kSkipped) {
        if (!word.equals(skipped)) continue;
        if (state_.destination != Destination::Numbering) state_.destination = Destination::Skip;
        return true;
      }
      if (ignorable) {
        state_.destination = Destination::Skip;
        return true;
      }
    }
    switch (state_.destination) {
      case Destination::Skip: return true;
      case Destination::Colors: {
        const uint32_t shift = word.equals("red") ? 16 : word.equals("green") ? 8 : word.equals("blue") ? 0 : 32;
        if (shift < 32) {
          color_ = (color_ & ~(0xFFu << shift)) | (static_cast<uint32_t>(value & 0xFF) << shift);
          color_given_ = true;
        }
        return true;
      }
      case Destination::Fonts:
        if (word.equals("f")) font_ = value;
        else if (word.equals("fcharset") && charsets_.count() < 256) return charsets_.push_back(FontCharset{font_, encoding_of_code_page(code_page_of_charset(value))});
        return true;
      case Destination::Numbering:
        if (word.equals("pnlvlblt")) state_.block.list = ListKind::Bullet;
        else if (word.equals("pnlvlbody") || word.equals("pndec") || word.equals("pnlvl")) state_.block.list = ListKind::Number;
        return true;
      case Destination::Body: break;
    }
    // --- Characters
    if (word.equals("u")) {
      const uint32_t unit = static_cast<uint32_t>(value < 0 ? value + 65536 : value);
      skip_fallback_ = state_.fallback;
      if (unit >= 0xD800 && unit < 0xDC00) {
        high_surrogate_ = unit;
        return true;
      }
      uint32_t cp = unit;
      if (unit >= 0xDC00 && unit < 0xE000) cp = high_surrogate_ != 0 ? 0x10000 + ((high_surrogate_ - 0xD800) << 10) + (unit - 0xDC00) : 0xFFFD;
      high_surrogate_ = 0;
      return add_code_point(cp);
    }
    struct Character {
      const char* word;
      const char* text;
    };
    constexpr Character kCharacters[] = {{"tab", "\t"}, {"emdash", "\xE2\x80\x94"}, {"endash", "\xE2\x80\x93"}, {"bullet", "\xE2\x80\xA2"}, {"lquote", "\xE2\x80\x98"}, {"rquote", "\xE2\x80\x99"},
                                         {"ldblquote", "\xE2\x80\x9C"}, {"rdblquote", "\xE2\x80\x9D"}, {"emspace", "\xE2\x80\x83"}, {"enspace", "\xE2\x80\x82"}, {"cell", "\t"}};
    for (const Character& c : kCharacters)
      if (word.equals(c.word)) return add(c.text);
    if (word.equals("par") || word.equals("row") || word.equals("sect") || word.equals("page")) return new_paragraph();
    if (word.equals("line")) {
      has_text_ = true;
      return out_.line_break();
    }
    // --- Their style
    if (word.equals("plain")) {
      style = MarkStyle();
      state_.encoding = encoding_;
    } else if (word.equals("b")) {
      style.bold = on;
    } else if (word.equals("i")) {
      style.italic = on;
    } else if (word.equals("ul") || word.equals("ulw") || word.equals("uld") || word.equals("uldb")) {
      style.underline = on;
    } else if (word.equals("ulnone")) {
      style.underline = false;
    } else if (word.equals("strike")) {
      style.strike = on;
    } else if (word.equals("super") || word.equals("up")) {
      style.superscript = on;
    } else if (word.equals("nosupersub") || word.equals("sub") || word.equals("dn")) {
      style.superscript = false;
    } else if (word.equals("v")) {
      style.hidden = on;
    } else if (word.equals("fs")) {
      style.size = given && value > 0 && value < 400 ? static_cast<uint16_t>(value) : 0;
    } else if (word.equals("cf")) {
      const uint32_t index = value < 0 ? 0 : static_cast<uint32_t>(value);
      style.color = colors_given_ ? (index < colors_.count() ? colors_[index] : 0) : (index >= 1 && index <= 16 ? kPalette[index - 1] : 0);
      style.red = style.color == 0xFFFF0000;
      if (style.color == 0xFF000000) style.color = 0;   // (black is the colour text has anyway)
    } else if (word.equals("f")) {
      state_.encoding = encoding_;
      for (const FontCharset& f : charsets_.view())
        if (f.font == value) state_.encoding = f.encoding;
    } else if (word.equals("uc")) {
      state_.fallback = static_cast<uint8_t>(value < 0 ? 0 : value > 16 ? 16 : value);
    } else if (word.equals("ansicpg")) {
      encoding_ = state_.encoding = encoding_of_code_page(value);
    // --- The paragraph
    } else if (word.equals("pard")) {
      state_.block = BlockStyle();
      return restyle();
    } else if (word.equals("ql") || word.equals("qc") || word.equals("qr") || word.equals("qj")) {
      state_.block.alignment = word[1] == 'c' ? Alignment::Center : word[1] == 'r' ? Alignment::Right : word[1] == 'j' ? Alignment::Justify : Alignment::Left;
      return restyle();
    } else if (word.equals("li") || word.equals("lin")) {
      state_.block.indent = static_cast<uint16_t>(value < 0 ? 0 : value > wordprocessor::ParagraphStyle::kMaxIndent ? wordprocessor::ParagraphStyle::kMaxIndent : value);
      return restyle();
    }
    return true;
  }

  StringView text_;
  uint64_t at_ = 0;
  Gatherer out_;
  State state_;
  List<State> stack_;
  uint32_t too_deep_ = 0;
  List<uint32_t> colors_;        // of a colour table in the piece (0: the automatic colour)
  bool colors_given_ = false, color_given_ = false;
  uint32_t color_ = 0;
  List<FontCharset> charsets_;
  int32_t font_ = 0;
  dom::Encoding encoding_ = dom::Encoding::Windows1252;
  String bytes_, decoded_;
  uint32_t skip_fallback_ = 0, high_surrogate_ = 0;
  bool fresh_group_ = false, ignorable_ = false;
  bool has_text_ = false;        // of the paragraph being filled
};

// --------------------------------------------------------------------------------------------------------------------------- HTML

enum class Tag : uint8_t {
  Other, Paragraph, Break, Heading, Bold, Italic, Underline, Strike, Superscript, Subscript, Font, Span, Anchor, Red, Blue, Strong, Morphology, Note, VerseReference, Bullets,
  Numbers, Item, Centre, Quote, Row, Cell, Rule, Dropped,
};
struct TagName {
  const char* name;
  Tag tag;
};
constexpr TagName kTags[] = {
    {"p", Tag::Paragraph}, {"div", Tag::Paragraph}, {"section", Tag::Paragraph}, {"article", Tag::Paragraph}, {"pre", Tag::Paragraph}, {"table", Tag::Paragraph}, {"dl", Tag::Paragraph},
    {"dt", Tag::Paragraph}, {"dd", Tag::Quote}, {"br", Tag::Break}, {"b", Tag::Bold}, {"strong", Tag::Bold}, {"th", Tag::Cell}, {"i", Tag::Italic}, {"em", Tag::Italic},
    {"cite", Tag::Italic}, {"u", Tag::Underline}, {"ins", Tag::Underline}, {"s", Tag::Strike}, {"strike", Tag::Strike}, {"del", Tag::Strike}, {"sup", Tag::Superscript},
    {"sub", Tag::Subscript}, {"font", Tag::Font}, {"span", Tag::Span}, {"a", Tag::Anchor}, {"red", Tag::Red}, {"blu", Tag::Blue}, {"num", Tag::Strong}, {"tvm", Tag::Morphology},
    {"not", Tag::Note}, {"ref", Tag::VerseReference}, {"ul", Tag::Bullets}, {"ol", Tag::Numbers}, {"li", Tag::Item}, {"center", Tag::Centre}, {"blockquote", Tag::Quote}, {"tr", Tag::Row},
    {"td", Tag::Cell}, {"hr", Tag::Rule}, {"script", Tag::Dropped}, {"style", Tag::Dropped}, {"title", Tag::Dropped}, {"head", Tag::Dropped},
};

// The value of an attribute in the inside of a tag ("font color='red' size=2"); empty if it has none.
StringView attribute(StringView tag, StringView name) {
  uint64_t at = 0;
  while (at < tag.size() && !is_space(tag[at])) ++at;
  while (at < tag.size()) {
    while (at < tag.size() && (is_space(tag[at]) || tag[at] == '/')) ++at;
    const uint64_t start = at;
    while (at < tag.size() && !is_space(tag[at]) && tag[at] != '=') ++at;
    const StringView found = tag.substr(start, at - start);
    while (at < tag.size() && is_space(tag[at])) ++at;
    StringView value;
    if (at < tag.size() && tag[at] == '=') {
      ++at;
      while (at < tag.size() && is_space(tag[at])) ++at;
      const char quote = at < tag.size() && (tag[at] == '"' || tag[at] == '\'') ? tag[at] : 0;
      if (quote != 0) ++at;
      const uint64_t from = at;
      while (at < tag.size() && (quote != 0 ? tag[at] != quote : !is_space(tag[at]))) ++at;
      value = tag.substr(from, at - from);
      if (quote != 0 && at < tag.size()) ++at;
    }
    if (!found.empty() && found.equals_ignore_case(name)) return value;
    if (found.empty() && at == start) ++at;
  }
  return StringView();
}

// "#ff0000", "red", "rgb(255, 0, 0)"
bool parse_color(StringView text, uint32_t* out) {
  struct Named {
    const char* name;
    uint32_t color;
  };
  constexpr Named kNamed[] = {{"black", 0xFF000000}, {"red", 0xFFFF0000}, {"blue", 0xFF0000FF}, {"green", 0xFF008000}, {"gray", 0xFF808080}, {"grey", 0xFF808080}, {"navy", 0xFF000080},
                              {"maroon", 0xFF800000}, {"purple", 0xFF800080}, {"teal", 0xFF008080}, {"olive", 0xFF808000}, {"silver", 0xFFC0C0C0}, {"white", 0xFFFFFFFF}, {"lime", 0xFF00FF00},
                              {"yellow", 0xFFFFFF00}, {"fuchsia", 0xFFFF00FF}, {"magenta", 0xFFFF00FF}, {"aqua", 0xFF00FFFF}, {"cyan", 0xFF00FFFF}, {"brown", 0xFFA52A2A}, {"orange", 0xFFFFA500},
                              {"darkred", 0xFF8B0000}, {"darkblue", 0xFF00008B}, {"darkgreen", 0xFF006400}, {"crimson", 0xFFDC143C}, {"indigo", 0xFF4B0082}};
  text = text.trimmed();
  for (const Named& n : kNamed) {
    if (!text.equals_ignore_case(n.name)) continue;
    *out = n.color;
    return true;
  }
  if (text.size() == 4 && text[0] == '#') {
    uint32_t color = 0xFF;
    for (uint32_t i = 1; i < 4; ++i) {
      const int32_t digit = hex_value(text[i]);
      if (digit < 0) return false;
      color = (color << 8) | static_cast<uint32_t>(digit * 17);
    }
    *out = color;
    return true;
  }
  if (text.size() > 5 && text.first(4).equals_ignore_case("rgb(")) {
    StringView rest = text.substr(4), part;
    uint32_t color = 0xFF;
    for (uint32_t i = 0; i < 3; ++i) {
      uint64_t value = 0;
      if (!rest.next_token(i == 2 ? ')' : ',', &part) || !part.trimmed().parse_uint(&value)) return false;
      color = (color << 8) | static_cast<uint32_t>(value > 255 ? 255 : value);
    }
    *out = color;
    return true;
  }
  return wordprocessor::parse_hex_color(text, out);
}

class HtmlReader {
 public:
  HtmlReader(allocators::IAllocator& allocator, StringView text, IMarkupSink& sink) : text_(text), out_(allocator, sink), stack_(allocator), capture_(allocator), decoded_(allocator) {}

  bool run() {
    while (at_ < text_.size()) {
      if (text_[at_] == '<' && tag_starts()) {
        if (!markup()) [[unlikely]] return false;
      } else if (!characters()) [[unlikely]] {
        return false;
      }
    }
    while (stack_.count() != 0)
      if (!pop()) [[unlikely]] return false;
    return out_.flush();
  }

 private:
  struct Element {
    Tag tag;
    MarkStyle style;       // what to go back to
    BlockStyle block;
    bool captures;         // its text is a link
    LinkKind kind;
  };
  static constexpr uint32_t kMaxDepth = 512;

  bool tag_starts() const {
    if (at_ + 1 >= text_.size()) return false;
    const char next = text_[at_ + 1];
    return is_letter(next) || next == '/' || next == '!' || next == '?';
  }

  bool characters() {
    const uint64_t start = at_;
    ++at_;
    while (at_ < text_.size() && text_[at_] != '<') ++at_;
    if (dropped_ != 0) return true;
    const StringView part = text_.substr(start, at_ - start);
    for (uint64_t i = 0; i < part.size();) {
      const char c = part[i];
      if (is_space(c)) {
        space_ = true;
        ++i;
        continue;
      }
      if (c == '&') {
        decoded_.clear();
        i += dom::decode_reference(part, i, false, &decoded_);
        for (uint64_t k = 0; k < decoded_.size();)
          if (!add(dom::next_code_point(decoded_.view(), &k))) [[unlikely]] return false;
        continue;
      }
      if (!add(dom::next_code_point(part, &i))) [[unlikely]] return false;
    }
    return true;
  }

  bool add(uint32_t cp) {
    if (capturing_ != 0) {
      if (space_ && !capture_.empty() && !capture_.push_back(' ')) [[unlikely]] return false;
      if (space_ && capture_.empty()) lead_space_ = true;
      space_ = false;
      return wordprocessor::append_code_point(&capture_, cp);
    }
    if (!put_space()) [[unlikely]] return false;
    has_text_ = true;
    return out_.add_code_point(cp, style_);
  }
  // The white space before what comes next: one blank, none at the start of a line.
  bool put_space() {
    const bool wanted = space_ && has_text_;
    space_ = false;
    return !wanted || out_.add(" ", style_);
  }

  bool markup() {
    // Comments and declarations.
    if (text_.substr(at_).starts_with("<!--")) {
      const uint64_t end = text_.find(StringView("-->"), at_ + 4);
      at_ = end == StringView::npos ? text_.size() : end + 3;
      return true;
    }
    uint64_t end = at_ + 1;
    char quote = 0;
    while (end < text_.size() && (quote != 0 || text_[end] != '>')) {
      const char c = text_[end];
      if (quote != 0) quote = c == quote ? 0 : quote;
      else if ((c == '"' || c == '\'') && text_[end - 1] == '=') quote = c;
      ++end;
    }
    const StringView inside = text_.substr(at_ + 1, end - at_ - 1);
    at_ = end < text_.size() ? end + 1 : end;
    const bool closing = inside.starts_with('/');
    const StringView tag = closing ? inside.without_prefix(1) : inside;
    uint64_t length = 0;
    while (length < tag.size() && (is_letter(tag[length]) || is_digit(tag[length]))) ++length;
    const StringView name = tag.first(length);
    uint8_t level = 0;
    Tag which = Tag::Other;
    if (name.size() == 2 && (name[0] == 'h' || name[0] == 'H') && name[1] >= '1' && name[1] <= '6') {
      which = Tag::Heading;
      level = static_cast<uint8_t>(name[1] - '0');
    }
    for (const TagName& t : kTags)
      if (name.equals_ignore_case(t.name)) which = t.tag;
    if (closing) return close(which);
    if (name.equals_ignore_case("script") || name.equals_ignore_case("style")) return skip_past_end_of(name);
    if (which == Tag::Break) return open_break();
    if (which == Tag::Rule) return block_break(block_);
    if (which == Tag::Paragraph && tag.ends_with('/')) return block_break(block_);
    if (which == Tag::Other || tag.ends_with('/')) return true;
    return open(which, level, tag);
  }

  // The inside of a script or a style sheet is no markup: it goes to the closing tag.
  bool skip_past_end_of(StringView name) {
    for (uint64_t at = text_.find(StringView("</"), at_); at != StringView::npos; at = text_.find(StringView("</"), at + 2)) {
      StringView found;
      if (!text_.try_substr(at + 2, name.size(), &found) || !found.equals_ignore_case(name)) continue;
      const uint64_t end = text_.find('>', at);
      at_ = end == StringView::npos ? text_.size() : end + 1;
      return true;
    }
    at_ = text_.size();
    return true;
  }

  bool open_break() {
    if (capturing_ != 0 || dropped_ != 0) return true;
    space_ = false;
    has_text_ = false;
    return out_.line_break();
  }
  bool block_break(const BlockStyle& style) {
    space_ = false;
    has_text_ = false;
    return capturing_ != 0 || out_.paragraph(style, false);
  }

  bool open(Tag tag, uint8_t level, StringView inside) {
    // A paragraph, an item, a row or a cell ends the one before it, whether that was closed or not.
    if (tag == Tag::Paragraph || tag == Tag::Item || tag == Tag::Row || tag == Tag::Cell || tag == Tag::Heading) {
      const Tag same = tag;
      if (stack_.count() != 0 && stack_[stack_.count() - 1].tag == same && same != Tag::Paragraph && !pop()) [[unlikely]] return false;
    }
    if (stack_.count() >= kMaxDepth) return true;
    Element element{tag, style_, block_, false, LinkKind::Verse};
    MarkStyle next = style_;
    BlockStyle block = block_;
    bool blocks = false;
    switch (tag) {
      case Tag::Bold: next.bold = true; break;
      case Tag::Italic: next.italic = true; break;
      case Tag::Underline: next.underline = true; break;
      case Tag::Strike: next.strike = true; break;
      case Tag::Superscript:
        next.superscript = true;
        if (attribute(inside, "class").equals_ignore_case("str")) capture(&element, LinkKind::Strong);
        break;
      case Tag::Subscript: next.superscript = false; break;
      case Tag::Red: next.red = true; break;
      case Tag::Blue: break;
      case Tag::Font:
      case Tag::Span:
      case Tag::Anchor: {
        const StringView kind = attribute(inside, "class");
        if (kind.equals_ignore_case("xref") || kind.equals_ignore_case("ref") || kind.equals_ignore_case("bible")) capture(&element, LinkKind::Verse);
        else if (kind.equals_ignore_case("str") || kind.equals_ignore_case("strongs")) capture(&element, LinkKind::Strong);
        uint32_t color = 0;
        if (tag == Tag::Font && parse_color(attribute(inside, "color"), &color)) set_color(&next, color);
        css(attribute(inside, "style"), &next, &block);
        break;
      }
      case Tag::Strong: capture(&element, LinkKind::Strong); next.superscript = true; break;
      case Tag::Morphology: capture(&element, LinkKind::Morphology); next.superscript = true; break;
      case Tag::Note: capture(&element, LinkKind::Note); next.superscript = true; break;
      case Tag::VerseReference: capture(&element, LinkKind::Verse); break;
      case Tag::Heading:
        next.heading = level;
        next.bold = true;
        blocks = true;
        break;
      case Tag::Paragraph: blocks = true; break;
      case Tag::Centre:
        block.alignment = Alignment::Center;
        blocks = true;
        break;
      case Tag::Quote:
        block.indent = static_cast<uint16_t>(block.indent + 360 < wordprocessor::ParagraphStyle::kMaxIndent ? block.indent + 360 : block.indent);
        blocks = true;
        break;
      case Tag::Bullets:
      case Tag::Numbers:
        // (the list's items are its paragraphs)
        if (block_.list != ListKind::None || in_list_ != 0) block.indent = static_cast<uint16_t>(block.indent + 360 < wordprocessor::ParagraphStyle::kMaxIndent ? block.indent + 360 : block.indent);
        block.list = ListKind::None;
        ++in_list_;
        numbers_ = tag == Tag::Numbers;
        blocks = true;
        break;
      case Tag::Item:
        block.list = numbers_ ? ListKind::Number : ListKind::Bullet;
        blocks = true;
        break;
      case Tag::Row: blocks = true; break;
      case Tag::Cell:
        if (has_text_ && capturing_ == 0 && !out_.add("\t", style_)) [[unlikely]] return false;
        space_ = false;
        break;
      case Tag::Dropped: ++dropped_; break;
      default: break;
    }
    if (blocks) {
      const StringView align = attribute(inside, "align");
      if (!align.empty()) align_by(align, &block);
      css(attribute(inside, "style"), &next, &block);
      if (!block_break(block)) [[unlikely]] return false;
      block_ = block;
    }
    if (element.captures) {
      if (capturing_ == 0) capture_.clear();
      ++capturing_;
    }
    if (!stack_.push_back(element)) [[unlikely]] return false;
    style_ = next;
    return true;
  }

  static void capture(Element* element, LinkKind kind) {
    element->captures = true;
    element->kind = kind;
  }
  static void set_color(MarkStyle* style, uint32_t color) {
    style->red = color == 0xFFFF0000;
    style->color = color == 0xFF000000 ? 0 : color;
  }
  static void align_by(StringView word, BlockStyle* block) {
    word = word.trimmed();
    if (word.equals_ignore_case("center")) block->alignment = Alignment::Center;
    else if (word.equals_ignore_case("right")) block->alignment = Alignment::Right;
    else if (word.equals_ignore_case("justify")) block->alignment = Alignment::Justify;
    else if (word.equals_ignore_case("left")) block->alignment = Alignment::Left;
  }
  static void css(StringView text, MarkStyle* style, BlockStyle* block) {
    StringView declaration, name, value;
    while (text.next_token(';', &declaration)) {
      if (!declaration.split_once(':', &name, &value)) continue;
      name = name.trimmed();
      value = value.trimmed();
      uint32_t color = 0;
      if (name.equals_ignore_case("color") && parse_color(value, &color)) set_color(style, color);
      else if (name.equals_ignore_case("font-weight")) style->bold = value.equals_ignore_case("bold") || value.starts_with('7') || value.starts_with('8') || value.starts_with('9');
      else if (name.equals_ignore_case("font-style")) style->italic = value.equals_ignore_case("italic") || value.equals_ignore_case("oblique");
      else if (name.equals_ignore_case("text-decoration")) {
        style->underline |= value.contains("underline");
        style->strike |= value.contains("line-through");
      } else if (name.equals_ignore_case("vertical-align")) style->superscript = value.equals_ignore_case("super");
      else if (name.equals_ignore_case("display") && value.equals_ignore_case("none")) style->hidden = true;
      else if (name.equals_ignore_case("text-align")) align_by(value, block);
    }
  }

  // Ends the innermost element of that kind, and those in it that were left open.
  bool close(Tag tag) {
    uint64_t found = stack_.count();
    while (found > 0 && stack_[found - 1].tag != tag) --found;
    if (found == 0) return true;   // (it ends nothing)
    while (stack_.count() >= found)
      if (!pop()) [[unlikely]] return false;
    return true;
  }

  bool pop() {
    const Element element = stack_[stack_.count() - 1];
    (void)stack_.remove_at(stack_.count() - 1);
    if (element.captures && --capturing_ == 0 && !end_link(element.kind)) [[unlikely]] return false;
    if (element.tag == Tag::Dropped && dropped_ != 0) --dropped_;
    if (element.tag == Tag::Bullets || element.tag == Tag::Numbers) {
      in_list_ -= in_list_ != 0;
      numbers_ = false;
      for (const Element& e : stack_.view())
        if (e.tag == Tag::Bullets || e.tag == Tag::Numbers) numbers_ = e.tag == Tag::Numbers;
    }
    style_ = element.style;
    block_ = element.block;
    switch (element.tag) {
      case Tag::Paragraph:
      case Tag::Heading:
      case Tag::Centre:
      case Tag::Quote:
      case Tag::Bullets:
      case Tag::Numbers:
      case Tag::Item:
      case Tag::Row: return block_break(block_);
      default: return true;
    }
  }

  bool end_link(LinkKind kind) {
    const bool trailing = space_;
    const StringView shown = capture_.view().trimmed();
    if (shown.empty() || style_.hidden || dropped_ != 0) {
      capture_.clear();
      space_ |= lead_space_;
      lead_space_ = false;
      return true;
    }
    space_ = lead_space_;
    lead_space_ = false;
    if (!put_space()) [[unlikely]] return false;
    has_text_ = true;
    space_ = trailing;
    Reference reference;
    bool ok = true;
    if (kind == LinkKind::Verse) {
      // "Genesis 1:3", or "Genesis 1:3" after a dash as the end of a passage. What is no reference is only text.
      if (parse_reference(shown, &reference)) {
        String& target = decoded_;
        ok = format_reference(reference, &target) && out_.link(shown, kind, target.view(), reference, style_);
      } else {
        ok = out_.add(shown, style_);
      }
    } else if (kind == LinkKind::Strong) {
      // (a number may stand with others, and without its letter: then it is only text)
      uint64_t from = 0;
      while (ok && from < shown.size()) {
        const uint64_t length = strong_length(shown, from);
        if (length != 0) {
          ok = out_.link(shown.substr(from, length), kind, shown.substr(from, length), reference, style_);
          from += length;
          continue;
        }
        const uint64_t start = from;
        while (from < shown.size() && (from == start || strong_length(shown, from) == 0)) ++from;
        ok = out_.add(shown.substr(start, from - start), style_);
      }
    } else {
      ok = out_.link(shown, kind, shown, reference, style_);
    }
    capture_.clear();
    return ok;
  }

  StringView text_;
  uint64_t at_ = 0;
  Gatherer out_;
  List<Element> stack_;
  MarkStyle style_;
  BlockStyle block_;
  String capture_, decoded_;
  uint32_t capturing_ = 0, dropped_ = 0, in_list_ = 0;
  bool space_ = false, lead_space_ = false;
  bool has_text_ = false;        // on the line being filled
  bool numbers_ = false;
};

// --------------------------------------------------------------------------------------------------------------------------- OSIS

// The markup of SWORD modules (OSIS): a verse's words, with its Strong's numbers (the lemma of <w>), morphology codes, the words of Jesus
// (<q who="Jesus">), words added by the translators (<transChange>), notes (<note>) and paragraphs. Other elements are passed over as
// their text, as SWORD's own filters do.
class OsisReader {
 public:
  OsisReader(allocators::IAllocator& allocator, StringView text, IMarkupSink& sink)
      : text_(text), out_(allocator, sink), stack_(allocator), decoded_(allocator) {}

  bool run() {
    while (at_ < text_.size()) {
      if (text_[at_] == '<' && tag_starts()) {
        if (!markup()) [[unlikely]] return false;
      } else if (!characters()) [[unlikely]] {
        return false;
      }
    }
    while (stack_.count() != 0)
      if (!pop()) [[unlikely]] return false;
    return out_.flush();
  }

 private:
  enum class Kind : uint8_t { Other, Word, Note, Red };
  struct Element {
    StringView name;
    Kind kind = Kind::Other;
    MarkStyle style;
    BlockStyle block;
    StringView lemma, morph;
    bool blocks = false;
  };
  static constexpr uint32_t kMaxDepth = 512;

  bool tag_starts() const {
    if (at_ + 1 >= text_.size()) return false;
    const char next = text_[at_ + 1];
    return is_letter(next) || next == '/' || next == '!' || next == '?';
  }

  static bool contains_word(StringView text, StringView word) {
    if (word.empty()) return true;
    if (text.size() < word.size()) return false;
    const auto same_char = [](char a, char b) {
      const auto lower = [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c); };
      return lower(a) == lower(b);
    };
    for (uint64_t i = 0; i + word.size() <= text.size(); ++i) {
      bool same = true;
      for (uint64_t k = 0; k < word.size() && same; ++k) same = same_char(text[i + k], word[k]);
      if (same) return true;
    }
    return false;
  }

  bool characters() {
    const uint64_t start = at_;
    ++at_;
    while (at_ < text_.size() && text_[at_] != '<') ++at_;
    const StringView part = text_.substr(start, at_ - start);
    for (uint64_t i = 0; i < part.size();) {
      const char c = part[i];
      if (is_space(c)) {
        space_ = true;
        ++i;
        continue;
      }
      if (c == '&') {
        decoded_.clear();
        const uint64_t used = dom::decode_reference(part, i, false, &decoded_);
        if (used == 0) {
          if (!add_code_point('&')) [[unlikely]] return false;
          ++i;
          continue;
        }
        i += used;
        for (uint64_t k = 0; k < decoded_.size();)
          if (!add_code_point(dom::next_code_point(decoded_.view(), &k))) [[unlikely]] return false;
        continue;
      }
      if (!add_code_point(dom::next_code_point(part, &i))) [[unlikely]] return false;
    }
    return true;
  }

  bool add_code_point(uint32_t cp) {
    if (!put_space()) [[unlikely]] return false;
    has_text_ = true;
    return out_.add_code_point(cp, style_);
  }
  bool put_space() {
    const bool wanted = space_ && has_text_;
    space_ = false;
    return !wanted || out_.add(" ", style_);
  }

  bool markup() {
    if (text_.substr(at_).starts_with("<!--")) {
      const uint64_t end = text_.find(StringView("-->"), at_ + 4);
      at_ = end == StringView::npos ? text_.size() : end + 3;
      return true;
    }
    if (text_.substr(at_).starts_with("<![CDATA[")) {
      const uint64_t start = at_ + 9;
      const uint64_t end = text_.find(StringView("]]>"), start);
      const uint64_t stop = end == StringView::npos ? text_.size() : end;
      const StringView part = text_.substr(start, stop - start);
      for (uint64_t i = 0; i < part.size();)
        if (!add_code_point(dom::next_code_point(part, &i))) [[unlikely]] return false;
      at_ = end == StringView::npos ? text_.size() : end + 3;
      return true;
    }
    uint64_t end = at_ + 1;
    char quote = 0;
    while (end < text_.size() && (quote != 0 || text_[end] != '>')) {
      const char c = text_[end];
      if (quote != 0) quote = c == quote ? 0 : quote;
      else if ((c == '"' || c == '\'') && text_[end - 1] == '=') quote = c;
      ++end;
    }
    const StringView inside = text_.substr(at_ + 1, end - at_ - 1);
    at_ = end < text_.size() ? end + 1 : end;
    if (inside.starts_with('?') || inside.starts_with('!')) return true;   // (declarations and DOCTYPE)
    const bool closing = inside.starts_with('/');
    const StringView tag = closing ? inside.without_prefix(1) : inside;
    uint64_t length = 0;
    while (length < tag.size() && (is_letter(tag[length]) || is_digit(tag[length]) || tag[length] == ':' || tag[length] == '-' || tag[length] == '_')) ++length;
    StringView name = tag.first(length);
    const uint64_t colon = name.rfind(':');
    if (colon != StringView::npos) name = name.substr(colon + 1);
    uint64_t last = inside.size();
    while (last > 0 && is_space(inside[last - 1])) --last;
    const bool empty = last > 0 && inside[last - 1] == '/';
    if (closing) return close(name);
    if (name.equals_ignore_case("milestone")) {
      if (attribute(inside, "type").equals_ignore_case("x-p")) {
        space_ = false;
        has_text_ = false;
        return out_.paragraph(block_, false);
      }
      return true;
    }
    if (name.equals_ignore_case("chapter") || name.equals_ignore_case("verse") || name.equals_ignore_case("div") || name.equals_ignore_case("q")) {
      const StringView s_id = attribute(inside, "sID"), e_id = attribute(inside, "eID");
      if (!s_id.empty() || !e_id.empty()) {   // (a milestone, not a container)
        if (name.equals_ignore_case("q") && contains_word(attribute(inside, "who"), StringView("Jesus"))) style_.red = !s_id.empty();
        return true;
      }
      if (empty) return true;
    }
    if (name.equals_ignore_case("l") || name.equals_ignore_case("lb")) {
      space_ = false;
      has_text_ = false;
      return out_.line_break();
    }
    if (empty) return true;
    return open(name, inside);
  }

  bool open(StringView name, StringView inside) {
    Element element;
    element.name = name;
    element.style = style_;
    element.block = block_;
    MarkStyle next = style_;
    BlockStyle block = block_;
    if (name.equals_ignore_case("p") || name.equals_ignore_case("div")) {
      element.blocks = true;
    } else if (name.equals_ignore_case("title")) {
      next.heading = 3;
      next.bold = true;
      element.blocks = true;
    } else if (name.equals_ignore_case("hi")) {
      StringView type = attribute(inside, "type");
      if (type.empty()) type = attribute(inside, "rend");
      if (type.equals_ignore_case("bold") || type.equals_ignore_case("b")) next.bold = true;
      else if (type.equals_ignore_case("underline")) next.underline = true;
      else if (type.equals_ignore_case("sup") || type.equals_ignore_case("superscript")) next.superscript = true;
      else next.italic = true;
    } else if (name.equals_ignore_case("b") || name.equals_ignore_case("strong")) {
      next.bold = true;
    } else if (name.equals_ignore_case("i") || name.equals_ignore_case("em") || name.equals_ignore_case("transChange") || name.equals_ignore_case("foreign")) {
      next.italic = true;
    } else if (name.equals_ignore_case("u")) {
      next.underline = true;
    } else if (name.equals_ignore_case("sup")) {
      next.superscript = true;
    } else if (name.equals_ignore_case("sub")) {
      next.superscript = false;
    } else if (name.equals_ignore_case("q")) {
      if (contains_word(attribute(inside, "who"), StringView("Jesus"))) next.red = true;
      element.kind = Kind::Red;
    } else if (name.equals_ignore_case("note")) {
      next.superscript = true;
      element.kind = Kind::Note;
    } else if (name.equals_ignore_case("w")) {
      element.kind = Kind::Word;
      element.lemma = attribute(inside, "lemma");
      element.morph = attribute(inside, "morph");
    }
    if (stack_.count() >= kMaxDepth) return true;
    if (element.blocks) {
      space_ = false;
      has_text_ = false;
      if (!out_.paragraph(block, false)) [[unlikely]] return false;
      block_ = block;
    }
    if (!stack_.push_back(element)) [[unlikely]] return false;
    style_ = next;
    return true;
  }

  bool close(StringView name) {
    uint64_t found = stack_.count();
    while (found > 0 && !stack_[found - 1].name.equals_ignore_case(name)) --found;
    if (found == 0) return true;
    while (stack_.count() >= found)
      if (!pop()) [[unlikely]] return false;
    return true;
  }

  bool pop() {
    const Element element = stack_[stack_.count() - 1];
    (void)stack_.remove_at(stack_.count() - 1);
    style_ = element.style;
    block_ = element.block;
    if (element.kind == Kind::Word && !emit_links(element)) [[unlikely]] return false;
    if (element.blocks) {
      space_ = false;
      has_text_ = false;
      return out_.paragraph(block_, false);
    }
    return true;
  }

  // The Strong's numbers and morphology codes of a word, in superscript after it: "<w lemma="strong:G2316" morph="robinson:N-NSM">God</w>".
  bool emit_links(const Element& element) {
    MarkStyle style = style_;
    style.superscript = true;
    bool wrote = false;
    const auto emit = [&](StringView value, LinkKind kind) {
      if (value.empty()) return true;
      if (wrote && !out_.add(" ", style)) [[unlikely]] return false;
      wrote = true;
      Reference reference;
      return out_.link(value, kind, value, reference, style);
    };
    StringView token, lemma = element.lemma, morph = element.morph;
    while (lemma.next_token(' ', &token)) {
      if (token.size() > 7 && token.first(7).equals_ignore_case("strong:"))
        if (!emit(token.substr(7), LinkKind::Strong)) [[unlikely]] return false;
    }
    while (morph.next_token(' ', &token)) {
      const uint64_t colon = token.find(':');
      if (!emit(colon == StringView::npos ? token : token.substr(colon + 1), LinkKind::Morphology)) [[unlikely]] return false;
    }
    return true;
  }

  StringView text_;
  uint64_t at_ = 0;
  Gatherer out_;
  List<Element> stack_;
  MarkStyle style_;
  BlockStyle block_;
  String decoded_;
  bool space_ = false;
  bool has_text_ = false;
};

}  // namespace

bool read_markup(allocators::IAllocator& allocator, StringView markup, MarkupKind kind, IMarkupSink& sink) {
  if (kind == MarkupKind::Html) return HtmlReader(allocator, markup, sink).run();
  if (kind == MarkupKind::Osis) return OsisReader(allocator, markup, sink).run();
  return RtfReader(allocator, markup, sink).run();
}

// -------------------------------------------------------------------------------------------------------------------------- Sinks

bool PlainTextSink::text(StringView text, const MarkStyle& style) {
  if (style.superscript) return true;
  for (const char c : text.chars())
    if (!(c == ' ' || c == '\t' ? space() : out_->push_back(c))) [[unlikely]] return false;
  return true;
}

bool PlainTextSink::link(StringView shown, LinkKind kind, StringView, const Reference&, const MarkStyle&) { return kind != LinkKind::Verse || out_->append(shown); }

uint32_t readable_color(uint32_t color, uint32_t background, uint32_t fallback) {
  const auto brightness = [](uint32_t c) { return static_cast<int32_t>((((c >> 16) & 0xFF) * 299 + ((c >> 8) & 0xFF) * 587 + (c & 0xFF) * 114) / 1000); };
  const int32_t difference = brightness(color) - brightness(background);
  return (difference < 0 ? -difference : difference) < 90 ? fallback : color;
}

TextStyle RichTextSink::base_style() const {
  TextStyle style;
  style.size = style_.size;
  style.family = style_.family;
  style.color = style_.text;
  return style;
}

TextStyle RichTextSink::style_of(const MarkStyle& mark) const {
  TextStyle style = base_style();
  uint32_t size = style_.keep_sizes && mark.size != 0 ? mark.size : style_.size;
  if (mark.heading != 0) size = size * (mark.heading == 1 ? 150 : mark.heading == 2 ? 130 : mark.heading == 3 ? 115 : 100) / 100;
  if (mark.superscript) size = size * 7 / 10;
  style.size = static_cast<uint16_t>(size < TextStyle::kMinSize ? TextStyle::kMinSize : size > TextStyle::kMaxSize ? TextStyle::kMaxSize : size);
  style.flags = static_cast<uint8_t>((mark.bold ? TextStyle::kBold : 0) | (mark.italic ? TextStyle::kItalic : 0) | (mark.underline ? TextStyle::kUnderline : 0) |
                                     (mark.strike ? TextStyle::kStrike : 0));
  if (mark.red) style.color = style_.red_letters ? readable_color(style_.red, style_.background, style_.text) : style_.text;
  else if (mark.color != 0) style.color = readable_color(mark.color, style_.background, style_.text);
  return style;
}

bool RichTextSink::add(StringView text, const TextStyle& style) { return document_->append_text(text, style) == Status::Ok; }

bool RichTextSink::text(StringView text, const MarkStyle& style) { return add(text, style_of(style)); }

bool RichTextSink::add_link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const TextStyle& style) {
  Link link(document_->allocator());
  link.range.start = document_->end();
  if (!link.target.assign(target) || !add(shown, style)) [[unlikely]] return false;
  link.range.end = document_->end();
  link.kind = kind;
  link.reference = reference;
  return link.range.empty() || links_->push_back(static_cast<Link&&>(link));
}

bool RichTextSink::link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle& mark) {
  if (kind == LinkKind::Note ? !style_.notes : kind != LinkKind::Verse && !style_.strongs) return true;
  TextStyle style = style_of(mark);
  style.color = kind == LinkKind::Verse ? style_.link : style_.quiet;
  if (kind == LinkKind::Verse) style.flags |= TextStyle::kUnderline;
  return add_link(shown, kind, target, reference, style);
}

bool RichTextSink::line_break() { return add(wordprocessor::kLineBreak, base_style()); }

bool RichTextSink::paragraph(const BlockStyle& block, bool always) {
  wordprocessor::ParagraphStyle style;
  style.alignment = block.alignment;
  style.list = block.list;
  style.left_indent = block.indent;
  style.space_after = space_after_;
  if (!always && document_->paragraph(document_->paragraph_count() - 1).size() == 0) {
    document_->set_last_paragraph_style(style);
    return true;
  }
  return document_->append_paragraph(base_style(), style) == Status::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------- Writing

bool write_rtf_fragment(const Document& document, String* out) {
  out->clear();
  // The nearest of the palette's colours; 0 for black.
  const auto color_index = [](uint32_t color) -> uint32_t {
    uint32_t best = 0;
    int64_t best_distance = INT64_MAX;
    for (uint32_t i = 0; i < 16; ++i) {
      int64_t distance = 0;
      for (uint32_t shift = 0; shift < 24; shift += 8) {
        const int64_t d = static_cast<int64_t>((color >> shift) & 0xFF) - static_cast<int64_t>((kPalette[i] >> shift) & 0xFF);
        distance += d * d;
      }
      if (distance >= best_distance) continue;
      best = i;
      best_distance = distance;
    }
    return best == 0 ? 0 : best + 1;
  };
  bool ok = true;
  const auto put = [&](StringView text) { ok = ok && out->append(text); };
  for (uint32_t p = 0; p < document.paragraph_count() && ok; ++p) {
    const wordprocessor::Paragraph& paragraph = document.paragraph(p);
    const wordprocessor::ParagraphStyle& style = paragraph.style();
    if (p != 0) put("\\par\r\n");
    put("\\pard");
    if (style.alignment != Alignment::Left) put(style.alignment == Alignment::Center ? "\\qc" : style.alignment == Alignment::Right ? "\\qr" : "\\qj");
    if (style.left_indent != 0) {
      put("\\li");
      ok = ok && out->append_uint(style.left_indent);
    }
    put("\\plain ");
    if (style.list == ListKind::Bullet) put("{\\pntext\\'95\\tab}{\\*\\pn\\pnlvlblt{\\pntxtb\\'95}}");
    else if (style.list == ListKind::Number) put("{\\pntext 1.\\tab}{\\*\\pn\\pnlvlbody\\pndec{\\pntxta.}}");
    uint32_t start = 0;
    for (const wordprocessor::Run& run : paragraph.runs()) {
      const StringView text = paragraph.text().substr(start, run.end - start);
      start = run.end;
      if (text.empty()) continue;
      const TextStyle& s = run.style;
      const uint32_t color = color_index(s.color);
      const bool marked = s.flags != 0 || color != 0 || s.size != TextStyle::kDefaultSize;
      if (marked) {
        put("{");
        if (s.bold()) put("\\b");
        if (s.italic()) put("\\i");
        if (s.underline()) put("\\ul");
        if (s.strike()) put("\\strike");
        if (color != 0) {
          put("\\cf");
          ok = ok && out->append_uint(color);
        }
        if (s.size != TextStyle::kDefaultSize) {
          put("\\fs");
          ok = ok && out->append_uint(s.size);
        }
        put(" ");
      }
      for (uint64_t at = 0; at < text.size() && ok;) {
        const uint32_t cp = wordprocessor::next_code_point(text, &at);
        if (cp == '\\' || cp == '{' || cp == '}') {
          put("\\");
          ok = ok && out->push_back(static_cast<char>(cp));
        } else if (cp == '\t') {
          put("\\tab ");
        } else if (cp == wordprocessor::kLineBreakCodePoint) {
          put("\\line ");
        } else if (cp < 0x80) {
          ok = ok && out->push_back(static_cast<char>(cp));
        } else {
          const uint32_t units[2] = {cp < 0x10000 ? cp : 0xD800 + ((cp - 0x10000) >> 10), 0xDC00 + ((cp - 0x10000) & 0x3FF)};
          for (uint32_t i = 0; i < (cp < 0x10000 ? 1u : 2u); ++i) {
            put("\\u");
            ok = ok && out->append_int(units[i] >= 0x8000 ? static_cast<int64_t>(units[i]) - 65536 : static_cast<int64_t>(units[i]));
            put("?");
          }
        }
      }
      if (marked) put("}");
    }
  }
  return ok;
}

}  // namespace bible
