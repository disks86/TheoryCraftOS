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

#include "WordProcessor/Rtf.hpp"

namespace wordprocessor {

namespace {

// --- reading --------------------------------------------------------------------------------------------------------------------------

enum class Destination : uint8_t { Body, Skip, FontTable, ColorTable, ListTable, ListOverrideTable, Numbering };

struct GroupState {
  TextStyle text;
  ParagraphStyle paragraph;
  int32_t line_height = 0;       // \sl
  bool line_multiple = false;    // \slmult1
  uint16_t fallback = 1;         // \uc: the characters after a \u that stand in for it
  Destination destination = Destination::Body;
  bool hidden = false;           // \v
  bool fresh = true;             // nothing has come since the group opened: a destination word may
  bool starred = false;          // \* came: a destination this reader does not know is skipped
};

// Code page 1252's 0x80..0x9F (the rest is Latin-1).
constexpr uint16_t kCp1252[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
                                  0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};

// Destinations with nothing in them for the document.
constexpr StringView kSkipped[] = {"stylesheet", "info",      "pict",       "object",    "objdata",   "objclass",  "header",   "headerl",  "headerr", "headerf",
                                   "footer",     "footerl",   "footerr",    "footerf",   "footnote",  "annotation", "atnid",   "atnauthor", "comment", "generator",
                                   "themedata",  "datastore", "latentstyles", "rsidtbl", "filetbl",   "revtbl",    "pntext",   "listtext", "fldinst", "shp",
                                   "shpinst",    "template",  "bkmkstart",  "bkmkend",   "panose",    "falt",      "pgdsctbl", "xmlnstbl", "colorschememapping",
                                   "mmathPr",    "userprops", "private",    "do",        "xe",        "tc"};

constexpr bool is_letter(uint8_t c) { return static_cast<uint8_t>((c | 0x20) - 'a') < 26; }
constexpr bool is_digit(uint8_t c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr int32_t hex_value(uint8_t c) { return is_digit(c) ? c - '0' : is_letter(c) && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10 : -1; }

template <uint64_t N>
bool in_list(StringView word, const StringView (&list)[N]) {
  for (const StringView& entry : list)
    if (entry.equals(word)) return true;
  return false;
}

[[nodiscard]] bool append_utf8(String* out, uint32_t code_point) {
  if (code_point > 0x10FFFF || (code_point - 0xD800 <= 0x7FFu)) code_point = 0xFFFD;
  char bytes[4];
  uint32_t count = 0;
  if (code_point < 0x80) {
    bytes[count++] = static_cast<char>(code_point);
  } else if (code_point < 0x800) {
    bytes[count++] = static_cast<char>(0xC0 | (code_point >> 6));
    bytes[count++] = static_cast<char>(0x80 | (code_point & 0x3F));
  } else if (code_point < 0x10000) {
    bytes[count++] = static_cast<char>(0xE0 | (code_point >> 12));
    bytes[count++] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | (code_point & 0x3F));
  } else {
    bytes[count++] = static_cast<char>(0xF0 | (code_point >> 18));
    bytes[count++] = static_cast<char>(0x80 | ((code_point >> 12) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | (code_point & 0x3F));
  }
  return out->append(StringView(bytes, count));
}

class Reader {
 public:
  Reader(ConstByteView data, Document* out)
      : data_(data), out_(*out), stack_(out->allocator()), fonts_(out->allocator()), colors_(out->allocator()), lists_(out->allocator()),
        overrides_(out->allocator()), pending_(out->allocator()), name_(out->allocator()) {}

  Status run();

 private:
  static constexpr uint32_t kMaxDepth = 256;
  static constexpr uint32_t kMaxTableEntries = 4096;

  struct Font {
    int32_t number = 0;
    FontFamily family = FontFamily::Sans;
  };
  struct ListEntry {
    int32_t id = 0;
    int32_t format = -1;   // \levelnfc of its first level: 23 is a bullet
  };
  struct Override {
    int32_t number = 0;    // \ls
    int32_t id = 0;
  };

  GroupState& state() { return stack_[stack_.count() - 1]; }
  bool at_end() const { return at_ >= data_.size(); }
  [[nodiscard]] Status open_group();
  void close_group();
  [[nodiscard]] Status control();
  [[nodiscard]] Status word(StringView name, bool has_parameter, int32_t parameter);
  [[nodiscard]] Status character(uint32_t code_point);
  [[nodiscard]] Status flush();
  [[nodiscard]] Status end_paragraph();
  void finish_font();
  void finish_color();
  FontFamily family_of(int32_t number) const;
  ListKind list_of(int32_t number) const;
  TextStyle plain() const;

  ConstByteView data_;
  uint64_t at_ = 0;
  Document& out_;
  List<GroupState> stack_;
  uint32_t overflow_ = 0;        // groups deeper than kMaxDepth: passed over
  List<Font> fonts_;
  List<uint32_t> colors_;
  List<ListEntry> lists_;
  List<Override> overrides_;
  String pending_;               // text read but not yet in the document, all in pending_style_
  TextStyle pending_style_;
  String name_;                  // the font name being read
  int32_t default_font_ = 0;
  // The font and colour table entries being read.
  Font font_;
  bool font_named_ = false, font_family_given_ = false;
  uint32_t red_ = 0, green_ = 0, blue_ = 0;
  bool color_given_ = false;
  int32_t override_id_ = 0;
  ListKind list_ = ListKind::None;   // of the paragraph being read (until \pard)
  bool break_before_ = false;        // a \page came before the paragraph being read
  bool any_paragraph_end_ = false;
  uint32_t skip_fallback_ = 0;       // characters still to pass over after a \u
  uint32_t high_surrogate_ = 0;
  bool finished_ = false;
};

TextStyle Reader::plain() const {
  TextStyle style;
  style.size = 24;   // (RTF's default: 12 pt)
  style.family = family_of(default_font_);
  return style;
}

FontFamily Reader::family_of(int32_t number) const {
  for (const Font& font : fonts_.view())
    if (font.number == number) return font.family;
  return FontFamily::Sans;
}

ListKind Reader::list_of(int32_t number) const {
  for (const Override& entry : overrides_.view()) {
    if (entry.number != number) continue;
    for (const ListEntry& list : lists_.view())
      if (list.id == entry.id) return list.format == 23 || list.format == 255 ? ListKind::Bullet : ListKind::Number;
  }
  return ListKind::Bullet;
}

Status Reader::flush() {
  if (pending_.empty()) return Status::Ok;
  const Status status = out_.append_text(pending_.view(), pending_style_);
  pending_.clear();
  return status;
}

Status Reader::end_paragraph() {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  const GroupState& now = state();
  ParagraphStyle style = now.paragraph;
  style.list = list_;
  style.page_break_before |= break_before_;
  if (now.line_height != 0 && now.line_multiple) {
    const int64_t height = now.line_height < 0 ? -int64_t{now.line_height} : now.line_height;
    const int64_t percent = height * 100 / 240;
    style.line_spacing = static_cast<uint16_t>(percent < ParagraphStyle::kMinLineSpacing ? ParagraphStyle::kMinLineSpacing
                                               : percent > ParagraphStyle::kMaxLineSpacing ? ParagraphStyle::kMaxLineSpacing : percent);
  }
  if (style.list != ListKind::None && style.first_indent < 0) {
    // "\fi-360\li720": the hanging indent holds the bullet; the model keeps where the bullet stands.
    const int32_t left = int32_t{style.left_indent} + style.first_indent;
    style.left_indent = static_cast<uint16_t>(left < 0 ? 0 : left);
    style.first_indent = 0;
  }
  out_.set_last_paragraph_style(style);
  out_.set_last_empty_style(now.text);
  break_before_ = false;
  any_paragraph_end_ = true;
  return out_.append_paragraph(now.text, ParagraphStyle());
}

Status Reader::open_group() {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  skip_fallback_ = 0;
  if (stack_.count() >= kMaxDepth) {
    ++overflow_;
    return Status::Ok;
  }
  GroupState next = state();
  next.fresh = true;
  next.starred = false;
  return stack_.push_back(next) ? Status::Ok : Status::OutOfMemory;
}

void Reader::close_group() {
  skip_fallback_ = 0;
  if (overflow_ != 0) {
    --overflow_;
    return;
  }
  if (state().destination == Destination::FontTable) finish_font();   // ("{\\f0 Arial}" without its semicolon)
  if (stack_.count() > 1) (void)stack_.remove_at(stack_.count() - 1);
  finished_ = stack_.count() == 1;   // the group the file is has closed: what follows is not part of it
}

void Reader::finish_font() {
  if (!font_named_ && name_.empty()) return;
  if (!font_family_given_) {
    // By name: "Courier New" and its kind are fixed-pitch, "Times New Roman" and its kind have serifs.
    constexpr StringView mono[] = {"courier", "mono", "consol", "typewriter", "fixed", "terminal", "menlo"};
    constexpr StringView serif[] = {"times", "georgia", "garamond", "cambria", "book", "palatino", "roman", "minion", "century", "baskerville", "didot", "serif"};
    String lower(out_.allocator());
    for (char c : name_.view()) (void)lower.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    font_.family = FontFamily::Sans;
    for (const StringView& word : serif)
      if (lower.view().contains(word) && !lower.view().contains("sans")) font_.family = FontFamily::Serif;
    for (const StringView& word : mono)
      if (lower.view().contains(word)) font_.family = FontFamily::Mono;
  }
  bool known = false;
  for (Font& font : fonts_.view()) {
    if (font.number != font_.number) continue;
    font = font_;
    known = true;
  }
  if (!known && fonts_.count() < kMaxTableEntries) (void)fonts_.push_back(font_);
  name_.clear();
  font_named_ = font_family_given_ = false;
}

void Reader::finish_color() {
  // (an entry with no components is "auto": the default colour, black)
  const uint32_t color = color_given_ ? 0xFF000000u | (red_ << 16) | (green_ << 8) | blue_ : 0xFF000000u;
  if (colors_.count() < kMaxTableEntries) (void)colors_.push_back(color);
  red_ = green_ = blue_ = 0;
  color_given_ = false;
}

Status Reader::character(uint32_t code_point) {
  GroupState& now = state();
  now.fresh = false;
  switch (now.destination) {
    case Destination::Body:
      break;
    case Destination::FontTable:
      if (code_point == ';') finish_font();
      else if (name_.size() < 128 && code_point < 0x80) (void)name_.push_back(static_cast<char>(code_point));
      return Status::Ok;
    case Destination::ColorTable:
      if (code_point == ';') finish_color();
      return Status::Ok;
    default:
      return Status::Ok;
  }
  if (now.hidden) return Status::Ok;
  if (!pending_.empty() && !(pending_style_ == now.text)) {
    const Status flushed = flush();
    if (flushed != Status::Ok) [[unlikely]] return flushed;
  }
  pending_style_ = now.text;
  return append_utf8(&pending_, code_point) ? Status::Ok : Status::OutOfMemory;
}

Status Reader::word(StringView name, bool has_parameter, int32_t parameter) {
  GroupState& now = state();
  const bool first = now.fresh;
  now.fresh = false;
  const int32_t value = has_parameter ? parameter : 0;
  const bool on = !has_parameter || parameter != 0;

  // A group that opens with a destination word is that destination.
  if (first) {
    if (name == "fonttbl") {
      now.destination = Destination::FontTable;
      return Status::Ok;
    }
    if (name == "colortbl") {
      now.destination = Destination::ColorTable;
      red_ = green_ = blue_ = 0;
      color_given_ = false;
      return Status::Ok;
    }
    if (name == "listtable") {
      now.destination = Destination::ListTable;
      return Status::Ok;
    }
    if (name == "listoverridetable") {
      now.destination = Destination::ListOverrideTable;
      return Status::Ok;
    }
    if (name == "pn") {
      now.destination = Destination::Numbering;
      return Status::Ok;
    }
    if (name == "fldrslt" || name == "shppict" || name == "nonshppict" || name == "upr" || name == "field") {
      return Status::Ok;   // (what they hold is read as part of the text)
    }
    if (in_list(name, kSkipped) || (now.starred && now.destination == Destination::Body)) {
      now.destination = Destination::Skip;
      return Status::Ok;
    }
  }

  switch (now.destination) {
    case Destination::Skip:
      return Status::Ok;
    case Destination::FontTable:
      if (name == "f") {
        font_.number = value;
        font_named_ = true;
      } else if (name == "froman") {
        font_.family = FontFamily::Serif;
        font_family_given_ = true;
      } else if (name == "fswiss") {
        font_.family = FontFamily::Sans;
        font_family_given_ = true;
      } else if (name == "fmodern") {
        font_.family = FontFamily::Mono;
        font_family_given_ = true;
      }
      return Status::Ok;
    case Destination::ColorTable:
      if (name == "red") red_ = static_cast<uint32_t>(value) & 0xFF, color_given_ = true;
      else if (name == "green") green_ = static_cast<uint32_t>(value) & 0xFF, color_given_ = true;
      else if (name == "blue") blue_ = static_cast<uint32_t>(value) & 0xFF, color_given_ = true;
      return Status::Ok;
    case Destination::ListTable:
      if (name == "list") {
        if (lists_.count() < kMaxTableEntries && !lists_.push_back(ListEntry())) [[unlikely]] return Status::OutOfMemory;
      } else if (lists_.count() != 0) {
        ListEntry& entry = lists_[lists_.count() - 1];
        if ((name == "levelnfc" || name == "levelnfcn") && entry.format < 0) entry.format = value;
        else if (name == "listid") entry.id = value;
      }
      return Status::Ok;
    case Destination::ListOverrideTable:
      if (name == "listid") override_id_ = value;
      else if (name == "ls" && overrides_.count() < kMaxTableEntries && !overrides_.push_back(Override{value, override_id_})) [[unlikely]] return Status::OutOfMemory;
      return Status::Ok;
    case Destination::Numbering:
      if (name == "pnlvlblt") list_ = ListKind::Bullet;
      else if (name == "pnlvlbody" || name == "pndec" || name == "pnucrm" || name == "pnlcrm" || name == "pnucltr" || name == "pnlcltr" || name == "pnlvlcont")
        list_ = list_ == ListKind::Bullet ? ListKind::Bullet : ListKind::Number;
      return Status::Ok;
    case Destination::Body:
      break;
  }

  // --- characters
  struct Special {
    StringView name;
    uint32_t code_point;
  };
  constexpr Special specials[] = {{"tab", '\t'},        {"line", kLineBreakCodePoint}, {"emdash", 0x2014},  {"endash", 0x2013},  {"emspace", 0x2003},
                                  {"enspace", 0x2002},  {"qmspace", 0x2005},           {"bullet", 0x2022},  {"lquote", 0x2018},  {"rquote", 0x2019},
                                  {"ldblquote", 0x201C}, {"rdblquote", 0x201D},        {"cell", '\t'},      {"nestcell", '\t'}};
  for (const Special& special : specials)
    if (name == special.name) return character(special.code_point);
  if (name == "u") {
    uint32_t unit = static_cast<uint32_t>(value) & 0xFFFF;   // (written as a signed 16-bit number)
    skip_fallback_ = now.fallback;
    if (unit - 0xD800 < 0x400u) {
      high_surrogate_ = unit;
      return Status::Ok;
    }
    if (unit - 0xDC00 < 0x400u && high_surrogate_ != 0) unit = 0x10000 + ((high_surrogate_ - 0xD800) << 10) + (unit - 0xDC00);
    high_surrogate_ = 0;
    const uint32_t keep = skip_fallback_;
    const Status status = character(unit);
    skip_fallback_ = keep;
    return status;
  }
  if (name == "par" || name == "row" || name == "sect") return name == "sect" ? Status::Ok : end_paragraph();
  if (name == "page") {
    // A page break in the middle of a paragraph ends it.
    const Status flushed = flush();
    if (flushed != Status::Ok) [[unlikely]] return flushed;
    if (out_.paragraph(out_.paragraph_count() - 1).size() != 0) {
      const Status ended = end_paragraph();
      if (ended != Status::Ok) [[unlikely]] return ended;
    }
    break_before_ = true;
    return Status::Ok;
  }

  // (a change of style ends the text read so far)
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;

  // --- character formatting
  if (name == "plain") {
    now.text = plain();
    now.hidden = false;
  } else if (name == "b") {
    now.text.flags = static_cast<uint8_t>(on ? now.text.flags | TextStyle::kBold : now.text.flags & ~TextStyle::kBold);
  } else if (name == "i") {
    now.text.flags = static_cast<uint8_t>(on ? now.text.flags | TextStyle::kItalic : now.text.flags & ~TextStyle::kItalic);
  } else if (name == "ul" || name == "uld" || name == "uldb" || name == "ulw" || name == "uldash" || name == "ulth" || name == "ulwave") {
    now.text.flags = static_cast<uint8_t>(on ? now.text.flags | TextStyle::kUnderline : now.text.flags & ~TextStyle::kUnderline);
  } else if (name == "ulnone") {
    now.text.flags = static_cast<uint8_t>(now.text.flags & ~TextStyle::kUnderline);
  } else if (name == "strike" || name == "striked") {
    now.text.flags = static_cast<uint8_t>(on ? now.text.flags | TextStyle::kStrike : now.text.flags & ~TextStyle::kStrike);
  } else if (name == "fs") {
    const int32_t size = value < TextStyle::kMinSize ? TextStyle::kMinSize : value > TextStyle::kMaxSize ? TextStyle::kMaxSize : value;
    now.text.size = static_cast<uint16_t>(size);
  } else if (name == "f") {
    now.text.family = family_of(value);
  } else if (name == "cf") {
    now.text.color = value > 0 && static_cast<uint64_t>(value) < colors_.count() ? colors_[static_cast<uint64_t>(value)] : 0xFF000000u;
  } else if (name == "v") {
    now.hidden = on;
  } else if (name == "uc") {
    now.fallback = static_cast<uint16_t>(value < 0 ? 0 : value > 16 ? 16 : value);
  } else if (name == "deff") {
    default_font_ = value;
    now.text.family = family_of(value);
  }
  // --- paragraph formatting
  else if (name == "pard") {
    now.paragraph = ParagraphStyle();
    now.line_height = 0;
    now.line_multiple = false;
    list_ = ListKind::None;
  } else if (name == "ql") {
    now.paragraph.alignment = Alignment::Left;
  } else if (name == "qc") {
    now.paragraph.alignment = Alignment::Center;
  } else if (name == "qr") {
    now.paragraph.alignment = Alignment::Right;
  } else if (name == "qj") {
    now.paragraph.alignment = Alignment::Justify;
  } else if (name == "li" || name == "lin") {
    now.paragraph.left_indent = static_cast<uint16_t>(value < 0 ? 0 : value > ParagraphStyle::kMaxIndent ? ParagraphStyle::kMaxIndent : value);
  } else if (name == "fi") {
    const int32_t limit = ParagraphStyle::kMaxIndent;
    now.paragraph.first_indent = static_cast<int16_t>(value < -limit ? -limit : value > limit ? limit : value);
  } else if (name == "sa") {
    now.paragraph.space_after = static_cast<uint16_t>(value < 0 ? 0 : value > ParagraphStyle::kMaxSpace ? ParagraphStyle::kMaxSpace : value);
  } else if (name == "sl") {
    now.line_height = value;
  } else if (name == "slmult") {
    now.line_multiple = value == 1;
  } else if (name == "pagebb") {
    now.paragraph.page_break_before = on;
  } else if (name == "ls") {
    list_ = list_of(value);
  }
  return Status::Ok;
}

Status Reader::control() {
  // (the backslash has been read)
  if (at_end()) return Status::Ok;
  const uint8_t c = data_[at_];
  if (!is_letter(c)) {
    ++at_;
    switch (c) {
      case '\'': {
        // Two hexadecimal digits: a character of the file's code page.
        int32_t high = -1, low = -1;
        if (data_.size() - at_ >= 2) {
          high = hex_value(data_[at_]);
          low = hex_value(data_[at_ + 1]);
        }
        if (high < 0 || low < 0) return Status::Ok;
        at_ += 2;
        if (skip_fallback_ != 0) {
          --skip_fallback_;
          return Status::Ok;
        }
        const uint32_t byte = static_cast<uint32_t>(high * 16 + low);
        return character(byte - 0x80 < 32u ? kCp1252[byte - 0x80] : byte);
      }
      case '*':
        state().starred = true;
        return Status::Ok;
      case '~': skip_fallback_ = 0; return character(0xA0);
      case '_': skip_fallback_ = 0; return character(0x2011);
      case '{':
      case '}':
      case '\\': skip_fallback_ = 0; return character(c);
      case '\r':
      case '\n': skip_fallback_ = 0; return state().destination == Destination::Body ? end_paragraph() : Status::Ok;
      default: skip_fallback_ = 0; state().fresh = false; return Status::Ok;   // \- \| \: and the like: nothing to show
    }
  }
  const uint64_t start = at_;
  while (!at_end() && is_letter(data_[at_]) && at_ - start < 32) ++at_;
  const StringView name(data_.subview(start, at_ - start));
  bool has_parameter = false, negative = false;
  int64_t parameter = 0;
  if (!at_end() && data_[at_] == '-' && at_ + 1 < data_.size() && is_digit(data_[at_ + 1])) {
    negative = true;
    ++at_;
  }
  uint32_t digits = 0;
  while (!at_end() && is_digit(data_[at_]) && digits < 10) {
    parameter = parameter * 10 + (data_[at_] - '0');
    has_parameter = true;
    ++at_;
    ++digits;
  }
  if (parameter > INT32_MAX) parameter = INT32_MAX;
  if (negative) parameter = -parameter;
  if (!at_end() && data_[at_] == ' ') ++at_;   // (the blank that ends a control word belongs to it)

  if (name == "bin") {
    // Raw bytes follow: not text, whatever they look like.
    const uint64_t count = parameter > 0 ? static_cast<uint64_t>(parameter) : 0;
    at_ = count > data_.size() - at_ ? data_.size() : at_ + count;
    return Status::Ok;
  }
  if (name != "u") skip_fallback_ = 0;
  return word(name, has_parameter, static_cast<int32_t>(parameter));
}

Status Reader::run() {
  if (!looks_like_rtf(data_)) return Status::InvalidData;
  Status status = out_.reset();
  if (status != Status::Ok || !stack_.push_back(GroupState())) [[unlikely]] return Status::OutOfMemory;
  state().text = plain();
  while (status == Status::Ok && !at_end() && !finished_) {
    const uint8_t c = data_[at_++];
    if (overflow_ != 0) {
      // Too deep to keep the state of: only the braces are followed.
      if (c == '\\' && !at_end()) ++at_;
      else if (c == '{') ++overflow_;
      else if (c == '}') --overflow_;
      continue;
    }
    switch (c) {
      case '{': status = open_group(); break;
      case '}':
        status = flush();
        close_group();
        break;
      case '\\': status = control(); break;
      case '\r':
      case '\n':
      case 0: break;   // (line ends in the file mean nothing)
      default:
        if (skip_fallback_ != 0) --skip_fallback_;
        else status = character(c < 0x80 ? uint32_t{c} : uint32_t{c} - 0x80 < 32u ? uint32_t{kCp1252[c - 0x80]} : uint32_t{c});
        break;
    }
  }
  if (status == Status::Ok) status = flush();
  if (status != Status::Ok) [[unlikely]] return status;
  // The paragraph the file ends in: a real one if it has text, the mark after the last \par otherwise.
  if (out_.paragraph(out_.paragraph_count() - 1).size() != 0 || !any_paragraph_end_) {
    ParagraphStyle style = state().paragraph;
    style.list = list_;
    style.page_break_before |= break_before_;
    out_.set_last_paragraph_style(style);
  } else {
    out_.drop_empty_last_paragraph();
  }
  return Status::Ok;
}

// --- writing --------------------------------------------------------------------------------------------------------------------------

[[nodiscard]] bool put_number(String* out, StringView word, int64_t value) { return out->append(word) && out->append_int(value); }

[[nodiscard]] bool put_text(String* out, StringView text) {
  for (uint64_t at = 0; at < text.size();) {
    const uint8_t c = static_cast<uint8_t>(text[at]);
    if (c < 0x80) {
      ++at;
      bool ok = true;
      if (c == '\\' || c == '{' || c == '}') ok = out->push_back('\\') && out->push_back(static_cast<char>(c));
      else if (c == '\t') ok = out->append("\\tab ");
      else if (c >= 0x20) ok = out->push_back(static_cast<char>(c));
      if (!ok) [[unlikely]] return false;
      continue;
    }
    // (the document holds valid UTF-8: Document::replace and append_text see to it)
    const uint32_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    if (length > text.size() - at) break;
    uint32_t code_point = c & (0xFFu >> (length + 1));
    for (uint32_t i = 1; i < length; ++i) code_point = (code_point << 6) | (static_cast<uint8_t>(text[at + i]) & 0x3F);
    at += length;
    if (code_point == kLineBreakCodePoint) {
      if (!out->append("\\line ")) [[unlikely]] return false;
      continue;
    }
    // \u takes a signed 16-bit number; a character past U+FFFF is written as its two UTF-16 halves. The '?' is what a reader without
    // Unicode shows.
    uint32_t units[2] = {code_point, 0};
    uint32_t count = 1;
    if (code_point >= 0x10000) {
      units[0] = 0xD800 + ((code_point - 0x10000) >> 10);
      units[1] = 0xDC00 + ((code_point - 0x10000) & 0x3FF);
      count = 2;
    }
    for (uint32_t i = 0; i < count; ++i) {
      const int32_t number = units[i] >= 0x8000 ? static_cast<int32_t>(units[i]) - 0x10000 : static_cast<int32_t>(units[i]);
      if (!put_number(out, "\\u", number) || !out->push_back('?')) [[unlikely]] return false;
    }
  }
  return true;
}

}  // namespace

bool looks_like_rtf(ConstByteView data) {
  const StringView text(data);
  return text.starts_with("{\\rtf");
}

Status read_rtf(ConstByteView data, Document* out) {
  Status status;
  {
    Reader reader(data, out);
    status = reader.run();
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status write_rtf(const Document& document, String* out) {
  out->clear();
  // The colours in use, black first (index 1; index 0 is "auto").
  List<uint32_t> colors(document.allocator());
  if (!colors.push_back(0xFF000000u)) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t p = 0; p < document.paragraph_count(); ++p) {
    for (const Run& run : document.paragraph(p).runs()) {
      bool known = false;
      for (uint32_t color : colors.view()) known |= color == run.style.color;
      if (!known && !colors.push_back(run.style.color)) [[unlikely]] return Status::OutOfMemory;
    }
  }
  bool ok = out->append("{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1"
                        "{\\fonttbl{\\f0\\fswiss\\fcharset0 Arial;}{\\f1\\froman\\fcharset0 Times New Roman;}{\\f2\\fmodern\\fcharset0 Courier New;}}\r\n"
                        "{\\colortbl ;");
  for (uint32_t color : colors.view()) {
    ok = ok && put_number(out, "\\red", (color >> 16) & 0xFF) && put_number(out, "\\green", (color >> 8) & 0xFF) && put_number(out, "\\blue", color & 0xFF) &&
         out->push_back(';');
  }
  ok = ok && out->append("}\r\n");

  uint32_t number = 0;   // of the numbered paragraph before this one (0: it was not numbered)
  uint16_t number_indent = 0;
  for (uint32_t p = 0; ok && p < document.paragraph_count(); ++p) {
    const Paragraph& para = document.paragraph(p);
    const ParagraphStyle& style = para.style();
    ok = ok && out->append("\\pard");
    if (style.page_break_before) ok = ok && out->append("\\pagebb");
    constexpr StringView alignments[] = {"\\ql", "\\qc", "\\qr", "\\qj"};
    ok = ok && out->append(alignments[static_cast<uint32_t>(style.alignment) & 3]);
    const bool listed = style.list != ListKind::None;
    // (a list's bullet hangs in a quarter inch before its text)
    const int32_t left = style.left_indent + (listed ? 360 : 0), first = listed ? -360 : style.first_indent;
    if (first != 0) ok = ok && put_number(out, "\\fi", first);
    if (left != 0) ok = ok && put_number(out, "\\li", left);
    if (style.line_spacing != 100) ok = ok && put_number(out, "\\sl", int64_t{style.line_spacing} * 240 / 100) && out->append("\\slmult1");
    if (style.space_after != 0) ok = ok && put_number(out, "\\sa", style.space_after);
    number = style.list == ListKind::Number ? (number != 0 && number_indent == style.left_indent ? number + 1 : 1) : 0;
    number_indent = style.left_indent;
    if (style.list == ListKind::Bullet) {
      ok = ok && out->append("{\\pntext\\f0\\'B7\\tab}{\\*\\pn\\pnlvlblt\\pnf0\\pnindent360{\\pntxtb\\'B7}}");
    } else if (style.list == ListKind::Number) {
      ok = ok && out->append("{\\pntext\\f0 ") && out->append_uint(number) && out->append(".\\tab}{\\*\\pn\\pnlvlbody\\pnf0\\pnindent360\\pnstart1\\pndec{\\pntxta.}}");
    }
    uint32_t start = 0;
    for (const Run& run : para.runs()) {
      uint32_t color = 1;
      for (uint32_t i = 0; i < colors.count(); ++i)
        if (colors[i] == run.style.color) color = i + 1;
      ok = ok && out->append("\\plain") && put_number(out, "\\f", static_cast<uint32_t>(run.style.family) % 3) && put_number(out, "\\fs", run.style.size) &&
           put_number(out, "\\cf", color);
      if (run.style.bold()) ok = ok && out->append("\\b");
      if (run.style.italic()) ok = ok && out->append("\\i");
      if (run.style.underline()) ok = ok && out->append("\\ul");
      if (run.style.strike()) ok = ok && out->append("\\strike");
      ok = ok && out->push_back(' ') && put_text(out, para.text().substr(start, run.end - start));
      start = run.end;
    }
    ok = ok && out->append("\\par\r\n");
  }
  ok = ok && out->append("}\r\n");
  if (!ok) [[unlikely]] {
    out->clear();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

Status read_plain_text(ConstByteView data, Document* out) {
  Status status = out->reset();
  StringView text(data);
  if (text.starts_with("\xEF\xBB\xBF")) text = text.substr(3);
  uint64_t from = 0;
  while (status == Status::Ok) {
    const uint64_t next = text.find('\n', from);
    const StringView line = next == StringView::npos ? text.substr(from) : text.substr(from, next - from);
    status = out->append_text(line, TextStyle());   // (a CR before the LF is a control character: dropped)
    if (next == StringView::npos || status != Status::Ok) break;
    from = next + 1;
    if (from == text.size()) break;   // (the line end that ends the file starts no paragraph)
    status = out->append_paragraph(TextStyle(), ParagraphStyle());
  }
  if (status != Status::Ok) [[unlikely]] (void)out->reset();
  return status;
}

Status write_plain_text(const Document& document, String* out) {
  if (!document.text(out) || !out->push_back('\n')) [[unlikely]] {
    out->clear();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

}  // namespace wordprocessor
