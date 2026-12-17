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

// Right-to-left text in inline formatting. order_tokens() runs after the content of a block was cut into tokens: it gives each paragraph (the text between
// two forced breaks) to the bidirectional algorithm, with the controls that CSS unicode-bidi stands for, and leaves a level in every token; a word with
// characters of both directions becomes several. It also finds how the letters of a word join across the tokens and boxes it is spread over, and measures
// again what that changes. place_ordered_line() then puts the tokens of one line where they are seen (UAX #9, rules L1 and L2); the boxes around them
// follow, and an inline box can come out in several pieces.
// Nothing here runs for content that has only left-to-right text in left-to-right boxes.
#include "Font/Bidi.hpp"
#include "Font/Utf8Decode.hpp"
#include "Layout/LayoutInternal.hpp"

namespace layout {

using browser::Direction;
using browser::Style;
using browser::UnicodeBidi;

namespace {

constexpr uint32_t kLre = 0x202A, kRle = 0x202B, kPdf = 0x202C, kLro = 0x202D, kRlo = 0x202E, kLri = 0x2066, kRli = 0x2067, kFsi = 0x2068, kPdi = 0x2069;
constexpr uint32_t kNonJoiner = 0x200C, kObject = 0xFFFC, kTab = 0x09;

// The code points of one paragraph, and which token each stretch of them belongs to.
struct ParagraphText {
  explicit ParagraphText(allocators::IAllocator& allocator) : points(allocator), first(allocator) {}
  List<uint32_t> points;
  List<uint32_t> first;   // per token: the index of its first code point; one more at the end
  bool ok = true;

  void add(uint32_t point) { ok &= points.push_back(point); }
  // What a box's unicode-bidi means at its start and its end (CSS Writing Modes, section 2.4.2).
  void open(const Style& s) {
    const bool rtl = s.direction == Direction::Rtl;
    switch (s.unicode_bidi) {
      case UnicodeBidi::Normal: break;
      case UnicodeBidi::Embed: add(rtl ? kRle : kLre); break;
      case UnicodeBidi::Override: add(rtl ? kRlo : kLro); break;
      case UnicodeBidi::Isolate: add(kNonJoiner), add(rtl ? kRli : kLri); break;   // (letters do not join across the edge of an isolate)
      case UnicodeBidi::IsolateOverride: add(kNonJoiner), add(rtl ? kRli : kLri), add(rtl ? kRlo : kLro); break;
      case UnicodeBidi::Plaintext: add(kNonJoiner), add(kFsi); break;
    }
  }
  void close(const Style& s) {
    switch (s.unicode_bidi) {
      case UnicodeBidi::Normal: break;
      case UnicodeBidi::Embed: case UnicodeBidi::Override: add(kPdf); break;
      case UnicodeBidi::Isolate: case UnicodeBidi::Plaintext: add(kPdi), add(kNonJoiner); break;
      case UnicodeBidi::IsolateOverride: add(kPdf), add(kPdi), add(kNonJoiner); break;
    }
  }
};

}  // namespace

bool LayoutContext::order_tokens(BoxId container, List<Token>* tokens) {
  const Style& outer = tree_.box(container).style;
  const bool automatic = outer.unicode_bidi == UnicodeBidi::Plaintext, override_all = outer.unicode_bidi == UnicodeBidi::Override || outer.unicode_bidi == UnicodeBidi::IsolateOverride;
  const font::bidi::Direction direction = automatic ? font::bidi::Direction::Auto : outer.direction == Direction::Rtl ? font::bidi::Direction::RightToLeft : font::bidi::Direction::LeftToRight;
  List<Token> out(tree_.allocator());
  List<BoxId> around(tree_.allocator());   // the inline boxes open at the start of the paragraph: their embeddings start again in it
  ParagraphText text(tree_.allocator());
  font::bidi::Paragraph paragraph(tree_.allocator());
  List<uint8_t> links(tree_.allocator());
  const uint64_t count = tokens->count();
  for (uint64_t from = 0; from < count;) {
    uint64_t to = from;
    while (to < count && (*tokens)[to].type != Token::Type::Break) ++to;
    text.points.clear();
    text.first.clear();
    if (override_all) text.add(outer.direction == Direction::Rtl ? kRlo : kLro);
    for (const BoxId id : around) text.open(tree_.box(id).style);
    for (uint64_t k = from; k < to; ++k) {
      const Token& t = (*tokens)[k];
      text.ok &= text.first.push_back(static_cast<uint32_t>(text.points.count()));
      switch (t.type) {
        case Token::Type::Open:
          if (!t.width.is_zero()) text.add(kNonJoiner);   // (letters do not join across an edge that takes room)
          text.open(tree_.box(t.box).style);
          text.ok &= around.push_back(t.box);
          break;
        case Token::Type::Close:
          text.close(tree_.box(t.box).style);
          if (!t.width.is_zero()) text.add(kNonJoiner);
          if (around.count() > 0) around.remove_at(around.count() - 1);
          break;
        case Token::Type::Word: case Token::Type::Space: {
          if (t.tab) {   // (a tab has become spaces, but it still parts the text on its two sides)
            text.add(kTab);
            break;
          }
          const StringView words = tree_.box(t.box).text.view().substr(t.offset, t.length);
          for (uint64_t at = 0; at < words.size();) text.add(font::decode_utf8(words, &at));
          break;
        }
        case Token::Type::Atomic: text.add(kObject); break;
        case Token::Type::Abs: case Token::Type::Float: case Token::Type::Break: break;
      }
    }
    text.ok &= text.first.push_back(static_cast<uint32_t>(text.points.count()));
    if (!text.ok || !paragraph.resolve(text.points.view(), direction) || !links.resize(text.points.count())) [[unlikely]] return false;
    font::bidi::joining_links(text.points.view(), false, false, links.view());
    const ArrayView<const uint8_t> levels = paragraph.levels();
    const uint8_t base = paragraph.base_level();
    uint8_t level = base;
    for (uint64_t k = from; k < to; ++k) {
      Token t = (*tokens)[k];
      const uint32_t first = text.first[k - from], end = text.first[k - from + 1];
      t.base_level = base;
      t.level = first < end ? levels[end - 1] : level;   // (what has no characters goes with what is before it)
      level = t.level;
      if (t.type == Token::Type::Space) t.level = levels[first];
      if (t.type != Token::Type::Word || t.unseen || t.tab) {
        if (!out.push_back(t)) [[unlikely]] return false;
        continue;
      }
      // a word: a token for each stretch of one level
      const Style& style = tree_.box(t.box).style;
      const StringView word = tree_.box(t.box).text.view().substr(t.offset, t.length);
      uint64_t at = 0;
      for (uint32_t i = first; i < end;) {
        const uint64_t start = at;
        const uint32_t piece = i;
        uint8_t joins = 0, joins_first = 0;   // how its last and first letters join (marks have no links)
        do {
          (void)font::decode_utf8(word, &at);
          if (links[i]) joins = links[i];
          if (joins_first == 0) joins_first = links[i];
          ++i;
        } while (i < end && levels[i] == levels[piece]);
        Token p = t;
        p.offset = t.offset + static_cast<uint32_t>(start);
        p.length = static_cast<uint32_t>(at - start);
        p.level = levels[piece];
        p.break_after = t.break_after && i == end;
        p.glued = i != end;
        p.join_before = (joins_first & font::bidi::kJoinsPrevious) && piece > 0 && levels[piece - 1] == p.level;
        p.join_after = (joins & font::bidi::kJoinsNext) && i < levels.size() && levels[i] == p.level;
        if (p.length != t.length || (p.level & 1) || p.join_before || p.join_after) p.width = measurer_.run_width(style, word.substr(start, at - start), p.run());
        if (!out.push_back(p)) [[unlikely]] return false;
      }
    }
    if (to < count) {
      Token t = (*tokens)[to];
      t.base_level = t.level = base;
      if (!out.push_back(t)) [[unlikely]] return false;
      ++to;
    }
    from = to;
  }
  tokens->clear();
  return tokens->append(out.view());
}

bool LayoutContext::place_ordered_line(const List<Token>& tokens, uint64_t from, uint64_t to, List<OpenBox>* open, List<Placed>* placed, LayoutUnit* width) {
  constexpr uint32_t kNone = 0xFFFFFFFFu;
  struct LineBox {   // an inline box with something of it on the line
    OpenBox box;
    uint32_t parent;
    bool ends;
    LayoutUnit left, right;   // the room its edges take (the side its start is on depends on its direction)
    uint32_t runs, seen;      // in how many pieces it is seen, and how many of them are placed
    LayoutUnit start;         // where the piece being placed starts
  };
  struct Leaf {
    uint32_t token, box;   // (token kNone: it only marks the place of a box with nothing in it)
    LayoutUnit x;
  };
  allocators::IAllocator& allocator = tree_.allocator();
  List<LineBox> boxes(allocator);
  List<Leaf> leaves(allocator);
  List<uint8_t> levels(allocator);
  List<uint32_t> order(allocator), path(allocator), chain(allocator);
  const uint8_t base = from < to ? tokens[from].base_level : 0;
  bool ok = true;
  uint32_t current = kNone;
  auto enter = [&](const OpenBox& box) {
    LineBox b{};
    b.box = box;
    b.parent = current;
    current = static_cast<uint32_t>(boxes.count());
    ok &= boxes.push_back(b);
  };
  auto leaf = [&](uint32_t token, uint8_t level) {
    Leaf l{};
    l.token = token;
    l.box = current;
    ok &= leaves.push_back(l) && levels.push_back(level);
  };
  auto rtl = [&](const LineBox& b) { return tree_.box(b.box.box).style.direction == Direction::Rtl; };
  for (const OpenBox& box : *open) enter(box);

  // --- what is on the line, in reading order, and the box each thing is in
  List<uint64_t> first_leaf(allocator);   // per open box: the leaves before it
  for (uint64_t i = 0; i < boxes.count(); ++i) ok &= first_leaf.push_back(0);
  for (uint64_t k = from; k < to && ok; ++k) {
    const Token& t = tokens[k];
    if (t.hidden) continue;
    switch (t.type) {
      case Token::Type::Open: {
        OpenBox o;
        o.box = t.box;
        o.raise = t.raise;
        o.valign = t.vertical_align;
        o.starts = true;
        enter(o);
        ok &= first_leaf.push_back(leaves.count());
        if (!ok) [[unlikely]] return false;
        (rtl(boxes[current]) ? boxes[current].right : boxes[current].left) = t.width;
        break;
      }
      case Token::Type::Close: {
        if (current == kNone) break;
        LineBox& b = boxes[current];
        b.ends = true;
        (rtl(b) ? b.left : b.right) = t.width;
        if (leaves.count() == first_leaf[first_leaf.count() - 1]) leaf(kNone, leaves.count() > 0 ? levels[levels.count() - 1] : base);
        first_leaf.remove_at(first_leaf.count() - 1);
        current = b.parent;
        break;
      }
      case Token::Type::Word: case Token::Type::Space: case Token::Type::Atomic: case Token::Type::Abs:
        leaf(static_cast<uint32_t>(k), t.level);
        break;
      case Token::Type::Break: case Token::Type::Float: break;
    }
  }
  if (!ok) [[unlikely]] return false;
  open->clear();
  {   // the boxes that go on in the next line (outermost first), and the place of one that starts here with nothing in it yet
    if (current != kNone && boxes[current].box.starts && leaves.count() == first_leaf[first_leaf.count() - 1]) leaf(kNone, leaves.count() > 0 ? levels[levels.count() - 1] : base);
    for (uint32_t b = current; b != kNone; b = boxes[b].parent) ok &= chain.push_back(b);
    for (uint64_t i = chain.count(); i > 0; --i) {
      OpenBox o = boxes[chain[i - 1]].box;
      o.starts = false;
      ok &= open->push_back(o);
    }
  }
  // L1: white space at the end of the line, and before a tab, stands where the paragraph's direction puts it
  bool trailing = true;
  for (uint64_t i = leaves.count(); i > 0; --i) {
    const Leaf& l = leaves[i - 1];
    const bool tab = l.token != kNone && tokens[l.token].tab;
    trailing = tab || (trailing && (l.token == kNone || tokens[l.token].blank()));
    if (trailing) levels[i - 1] = base;
  }
  if (!ok || !order.resize(leaves.count())) [[unlikely]] return false;
  font::bidi::visual_order(levels.view(), order.view());

  // --- from left to right, twice: first to count the pieces each box is in, then to place everything
  LayoutUnit x;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    auto leave_to = [&](uint64_t depth) {
      while (path.count() > depth) {
        LineBox& b = boxes[path[path.count() - 1]];
        path.remove_at(path.count() - 1);
        if (pass == 0) continue;
        const bool first = b.seen == 1, last = b.seen == b.runs, turned = rtl(b);
        const bool right_edge = last && (turned ? b.box.starts : b.ends);
        if (right_edge) x += b.right;
        Placed p{};
        p.kind = 1;
        p.box = b.box.box;
        p.x = b.start;
        p.width = x - b.start;
        p.raise = b.box.raise;
        p.valign = b.box.valign;
        p.starts = first && (turned ? b.ends : b.box.starts);
        p.ends = right_edge;
        ok &= placed->push_back(p);
      }
    };
    for (const uint32_t at : order) {
      Leaf& l = leaves[at];
      chain.clear();
      for (uint32_t b = l.box; b != kNone; b = boxes[b].parent) ok &= chain.push_back(b);
      if (!ok) [[unlikely]] return false;
      uint64_t common = 0;
      while (common < path.count() && common < chain.count() && path[common] == chain[chain.count() - 1 - common]) ++common;
      leave_to(common);
      for (uint64_t i = common; i < chain.count(); ++i) {
        const uint32_t id = chain[chain.count() - 1 - i];
        LineBox& b = boxes[id];
        ok &= path.push_back(id);
        if (pass == 0) {
          ++b.runs;
          continue;
        }
        b.start = x;
        if (b.seen++ == 0 && (rtl(b) ? b.ends : b.box.starts)) x += b.left;
      }
      l.x = x;
      if (pass == 1 && l.token != kNone) x += tokens[l.token].width;
    }
    leave_to(0);
  }
  *width = x;

  // --- the text and the atomic boxes, in reading order: neighbours in one piece of text are one fragment
  uint64_t before = leaves.count();   // the leaf the last text fragment ends with
  for (uint64_t i = 0; i < leaves.count() && ok; ++i) {
    const Leaf& l = leaves[i];
    if (l.token == kNone) continue;
    const Token& t = tokens[l.token];
    if (t.unseen) continue;
    const bool is_text = t.type == Token::Type::Word || t.type == Token::Type::Space;
    if (is_text && before + 1 == i && levels[before] == levels[i]) {
      Placed& last = (*placed)[placed->count() - 1];
      if (last.box == t.box && last.offset + last.length == t.offset) {
        last.length += t.length;
        last.width += t.width;
        last.x = min(last.x, l.x);
        last.join_after = t.join_after;
        before = i;
        continue;
      }
    }
    Placed p{};
    p.kind = is_text ? 0 : t.type == Token::Type::Atomic ? 2 : 3;
    p.box = t.box;
    p.x = l.x;
    p.width = t.width;
    p.valign = t.vertical_align;
    p.raise = t.raise;
    if (is_text) {
      p.offset = t.offset;
      p.length = t.length;
      p.right_to_left = levels[i] & 1;
      p.join_before = t.join_before;
      p.join_after = t.join_after;
      before = i;
    }
    ok &= placed->push_back(p);
  }
  return ok;
}

}  // namespace layout
