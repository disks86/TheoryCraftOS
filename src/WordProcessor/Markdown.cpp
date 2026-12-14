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

// The reader follows the parsing strategy of the CommonMark specification (appendix "A parsing strategy", as the reference implementations
// cmark and commonmark.js carry it out): the lines are read into a tree of blocks first (containers that a line continues or not, then the
// starts of new blocks, then lazy continuation), and the text of each leaf block is then read for its inline structure with the delimiter
// stack and process_emphasis. Where the reference builds a tree of inline nodes, this reader keeps a flat list of text pieces and marks where
// each emphasis begins and ends, since the document has no nesting of its own: the styles are summed over the list when it is written out.

#include "WordProcessor/Markdown.hpp"

#include "Dom/Entities.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace {

// --- common ---------------------------------------------------------------------------------------------------------------------------

// Passes requests on and notes whether one was refused (the reader's own lists, and the entity decoder, which does not report it).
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

constexpr uint32_t kNone = 0xFFFFFFFFu;
// The files this reader takes in at most.
constexpr uint64_t kMaxFileBytes = 32ull << 20;
// Containers (block quotes, list items) nested deeper than this are not opened: their markers are read as text. (Each line walks the open
// containers, so an unbounded depth would cost the square of the file.)
constexpr uint32_t kMaxNesting = 128;

constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr bool is_letter(char c) { return static_cast<uint8_t>((c | 0x20) - 'a') < 26; }
constexpr bool is_space_or_tab(char c) { return c == ' ' || c == '\t'; }
// ASCII white space as the specification counts it (space, tab, line feed, line tabulation, form feed, carriage return).
constexpr bool is_ascii_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }
constexpr bool is_ascii_punctuation(uint32_t c) { return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E); }

// Unicode white space (Zs, tab, line feed, form feed, carriage return).
constexpr bool is_unicode_space(uint32_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F ||
         c == 0x205F || c == 0x3000;
}

// Unicode punctuation (the general categories P and S). Outside ASCII the blocks of punctuation and symbols are taken whole: the letters
// in them are few and rare.
bool is_unicode_punctuation(uint32_t c) {
  if (c < 0x80) return is_ascii_punctuation(c);
  struct Range {
    uint32_t first, last;
  };
  constexpr Range ranges[] = {{0xA1, 0xA9}, {0xAB, 0xAC}, {0xAE, 0xB1}, {0xB4, 0xB4}, {0xB6, 0xB8}, {0xBB, 0xBB}, {0xBF, 0xBF}, {0xD7, 0xD7},
                              {0xF7, 0xF7}, {0x2010, 0x2027}, {0x2030, 0x205E}, {0x20A0, 0x20C0}, {0x2190, 0x23FF}, {0x2500, 0x27BF},
                              {0x2900, 0x2BFF}, {0x2E00, 0x2E5D}, {0x3001, 0x3003}, {0x3008, 0x3011}, {0x3014, 0x301F}, {0xFE10, 0xFE19},
                              {0xFE30, 0xFE4F}, {0xFF01, 0xFF0F}, {0xFF1A, 0xFF20}, {0xFF3B, 0xFF40}, {0xFF5B, 0xFF65}, {0x1F300, 0x1FAFF}};
  for (const Range& range : ranges)
    if (c >= range.first && c <= range.last) return true;
  return false;
}

// The code point that ends just before text[at] (U+FFFD for bytes that are not UTF-8).
uint32_t code_point_before(StringView text, uint64_t at) {
  uint64_t start = at;
  for (uint32_t back = 0; back < 4 && start > 0; ++back) {
    --start;
    if ((static_cast<uint8_t>(text[start]) & 0xC0) != 0x80) break;
  }
  uint64_t cursor = start;
  const uint32_t c = next_code_point(text, &cursor);
  return cursor == at ? c : 0xFFFD;
}

uint32_t code_point_at(StringView text, uint64_t at) {
  uint64_t cursor = at;
  return next_code_point(text, &cursor);
}

constexpr uint8_t kMono = 1 << 4;   // (with TextStyle's flags: what a piece of inline text is set in)

// --- inline HTML ----------------------------------------------------------------------------------------------------------------------

struct Tag {
  StringView name;
  bool closing = false;
};

// An open tag ("<name attr="v" ...>", "<br/>") or a closing tag ("</name >") at text[at]: its length, or 0 if there is none.
uint64_t match_tag(StringView text, uint64_t at, Tag* tag) {
  uint64_t i = at;
  if (i >= text.size() || text[i] != '<') return 0;
  ++i;
  const bool closing = i < text.size() && text[i] == '/';
  i += closing;
  const uint64_t name_start = i;
  if (i >= text.size() || !is_letter(text[i])) return 0;
  while (i < text.size() && (is_letter(text[i]) || is_digit(text[i]) || text[i] == '-')) ++i;
  tag->name = text.substr(name_start, i - name_start);
  tag->closing = closing;
  if (closing) {
    while (i < text.size() && is_ascii_space(text[i])) ++i;
    return i < text.size() && text[i] == '>' ? i + 1 - at : 0;
  }
  for (;;) {
    const uint64_t before_space = i;
    while (i < text.size() && is_ascii_space(text[i])) ++i;
    if (i >= text.size()) return 0;
    if (text[i] == '>') return i + 1 - at;
    if (text[i] == '/') return i + 1 < text.size() && text[i + 1] == '>' ? i + 2 - at : 0;
    // An attribute: white space before it, a name, and perhaps "= value".
    if (i == before_space) return 0;
    const char first = text[i];
    if (!(is_letter(first) || first == '_' || first == ':')) return 0;
    while (i < text.size() && (is_letter(text[i]) || is_digit(text[i]) || text[i] == '_' || text[i] == '.' || text[i] == ':' || text[i] == '-')) ++i;
    uint64_t j = i;
    while (j < text.size() && is_ascii_space(text[j])) ++j;
    if (j < text.size() && text[j] == '=') {
      ++j;
      while (j < text.size() && is_ascii_space(text[j])) ++j;
      if (j >= text.size()) return 0;
      const char quote = text[j];
      if (quote == '"' || quote == '\'') {
        const uint64_t end = text.find(quote, j + 1);
        if (end == StringView::npos) return 0;
        j = end + 1;
      } else {
        const uint64_t start = j;
        while (j < text.size()) {
          const char c = text[j];
          if (c == '"' || c == '\'' || c == '=' || c == '<' || c == '>' || c == '`' || static_cast<uint8_t>(c) <= 0x20) break;
          ++j;
        }
        if (j == start) return 0;
      }
      i = j;
    }
  }
}

// A comment ("<!-->", "<!--->", "<!-- ... -->") at text[at]: its length, or 0.
uint64_t match_comment(StringView text, uint64_t at) {
  const StringView rest = text.substr(at);
  if (!rest.starts_with("<!--")) return 0;
  if (rest.starts_with("<!-->")) return 5;
  if (rest.starts_with("<!--->")) return 6;
  const uint64_t end = rest.find("-->", 4);
  return end == StringView::npos ? 0 : end + 3;
}

// A processing instruction, declaration or CDATA section at text[at]: its length, or 0.
uint64_t match_other_html(StringView text, uint64_t at) {
  const StringView rest = text.substr(at);
  StringView close;
  if (rest.starts_with("<?")) close = "?>";
  else if (rest.starts_with("<![CDATA[")) close = "]]>";
  else if (rest.size() > 2 && rest.starts_with("<!") && is_letter(rest[2])) close = ">";
  else return 0;
  const uint64_t end = rest.find(close, 2);
  return end == StringView::npos ? 0 : end + close.size();
}

// The style an inline tag stands for (b, strong, i, em, u, ins, s, strike, del, code, kbd, tt, samp); 0 for others.
uint8_t tag_style(StringView name) {
  struct Entry {
    StringView name;
    uint8_t flag;
  };
  constexpr Entry entries[] = {{"b", TextStyle::kBold},       {"strong", TextStyle::kBold}, {"i", TextStyle::kItalic}, {"em", TextStyle::kItalic},
                               {"u", TextStyle::kUnderline},  {"ins", TextStyle::kUnderline}, {"s", TextStyle::kStrike}, {"strike", TextStyle::kStrike},
                               {"del", TextStyle::kStrike},   {"code", kMono},              {"kbd", kMono},            {"tt", kMono},
                               {"samp", kMono}};
  for (const Entry& entry : entries)
    if (name.equals_ignore_case(entry.name)) return entry.flag;
  return 0;
}

// --- link references ------------------------------------------------------------------------------------------------------------------

// The label normalized as the specification matches labels (white space collapsed, case folded: ASCII and Latin-1 letters are folded
// here, which covers the labels files use), hashed. 0 for a label with nothing but white space.
uint64_t label_key(StringView label) {
  uint64_t hash = 0xCBF29CE484222325ull;
  bool space = false, any = false;
  for (uint64_t at = 0; at < label.size();) {
    uint32_t c = next_code_point(label, &at);
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
      space = any;
      continue;
    }
    if (space) {
      hash = (hash ^ ' ') * 0x100000001B3ull;
      space = false;
    }
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) c += 32;
    any = true;
    for (uint32_t shift = 0; shift < 32; shift += 8) hash = (hash ^ ((c >> shift) & 0xFF)) * 0x100000001B3ull;
  }
  return any ? (hash | 1) : 0;
}

// A link label "[...]" at text[at] (no unescaped brackets inside, at most 999 characters): its length with the brackets, or 0.
uint64_t match_label(StringView text, uint64_t at) {
  if (at >= text.size() || text[at] != '[') return 0;
  uint64_t i = at + 1;
  while (i < text.size() && i - at <= 1000) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size() && is_ascii_punctuation(static_cast<uint8_t>(text[i + 1]))) {
      i += 2;
      continue;
    }
    if (c == '[') return 0;
    if (c == ']') return i - at - 1 <= 999 ? i + 1 - at : 0;
    ++i;
  }
  return 0;
}

// Spaces and tabs, up to one line end, spaces and tabs.
uint64_t skip_spnl(StringView text, uint64_t at) {
  while (at < text.size() && is_space_or_tab(text[at])) ++at;
  if (at < text.size() && text[at] == '\n') ++at;
  while (at < text.size() && is_space_or_tab(text[at])) ++at;
  return at;
}

// A link destination at text[at] ("<...>" or text with balanced brackets and no white space): the place after it, or kNone.
// `empty_ok`: an empty destination is one (before the ')' of an inline link).
uint64_t match_destination(StringView text, uint64_t at, bool empty_ok) {
  if (at < text.size() && text[at] == '<') {
    uint64_t i = at + 1;
    while (i < text.size()) {
      const char c = text[i];
      if (c == '\\' && i + 1 < text.size() && is_ascii_punctuation(static_cast<uint8_t>(text[i + 1]))) {
        i += 2;
        continue;
      }
      if (c == '>') return i + 1;
      if (c == '<' || c == '\n') return kNone;
      ++i;
    }
    return kNone;
  }
  uint64_t i = at;
  uint32_t depth = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size() && is_ascii_punctuation(static_cast<uint8_t>(text[i + 1]))) {
      i += 2;
      continue;
    }
    if (c == '(') {
      if (++depth > 32) return kNone;
    } else if (c == ')') {
      if (depth == 0) break;
      --depth;
    } else if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) {
      break;
    }
    ++i;
  }
  if (depth != 0) return kNone;
  if (i == at && !(empty_ok && i < text.size() && text[i] == ')')) return kNone;
  return i;
}

// A link title ("...", '...' or (...)) at text[at]: the place after it, or kNone.
uint64_t match_title(StringView text, uint64_t at) {
  if (at >= text.size()) return kNone;
  const char open = text[at];
  const char close = open == '(' ? ')' : open;
  if (open != '"' && open != '\'' && open != '(') return kNone;
  for (uint64_t i = at + 1; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size()) {
      ++i;
      continue;
    }
    if (c == close) return i + 1;
    if (open == '(' && c == '(') return kNone;
  }
  return kNone;
}

// --- blocks ---------------------------------------------------------------------------------------------------------------------------

enum class BlockType : uint8_t { Document, BlockQuote, List, Item, Paragraph, Heading, ThematicBreak, CodeBlock, HtmlBlock };

struct ListData {
  uint32_t marker_offset = 0;
  uint32_t padding = 0;
  uint32_t start = 1;
  char bullet = 0;      // '-', '+', '*'; 0 for an ordered list
  char delimiter = 0;   // '.' or ')' of an ordered list
};

struct Block {
  explicit Block(allocators::IAllocator& allocator) : content(allocator) {}
  Block(Block&&) = default;
  Block& operator=(Block&&) = default;

  String content;
  uint32_t parent = kNone, first_child = kNone, last_child = kNone, next = kNone, previous = kNone;
  BlockType type = BlockType::Document;
  bool open = true;
  bool fenced = false;
  char fence_char = 0;
  uint8_t level = 0;          // of a heading
  uint8_t html_type = 0;      // 1..7, the kind of HTML block
  uint32_t fence_length = 0, fence_offset = 0;
  uint32_t depth = 0;         // the containers it is in
  ListData list;
};

constexpr bool accepts_lines(BlockType type) { return type == BlockType::Paragraph || type == BlockType::CodeBlock || type == BlockType::HtmlBlock; }

constexpr bool can_contain(BlockType parent, BlockType child) {
  switch (parent) {
    case BlockType::Document:
    case BlockType::BlockQuote:
    case BlockType::Item:
      return child != BlockType::Item;
    case BlockType::List:
      return child == BlockType::Item;
    default:
      return false;
  }
}

// The tag names of HTML blocks of kind 6.
bool is_block_tag(StringView name) {
  constexpr StringView names[] = {"address", "article", "aside", "base", "basefont", "blockquote", "body", "caption", "center", "col", "colgroup", "dd",
                                  "details", "dialog", "dir", "div", "dl", "dt", "fieldset", "figcaption", "figure", "footer", "form", "frame", "frameset",
                                  "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "hr", "html", "iframe", "legend", "li", "link", "main", "menu",
                                  "menuitem", "nav", "noframes", "ol", "optgroup", "option", "p", "param", "search", "section", "summary", "table",
                                  "tbody", "td", "tfoot", "th", "thead", "title", "tr", "track", "ul"};
  for (const StringView& block : names)
    if (name.equals_ignore_case(block)) return true;
  return false;
}

// Does `text` begin with `word` (ASCII, either case)?
bool starts_with_ignore_case(StringView text, StringView word) { return text.size() >= word.size() && text.first(word.size()).equals_ignore_case(word); }

// The kind (1..7) of HTML block that `rest` (a line from its first non-space) starts; 0 for none. Kind 7 is reported only if `may_be_7`.
uint8_t html_block_start(StringView rest, bool may_be_7) {
  if (!rest.starts_with('<')) return 0;
  constexpr StringView kind1[] = {"<script", "<pre", "<textarea", "<style"};
  for (const StringView& open : kind1) {
    if (!starts_with_ignore_case(rest, open)) continue;
    if (rest.size() == open.size()) return 1;
    const char next = rest[open.size()];
    if (is_ascii_space(next) || next == '>') return 1;
  }
  if (rest.starts_with("<!--")) return 2;
  if (rest.starts_with("<?")) return 3;
  if (rest.size() > 2 && rest.starts_with("<!") && is_letter(rest[2])) return 4;
  if (rest.starts_with("<![CDATA[")) return 5;
  {
    uint64_t at = 1 + (rest.size() > 1 && rest[1] == '/');
    const uint64_t start = at;
    while (at < rest.size() && (is_letter(rest[at]) || is_digit(rest[at]))) ++at;
    if (at > start && is_letter(rest[start]) && is_block_tag(rest.substr(start, at - start))) {
      if (at == rest.size() || is_ascii_space(rest[at]) || rest[at] == '>' || rest.substr(at).starts_with("/>")) return 6;
    }
  }
  if (may_be_7) {
    Tag tag;
    const uint64_t length = match_tag(rest, 0, &tag);
    if (length != 0 && !tag.name.equals_ignore_case("script") && !tag.name.equals_ignore_case("style") && !tag.name.equals_ignore_case("pre") &&
        !tag.name.equals_ignore_case("textarea")) {
      uint64_t at = length;
      while (at < rest.size() && is_space_or_tab(rest[at])) ++at;
      if (at == rest.size()) return 7;
    }
  }
  return 0;
}

// Does the line end an HTML block of kind 1..5?
bool html_block_ends(uint8_t kind, StringView line) {
  auto contains_ignore_case = [&](StringView word) {
    for (uint64_t at = 0; at + word.size() <= line.size(); ++at)
      if (line.substr(at, word.size()).equals_ignore_case(word)) return true;
    return false;
  };
  switch (kind) {
    case 1: return contains_ignore_case("</script>") || contains_ignore_case("</pre>") || contains_ignore_case("</textarea>") || contains_ignore_case("</style>");
    case 2: return line.contains("-->");
    case 3: return line.contains("?>");
    case 4: return line.contains('>');
    case 5: return line.contains("]]>");
    default: return false;
  }
}

class BlockParser {
 public:
  BlockParser(NotingAllocator& scratch, List<Block>* blocks, List<uint64_t>* references) : scratch_(scratch), blocks_(*blocks), references_(*references) {}

  [[nodiscard]] bool run(StringView text);

 private:
  Block& at(uint32_t index) { return blocks_[index]; }
  char peek(uint64_t i) const { return i < line_.size() ? line_[i] : '\0'; }
  void find_next_nonspace();
  void advance_next_nonspace() {
    offset_ = next_nonspace_;
    column_ = next_nonspace_column_;
    partially_consumed_tab_ = false;
  }
  void advance_offset(uint64_t count, bool columns);
  void add_line();
  uint32_t add_child(BlockType type);
  void finalize(uint32_t block);
  void close_unmatched();
  // 0: not continued, 1: continued, 2: the line is done.
  uint32_t continues(uint32_t block);
  // 0: no start, 1: a container started, 2: a leaf started.
  uint32_t try_starts(uint32_t container);
  bool parse_list_marker(uint32_t container, ListData* data);
  void incorporate_line();
  void unlink(uint32_t block);
  void add_reference(uint64_t key);
  // Takes the link reference definitions off the front of a paragraph's text.
  void take_references(uint32_t paragraph);

  NotingAllocator& scratch_;
  List<Block>& blocks_;
  List<uint64_t>& references_;   // the keys of the defined labels, sorted
  StringView line_;
  uint64_t offset_ = 0, column_ = 0, next_nonspace_ = 0, next_nonspace_column_ = 0, indent_ = 0;
  bool indented_ = false, blank_ = false, partially_consumed_tab_ = false, all_closed_ = true;
  uint32_t tip_ = 0, old_tip_ = 0, last_matched_ = 0;
  bool ok_ = true;
};

void BlockParser::find_next_nonspace() {
  uint64_t i = offset_, columns = column_;
  char c = '\0';
  while (i < line_.size()) {
    c = line_[i];
    if (c == ' ') {
      ++i;
      ++columns;
    } else if (c == '\t') {
      ++i;
      columns += 4 - (columns % 4);
    } else {
      break;
    }
  }
  blank_ = i >= line_.size();
  next_nonspace_ = i;
  next_nonspace_column_ = columns;
  indent_ = next_nonspace_column_ - column_;
  indented_ = indent_ >= 4;
}

void BlockParser::advance_offset(uint64_t count, bool columns) {
  while (count > 0 && offset_ < line_.size()) {
    if (line_[offset_] == '\t') {
      const uint64_t to_tab = 4 - (column_ % 4);
      if (columns) {
        partially_consumed_tab_ = to_tab > count;
        const uint64_t advance = to_tab > count ? count : to_tab;
        column_ += advance;
        offset_ += partially_consumed_tab_ ? 0 : 1;
        count -= advance;
      } else {
        partially_consumed_tab_ = false;
        column_ += to_tab;
        offset_ += 1;
        count -= 1;
      }
    } else {
      partially_consumed_tab_ = false;
      offset_ += 1;
      column_ += 1;
      count -= 1;
    }
  }
}

void BlockParser::add_line() {
  Block& tip = at(tip_);
  if (partially_consumed_tab_) {
    offset_ += 1;   // (skip over the tab)
    const uint64_t to_tab = 4 - (column_ % 4);
    for (uint64_t i = 0; i < to_tab; ++i) ok_ = ok_ && tip.content.push_back(' ');
  }
  ok_ = ok_ && tip.content.append(line_.substr(offset_ < line_.size() ? offset_ : line_.size())) && tip.content.push_back('\n');
}

uint32_t BlockParser::add_child(BlockType type) {
  // (after a failure the tree may lack the block the child needs, e.g. the list for an item: nothing more is added)
  if (!ok_) [[unlikely]] return tip_;
  while (!can_contain(at(tip_).type, type)) {
    if (tip_ == 0) [[unlikely]] {
      ok_ = false;
      return tip_;
    }
    finalize(tip_);
  }
  Block child(scratch_);
  child.type = type;
  child.parent = tip_;
  child.depth = at(tip_).depth + 1;
  const uint32_t index = static_cast<uint32_t>(blocks_.count());
  if (!blocks_.push_back(static_cast<Block&&>(child))) [[unlikely]] {
    ok_ = false;
    return tip_;
  }
  Block& parent = at(tip_);
  if (parent.last_child != kNone) {
    at(parent.last_child).next = index;
    at(index).previous = parent.last_child;
  } else {
    parent.first_child = index;
  }
  at(tip_).last_child = index;
  tip_ = index;
  return index;
}

void BlockParser::unlink(uint32_t index) {
  Block& block = at(index);
  if (block.parent == kNone) return;
  Block& parent = at(block.parent);
  if (block.previous != kNone) at(block.previous).next = block.next;
  else parent.first_child = block.next;
  if (block.next != kNone) at(block.next).previous = block.previous;
  else at(block.parent).last_child = block.previous;
  at(index).parent = kNone;
  at(index).next = at(index).previous = kNone;
}

void BlockParser::add_reference(uint64_t key) {
  // (the first definition of a label is the one that counts; only whether there is one matters here)
  uint64_t low = 0, high = references_.count();
  while (low < high) {
    const uint64_t middle = (low + high) / 2;
    if (references_[middle] < key) low = middle + 1;
    else high = middle;
  }
  if (low < references_.count() && references_[low] == key) return;
  ok_ = ok_ && references_.insert(low, key);
}

void BlockParser::take_references(uint32_t index) {
  StringView text = at(index).content.view();
  uint64_t taken = 0;
  while (taken < text.size() && text[taken] == '[') {
    // [label]: destination "title"
    const uint64_t label = match_label(text, taken);
    if (label == 0 || taken + label >= text.size() || text[taken + label] != ':') break;
    const uint64_t key = label_key(text.substr(taken + 1, label - 2));
    if (key == 0) break;
    uint64_t i = skip_spnl(text, taken + label + 1);
    const uint64_t destination_end = match_destination(text, i, false);
    if (destination_end == kNone) break;
    i = destination_end;
    const uint64_t before_title = i;
    i = skip_spnl(text, i);
    uint64_t end = kNone;
    if (i != before_title) {
      const uint64_t title_end = match_title(text, i);
      if (title_end != kNone) {
        uint64_t j = title_end;
        while (j < text.size() && is_space_or_tab(text[j])) ++j;
        if (j >= text.size() || text[j] == '\n') end = j < text.size() ? j + 1 : j;
      }
    }
    if (end == kNone) {
      // No title (or one with more after it on its line): the definition ends with the destination's line.
      uint64_t j = before_title;
      while (j < text.size() && is_space_or_tab(text[j])) ++j;
      if (j < text.size() && text[j] != '\n') break;
      end = j < text.size() ? j + 1 : j;
    }
    add_reference(key);
    taken = end;
  }
  if (taken == 0) return;
  Block& block = at(index);
  ok_ = ok_ && block.content.erase(0, taken);
}

void BlockParser::finalize(uint32_t index) {
  Block& block = at(index);
  const uint32_t parent = block.parent;
  block.open = false;
  if (block.type == BlockType::Paragraph) {
    take_references(index);
    bool blank = true;
    for (char c : at(index).content.view()) blank &= is_ascii_space(c);
    if (blank) unlink(index);
  } else if (block.type == BlockType::CodeBlock) {
    String& content = at(index).content;
    if (at(index).fenced) {
      // The first line is the info string.
      const uint64_t end = content.view().find('\n');
      ok_ = ok_ && content.erase(0, end == StringView::npos ? content.size() : end + 1);
    } else {
      // Blank lines at the end are not part of the code.
      uint64_t keep = content.size();
      for (;;) {
        uint64_t line_start = keep;
        if (line_start == 0) break;
        // keep ends with '\n': find the line before it
        uint64_t i = keep - 1;
        while (i > 0 && content[i - 1] != '\n') --i;
        line_start = i;
        bool blank = true;
        for (uint64_t k = line_start; k + 1 < keep; ++k) blank &= content[k] == ' ' || content[k] == '\t';
        if (!blank) break;
        keep = line_start;
      }
      content.truncate(keep);
    }
  }
  tip_ = parent == kNone ? 0 : parent;
}

void BlockParser::close_unmatched() {
  if (all_closed_) return;
  while (old_tip_ != last_matched_ && old_tip_ != kNone) {
    const uint32_t parent = at(old_tip_).parent;
    finalize(old_tip_);
    old_tip_ = parent;
  }
  all_closed_ = true;
}

uint32_t BlockParser::continues(uint32_t index) {
  Block& block = at(index);
  switch (block.type) {
    case BlockType::Document:
    case BlockType::List:
      return 1;
    case BlockType::BlockQuote:
      if (!indented_ && peek(next_nonspace_) == '>') {
        advance_next_nonspace();
        advance_offset(1, false);
        if (is_space_or_tab(peek(offset_))) advance_offset(1, true);
        return 1;
      }
      return 0;
    case BlockType::Item:
      if (blank_) {
        if (block.first_child == kNone) return 0;   // (an item can begin with one blank line at most)
        advance_next_nonspace();
        return 1;
      }
      if (indent_ >= block.list.marker_offset + block.list.padding) {
        advance_offset(block.list.marker_offset + block.list.padding, true);
        return 1;
      }
      return 0;
    case BlockType::Heading:
    case BlockType::ThematicBreak:
      return 0;
    case BlockType::CodeBlock:
      if (block.fenced) {
        if (indent_ <= 3 && peek(next_nonspace_) == block.fence_char) {
          uint64_t i = next_nonspace_;
          while (i < line_.size() && line_[i] == block.fence_char) ++i;
          const uint64_t run = i - next_nonspace_;
          while (i < line_.size() && is_space_or_tab(line_[i])) ++i;
          if (run >= block.fence_length && i >= line_.size()) {
            finalize(index);
            return 2;
          }
        }
        // (the fence's own indent is taken off each line)
        for (uint32_t i = block.fence_offset; i > 0 && is_space_or_tab(peek(offset_)); --i) advance_offset(1, true);
        return 1;
      }
      if (indent_ >= 4) {
        advance_offset(4, true);
        return 1;
      }
      if (blank_) {
        advance_next_nonspace();
        return 1;
      }
      return 0;
    case BlockType::HtmlBlock:
      return blank_ && (block.html_type == 6 || block.html_type == 7) ? 0 : 1;
    case BlockType::Paragraph:
      return blank_ ? 0 : 1;
  }
  return 0;
}

bool BlockParser::parse_list_marker(uint32_t container, ListData* data) {
  if (indent_ >= 4) return false;
  const StringView rest = line_.substr(next_nonspace_);
  if (rest.empty()) return false;
  uint64_t length;
  *data = ListData();
  data->marker_offset = static_cast<uint32_t>(indent_);
  const char first = rest[0];
  const bool paragraph = at(container).type == BlockType::Paragraph;
  if (first == '-' || first == '+' || first == '*') {
    data->bullet = first;
    length = 1;
  } else {
    uint64_t digits = 0;
    uint32_t start = 0;
    while (digits < rest.size() && digits < 9 && is_digit(rest[digits])) start = start * 10 + static_cast<uint32_t>(rest[digits++] - '0');
    if (digits == 0 || digits >= rest.size() || (rest[digits] != '.' && rest[digits] != ')')) return false;
    if (paragraph && start != 1) return false;   // (only a list that starts at 1 interrupts a paragraph)
    data->start = start;
    data->delimiter = rest[digits];
    length = digits + 1;
  }
  const char after = peek(next_nonspace_ + length);
  if (!(after == '\0' || after == ' ' || after == '\t')) return false;
  if (paragraph) {
    // (an empty item does not interrupt a paragraph)
    bool blank = true;
    for (uint64_t i = next_nonspace_ + length; i < line_.size(); ++i) blank &= is_space_or_tab(line_[i]);
    if (blank) return false;
  }
  advance_next_nonspace();
  advance_offset(length, true);
  const uint64_t spaces_start_column = column_, spaces_start_offset = offset_;
  do {
    advance_offset(1, true);
  } while (column_ - spaces_start_column < 5 && is_space_or_tab(peek(offset_)));
  const bool blank_item = offset_ >= line_.size();
  const uint64_t spaces_after = column_ - spaces_start_column;
  if (spaces_after >= 5 || spaces_after < 1 || blank_item) {
    data->padding = static_cast<uint32_t>(length + 1);
    column_ = spaces_start_column;
    offset_ = spaces_start_offset;
    partially_consumed_tab_ = false;
    if (is_space_or_tab(peek(offset_))) advance_offset(1, true);
  } else {
    data->padding = static_cast<uint32_t>(length + spaces_after);
  }
  return true;
}

uint32_t BlockParser::try_starts(uint32_t container) {
  const StringView rest = line_.substr(next_nonspace_);
  const char first = rest.empty() ? '\0' : rest[0];
  const bool deep = at(container).depth >= kMaxNesting;
  // Block quote.
  if (!indented_ && first == '>' && !deep) {
    advance_next_nonspace();
    advance_offset(1, false);
    if (is_space_or_tab(peek(offset_))) advance_offset(1, true);
    close_unmatched();
    add_child(BlockType::BlockQuote);
    return 1;
  }
  // ATX heading.
  if (!indented_ && first == '#') {
    uint64_t hashes = 0;
    while (hashes < rest.size() && rest[hashes] == '#') ++hashes;
    if (hashes <= 6 && (hashes == rest.size() || is_space_or_tab(rest[hashes]))) {
      advance_next_nonspace();
      close_unmatched();
      const uint32_t heading = add_child(BlockType::Heading);
      at(heading).level = static_cast<uint8_t>(hashes);
      // The text without the closing sequence ("# foo ##").
      StringView text = rest.substr(hashes).trimmed();
      uint64_t end = text.size();
      while (end > 0 && text[end - 1] == '#') --end;
      if (end == 0) text = StringView();
      else if (end < text.size() && is_space_or_tab(text[end - 1])) text = text.first(end).trimmed();
      ok_ = ok_ && at(heading).content.assign(text);
      advance_offset(line_.size() - offset_, false);
      return 2;
    }
  }
  // Fenced code.
  if (!indented_ && (first == '`' || first == '~')) {
    uint64_t run = 0;
    while (run < rest.size() && rest[run] == first) ++run;
    if (run >= 3 && !(first == '`' && rest.substr(run).contains('`'))) {
      close_unmatched();
      const uint32_t code = add_child(BlockType::CodeBlock);
      at(code).fenced = true;
      at(code).fence_char = first;
      at(code).fence_length = static_cast<uint32_t>(run);
      at(code).fence_offset = static_cast<uint32_t>(indent_);
      advance_next_nonspace();
      advance_offset(run, false);
      return 2;
    }
  }
  // HTML block.
  if (!indented_ && first == '<') {
    const bool lazy_paragraph = !all_closed_ && !blank_ && at(tip_).type == BlockType::Paragraph;
    const uint8_t kind = html_block_start(rest, at(container).type != BlockType::Paragraph && !lazy_paragraph);
    if (kind != 0) {
      close_unmatched();
      const uint32_t html = add_child(BlockType::HtmlBlock);
      at(html).html_type = kind;
      return 2;
    }
  }
  // Setext heading underline.
  if (!indented_ && at(container).type == BlockType::Paragraph && (first == '=' || first == '-')) {
    uint64_t run = 0;
    while (run < rest.size() && rest[run] == first) ++run;
    uint64_t i = run;
    while (i < rest.size() && is_space_or_tab(rest[i])) ++i;
    if (i == rest.size()) {
      close_unmatched();
      take_references(container);
      bool blank = true;
      for (char c : at(container).content.view()) blank &= is_ascii_space(c);
      if (!blank) {
        // The paragraph becomes the heading.
        at(container).type = BlockType::Heading;
        at(container).level = first == '=' ? 1 : 2;
        advance_offset(line_.size() - offset_, false);
        return 2;
      }
    }
  }
  // Thematic break.
  if (!indented_ && (first == '*' || first == '-' || first == '_')) {
    uint32_t count = 0;
    bool only = true;
    for (char c : rest) {
      if (c == first) ++count;
      else if (!is_space_or_tab(c)) only = false;
    }
    if (only && count >= 3) {
      close_unmatched();
      add_child(BlockType::ThematicBreak);
      advance_offset(line_.size() - offset_, false);
      return 2;
    }
  }
  // List item.
  if ((!indented_ || at(container).type == BlockType::List) && !deep) {
    ListData data;
    if (parse_list_marker(container, &data)) {
      close_unmatched();
      const Block& tip = at(tip_);
      const bool same = tip.type == BlockType::List && tip.list.bullet == data.bullet && tip.list.delimiter == data.delimiter;
      if (!same) {
        const uint32_t list = add_child(BlockType::List);
        at(list).list = data;
      }
      const uint32_t item = add_child(BlockType::Item);
      at(item).list = data;
      return 1;
    }
  }
  // Indented code.
  if (indented_ && at(tip_).type != BlockType::Paragraph && !blank_) {
    advance_offset(4, true);
    close_unmatched();
    add_child(BlockType::CodeBlock);
    return 2;
  }
  return 0;
}

void BlockParser::incorporate_line() {
  uint32_t container = 0;
  old_tip_ = tip_;
  offset_ = column_ = 0;
  blank_ = false;
  partially_consumed_tab_ = false;
  // 1. The open blocks the line continues.
  bool all_matched = true;
  for (;;) {
    const uint32_t last = at(container).last_child;
    if (last == kNone || !at(last).open) break;
    container = last;
    find_next_nonspace();
    const uint32_t result = continues(container);
    if (result == 2) return;   // (a closing fence: the line is done)
    if (result == 0) {
      container = at(container).parent;
      all_matched = false;
      break;
    }
  }
  (void)all_matched;
  all_closed_ = container == old_tip_;
  last_matched_ = container;
  bool matched_leaf = at(container).type != BlockType::Paragraph && accepts_lines(at(container).type);
  // 2. New blocks the line starts.
  while (!matched_leaf && ok_) {
    find_next_nonspace();
    // (only these characters start a block: a line of anything else is passed over quickly)
    const char c = peek(next_nonspace_);
    const bool maybe_special = c == '#' || c == '`' || c == '~' || c == '*' || c == '+' || c == '_' || c == '=' || c == '<' || c == '>' || c == '-' || is_digit(c);
    if (!indented_ && !maybe_special) {
      advance_next_nonspace();
      break;
    }
    const uint32_t result = try_starts(container);
    if (result == 0) {
      advance_next_nonspace();
      break;
    }
    container = tip_;
    if (result == 2) matched_leaf = true;
  }
  // 3. What is left of the line.
  if (!all_closed_ && !blank_ && at(tip_).type == BlockType::Paragraph) {
    add_line();   // (lazy continuation of a paragraph)
    return;
  }
  close_unmatched();
  const BlockType type = at(container).type;
  if (accepts_lines(type)) {
    add_line();
    const Block& block = at(container);
    if (type == BlockType::HtmlBlock && block.html_type >= 1 && block.html_type <= 5 && html_block_ends(block.html_type, line_.substr(offset_ < line_.size() ? offset_ : line_.size())))
      finalize(container);
  } else if (offset_ < line_.size() && !blank_) {
    add_child(BlockType::Paragraph);
    advance_next_nonspace();
    add_line();
  }
}

bool BlockParser::run(StringView text) {
  Block document(scratch_);
  if (!blocks_.push_back(static_cast<Block&&>(document))) [[unlikely]] return false;
  tip_ = 0;
  uint64_t at_byte = 0;
  while (at_byte < text.size() && ok_) {
    uint64_t end = at_byte;
    while (end < text.size() && text[end] != '\n' && text[end] != '\r') ++end;
    line_ = text.substr(at_byte, end - at_byte);
    incorporate_line();
    if (end < text.size() && text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n') ++end;
    at_byte = end + 1;
  }
  while (ok_ && at(tip_).open && tip_ != 0) finalize(tip_);
  if (ok_) finalize(0);
  return ok_;
}

// --- inlines --------------------------------------------------------------------------------------------------------------------------

enum class InlineKind : uint8_t { Text, SoftBreak, HardBreak };

struct Inline {
  uint32_t start = 0, end = 0;   // in the parser's text
  uint32_t next = kNone;
  InlineKind kind = InlineKind::Text;
  uint8_t flags = 0;             // from inline HTML tags and code spans
  // Emphasis that begins after this piece and ends before it: italic, bold, strikethrough.
  uint16_t opens[3] = {0, 0, 0};
  uint16_t closes[3] = {0, 0, 0};
  bool removed = false;
  bool code = false;             // a code span: its spaces are its own
};

struct Delimiter {
  uint32_t node = 0;
  uint32_t previous = kNone, next = kNone;
  uint32_t count = 0, original = 0;
  char character = 0;
  bool can_open = false, can_close = false;
};

struct Bracket {
  uint32_t node = 0;
  uint32_t previous = kNone;
  uint32_t previous_delimiter = kNone;
  uint64_t index = 0;   // in the subject, after the bracket
  bool image = false, active = true, bracket_after = false;
};

// What the walk over the blocks writes paragraphs with.
class Builder {
 public:
  Builder(NotingAllocator& scratch, Document& out) : out_(out), pending_(scratch) {}

  Status status() const { return status_; }
  bool ok() const { return status_ == Status::Ok; }
  void fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
  }
  // Starts a paragraph in that style (the page break that a thematic break left is taken).
  void begin(const ParagraphStyle& style, const TextStyle& empty_style) {
    end();
    ParagraphStyle own = style;
    own.page_break_before = page_break_;
    page_break_ = false;
    if (any_) {
      if (ok()) model(out_.append_paragraph(empty_style, own));
    } else {
      out_.set_last_paragraph_style(own);
      out_.set_last_empty_style(empty_style);
    }
    any_ = true;
  }
  void put(StringView text, const TextStyle& style) {
    if (!pending_.empty() && !(style == pending_style_)) flush();
    pending_style_ = style;
    if (!pending_.append(text)) [[unlikely]] fail(Status::OutOfMemory);
  }
  void end() { flush(); }
  void page_break() { page_break_ = true; }

 private:
  void model(Status status) {
    if (status != Status::Ok) [[unlikely]] fail(status);
  }
  void flush() {
    if (pending_.empty() || !ok()) return;
    model(out_.append_text(pending_.view(), pending_style_));
    pending_.clear();
  }

  Document& out_;
  String pending_;
  TextStyle pending_style_;
  Status status_ = Status::Ok;
  bool any_ = false, page_break_ = false;
};

class InlineParser {
 public:
  InlineParser(NotingAllocator& scratch, const List<uint64_t>& references)
      : scratch_(scratch), references_(references), nodes_(scratch), delimiters_(scratch), brackets_(scratch), text_(scratch) {}

  // Reads `subject` and writes it to the builder's paragraph in `base`. With `html_block` the text is the content of an HTML block: only
  // its tags and character references are read (Markdown is not, inside HTML), and its line ends are kept as line breaks.
  void run(StringView subject, const TextStyle& base, bool html_block, Builder& builder);

 private:
  bool ok() const { return ok_; }
  char peek() const { return pos_ < subject_.size() ? subject_[pos_] : '\0'; }
  uint32_t add_node(StringView text, InlineKind kind = InlineKind::Text, uint8_t extra = 0);
  uint8_t html_flags() const {
    return static_cast<uint8_t>((depth_[0] ? TextStyle::kBold : 0) | (depth_[1] ? TextStyle::kItalic : 0) | (depth_[2] ? TextStyle::kUnderline : 0) |
                                (depth_[3] ? TextStyle::kStrike : 0) | (depth_[4] ? kMono : 0));
  }
  void parse_newline();
  void parse_backslash();
  void parse_backticks();
  bool handle_delimiter(char c);
  void parse_open_bracket(bool image);
  void parse_close_bracket();
  bool parse_angle();
  bool parse_entity();
  void parse_string();
  void process_emphasis(uint32_t stack_bottom);
  void remove_delimiter(uint32_t index);
  bool is_reference(StringView label) const;

  NotingAllocator& scratch_;
  const List<uint64_t>& references_;
  List<Inline> nodes_;
  List<Delimiter> delimiters_;
  List<Bracket> brackets_;
  String text_;
  StringView subject_;
  uint64_t pos_ = 0;
  uint32_t head_ = kNone, tail_ = kNone;
  uint32_t delimiter_top_ = kNone, bracket_top_ = kNone;
  uint16_t depth_[5] = {0, 0, 0, 0, 0};   // inline HTML open: b, i, u, s, code
  // A closing backtick run of length n (1..32) is known not to come after this place in the subject.
  uint64_t no_ticks_after_[33];
  bool ok_ = true;
};

uint32_t InlineParser::add_node(StringView text, InlineKind kind, uint8_t extra) {
  Inline node;
  node.start = static_cast<uint32_t>(text_.size());
  ok_ = ok_ && text_.append(text);
  node.end = static_cast<uint32_t>(text_.size());
  node.kind = kind;
  node.flags = static_cast<uint8_t>(html_flags() | extra);
  const uint32_t index = static_cast<uint32_t>(nodes_.count());
  if (!nodes_.push_back(node)) [[unlikely]] {
    ok_ = false;
    return kNone;
  }
  if (tail_ != kNone) nodes_[tail_].next = index;
  else head_ = index;
  tail_ = index;
  return index;
}

void InlineParser::parse_newline() {
  ++pos_;
  InlineKind kind = InlineKind::SoftBreak;
  if (tail_ != kNone && nodes_[tail_].kind == InlineKind::Text && !nodes_[tail_].removed && !nodes_[tail_].code) {
    Inline& last = nodes_[tail_];
    uint32_t spaces = 0;
    while (last.end - spaces > last.start && text_[last.end - spaces - 1] == ' ') ++spaces;
    if (spaces >= 2) kind = InlineKind::HardBreak;
    last.end -= spaces;
  }
  (void)add_node(StringView(), kind);
  while (peek() == ' ') ++pos_;   // (the next line's leading spaces)
}

void InlineParser::parse_backslash() {
  ++pos_;
  const char c = peek();
  if (c == '\n') {
    ++pos_;
    (void)add_node(StringView(), InlineKind::HardBreak);
  } else if (c != '\0' && is_ascii_punctuation(static_cast<uint8_t>(c))) {
    (void)add_node(subject_.substr(pos_, 1));
    ++pos_;
  } else {
    (void)add_node("\\");
  }
}

void InlineParser::parse_backticks() {
  const uint64_t start = pos_;
  while (peek() == '`') ++pos_;
  const uint64_t ticks = pos_ - start;
  const uint64_t after_open = pos_;
  if (ticks > 32 || no_ticks_after_[ticks] > after_open) {
    // Find a run of exactly as many backticks.
    uint64_t i = after_open;
    while (i < subject_.size()) {
      if (subject_[i] != '`') {
        ++i;
        continue;
      }
      const uint64_t run_start = i;
      while (i < subject_.size() && subject_[i] == '`') ++i;
      if (i - run_start != ticks) continue;
      // The code: line ends are spaces, and one space is taken off each end if both have one (and there is more than spaces).
      StringView content = subject_.substr(after_open, run_start - after_open);
      bool all_spaces = true;
      for (char c : content) all_spaces &= c == ' ' || c == '\n';
      if (!all_spaces && content.size() >= 2 && (content[0] == ' ' || content[0] == '\n') && (content.back() == ' ' || content.back() == '\n'))
        content = content.substr(1, content.size() - 2);
      const uint32_t node = add_node(StringView(), InlineKind::Text, kMono);
      if (node == kNone) return;
      Inline& code = nodes_[node];
      code.code = true;
      for (char c : content) ok_ = ok_ && text_.push_back(c == '\n' ? ' ' : c);
      code.end = static_cast<uint32_t>(text_.size());
      pos_ = i;
      return;
    }
    if (ticks <= 32) no_ticks_after_[ticks] = after_open;
  }
  (void)add_node(subject_.substr(start, ticks));
}

bool InlineParser::handle_delimiter(char c) {
  const uint64_t start = pos_;
  uint64_t end = pos_;
  while (end < subject_.size() && subject_[end] == c) ++end;
  const uint64_t count = end - start;
  if (c == '~' && count > 2) {
    // (three or more tildes are no strikethrough)
    (void)add_node(subject_.substr(start, count));
    pos_ = end;
    return true;
  }
  const uint32_t before = start == 0 ? '\n' : code_point_before(subject_, start);
  const uint32_t after = end >= subject_.size() ? '\n' : code_point_at(subject_, end);
  const bool after_space = is_unicode_space(after), after_punct = is_unicode_punctuation(after);
  const bool before_space = is_unicode_space(before), before_punct = is_unicode_punctuation(before);
  const bool left = !after_space && (!after_punct || before_space || before_punct);
  const bool right = !before_space && (!before_punct || after_space || after_punct);
  Delimiter delimiter;
  delimiter.character = c;
  delimiter.count = delimiter.original = static_cast<uint32_t>(count > 0xFFFFFF ? 0xFFFFFF : count);
  if (c == '_') {
    delimiter.can_open = left && (!right || before_punct);
    delimiter.can_close = right && (!left || after_punct);
  } else {
    delimiter.can_open = left;
    delimiter.can_close = right;
  }
  delimiter.node = add_node(subject_.substr(start, count));
  pos_ = end;
  if (delimiter.node == kNone) return true;
  delimiter.previous = delimiter_top_;
  const uint32_t index = static_cast<uint32_t>(delimiters_.count());
  if (!delimiters_.push_back(delimiter)) [[unlikely]] {
    ok_ = false;
    return true;
  }
  if (delimiter_top_ != kNone) delimiters_[delimiter_top_].next = index;
  delimiter_top_ = index;
  return true;
}

void InlineParser::remove_delimiter(uint32_t index) {
  Delimiter& delimiter = delimiters_[index];
  if (delimiter.previous != kNone) delimiters_[delimiter.previous].next = delimiter.next;
  if (delimiter.next == kNone) delimiter_top_ = delimiter.previous;
  else delimiters_[delimiter.next].previous = delimiter.previous;
}

void InlineParser::process_emphasis(uint32_t stack_bottom) {
  // openers_bottom: for '*' and '_' by whether the closer can open and its length mod 3; for '~' by its length.
  uint32_t bottom[14];
  for (uint32_t& entry : bottom) entry = stack_bottom;
  // The first delimiter above the bottom.
  uint32_t closer = delimiter_top_ == stack_bottom ? kNone : delimiter_top_;
  while (closer != kNone && delimiters_[closer].previous != stack_bottom) closer = delimiters_[closer].previous;
  while (closer != kNone && ok_) {
    Delimiter& c = delimiters_[closer];
    if (!c.can_close) {
      closer = c.next;
      continue;
    }
    const char character = c.character;
    const uint32_t slot = character == '~' ? (c.original == 1 ? 0u : 1u)
                                           : (character == '_' ? 2u : 8u) + (c.can_open ? 3u : 0u) + c.original % 3;
    uint32_t opener = c.previous;
    bool found = false;
    while (opener != kNone && opener != stack_bottom && opener != bottom[slot]) {
      const Delimiter& o = delimiters_[opener];
      if (character == '~') {
        if (o.character == '~' && o.can_open && o.count == c.count) {
          found = true;
          break;
        }
      } else {
        const bool odd = (c.can_open || o.can_close) && c.original % 3 != 0 && (o.original + c.original) % 3 == 0;
        if (o.character == character && o.can_open && !odd) {
          found = true;
          break;
        }
      }
      opener = o.previous;
    }
    const uint32_t old_closer = closer;
    if (!found) {
      closer = c.next;
      bottom[slot] = delimiters_[old_closer].previous;
      if (!delimiters_[old_closer].can_open) remove_delimiter(old_closer);
      continue;
    }
    Delimiter& o = delimiters_[opener];
    Delimiter& cl = delimiters_[closer];
    uint32_t use;
    uint32_t which;   // 0 italic, 1 bold, 2 strikethrough
    if (character == '~') {
      use = cl.count;
      which = 2;
    } else {
      use = cl.count >= 2 && o.count >= 2 ? 2 : 1;
      which = use == 2 ? 1 : 0;
    }
    o.count -= use;
    cl.count -= use;
    nodes_[o.node].end -= use;
    nodes_[cl.node].end -= use;
    nodes_[o.node].opens[which] = static_cast<uint16_t>(nodes_[o.node].opens[which] + 1);
    nodes_[cl.node].closes[which] = static_cast<uint16_t>(nodes_[cl.node].closes[which] + 1);
    // The delimiters between the two are done with.
    if (o.next != closer) {
      o.next = closer;
      cl.previous = opener;
    }
    if (o.count == 0) {
      nodes_[o.node].removed = true;
      remove_delimiter(opener);
    }
    if (delimiters_[closer].count == 0) {
      nodes_[delimiters_[closer].node].removed = true;
      const uint32_t next = delimiters_[closer].next;
      remove_delimiter(closer);
      closer = next;
    }
  }
  while (delimiter_top_ != kNone && delimiter_top_ != stack_bottom) remove_delimiter(delimiter_top_);
}

void InlineParser::parse_open_bracket(bool image) {
  const uint64_t start = pos_;
  pos_ += image ? 2 : 1;
  Bracket bracket;
  bracket.node = add_node(subject_.substr(start, pos_ - start));
  if (bracket.node == kNone) return;
  bracket.previous = bracket_top_;
  bracket.previous_delimiter = delimiter_top_;
  bracket.index = pos_;
  bracket.image = image;
  if (bracket_top_ != kNone) brackets_[bracket_top_].bracket_after = true;
  const uint32_t index = static_cast<uint32_t>(brackets_.count());
  if (!brackets_.push_back(bracket)) [[unlikely]] {
    ok_ = false;
    return;
  }
  bracket_top_ = index;
}

bool InlineParser::is_reference(StringView label) const {
  const uint64_t key = label_key(label);
  if (key == 0) return false;
  uint64_t low = 0, high = references_.count();
  while (low < high) {
    const uint64_t middle = (low + high) / 2;
    if (references_[middle] < key) low = middle + 1;
    else high = middle;
  }
  return low < references_.count() && references_[low] == key;
}

void InlineParser::parse_close_bracket() {
  const uint64_t start = pos_;
  ++pos_;
  if (bracket_top_ == kNone) {
    (void)add_node("]");
    return;
  }
  const uint32_t opener_index = bracket_top_;
  if (!brackets_[opener_index].active) {
    (void)add_node("]");
    bracket_top_ = brackets_[opener_index].previous;
    return;
  }
  const bool image = brackets_[opener_index].image;
  const uint64_t save = pos_;
  bool matched = false;
  // An inline link: (destination "title").
  if (peek() == '(') {
    uint64_t i = skip_spnl(subject_, pos_ + 1);
    const uint64_t destination_end = match_destination(subject_, i, true);
    if (destination_end != kNone) {
      i = destination_end;
      const uint64_t before_title = i;
      i = skip_spnl(subject_, i);
      if (i != before_title) {
        const uint64_t title_end = match_title(subject_, i);
        if (title_end != kNone) i = skip_spnl(subject_, title_end);
      }
      if (i < subject_.size() && subject_[i] == ')') {
        pos_ = i + 1;
        matched = true;
      }
    }
  }
  if (!matched) {
    // A reference: [label], [] (the text is the label) or nothing more (the same).
    const Bracket& opener = brackets_[opener_index];
    const uint64_t label = match_label(subject_, pos_);
    StringView reference;
    if (label > 2) reference = subject_.substr(pos_ + 1, label - 2);
    else if (!opener.bracket_after) reference = subject_.substr(opener.index, start - opener.index);
    pos_ = label == 0 ? save : save + label;
    matched = !reference.empty() && reference.size() <= 999 && is_reference(reference);
  }
  if (!matched) {
    bracket_top_ = brackets_[opener_index].previous;
    pos_ = start + 1;
    (void)add_node("]");
    return;
  }
  // The link's (or image's) text stays where it is; the brackets and the destination go.
  process_emphasis(brackets_[opener_index].previous_delimiter);
  nodes_[brackets_[opener_index].node].removed = true;
  bracket_top_ = brackets_[opener_index].previous;
  if (!image) {
    // (links do not contain links)
    for (uint32_t b = bracket_top_; b != kNone; b = brackets_[b].previous)
      if (!brackets_[b].image) brackets_[b].active = false;
  }
}

bool InlineParser::parse_angle() {
  const StringView rest = subject_.substr(pos_);
  // A URI autolink: <scheme:...>.
  {
    uint64_t i = 1;
    if (i < rest.size() && is_letter(rest[i])) {
      ++i;
      while (i < rest.size() && i <= 33 && (is_letter(rest[i]) || is_digit(rest[i]) || rest[i] == '+' || rest[i] == '.' || rest[i] == '-')) ++i;
      if (i >= 3 && i <= 33 && i < rest.size() && rest[i] == ':') {
        uint64_t j = i + 1;
        while (j < rest.size() && rest[j] != '>' && rest[j] != '<' && static_cast<uint8_t>(rest[j]) > 0x20) ++j;
        if (j < rest.size() && rest[j] == '>') {
          (void)add_node(rest.substr(1, j - 1));
          pos_ += j + 1;
          return true;
        }
      }
    }
  }
  // An email autolink: <local@domain>.
  {
    uint64_t i = 1;
    auto local = [](char c) {
      return is_letter(c) || is_digit(c) || c == '.' || c == '!' || c == '#' || c == '$' || c == '%' || c == '&' || c == '\'' || c == '*' || c == '+' ||
             c == '/' || c == '=' || c == '?' || c == '^' || c == '_' || c == '`' || c == '{' || c == '|' || c == '}' || c == '~' || c == '-';
    };
    while (i < rest.size() && local(rest[i])) ++i;
    if (i > 1 && i < rest.size() && rest[i] == '@') {
      uint64_t j = i + 1;
      bool valid = true;
      for (;;) {
        const uint64_t label_start = j;
        while (j < rest.size() && (is_letter(rest[j]) || is_digit(rest[j]) || rest[j] == '-')) ++j;
        const uint64_t length = j - label_start;
        if (length == 0 || length > 63 || rest[label_start] == '-' || rest[j - 1] == '-') {
          valid = false;
          break;
        }
        if (j < rest.size() && rest[j] == '.') {
          ++j;
          continue;
        }
        break;
      }
      if (valid && j < rest.size() && rest[j] == '>') {
        (void)add_node(rest.substr(1, j - 1));
        pos_ += j + 1;
        return true;
      }
    }
  }
  // Raw HTML: the style tags and <br> are read; comments are passed over; anything else is text.
  Tag tag;
  uint64_t length = match_tag(subject_, pos_, &tag);
  if (length != 0) {
    const uint8_t flag = tag_style(tag.name);
    if (tag.name.equals_ignore_case("br") && !tag.closing) {
      (void)add_node(StringView(), InlineKind::HardBreak);
    } else if (flag != 0) {
      const uint32_t slot = flag == TextStyle::kBold ? 0 : flag == TextStyle::kItalic ? 1 : flag == TextStyle::kUnderline ? 2 : flag == TextStyle::kStrike ? 3 : 4;
      if (tag.closing) depth_[slot] = static_cast<uint16_t>(depth_[slot] - (depth_[slot] != 0));
      else if (depth_[slot] < 0xFFFF) ++depth_[slot];
    } else {
      (void)add_node(subject_.substr(pos_, length));
    }
    pos_ += length;
    return true;
  }
  length = match_comment(subject_, pos_);
  if (length != 0) {
    pos_ += length;
    return true;
  }
  length = match_other_html(subject_, pos_);
  if (length != 0) {
    (void)add_node(subject_.substr(pos_, length));
    pos_ += length;
    return true;
  }
  return false;
}

bool InlineParser::parse_entity() {
  // &name; &#digits; &#xhex; (the reference's own rules: a name of letters and digits, at most 7 decimal or 6 hex digits)
  const StringView rest = subject_.substr(pos_);
  uint64_t i = 1;
  if (i < rest.size() && rest[i] == '#') {
    ++i;
    const bool hex = i < rest.size() && (rest[i] == 'x' || rest[i] == 'X');
    i += hex;
    const uint64_t start = i;
    while (i < rest.size() && (is_digit(rest[i]) || (hex && static_cast<uint8_t>((rest[i] | 0x20) - 'a') < 6))) ++i;
    if (i == start || i - start > (hex ? 6u : 7u)) return false;
  } else {
    const uint64_t start = i;
    while (i < rest.size() && (is_letter(rest[i]) || is_digit(rest[i]))) ++i;
    if (i - start < 2 || i - start > 32 || !is_letter(rest[start])) return false;
  }
  if (i >= rest.size() || rest[i] != ';') return false;
  const StringView reference = rest.first(i + 1);
  String decoded(scratch_);
  if (dom::decode_reference(reference, 0, false, &decoded) != reference.size()) return false;
  (void)add_node(decoded.view());
  pos_ += reference.size();
  return true;
}

void InlineParser::parse_string() {
  const uint64_t start = pos_;
  while (pos_ < subject_.size()) {
    const char c = subject_[pos_];
    if (c == '\n' || c == '\\' || c == '`' || c == '*' || c == '_' || c == '~' || c == '[' || c == ']' || c == '!' || c == '<' || c == '&') break;
    ++pos_;
  }
  if (pos_ == start) ++pos_;
  (void)add_node(subject_.substr(start, pos_ - start));
}

void InlineParser::run(StringView subject, const TextStyle& base, bool html_block, Builder& builder) {
  subject_ = subject;
  for (uint64_t& entry : no_ticks_after_) entry = ~0ull;
  const bool soft_breaks_are_lines = html_block;
  while (pos_ < subject_.size() && ok_) {
    const char c = subject_[pos_];
    if (html_block && c != '\n' && c != '<' && c != '&') {
      const uint64_t start = pos_;
      while (pos_ < subject_.size() && subject_[pos_] != '\n' && subject_[pos_] != '<' && subject_[pos_] != '&') ++pos_;
      (void)add_node(subject_.substr(start, pos_ - start));
      continue;
    }
    switch (c) {
      case '\n': parse_newline(); break;
      case '\\': parse_backslash(); break;
      case '`': parse_backticks(); break;
      case '*':
      case '_':
      case '~': (void)handle_delimiter(c); break;
      case '[': parse_open_bracket(false); break;
      case '!':
        if (pos_ + 1 < subject_.size() && subject_[pos_ + 1] == '[') parse_open_bracket(true);
        else parse_string();
        break;
      case ']': parse_close_bracket(); break;
      case '<':
        if (!parse_angle()) {
          (void)add_node("<");
          ++pos_;
        }
        break;
      case '&':
        if (!parse_entity()) {
          (void)add_node("&");
          ++pos_;
        }
        break;
      default: parse_string(); break;
    }
  }
  if (!ok_) {
    builder.fail(Status::OutOfMemory);
    return;
  }
  process_emphasis(kNone);
  // The pieces in order, each in the base style with its own flags and those of the emphasis around it.
  uint32_t active[3] = {0, 0, 0};
  constexpr uint8_t emphasis[3] = {TextStyle::kItalic, TextStyle::kBold, TextStyle::kStrike};
  for (uint32_t n = head_; n != kNone && builder.ok(); n = nodes_[n].next) {
    const Inline& node = nodes_[n];
    for (uint32_t k = 0; k < 3; ++k) active[k] -= node.closes[k] < active[k] ? node.closes[k] : active[k];
    TextStyle style = base;
    uint8_t flags = node.flags;
    for (uint32_t k = 0; k < 3; ++k) flags |= active[k] != 0 ? emphasis[k] : 0;
    style.flags = static_cast<uint8_t>(style.flags | (flags & (TextStyle::kBold | TextStyle::kItalic | TextStyle::kUnderline | TextStyle::kStrike)));
    if (flags & kMono) style.family = FontFamily::Mono;
    if (!node.removed) {
      if (node.kind == InlineKind::Text) {
        if (node.end > node.start) builder.put(text_.view().substr(node.start, node.end - node.start), style);
      } else if (node.kind == InlineKind::HardBreak || soft_breaks_are_lines) {
        builder.put(StringView(kLineBreak), style);
      } else {
        builder.put(" ", style);
      }
    }
    for (uint32_t k = 0; k < 3; ++k) active[k] += node.opens[k];
  }
}

// --- from blocks to paragraphs --------------------------------------------------------------------------------------------------------

class Walker {
 public:
  Walker(NotingAllocator& scratch, const List<Block>& blocks, const List<uint64_t>& references, Builder& builder)
      : scratch_(scratch), blocks_(blocks), references_(references), builder_(builder), frames_(scratch) {}
  void run();

 private:
  struct Frame {
    uint32_t block = 0;
    int32_t content_left = 0;   // where the text of what is in the block stands (twips)
    int32_t marker_left = 0;    // an item: where its bullet stands
  };

  // The style of the next paragraph at `left`: a list item's first takes its bullet.
  ParagraphStyle paragraph_style(int32_t left);
  void leaf(uint32_t index, int32_t left);
  void inline_text(StringView text, const TextStyle& base, bool lines);
  void flush_marker();

  NotingAllocator& scratch_;
  const List<Block>& blocks_;
  const List<uint64_t>& references_;
  Builder& builder_;
  List<Frame> frames_;
  bool marker_pending_ = false;
  ListKind marker_kind_ = ListKind::None;
  int32_t marker_left_ = 0;
};

ParagraphStyle Walker::paragraph_style(int32_t left) {
  ParagraphStyle style;
  if (marker_pending_) {
    style.list = marker_kind_;
    left = marker_left_;
    marker_pending_ = false;
  }
  style.left_indent = static_cast<uint16_t>(left < 0 ? 0 : left > ParagraphStyle::kMaxIndent ? ParagraphStyle::kMaxIndent : left);
  return style;
}

void Walker::flush_marker() {
  // An item that has no paragraph of its own (empty, or a list straight away) is an empty item.
  if (!marker_pending_) return;
  const ParagraphStyle style = paragraph_style(0);
  builder_.begin(style, TextStyle());
}

void Walker::inline_text(StringView text, const TextStyle& base, bool lines) {
  // (the text of a paragraph or heading without the white space it begins and ends with)
  uint64_t first = 0, last = text.size();
  while (first < last && is_ascii_space(text[first])) ++first;
  while (last > first && is_ascii_space(text[last - 1])) --last;
  InlineParser parser(scratch_, references_);
  parser.run(text.substr(first, last - first), base, lines, builder_);
}

void Walker::leaf(uint32_t index, int32_t left) {
  const Block& block = blocks_[index];
  switch (block.type) {
    case BlockType::Paragraph: {
      builder_.begin(paragraph_style(left), TextStyle());
      inline_text(block.content.view(), TextStyle(), false);
      break;
    }
    case BlockType::Heading: {
      TextStyle base;
      base.flags = TextStyle::kBold;
      base.size = heading_size(block.level);
      builder_.begin(paragraph_style(left), base);
      inline_text(block.content.view(), base, false);
      break;
    }
    case BlockType::CodeBlock: {
      // Each line a paragraph of its own, in the fixed-pitch font, as it is.
      TextStyle base;
      base.family = FontFamily::Mono;
      StringView rest = block.content.view(), line;
      while (rest.next_token('\n', &line) && builder_.ok()) {
        builder_.begin(paragraph_style(left), base);
        if (!line.empty()) builder_.put(line, base);
      }
      break;
    }
    case BlockType::HtmlBlock: {
      const StringView text = block.content.view().trimmed();
      if (block.html_type == 2) {
        // A comment shows nothing; one that begins an item leaves the item empty (what the writer puts for an empty item that more
        // paragraphs follow).
        flush_marker();
        break;
      }
      if (text.equals_ignore_case("<p></p>") || text.equals_ignore_case("<p/>") || text.equals_ignore_case("<p />")) {
        builder_.begin(paragraph_style(left), TextStyle());   // (what the writer puts for an empty paragraph)
        break;
      }
      builder_.begin(paragraph_style(left), TextStyle());
      inline_text(block.content.view(), TextStyle(), true);
      break;
    }
    case BlockType::ThematicBreak:
      builder_.page_break();
      break;
    default:
      break;
  }
}

void Walker::run() {
  if (!frames_.push_back(Frame())) [[unlikely]] {
    builder_.fail(Status::OutOfMemory);
    return;
  }
  // Depth first through the tree, a frame for each container.
  uint32_t node = blocks_[0].first_child;
  while (node != kNone && builder_.ok()) {
    const Block& block = blocks_[node];
    const Frame& parent = frames_[frames_.count() - 1];
    const bool container = block.type == BlockType::BlockQuote || block.type == BlockType::List || block.type == BlockType::Item;
    if (container) {
      Frame frame;
      frame.block = node;
      if (block.type == BlockType::BlockQuote) {
        frame.content_left = parent.content_left + ParagraphStyle::kIndentStep;
      } else if (block.type == BlockType::List) {
        // (a list inside an item hangs its bullets where the item's text is)
        const bool nested = blocks_[parent.block].type == BlockType::Item && frames_.count() > 1;
        frame.content_left = parent.content_left + (nested ? kListHang : 0);
      } else {
        flush_marker();
        frame.marker_left = parent.content_left;
        frame.content_left = parent.content_left + kListHang;
        marker_pending_ = true;
        marker_kind_ = blocks_[block.parent].list.bullet != 0 ? ListKind::Bullet : ListKind::Number;
        marker_left_ = frame.marker_left;
      }
      if (!frames_.push_back(frame)) [[unlikely]] {
        builder_.fail(Status::OutOfMemory);
        return;
      }
      if (block.first_child != kNone) {
        node = block.first_child;
        continue;
      }
    } else {
      leaf(node, parent.content_left);
    }
    // To the next block: up through the containers that are done.
    uint32_t at = node;
    for (;;) {
      const Block& here = blocks_[at];
      const bool was_container = here.type == BlockType::BlockQuote || here.type == BlockType::List || here.type == BlockType::Item;
      if (was_container) {
        if (here.type == BlockType::Item) flush_marker();
        (void)frames_.remove_at(frames_.count() - 1);
      }
      if (here.next != kNone) {
        node = here.next;
        break;
      }
      at = here.parent;
      if (at == 0 || at == kNone) {
        node = kNone;
        break;
      }
    }
  }
  builder_.end();
}

// --- writing --------------------------------------------------------------------------------------------------------------------------

class MarkdownWriter {
 public:
  MarkdownWriter(const Document& document, String* out) : document_(document), out_(*out) {}
  bool run();

 private:
  struct Level {
    uint32_t marker_column = 0, content_column = 0;
    ListKind kind = ListKind::Bullet;
    char delimiter = '.';
  };
  struct Span {
    uint32_t from = 0, to = 0;   // bytes of the paragraph
    uint8_t flags = 0;           // TextStyle's flags and kMono
  };

  void put(StringView text) { ok_ = ok_ && out_.append(text); }
  void put_char(char c) { ok_ = ok_ && out_.push_back(c); }
  void put_spaces(uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) put_char(' ');
  }
  void blank_line() {
    if (!out_.empty()) put("\n");
  }
  // The text of a paragraph: its lines (split at its line breaks), the later ones after `indent`.
  void paragraph_text(const Paragraph& paragraph, uint8_t base, StringView indent);
  void line(const Paragraph& paragraph, uint32_t from, uint32_t to, uint8_t base);
  void escaped(StringView text, bool line_start, bool line_end, String* out);
  void code_span(StringView text, String* out);
  bool code_block_line(const Paragraph& paragraph) const;

  const Document& document_;
  String& out_;
  bool ok_ = true;
  Level levels_[13];
  uint32_t depth_ = 0;
};

uint8_t markdown_flags(const TextStyle& style) {
  return static_cast<uint8_t>((style.flags & (TextStyle::kBold | TextStyle::kItalic | TextStyle::kUnderline | TextStyle::kStrike)) |
                              (style.family == FontFamily::Mono ? kMono : 0));
}

void MarkdownWriter::escaped(StringView text, bool line_start, bool line_end, String* out) {
  for (uint64_t at = 0; at < text.size();) {
    const uint64_t here = at;
    const uint32_t c = next_code_point(text, &at);
    const bool first = line_start && here == 0, last = line_end && at == text.size();
    bool ok = true;
    if ((first || last) && (c == ' ' || c == '\t')) {
      // (white space that begins or ends a line is not kept by a reader: as a reference it is)
      ok = out->append(c == ' ' ? StringView("&#32;") : StringView("&#9;"));
    } else if (c == '\\' || c == '`' || c == '*' || c == '_' || c == '~' || c == '[' || c == ']' || c == '<' || c == '&' || c == '#' ||
               (first && (c == '-' || c == '+' || c == '>' || c == '=' || c == '|'))) {
      ok = out->push_back('\\') && out->push_back(static_cast<char>(c));
    } else if (first && is_digit(static_cast<char>(c < 0x80 ? c : 0))) {
      // "1." or "1)" at the start of a line is a list item: the delimiter is escaped.
      uint64_t end = here;
      while (end < text.size() && is_digit(text[end])) ++end;
      ok = out->append(text.substr(here, end - here));
      if (end < text.size() && (text[end] == '.' || text[end] == ')')) {
        ok = ok && out->push_back('\\') && out->push_back(text[end]);
        ++end;
      }
      at = end;
    } else {
      ok = out->append(text.substr(here, at - here));
    }
    if (!ok) [[unlikely]] {
      ok_ = false;
      return;
    }
  }
}

void MarkdownWriter::code_span(StringView text, String* out) {
  // As many backticks as the longest run in the text, plus one; a space inside each end when the text begins or ends with a backtick or
  // with spaces at both ends (a reader takes one off each end then).
  uint64_t longest = 0, run = 0;
  for (char c : text) {
    run = c == '`' ? run + 1 : 0;
    longest = run > longest ? run : longest;
  }
  bool all_spaces = true;
  for (char c : text) all_spaces &= c == ' ';
  const bool pad = !all_spaces && (text.starts_with('`') || text.ends_with('`') || (text.starts_with(' ') && text.ends_with(' ')));
  bool ok = true;
  for (uint64_t i = 0; i <= longest; ++i) ok = ok && out->push_back('`');
  if (pad) ok = ok && out->push_back(' ');
  ok = ok && out->append(text);
  if (pad) ok = ok && out->push_back(' ');
  for (uint64_t i = 0; i <= longest; ++i) ok = ok && out->push_back('`');
  ok_ = ok_ && ok;
}

// One line of a paragraph (no line breaks in it): spans of one set of flags, each written with Markdown's delimiters where a reader will
// take them as such, and with inline HTML where it would not (next to another delimited span, or where the flanking rules fail).
void MarkdownWriter::line(const Paragraph& paragraph, uint32_t from, uint32_t to, uint8_t base) {
  const StringView text = paragraph.text();
  List<Span> spans(document_.allocator());
  uint32_t run_start = 0;
  for (const Run& run : paragraph.runs()) {
    const uint32_t span_from = run_start > from ? run_start : from;
    const uint32_t span_to = run.end < to ? run.end : to;
    run_start = run.end;
    if (span_from >= span_to) continue;
    const uint8_t flags = static_cast<uint8_t>(markdown_flags(run.style) & ~base);
    if (spans.count() > 0 && spans[spans.count() - 1].flags == flags) {
      spans[spans.count() - 1].to = span_to;
      continue;
    }
    if (!spans.push_back(Span{span_from, span_to, flags})) [[unlikely]] {
      ok_ = false;
      return;
    }
  }
  constexpr uint8_t kDelimited = TextStyle::kBold | TextStyle::kItalic | TextStyle::kStrike;
  // The character a neighbouring span shows next to this one, as it is written.
  auto edge = [&](const Span& span, bool its_end) -> uint32_t {
    if (span.flags & TextStyle::kUnderline) return its_end ? '>' : '<';
    if (span.flags & kDelimited) return its_end ? '>' : '<';   // (written with tags next to a delimited span)
    if (span.flags & kMono) return '`';
    return its_end ? code_point_before(text, span.to) : code_point_at(text, span.from);
  };
  String inner(document_.allocator());
  const uint64_t count = spans.count();
  for (uint64_t i = 0; i < count && ok_; ++i) {
    const Span span = spans[i];
    const uint8_t flags = span.flags;
    inner.clear();
    const StringView piece = text.substr(span.from, span.to - span.from);
    if (flags & kMono) code_span(piece, &inner);
    else escaped(piece, span.from == from, span.to == to, &inner);
    const uint8_t delimited = flags & kDelimited;
    bool markdown = delimited != 0;
    if (markdown) {
      // Not next to another delimited span (the delimiters would run together), and the flanking rules must hold.
      if ((i > 0 && (spans[i - 1].flags & kDelimited)) || (i + 1 < count && (spans[i + 1].flags & kDelimited))) markdown = false;
      uint32_t before = i > 0 ? edge(spans[i - 1], true) : ' ', after = i + 1 < count ? edge(spans[i + 1], false) : ' ';
      if (flags & TextStyle::kUnderline) {
        before = '>';
        after = '<';
      }
      const StringView written = inner.view();
      const uint32_t first = written.empty() ? ' ' : code_point_at(written, 0);
      const uint32_t last = written.empty() ? ' ' : code_point_before(written, written.size());
      // "~~**" has a delimiter run before a punctuation character: the one before it must be white space or punctuation too.
      const bool mixed = (delimited & TextStyle::kStrike) && (delimited & (TextStyle::kBold | TextStyle::kItalic));
      const bool before_ok = is_unicode_space(before) || is_unicode_punctuation(before);
      const bool after_ok = is_unicode_space(after) || is_unicode_punctuation(after);
      const bool opens = !is_unicode_space(first) && (mixed ? before_ok : (!is_unicode_punctuation(first) || before_ok));
      const bool closes = !is_unicode_space(last) && (mixed ? after_ok : (!is_unicode_punctuation(last) || after_ok));
      markdown = markdown && opens && closes;
    }
    if (flags & TextStyle::kUnderline) put("<u>");
    StringView stars = (flags & TextStyle::kBold) && (flags & TextStyle::kItalic) ? StringView("***")
                       : (flags & TextStyle::kBold)                               ? StringView("**")
                       : (flags & TextStyle::kItalic)                             ? StringView("*")
                                                                                  : StringView();
    if (markdown) {
      if (flags & TextStyle::kStrike) put("~~");
      put(stars);
    } else {
      if (flags & TextStyle::kStrike) put("<s>");
      if (flags & TextStyle::kBold) put("<b>");
      if (flags & TextStyle::kItalic) put("<i>");
    }
    put(inner.view());
    if (markdown) {
      put(stars);
      if (flags & TextStyle::kStrike) put("~~");
    } else {
      if (flags & TextStyle::kItalic) put("</i>");
      if (flags & TextStyle::kBold) put("</b>");
      if (flags & TextStyle::kStrike) put("</s>");
    }
    if (flags & TextStyle::kUnderline) put("</u>");
  }
}

void MarkdownWriter::paragraph_text(const Paragraph& paragraph, uint8_t base, StringView indent) {
  const StringView text = paragraph.text();
  uint32_t from = 0;
  for (uint64_t at = 0; at <= text.size() && ok_;) {
    const uint64_t here = at;
    const bool end = at == text.size();
    const bool is_break = !end && next_code_point(text, &at) == kLineBreakCodePoint;
    if (!end && !is_break) continue;
    line(paragraph, from, static_cast<uint32_t>(here), base);
    if (end) break;
    from = static_cast<uint32_t>(at);
    if (at == text.size()) {
      // A line break that ends the paragraph: a backslash would be text there, the tag is not.
      put("<br>");
      break;
    }
    put("\\\n");
    put(indent);
  }
}

bool MarkdownWriter::code_block_line(const Paragraph& paragraph) const {
  const ParagraphStyle& style = paragraph.style();
  if (style.list != ListKind::None || style.left_indent != 0) return false;
  for (const Run& run : paragraph.runs())
    if (markdown_flags(run.style) != kMono) return false;
  const StringView text = paragraph.text();
  for (uint64_t at = 0; at < text.size();)
    if (next_code_point(text, &at) == kLineBreakCodePoint) return false;
  return true;
}

bool MarkdownWriter::run() {
  out_.clear();
  uint32_t number = 0;   // as the layout numbers the paragraphs
  const Paragraph* previous = nullptr;
  for (uint32_t p = 0; p < document_.paragraph_count() && ok_; ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    const ParagraphStyle& style = paragraph.style();
    const bool restart = !(previous != nullptr && previous->style().list == ListKind::Number && previous->style().left_indent == style.left_indent);
    number = style.list == ListKind::Number ? (restart ? 1 : number + 1) : 0;
    if (style.page_break_before) {
      depth_ = 0;
      blank_line();
      put("***\n");
    }
    // Paragraphs all in the fixed-pitch font, one after another, are a fenced code block.
    if (code_block_line(paragraph)) {
      uint32_t last = p;
      while (last + 1 < document_.paragraph_count() && code_block_line(document_.paragraph(last + 1)) &&
             !document_.paragraph(last + 1).style().page_break_before)
        ++last;
      uint64_t longest = 0;
      for (uint32_t q = p; q <= last; ++q) {
        uint64_t run = 0;
        for (char c : document_.paragraph(q).text()) {
          run = c == '`' ? run + 1 : 0;
          longest = run > longest ? run : longest;
        }
      }
      const uint64_t fence = longest >= 3 ? longest + 1 : 3;
      depth_ = 0;
      blank_line();
      for (uint64_t i = 0; i < fence; ++i) put_char('`');
      put("\n");
      for (uint32_t q = p; q <= last; ++q) {
        put(document_.paragraph(q).text());
        put("\n");
      }
      for (uint64_t i = 0; i < fence; ++i) put_char('`');
      put("\n");
      previous = &document_.paragraph(last);
      p = last;
      continue;
    }
    if (style.list != ListKind::None) {
      uint32_t level = style.left_indent / ParagraphStyle::kIndentStep;
      if (level > depth_) level = depth_;   // (a level can only be one deeper than the one before)
      if (level > 12) level = 12;
      if (depth_ > level + 1) depth_ = level + 1;
      bool fresh = depth_ == level;
      if (!fresh) {
        Level& here = levels_[level];
        if (here.kind != style.list) {
          fresh = true;
        } else if (style.list == ListKind::Number && restart) {
          // (the model numbers from 1 again: another delimiter makes another list)
          here.delimiter = here.delimiter == '.' ? ')' : '.';
        }
      }
      if (fresh) {
        if (depth_ == 0) blank_line();
        Level& here = levels_[level];
        here.kind = style.list;
        here.delimiter = '.';
        here.marker_column = level == 0 ? 0 : levels_[level - 1].content_column;
        depth_ = level + 1;
        if (level > 0 && style.list == ListKind::Number) number = 1;   // (a list inside an item starts at 1 to interrupt its text)
      }
      Level& here = levels_[level];
      put_spaces(here.marker_column);
      uint32_t marker_length;
      if (style.list == ListKind::Bullet) {
        put("- ");
        marker_length = 2;
      } else {
        const uint64_t before = out_.size();
        ok_ = ok_ && out_.append_uint(number);
        put_char(here.delimiter);
        put_char(' ');
        marker_length = static_cast<uint32_t>(out_.size() - before);
      }
      here.content_column = here.marker_column + marker_length;
      if (paragraph.size() == 0) {
        put("<!-- -->\n");   // (an empty item: a comment shows nothing and keeps the item from being taken for something else)
      } else {
        String indent(document_.allocator());
        for (uint32_t i = 0; i < here.content_column; ++i) ok_ = ok_ && indent.push_back(' ');
        paragraph_text(paragraph, 0, indent.view());
        put("\n");
      }
      previous = &paragraph;
      continue;
    }
    // A paragraph that stands under the text of an open list item is more of that item; another indented one is a block quote, a level
    // for each step of indent.
    uint32_t inside = 0;
    for (uint32_t k = depth_; k > 0 && inside == 0; --k)
      if (style.left_indent == (k - 1) * ParagraphStyle::kIndentStep + kListHang) inside = k;
    String prefix(document_.allocator());
    if (inside != 0) {
      depth_ = inside;
      for (uint32_t i = 0; i < levels_[inside - 1].content_column; ++i) ok_ = ok_ && prefix.push_back(' ');
    } else {
      depth_ = 0;
      const uint32_t quotes = style.left_indent / ParagraphStyle::kIndentStep;
      for (uint32_t i = 0; i < quotes; ++i) ok_ = ok_ && prefix.append("> ");
    }
    blank_line();
    put(prefix.view());
    const uint32_t level = heading_level_of(paragraph);
    bool heading = level != 0;
    for (uint64_t at = 0; heading && at < paragraph.text().size();) heading = next_code_point(paragraph.text(), &at) != kLineBreakCodePoint;
    if (paragraph.size() == 0) {
      put("<p></p>\n");   // (Markdown has no empty paragraph: this HTML is one)
    } else if (heading) {
      for (uint32_t i = 0; i < level; ++i) put_char('#');
      put_char(' ');
      paragraph_text(paragraph, TextStyle::kBold, prefix.view());
      put("\n");
    } else {
      paragraph_text(paragraph, 0, prefix.view());
      put("\n");
    }
    previous = &paragraph;
  }
  if (!ok_) [[unlikely]] out_.clear();
  return ok_;
}

}  // namespace

Status read_markdown(ConstByteView data, Document* out) {
  Status status = out->reset();
  if (status == Status::Ok && data.size() > kMaxFileBytes) [[unlikely]] status = Status::TooLarge;
  if (status == Status::Ok) {
    NotingAllocator scratch(out->allocator());
    {
      StringView text(data);
      if (text.starts_with("\xEF\xBB\xBF")) text = text.substr(3);
      List<Block> blocks(scratch);
      List<uint64_t> references(scratch);
      BlockParser parser(scratch, &blocks, &references);
      if (!parser.run(text)) [[unlikely]] {
        status = Status::OutOfMemory;
      } else {
        Builder builder(scratch, *out);
        Walker walker(scratch, blocks, references, builder);
        walker.run();
        status = builder.status();
      }
    }
    if (status == Status::Ok && scratch.failed()) [[unlikely]] status = Status::OutOfMemory;
  }
  if (status != Status::Ok) [[unlikely]] (void)out->reset();
  return status;
}

Status write_markdown(const Document& document, String* out) {
  MarkdownWriter writer(document, out);
  return writer.run() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace wordprocessor
