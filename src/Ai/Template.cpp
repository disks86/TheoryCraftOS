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

// How it works: Parser turns the template into a flat list of nodes (no recursion to free them, indices instead of pointers), Renderer walks them.
//
// While rendering, values are Items. Text is shared and counted; lists, dictionaries, scopes and the like live in lists the Renderer owns and are only
// freed when it ends. So a template can make a list that contains itself without a leak, and one nested a million deep is freed without recursion.
// Everything the Renderer allocates goes through LimitedMemory.
//
// Both recurse, up to the limits below: at the deepest that takes about half a megabyte of stack.
#include "Ai/Template.hpp"
#include <initializer_list>
#include "Math/FloatMath.hpp"
#include "ObjectContainer/List.hpp"
#include "Regex/CaseFold.hpp"
#include "Regex/UnicodeProperties.hpp"
#include "Script/Number.hpp"
#include "Utility/Move.hpp"
#include "Utility/SharedPointer.hpp"

namespace ai {

namespace {

constexpr uint32_t kNone = ~uint32_t{0};           // no node
constexpr uint64_t kNowhere = ~uint64_t{0};
constexpr uint32_t kMaxNames = 4096;               // different names in one template
constexpr uint32_t kMaxNesting = 100;              // brackets and blocks inside each other, as the parser recurses into them
constexpr uint32_t kMaxTreeDepth = 250;            // the height of the tree: a + b + c + ... is as high as it is long
constexpr uint32_t kMaxRenderDepth = 600;          // nodes being evaluated inside each other, through macros too
constexpr uint32_t kMaxValueDepth = 64;            // lists in lists, when writing or comparing them
constexpr uint64_t kMaxRange = 1'000'000;          // numbers range() may give
constexpr uint64_t kMaxMessage = 4096;             // bytes of an error message
constexpr double kInt64Limit = 9223372036854775808.0;      // 2^63

// ---- text --------------------------------------------------------------------------------------------------------------------------------------------

constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr bool is_letter(char c) { return static_cast<uint8_t>((c | 0x20) - 'a') < 26; }
constexpr bool is_blank(char c) { return c == ' ' || static_cast<uint8_t>(c - '\t') < 5; }      // (tab, line feed, vertical tab, form feed, carriage return)
constexpr bool is_name_start(char c) { return is_letter(c) || c == '_' || static_cast<uint8_t>(c) >= 0x80; }
constexpr bool is_name_part(char c) { return is_name_start(c) || is_digit(c); }
constexpr uint32_t hex_digit(char c) { return is_digit(c) ? c - '0' : static_cast<uint8_t>((c | 0x20) - 'a') < 6 ? (c | 0x20) - 'a' + 10 : 99; }

// A byte that is not part of valid UTF-8 reads as this plus the byte (an unpaired surrogate, as Python's "surrogateescape") and is written back as it was.
constexpr uint32_t kRawByte = 0xDC00;

// The code point at *at, which moves past it. `at` must be inside the text.
uint32_t next_code(StringView text, uint64_t* at) {
  const uint8_t lead = static_cast<uint8_t>(text[(*at)++]);
  if (lead < 0x80) return lead;
  const uint32_t more = lead - 0xC2u < 30 ? 1 : lead - 0xE0u < 16 ? 2 : lead - 0xF0u < 5 ? 3 : 0;
  uint32_t code = lead & (0x3Fu >> more);
  for (uint32_t i = 0; i < more; ++i) {
    char c;
    if (!text.try_get(*at + i, &c) || (static_cast<uint8_t>(c) & 0xC0) != 0x80) return kRawByte + lead;
    code = code << 6 | (static_cast<uint8_t>(c) & 0x3Fu);
  }
  const bool overlong = code < (more == 1 ? 0x80u : more == 2 ? 0x800u : 0x10000u);
  if (more == 0 || overlong || code > 0x10FFFF || code - 0xD800u < 0x800u) return kRawByte + lead;
  *at += more;
  return code;
}

[[nodiscard]] bool append_code(uint32_t code, String* out) {
  if (code < 0x80) return out->push_back(static_cast<char>(code));
  if (code - kRawByte - 0x80u < 0x80u) return out->push_back(static_cast<char>(code - kRawByte));
  const uint32_t more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
  char bytes[4];
  for (uint32_t i = more; i > 0; --i, code >>= 6) bytes[i] = static_cast<char>(0x80 | (code & 0x3F));
  constexpr uint8_t kLeads[] = {0, 0xC0, 0xE0, 0xF0};
  bytes[0] = static_cast<char>(kLeads[more] | code);
  return out->append(StringView(bytes, more + 1));
}

template <uint32_t N>
bool in_ranges(const regex::Range (&ranges)[N], uint32_t code) {
  uint32_t low = 0, high = N;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (ranges[middle].hi < code) low = middle + 1;
    else high = middle;
  }
  return low < N && ranges[low].lo <= code;
}

uint32_t to_lower(uint32_t c) { return c < 0x80 ? c + (c - 'A' < 26u) * 32 : regex::casefold::simple_lower(c); }
uint32_t to_upper(uint32_t c) { return c < 0x80 ? c - (c - 'a' < 26u) * 32 : regex::casefold::simple_upper(c); }
bool is_space(uint32_t c) { return c < 0x80 ? is_blank(static_cast<char>(c)) || c - 0x1Cu < 4 : in_ranges(regex::unicode::k_White_Space, c); }
bool is_alphabetic(uint32_t c) { return c < 0x80 ? is_letter(static_cast<char>(c)) : in_ranges(regex::unicode::k_L, c); }
bool is_decimal(uint32_t c) { return c < 0x80 ? is_digit(static_cast<char>(c)) : in_ranges(regex::unicode::k_Nd, c); }
// What repr() writes as it is.
bool is_printable(uint32_t c) {
  if (c < 0x7F) return c >= 0x20;
  return !in_ranges(regex::unicode::k_C, c) && !in_ranges(regex::unicode::k_Z, c);
}

struct Text {
  explicit Text(String&& text) : chars(util::move(text)) {
    for (uint64_t at = 0; at < chars.size(); ++length) next_code(chars, &at);
  }
  bool ascii() const { return length == chars.size(); }
  StringView view() const { return chars.view(); }

  String chars;
  uint64_t length = 0;      // in code points, which is what Python counts
};
using TextPointer = SharedPointer<Text>;

// Whether `word` is one of the words of `list`, which has single spaces between them.
bool listed(StringView list, StringView word) {
  StringView entry;
  while (list.next_token(' ', &entry))
    if (entry == word) return true;
  return false;
}

// ---- the parsed template -----------------------------------------------------------------------------------------------------------------------------

enum class Kind : uint8_t {
  // Expressions.
  TextConstant,      // name: a text of Program::texts
  None, True, False,
  Int, Float,
  Name,
  List, Tuple,       // range: the items
  Dict,              // range: key, value, key, value, ...
  Attribute,         // a.name
  Index,             // a[b]
  Slice,             // as b of Index: [a:b:c], each may be missing
  Call,              // a(range)
  Keyword,           // in a Call: name=a
  Splat,             // in a Call: *a or, with op 2, **a
  Filter,            // a | name(range)
  Test,              // a is name(range), with op 1: is not
  Arithmetic,        // a op b
  Compare,           // a, then range: CompareStep
  CompareStep,       // op a
  And, Or, Not, Negative, Positive,
  Condition,         // b if a else c (c may be missing)
  BlockInput,        // in the filters of a block: what the block wrote
  // Statements.
  Output,            // name: a text of Program::texts
  Print,             // {{ a }}
  For,               // for a in b if c: range: body; d: the else block; op 1: recursive
  If,                // range: Branch
  Branch,            // a: the condition (missing: else), b: Block
  Set,               // a = b
  SetBlock,          // a = what block c wrote, through filters b (may be missing)
  Block,             // range: statements, with op 1 in a scope of their own
  Macro,             // name(range: Parameter), b: Block
  Parameter,         // name = a (may be missing)
  CallBlock,         // a: Call, b: the Macro that is its caller()
  FilterBlock,       // b: the filters, c: Block
  With,              // range: Set, c: Block
  Break, Continue,
  Do,                // a, for what it does
};

// An operator as its characters.
constexpr uint16_t op(char first, char second = '\0') { return static_cast<uint16_t>(static_cast<uint8_t>(first) | static_cast<uint8_t>(second) << 8); }
constexpr uint16_t kOpIn = op('i', 'n'), kOpNotIn = op('n', 'i');

struct Node {
  Kind kind = Kind::None;
  uint16_t op = 0;
  uint16_t height = 1;
  uint32_t line = 0;
  uint32_t name = kNone;
  uint32_t a = kNone, b = kNone, c = kNone, d = kNone;
  uint32_t first = 0, count = 0;      // the range: its part of Program::children
  union {
    int64_t integer = 0;
    double number;
  };
};

}  // namespace

struct ChatTemplate::Program {
  explicit Program(allocators::IAllocator& allocator) : nodes(allocator), children(allocator), names(allocator), texts(allocator) {}
  StringView name(uint32_t id) const { return names[id]->view(); }
  uint32_t child(const Node& node, uint32_t index) const { return children[uint64_t{node.first} + index]; }
  uint32_t find_name(StringView name) const {
    for (uint64_t i = 0; i < names.count(); ++i)
      if (names[i]->view() == name) return static_cast<uint32_t>(i);
    return kNone;
  }

  List<Node> nodes;
  List<uint32_t> children;
  List<TextPointer> names;
  List<TextPointer> texts;
  uint32_t root = kNone;
};

namespace {

// ---- parsing -----------------------------------------------------------------------------------------------------------------------------------------

struct Token {
  enum Type : uint8_t { End, Name, Text, Int, Float, Operator } type = End;      // End: of the tag
  uint16_t op = 0;
  uint32_t line = 0;
  StringView text;          // Name: it; Text: what is between the quotes
  int64_t integer = 0;
  double number = 0;
};

// (a template because ChatTemplate::Program is private: it is only ever made by ChatTemplate::parse)
template <class Program>
class Parser {
 public:
  Parser(allocators::IAllocator& allocator, StringView source, Program* program, String* error)
      : allocator_(allocator), source_(source), program_(*program), error_(error) {}

  bool run() { return body(StringView(), false, &program_.root, nullptr); }
  // Writes why run() failed.
  void report() {
    if (!error_) return;
    error_->clear();
    (void)(error_->append("line ") && error_->append_uint(error_line_ ? error_line_ : at_.line) && error_->append(": ") &&
           error_->append(failed_ ? message_ : StringView("out of memory")) && error_->append(subject_.first(subject_.size() < 80 ? subject_.size() : 80)) &&
           error_->append(message_end_));
  }

 private:
  // Where the reader is; copied to look ahead.
  struct Position {
    uint64_t offset = 0;
    uint32_t line = 1;
    uint32_t brackets = 0;          // open ones: a tag does not end inside them
    bool line_start = true;         // nothing but tags and dropped blanks since the last line end
  };
  enum class Tag : uint8_t { Block, Variable } tag_ = Tag::Block;

  // Counts how deep the parser is in itself.
  struct Nesting {
    explicit Nesting(uint32_t* depth) : depth_(depth) { ++*depth_; }
    ~Nesting() { --*depth_; }
    Nesting(const Nesting&) = delete;
    uint32_t* depth_;
  };
  bool too_deep() { return depth_ > kMaxNesting && !fail("nested too deeply"); }

  // Remembers the first error. `subject` is part of the source.
  bool fail(StringView message, StringView subject = StringView(), StringView end = StringView()) {
    if (failed_) return false;
    failed_ = true;
    message_ = message;
    subject_ = subject;
    message_end_ = end;
    error_line_ = token_.line > 0 && in_tag_ ? token_.line : at_.line;
    return false;
  }
  bool unexpected() {
    if (token_.type == Token::End) return fail("the tag ends too early");
    return fail("unexpected '", token_.text, "'");
  }

  // ---- characters and tokens

  char peek(uint64_t ahead = 0) const {
    char c = '\0';
    (void)source_.try_get(at_.offset + ahead, &c);
    return c;
  }
  bool here(StringView text) const {
    StringView part;
    return source_.try_substr(at_.offset, text.size(), &part) && part == text;
  }
  void move_to(uint64_t offset) {
    for (char c : source_.substr(at_.offset, offset - at_.offset)) at_.line += c == '\n';
    at_.offset = offset;
  }
  void skip_blanks() {
    while (at_.offset < source_.size() && is_blank(source_[at_.offset])) {
      at_.line += source_[at_.offset] == '\n';
      ++at_.offset;
    }
  }
  // Goes past the end of a tag: `length` bytes, then the blanks that its sign ('-') or trim_blocks take.
  void end_tag(uint64_t length, char sign, bool trims_line) {
    at_.offset += length;
    if (sign == '-') {
      skip_blanks();
    } else if (sign != '+' && trims_line && peek() == '\n') {
      ++at_.offset;
      ++at_.line;
    }
    at_.line_start = source_[at_.offset - 1] == '\n';
    in_tag_ = false;
  }

  // Reads the next token of a tag into token_.
  bool advance() {
    skip_blanks();
    token_ = Token();
    token_.line = at_.line;
    if (at_.offset >= source_.size()) return fail("the template ends inside a tag");
    const uint64_t start = at_.offset;
    const char c = peek();
    if (at_.brackets == 0) {
      const char sign = c == '-' || (c == '+' && tag_ == Tag::Block) ? c : '\0';
      if (peek(sign != '\0') == (tag_ == Tag::Block ? '%' : '}') && peek(1 + (sign != '\0')) == '}') {
        end_tag(sign ? 3 : 2, sign, tag_ == Tag::Block);
        return true;
      }
    }
    if (is_name_start(c)) {
      while (is_name_part(peek())) ++at_.offset;
      token_.type = Token::Name;
      token_.text = source_.substr(start, at_.offset - start);
      return true;
    }
    if (is_digit(c)) return number();
    if (c == '"' || c == '\'') {
      for (++at_.offset; peek() != c; ++at_.offset) {
        at_.line += peek() == '\n';
        if (peek() == '\\') {
          ++at_.offset;
          at_.line += peek() == '\n';
        }
        if (at_.offset >= source_.size()) [[unlikely]] return fail("a text without its closing quote");
      }
      token_.type = Token::Text;
      token_.text = source_.substr(start + 1, at_.offset - start - 1);
      ++at_.offset;
      return true;
    }
    const uint16_t pair = op(c, peek(1));
    const bool two = pair == op('=', '=') || pair == op('!', '=') || pair == op('<', '=') || pair == op('>', '=') || pair == op('/', '/') || pair == op('*', '*');
    if (!two && !StringView("+-*/%~()[]{}<>=.:|,").contains(c)) return fail("unexpected '", source_.substr(start, 1), "'");
    if (c == '(' || c == '[' || c == '{') ++at_.brackets;
    if (c == ')' || c == ']' || c == '}') {
      if (at_.brackets == 0) return fail("unexpected '", source_.substr(start, 1), "'");
      --at_.brackets;
    }
    at_.offset += two ? 2 : 1;
    token_.type = Token::Operator;
    token_.op = two ? pair : op(c);
    token_.text = source_.substr(start, at_.offset - start);
    return true;
  }

  // Digits of a base, with single underscores between them, onto `out`.
  bool digits(uint32_t base, String* out) {
    const uint64_t before = out->size();
    while (hex_digit(peek()) < base || (peek() == '_' && out->size() > before && hex_digit(peek(1)) < base)) {
      if (peek() != '_' && !out->push_back(peek())) [[unlikely]] return false;
      ++at_.offset;
    }
    return out->size() > before;
  }
  bool number() {
    const uint64_t start = at_.offset;
    String text(allocator_);
    const char prefix = static_cast<char>(peek(1) | 0x20);
    const uint32_t base = peek() != '0' ? 10 : prefix == 'x' ? 16 : prefix == 'o' ? 8 : prefix == 'b' ? 2 : 10;
    at_.offset += base == 10 ? 0 : 2;
    if (!digits(base, &text)) return fail("a number without digits");
    bool whole = true;
    if (base == 10) {
      if (peek() == '.' && is_digit(peek(1))) {
        whole = false;
        ++at_.offset;
        if (!text.push_back('.') || !digits(10, &text)) [[unlikely]] return false;
      }
      const bool sign = peek(1) == '+' || peek(1) == '-';
      if ((peek() | 0x20) == 'e' && is_digit(peek(1 + sign))) {
        whole = false;
        if (!text.push_back('e') || (sign && !text.push_back(peek(1)))) [[unlikely]] return false;
        at_.offset += 1 + sign;
        if (!digits(10, &text)) [[unlikely]] return false;
      }
    }
    token_.text = source_.substr(start, at_.offset - start);
    if (!whole) {
      token_.type = Token::Float;
      return script::parse_decimal(text, &token_.number) || fail("not a number: ", token_.text);
    }
    token_.type = Token::Int;
    for (char c : text.view())
      if (__builtin_mul_overflow(token_.integer, int64_t{base}, &token_.integer) || __builtin_add_overflow(token_.integer, int64_t{hex_digit(c)}, &token_.integer))
          [[unlikely]]
        return fail("a number that is too large: ", token_.text);
    return true;
  }

  bool is_op(uint16_t wanted) const { return token_.type == Token::Operator && token_.op == wanted; }
  bool is_name(StringView wanted) const { return token_.type == Token::Name && token_.text == wanted; }
  bool expect(uint16_t wanted) { return is_op(wanted) ? advance() : unexpected(); }
  bool expect_end() { return token_.type == Token::End || unexpected(); }
  bool expect_name(StringView wanted) { return is_name(wanted) ? advance() : unexpected(); }
  // The token after the current one.
  bool look_ahead(Token* out) {
    const Position position = at_;
    const Token token = token_;
    if (!advance()) return false;
    *out = token_;
    at_ = position;
    token_ = token;
    in_tag_ = true;
    return true;
  }

  // ---- nodes

  Node node(Kind kind) const {
    Node n;
    n.kind = kind;
    n.line = token_.line;
    return n;
  }
  // Gives `n` its range.
  bool range(const List<uint32_t>& ids, Node* n) {
    n->first = static_cast<uint32_t>(program_.children.count());
    n->count = static_cast<uint32_t>(ids.count());
    return program_.children.append(ids.view());
  }
  bool add(Node n, uint32_t* out) {
    uint32_t height = 0;
    const auto look = [&](uint32_t id) {
      if (id != kNone && program_.nodes[id].height > height) height = program_.nodes[id].height;
    };
    for (uint32_t id : {n.a, n.b, n.c, n.d}) look(id);
    for (uint32_t i = 0; i < n.count; ++i) look(program_.child(n, i));
    if (height >= kMaxTreeDepth) return fail("an expression that is too long or nested too deeply");
    n.height = static_cast<uint16_t>(height + 1);
    *out = static_cast<uint32_t>(program_.nodes.count());
    return program_.nodes.push_back(n);
  }
  bool add_text(String&& text, uint32_t* id) {
    *id = static_cast<uint32_t>(program_.texts.count());
    TextPointer made = TextPointer::make(allocator_, util::move(text));
    return made && program_.texts.push_back(util::move(made));
  }
  bool name_id(StringView name, uint32_t* id) {
    *id = program_.find_name(name);
    if (*id != kNone) return true;
    if (program_.names.count() >= kMaxNames) return fail("too many names");
    *id = static_cast<uint32_t>(program_.names.count());
    String copy(allocator_);
    if (!copy.assign(name)) [[unlikely]] return false;
    TextPointer made = TextPointer::make(allocator_, util::move(copy));
    return made && program_.names.push_back(util::move(made));
  }
  // The name the current token is.
  bool take_name(uint32_t* id) {
    if (token_.type != Token::Name) return unexpected();
    return name_id(token_.text, id) && advance();
  }

  // ---- expressions

  // a if b else c
  bool expression(uint32_t* out) {
    const Nesting nesting(&depth_);
    if (too_deep() || !operation(kOr, out)) return false;
    while (is_name("if")) {
      Node n = node(Kind::Condition);
      n.b = *out;
      if (!advance() || !operation(kOr, &n.a)) return false;
      if (is_name("else") && (!advance() || !expression(&n.c))) return false;
      if (!add(n, out)) return false;
    }
    return true;
  }

  // How tightly operators bind, loosest first.
  enum Level : uint32_t { kOr, kAnd, kNot, kCompare, kSum, kJoin, kProduct, kPower, kNoOperator };

  // The operator the current token is. `not in` takes two tokens, so it is looked for separately.
  Level operator_level() {
    if (token_.type == Token::Name) return token_.text == "or" ? kOr : token_.text == "and" ? kAnd : token_.text == "in" || token_.text == "not" ? kCompare : kNoOperator;
    if (token_.type != Token::Operator) return kNoOperator;
    switch (token_.op) {
      case op('=', '='): case op('!', '='): case op('<'): case op('>'): case op('<', '='): case op('>', '='): return kCompare;
      case op('+'): case op('-'): return kSum;
      case op('~'): return kJoin;
      case op('*'): case op('/'): case op('/', '/'): case op('%'): return kProduct;
      case op('*', '*'): return kPower;
      default: return kNoOperator;
    }
  }

  // Operands joined by operators of at least `lowest`.
  bool operation(uint32_t lowest, uint32_t* out) {
    const Nesting nesting(&depth_);
    if (too_deep()) return false;
    if (lowest <= kNot && is_name("not")) {
      Node n = node(Kind::Not);
      if (!advance() || !operation(kNot, &n.a) || !add(n, out)) return false;
    } else if (!unary(true, out)) {
      return false;
    }
    for (;;) {
      const Level level = operator_level();
      if (level == kNoOperator || level < lowest) return true;
      if (level == kCompare) {
        if (!comparison(out)) return false;
        continue;
      }
      Node n = node(level == kOr ? Kind::Or : level == kAnd ? Kind::And : Kind::Arithmetic);
      n.op = token_.op;
      n.a = *out;
      if (!advance() || !operation(level + 1, &n.b) || !add(n, out)) return false;      // (every one of them groups to the left, ** too)
    }
  }
  // a < b <= c: the rest of it, *out is a.
  bool comparison(uint32_t* out) {
    Node n = node(Kind::Compare);
    n.a = *out;
    List<uint32_t> steps(allocator_);
    while (operator_level() == kCompare) {
      Node step = node(Kind::CompareStep);
      step.op = token_.op;
      if (token_.type == Token::Name) {
        step.op = kOpIn;
        if (is_name("not")) {
          step.op = kOpNotIn;
          if (!advance() || !is_name("in")) return failed_ ? false : unexpected();
        }
      }
      uint32_t id;
      if (!advance() || !operation(kSum, &step.a) || !add(step, &id) || !steps.push_back(id)) return false;
    }
    return range(steps, &n) && add(n, out);
  }

  // A sign, or a value with what follows it: attributes, calls, filters, tests. A sign takes the value but not its filters: -1|abs is (-1)|abs.
  bool unary(bool filters, uint32_t* out) {
    if (is_op(op('-')) || is_op(op('+'))) {
      const Nesting nesting(&depth_);
      Node n = node(is_op(op('-')) ? Kind::Negative : Kind::Positive);
      if (too_deep() || !advance() || !unary(false, &n.a) || !add(n, out)) return false;
    } else if (!primary(out)) {
      return false;
    }
    for (;;) {
      if (is_op(op('.')) || is_op(op('['))) {
        if (!subscript(out)) return false;
      } else if (is_op(op('('))) {
        if (!call(out)) return false;
      } else if (filters && is_op(op('|'))) {
        if (!advance() || !filter(out)) return false;
      } else if (filters && is_name("is")) {
        if (!test(out)) return false;
      } else {
        return true;
      }
    }
  }

  bool primary(uint32_t* out) {
    Node n = node(Kind::None);
    switch (token_.type) {
      case Token::Name: {
        const StringView name = token_.text;
        if (listed("not and or in is if else", name)) return unexpected();
        if (name == "true" || name == "True") n.kind = Kind::True;
        else if (name == "false" || name == "False") n.kind = Kind::False;
        else if (name != "none" && name != "None") n.kind = Kind::Name;
        if (n.kind == Kind::Name && !name_id(name, &n.name)) return false;
        return advance() && add(n, out);
      }
      case Token::Int:
        n.kind = Kind::Int;
        n.integer = token_.integer;
        return advance() && add(n, out);
      case Token::Float:
        n.kind = Kind::Float;
        n.number = token_.number;
        return advance() && add(n, out);
      case Token::Text: {
        n.kind = Kind::TextConstant;
        String text(allocator_);
        while (token_.type == Token::Text)      // ("a" "b" is "ab")
          if (!unescape(token_.text, &text) || !advance()) return false;
        return add_text(util::move(text), &n.name) && add(n, out);
      }
      case Token::Operator: break;
      case Token::End: return fail("the tag ends where a value is expected");
    }
    if (is_op(op('('))) return advance() && tuple(true, true, StringView(), out) && expect(op(')'));
    if (is_op(op('[')) || is_op(op('{'))) {
      const bool dict = is_op(op('{'));
      const uint16_t close = op(dict ? '}' : ']');
      n.kind = dict ? Kind::Dict : Kind::List;
      List<uint32_t> items(allocator_);
      if (!advance()) return false;
      while (!is_op(close)) {
        uint32_t id;
        if (!expression(&id) || !items.push_back(id)) return false;
        if (dict && (!expect(op(':')) || !expression(&id) || !items.push_back(id))) return false;
        if (!is_op(close) && !expect(op(','))) return false;
      }
      return advance() && range(items, &n) && add(n, out);
    }
    return unexpected();
  }

  // What is between the quotes, with Python's escapes resolved.
  bool unescape(StringView raw, String* out) {
    constexpr StringView kLetters = "ntrabfv\\'\"", kMeanings = "\n\t\r\a\b\f\v\\'\"";
    for (uint64_t i = 0; i < raw.size();) {
      uint64_t next = raw.find('\\', i);
      if (next == StringView::npos) next = raw.size();
      if (!out->append(raw.substr(i, next - i))) [[unlikely]] return false;
      i = next + 2;
      if (i > raw.size()) break;
      const char c = raw[i - 1];
      const uint64_t letter = kLetters.find(c);
      uint32_t count = c == 'x' ? 2 : c == 'u' ? 4 : c == 'U' ? 8 : 0, code = 0;
      if (letter != StringView::npos) {
        if (!out->push_back(kMeanings[letter])) [[unlikely]] return false;
      } else if (count) {
        for (; count; --count, ++i) {
          char digit = '\0';
          if (!raw.try_get(i, &digit) || hex_digit(digit) > 15 || code > 0x10FFFF) return fail("an escape in a text that is not valid");
          code = code << 4 | hex_digit(digit);
        }
        if (code > 0x10FFFF || !append_code(code - 0xD800u < 0x800u ? 0xFFFD : code, out)) return fail("an escape in a text that is not valid");
      } else if (static_cast<uint8_t>(c - '0') < 8) {
        code = static_cast<uint32_t>(c - '0');
        char digit;
        for (count = 2; count && raw.try_get(i, &digit) && static_cast<uint8_t>(digit - '0') < 8; --count, ++i) code = code << 3 | static_cast<uint32_t>(digit - '0');
        if (!append_code(code, out)) [[unlikely]] return false;
      } else if (c != '\n') {      // (a backslash at the end of a line joins it with the next; before anything else it is only itself)
        if (!out->append(raw.substr(i - 2, 2))) [[unlikely]] return false;
      }
    }
    return true;
  }

  // One expression, or several with commas between them, which are a tuple. `end` is a name that ends it, if any.
  bool tuple(bool conditions, bool brackets, StringView end, uint32_t* out) {
    Node n = node(Kind::Tuple);
    List<uint32_t> items(allocator_);
    bool comma = false;
    while (token_.type != Token::End && !is_op(op(')')) && (end.empty() || !is_name(end))) {
      uint32_t id;
      if (!(conditions ? expression(&id) : operation(kOr, &id)) || !items.push_back(id)) return false;
      if (!is_op(op(','))) break;
      comma = true;
      if (!advance()) return false;
    }
    if (!comma && items.count() == 1) {
      *out = items[0];
      return true;
    }
    if (items.count() == 0 && (comma || !brackets)) return unexpected();
    return range(items, &n) && add(n, out);
  }

  // .name, .0 or [...]
  bool subscript(uint32_t* out) {
    Node n = node(Kind::Index);
    n.a = *out;
    if (is_op(op('.'))) {
      if (!advance()) return false;
      if (token_.type == Token::Int) return primary(&n.b) && add(n, out);
      n.kind = Kind::Attribute;
      return take_name(&n.name) && add(n, out);
    }
    if (!advance()) return false;
    Node slice = node(Kind::Slice);
    if (!is_op(op(':')) && !expression(&slice.a)) return false;
    if (is_op(op(':'))) {
      for (uint32_t* part : {&slice.b, &slice.c}) {
        if (!is_op(op(':'))) break;
        if (!advance() || (!is_op(op(':')) && !is_op(op(']')) && !expression(part))) return false;
      }
      if (!add(slice, &n.b)) return false;
    } else if (is_op(op(','))) {
      Node key = node(Kind::Tuple);
      List<uint32_t> items(allocator_);
      if (!items.push_back(slice.a)) [[unlikely]] return false;
      while (is_op(op(','))) {
        uint32_t id;
        if (!advance() || !expression(&id) || !items.push_back(id)) return false;
      }
      if (!range(items, &key) || !add(key, &n.b)) return false;
    } else {
      n.b = slice.a;
    }
    return expect(op(']')) && add(n, out);
  }

  // The arguments in brackets.
  bool arguments(Node* n) {
    List<uint32_t> items(allocator_);
    if (!expect(op('('))) return false;
    while (!is_op(op(')'))) {
      Node argument = node(Kind::Keyword);
      Token next;
      uint32_t id;
      if (is_op(op('*')) || is_op(op('*', '*'))) {
        argument.kind = Kind::Splat;
        argument.op = is_op(op('*')) ? 1 : 2;
        if (!advance() || !expression(&argument.a) || !add(argument, &id)) return false;
      } else if (token_.type == Token::Name && !look_ahead(&next)) {
        return false;
      } else if (token_.type == Token::Name && next.type == Token::Operator && next.op == op('=')) {
        if (!take_name(&argument.name) || !advance() || !expression(&argument.a) || !add(argument, &id)) return false;
      } else if (!expression(&id)) {
        return false;
      }
      if (!items.push_back(id)) [[unlikely]] return false;
      if (!is_op(op(')')) && !expect(op(','))) return false;
    }
    return advance() && range(items, n);
  }
  bool call(uint32_t* out) {
    Node n = node(Kind::Call);
    n.a = *out;
    return arguments(&n) && add(n, out);
  }
  // A filter after its '|'.
  bool filter(uint32_t* out) {
    Node n = node(Kind::Filter);
    n.a = *out;
    return take_name(&n.name) && (!is_op(op('(')) || arguments(&n)) && add(n, out);
  }
  // is name, is not name(...), is name argument
  bool test(uint32_t* out) {
    if (!advance()) return false;
    Node n = node(Kind::Test);
    n.a = *out;
    if (is_name("not")) {
      n.op = 1;
      if (!advance()) return false;
    }
    if (!take_name(&n.name)) return false;
    if (is_op(op('('))) return arguments(&n) && add(n, out);
    const bool starts_value = token_.type == Token::Name ? !listed("else or and if in not is", token_.text)
                                                         : token_.type != Token::End && (token_.type != Token::Operator || is_op(op('[')) || is_op(op('{')));
    if (starts_value) {
      List<uint32_t> items(allocator_);
      uint32_t id;
      if (!primary(&id)) return false;
      while (is_op(op('.')) || is_op(op('[')) || is_op(op('(')))
        if (!(is_op(op('(')) ? call(&id) : subscript(&id))) return false;
      if (!items.push_back(id) || !range(items, &n)) [[unlikely]] return false;
    }
    return add(n, out);
  }

  // ---- statements

  // What `for` and `set` assign to: a name, names with commas or brackets, or (for set) an attribute of a namespace.
  bool target(bool attributes, uint32_t* out) {
    const Nesting nesting(&depth_);
    if (too_deep()) return false;
    Node n = node(Kind::Tuple);
    List<uint32_t> items(allocator_);
    bool comma = false;
    do {
      uint32_t id;
      if (is_op(op('('))) {
        if (!advance() || !target(attributes, &id) || !expect(op(')'))) return false;
      } else {
        if (listed("true True false False none None not and or in is if else", token_.text)) return unexpected();
        Node name = node(Kind::Name);
        if (!take_name(&name.name) || !add(name, &id)) return false;
        if (attributes && is_op(op('.'))) {
          Node attribute = node(Kind::Attribute);
          attribute.a = id;
          if (!advance() || !take_name(&attribute.name) || !add(attribute, &id)) return false;
        }
      }
      if (!items.push_back(id)) [[unlikely]] return false;
      if (!is_op(op(','))) break;
      comma = true;
      if (!advance()) return false;
    } while (token_.type == Token::Name ? !is_name("in") : is_op(op('(')));
    if (!comma) {
      *out = items[0];
      return true;
    }
    return range(items, &n) && add(n, out);
  }

  // Statements up to one of the tags named in `ends` (the end of the template if there are none). *which is the one found, whose name has been read.
  bool body(StringView ends, bool scoped, uint32_t* out, StringView* which) {
    const Nesting nesting(&depth_);
    Node block;
    block.kind = Kind::Block;
    block.op = scoped;
    block.line = at_.line;
    List<uint32_t> items(allocator_);
    if (too_deep()) return false;
    for (;;) {
      // Text up to the next tag.
      uint64_t open = at_.offset;
      char type = '\0';
      for (;; ++open) {
        open = source_.find('{', open);
        if (open == StringView::npos) break;
        if (source_.try_get(open + 1, &type) && (type == '%' || type == '{' || type == '#')) break;
      }
      if (open == StringView::npos) {
        if (!ends.empty()) {
          move_to(source_.size());
          return fail("the template ends, but a block is open: missing ", ends.without_prefix(ends.rfind(' ') + 1));
        }
        return output(source_.without_prefix(at_.offset), &items) && range(items, &block) && add(block, out);
      }
      char sign = '\0';
      (void)source_.try_get(open + 2, &sign);
      if (sign != '-' && sign != '+') sign = '\0';
      if (!output(before_tag(source_.substr(at_.offset, open - at_.offset), type, sign), &items)) return false;
      move_to(open + 2 + (sign != '\0'));
      if (type == '#') {
        const uint64_t close = source_.find(StringView("#}"), at_.offset);
        if (close == StringView::npos) return fail("a comment without its #}");
        const char last = close > at_.offset ? source_[close - 1] : '\0';
        move_to(close);
        end_tag(2, last, true);
        continue;
      }
      in_tag_ = true;
      at_.brackets = 0;
      tag_ = type == '{' ? Tag::Variable : Tag::Block;
      uint32_t id = kNone;
      if (type == '{') {
        if (!advance()) return false;
        Node print = node(Kind::Print);
        if (!tuple(true, false, StringView(), &print.a) || !expect_end() || !add(print, &id)) return false;
      } else {
        bool raw = false;
        if (!raw_block(&raw, &items)) return false;
        if (raw) continue;
        if (!advance()) return false;
        if (token_.type != Token::Name) return unexpected();
        if (listed(ends, token_.text)) {
          *which = token_.text;
          return advance() && range(items, &block) && add(block, out);
        }
        if (!statement(&id)) return false;
      }
      if (!items.push_back(id)) [[unlikely]] return false;
    }
  }
  // Text ahead of a tag without the blanks that the tag takes: all of them with a '-', else (lstrip_blocks) those between the start of the line and a
  // block or comment.
  StringView before_tag(StringView text, char type, char sign) const {
    uint64_t end = text.size();
    while (end > 0 && is_blank(text[end - 1]) && (sign == '-' || text[end - 1] != '\n')) --end;
    if (sign == '-') return text.first(end);
    const bool alone = end > 0 ? text[end - 1] == '\n' : at_.line_start;
    return sign == '\0' && type != '{' && alone ? text.first(end) : text;
  }
  bool output(StringView text, List<uint32_t>* items) {
    if (text.empty()) return true;
    Node n;
    n.kind = Kind::Output;
    n.line = at_.line;
    String copy(allocator_);
    uint32_t id;
    return copy.assign(text) && add_text(util::move(copy), &n.name) && add(n, &id) && items->push_back(id);
  }

  // {% raw %}...{% endraw %}, whose content is text whatever it holds. *found: this tag (read up to its sign) is one.
  bool raw_block(bool* found, List<uint32_t>* items) {
    const Position start = at_;
    char sign = '\0';
    if (!raw_tag("raw", &sign) || sign == '+') {
      at_ = start;
      return true;
    }
    *found = true;
    end_tag(2, sign, false);
    for (uint64_t open = at_.offset;; ++open) {
      open = source_.find(StringView("{%"), open);
      if (open == StringView::npos) return fail("raw without endraw");
      const Position content = at_;
      char before = '\0', after = '\0';
      (void)source_.try_get(open + 2, &before);
      if (before != '-' && before != '+') before = '\0';
      at_.offset = open + 2 + (before != '\0');
      const bool end = raw_tag("endraw", &after);
      const uint64_t close = at_.offset;
      at_ = content;
      if (!end) continue;
      if (!output(before_tag(source_.substr(at_.offset, open - at_.offset), '%', before), items)) return false;
      move_to(close);
      end_tag(2, after, true);
      return true;
    }
  }
  // Reads "name" and the sign of the tag's end, up to the "%}".
  bool raw_tag(StringView name, char* sign) {
    skip_blanks();
    if (!here(name)) return false;
    at_.offset += name.size();
    skip_blanks();
    if (peek() == '-' || peek() == '+') {
      *sign = peek();
      ++at_.offset;
    }
    return here("%}");
  }

  // A body with one possible end, to the end of that tag.
  bool block_to(StringView end, bool scoped, uint32_t* out) {
    StringView which;
    return body(end, scoped, out, &which) && expect_end();
  }

  bool statement(uint32_t* out) {
    const StringView name = token_.text;
    Node n = node(Kind::Block);
    if (name == "generation") {      // (marks the text of the assistant when training)
      if (!advance() || !expect_end() || !block_to("endgeneration", true, &n.a)) return false;
      *out = n.a;
      return true;
    }
    if (name == "break" || name == "continue") {
      if (loops_ == 0) return fail("", name, " outside of a loop");
      n.kind = name == "break" ? Kind::Break : Kind::Continue;
      return advance() && expect_end() && add(n, out);
    }
    if (name == "for") return for_statement(n, out);
    if (name == "if") return if_statement(n, out);
    if (name == "set") return set_statement(n, out);
    if (name == "macro") {
      n.kind = Kind::Macro;
      return advance() && take_name(&n.name) && parameters(&n) && expect_end() && macro_body("endmacro", &n) && add(n, out);
    }
    if (name == "call") {
      n.kind = Kind::CallBlock;
      Node caller = node(Kind::Macro);
      if (!name_id("caller", &caller.name) || !advance() || (is_op(op('(')) && !parameters(&caller)) || !expression(&n.a) || !expect_end()) return false;
      if (program_.nodes[n.a].kind != Kind::Call) return fail("call needs a call");
      return macro_body("endcall", &caller) && add(caller, &n.b) && add(n, out);
    }
    if (name == "filter") {
      n.kind = Kind::FilterBlock;
      return advance() && block_filters(&n.b) && expect_end() && block_to("endfilter", true, &n.c) && add(n, out);
    }
    if (name == "with") {
      n.kind = Kind::With;
      List<uint32_t> items(allocator_);
      if (!advance()) return false;
      while (token_.type != Token::End) {
        Node set = node(Kind::Set);
        uint32_t id;
        // (one name at a time: the commas are between the assignments)
        Node variable = node(Kind::Name);
        if (!take_name(&variable.name) || !add(variable, &set.a) || !expect(op('=')) || !expression(&set.b) || !add(set, &id) || !items.push_back(id)) return false;
        if (token_.type != Token::End && !expect(op(','))) return false;
      }
      return range(items, &n) && block_to("endwith", false, &n.c) && add(n, out);
    }
    if (name == "do") {
      n.kind = Kind::Do;
      return advance() && tuple(true, false, StringView(), &n.a) && expect_end() && add(n, out);
    }
    return fail("unknown statement '", name, "'");
  }

  bool for_statement(Node n, uint32_t* out) {
    n.kind = Kind::For;
    if (!advance() || !target(false, &n.a) || !expect_name("in") || !tuple(false, false, "recursive", &n.b)) return false;
    if (is_name("if") && (!advance() || !expression(&n.c))) return false;
    if (is_name("recursive")) {
      n.op = 1;
      if (!advance()) return false;
    }
    StringView which;
    uint32_t block;
    ++loops_;
    const bool ok = expect_end() && body("else endfor", false, &block, &which);
    --loops_;
    if (!ok) return false;
    if (which == "else" && (!expect_end() || !body("endfor", true, &n.d, &which))) return false;
    n.first = program_.nodes[block].first;
    n.count = program_.nodes[block].count;
    return expect_end() && add(n, out);
  }

  bool if_statement(Node n, uint32_t* out) {
    n.kind = Kind::If;
    List<uint32_t> branches(allocator_);
    StringView which = "if";
    while (which != "endif") {
      Node branch = node(Kind::Branch);
      uint32_t id;
      const bool last = which == "else";
      if ((which == "if" && !advance()) || (!last && !tuple(true, false, StringView(), &branch.a)) || !expect_end()) return false;
      if (!body(last ? StringView("endif") : StringView("elif else endif"), false, &branch.b, &which) || !add(branch, &id) || !branches.push_back(id)) return false;
    }
    return expect_end() && range(branches, &n) && add(n, out);
  }

  bool set_statement(Node n, uint32_t* out) {
    if (!advance() || !target(true, &n.a)) return false;
    if (is_op(op('='))) {
      n.kind = Kind::Set;
      return advance() && tuple(true, false, StringView(), &n.b) && expect_end() && add(n, out);
    }
    n.kind = Kind::SetBlock;
    if (is_op(op('|')) && (!advance() || !block_filters(&n.b))) return false;
    return expect_end() && block_to("endset", true, &n.c) && add(n, out);
  }

  // name(...) | name ...: the filters a block's text goes through.
  bool block_filters(uint32_t* out) {
    if (!add(node(Kind::BlockInput), out) || !filter(out)) return false;
    while (is_op(op('|')))
      if (!advance() || !filter(out)) return false;
    return true;
  }

  // (a, b=1)
  bool parameters(Node* macro) {
    List<uint32_t> items(allocator_);
    if (!expect(op('('))) return false;
    while (!is_op(op(')'))) {
      Node parameter = node(Kind::Parameter);
      uint32_t id;
      if (!take_name(&parameter.name)) return false;
      if (is_op(op('=')) && (!advance() || !expression(&parameter.a))) return false;
      if (!add(parameter, &id) || !items.push_back(id)) [[unlikely]] return false;
      if (!is_op(op(')')) && !expect(op(','))) return false;
    }
    return advance() && range(items, macro);
  }
  bool macro_body(StringView end, Node* macro) {
    const uint32_t loops = loops_;
    loops_ = 0;      // (break does not reach out of a macro)
    const bool ok = block_to(end, false, &macro->b);
    loops_ = loops;
    return ok;
  }

  allocators::IAllocator& allocator_;
  StringView source_;
  Program& program_;
  String* error_;
  Position at_;
  Token token_;
  bool in_tag_ = false;
  bool failed_ = false;
  uint32_t depth_ = 0;
  uint32_t loops_ = 0;
  uint32_t error_line_ = 0;
  StringView message_, subject_, message_end_;
};

// ---- values of a render ------------------------------------------------------------------------------------------------------------------------------

// Hands out memory of another allocator up to a limit.
class LimitedMemory final : public allocators::IAllocator {
 public:
  LimitedMemory(allocators::IAllocator& source, uint64_t limit) : source_(source), left_(limit) {}
  void* allocate(uint64_t size) override {
    if (size == 0 || size > left_ || left_ - size < 2 * sizeof(Header)) [[unlikely]] return nullptr;
    const uint64_t whole = (size + sizeof(Header) + alignof(Header) - 1) & ~(uint64_t{alignof(Header)} - 1);
    void* memory = source_.allocate(whole);      // (a multiple of 16, so aligned to 16)
    if (!memory) [[unlikely]] return nullptr;
    left_ -= whole;
    return new (memory) Header{whole} + 1;
  }
  // Nothing here needs more than 16.
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return alignment <= alignof(Header) ? allocate(size) : nullptr; }
  void deallocate(void* memory) override {
    if (!memory) return;
    Header* header = static_cast<Header*>(memory) - 1;      // (what allocate() put in front)
    left_ += header->size;
    source_.deallocate(header);
  }

 private:
  struct alignas(16) Header {
    uint64_t size;
  };
  allocators::IAllocator& source_;
  uint64_t left_;
};

enum class Type : uint8_t {
  Undefined,      // text: the name that was not found; integer: the Type it was looked for in (0: a variable)
  None, Bool, Int, Float, Text,
  List, Tuple, Dict,
  Namespace,      // a dictionary whose members are attributes that `set` may change
  Loop,           // items[0]: what is gone through
  Macro,
  Function,       // integer: a FunctionId
  Method,         // text: its name; items[0]: what it belongs to
  Joiner,         // items[0]: the separator
  Cycler,         // items: what it goes through
};

struct Container;

struct Item {
  Item() = default;
  Item(Type t, int64_t i) : type(t), integer(i) {}
  Item(Type t, Container* c) : type(t), container(c) {}
  explicit Item(double d) : type(Type::Float), number(d) {}
  explicit Item(TextPointer t) : type(Type::Text), text(util::move(t)) {}
  static Item none() { return Item(Type::None, int64_t{0}); }
  static Item boolean(bool b) { return Item(Type::Bool, int64_t{b}); }
  static Item whole(int64_t i) { return Item(Type::Int, i); }

  bool is(Type t) const { return type == t; }
  bool is_text() const { return type == Type::Text; }
  bool is_dict() const { return type == Type::Dict; }
  bool is_sequence() const { return type == Type::List || type == Type::Tuple; }
  bool is_integral() const { return type == Type::Int || type == Type::Bool; }
  bool is_number() const { return is_integral() || type == Type::Float; }
  bool has_container() const { return type >= Type::List && type != Type::Function; }
  double as_number() const { return type == Type::Float ? number : static_cast<double>(integer); }
  StringView view() const { return text ? text->view() : StringView(); }

  Type type = Type::Undefined;
  union {
    int64_t integer = 0;          // Bool, Int and what Type says
    double number;                // Float
    Container* container;         // the types from List on; owned by the Renderer, which outlives every Item
  };
  TextPointer text;
};

struct Scope;

struct Container {
  explicit Container(allocators::IAllocator& allocator) : items(allocator), keys(allocator) {}
  List<Item> items;
  List<Item> keys;               // of a Dict or Namespace: as many as items
  Scope* scope = nullptr;        // Macro, Loop: where its body belongs
  uint32_t node = kNone;         // Macro, Loop: what it runs
  uint32_t level = 0;            // Loop: how many recursive loops it is in
  uint64_t at = 0;               // Loop, Cycler: the current item; Joiner: whether it was used
};

struct Variable {
  uint32_t name = kNone;
  Item value;
};

struct Scope {
  explicit Scope(allocators::IAllocator& allocator) : variables(allocator) {}
  List<Variable> variables;
  Scope* parent = nullptr;
  bool kept = false;             // a macro made in it may still use it
};

// What a call was given.
struct Arguments {
  explicit Arguments(allocators::IAllocator& allocator) : values(allocator), names(allocator) {}
  List<Item> values;
  List<Item> names;              // of each value; Undefined for those without one
};

// Something callable: its name, which one it is, its parameters (with spaces between; "*": it looks at the arguments itself) and how many must be given.
template <class Id>
struct Callable {
  StringView name;
  Id id;
  StringView parameters;
  uint32_t required = 0;
};
constexpr uint32_t kMaxParameters = 5;

template <class Id, uint64_t N>
const Callable<Id>* find_callable(const Callable<Id> (&table)[N], StringView name) {
  for (const Callable<Id>& entry : table)
    if (entry.name == name) return &entry;
  return nullptr;
}

enum class FunctionId : uint8_t { Range, Namespace, Dict, Raise, Now, Joiner, Cycler };
constexpr Callable<FunctionId> kFunctions[] = {
    {"range", FunctionId::Range, "start stop step", 1},
    {"namespace", FunctionId::Namespace, "*"},
    {"dict", FunctionId::Dict, "*"},
    {"raise_exception", FunctionId::Raise, "message", 1},
    {"strftime_now", FunctionId::Now, "format", 1},
    {"joiner", FunctionId::Joiner, "sep"},
    {"cycler", FunctionId::Cycler, "*"},
};

enum class TextMethod : uint8_t {
  Strip,
  LeftStrip,
  RightStrip,
  Split,
  RightSplit,
  SplitLines,
  StartsWith,
  EndsWith,
  Upper,
  Lower,
  Title,
  Capitalize,
  SwapCase,
  Replace,
  Join,
  Find,
  RightFind,
  Index,
  Count,
  IsDigit,
  IsAlpha,
  IsAlnum,
  IsSpace,
  IsUpper,
  IsLower,
  Format,
  RemovePrefix,
  RemoveSuffix,
  ZeroFill,
  Center,
  LeftJust,
  RightJust,
  Partition,
  RightPartition,
};
constexpr Callable<TextMethod> kTextMethods[] = {
    {"strip", TextMethod::Strip, "chars"},
    {"lstrip", TextMethod::LeftStrip, "chars"},
    {"rstrip", TextMethod::RightStrip, "chars"},
    {"split", TextMethod::Split, "sep maxsplit"},
    {"rsplit", TextMethod::RightSplit, "sep maxsplit"},
    {"splitlines", TextMethod::SplitLines, "keepends"},
    {"startswith", TextMethod::StartsWith, "prefix start end", 1},
    {"endswith", TextMethod::EndsWith, "suffix start end", 1},
    {"upper", TextMethod::Upper, ""},
    {"lower", TextMethod::Lower, ""},
    {"title", TextMethod::Title, ""},
    {"capitalize", TextMethod::Capitalize, ""},
    {"swapcase", TextMethod::SwapCase, ""},
    {"replace", TextMethod::Replace, "old new count", 2},
    {"join", TextMethod::Join, "iterable", 1},
    {"find", TextMethod::Find, "sub start end", 1},
    {"rfind", TextMethod::RightFind, "sub start end", 1},
    {"index", TextMethod::Index, "sub start end", 1},
    {"count", TextMethod::Count, "sub start end", 1},
    {"isdigit", TextMethod::IsDigit, ""},
    {"isnumeric", TextMethod::IsDigit, ""},
    {"isdecimal", TextMethod::IsDigit, ""},
    {"isalpha", TextMethod::IsAlpha, ""},
    {"isalnum", TextMethod::IsAlnum, ""},
    {"isspace", TextMethod::IsSpace, ""},
    {"isupper", TextMethod::IsUpper, ""},
    {"islower", TextMethod::IsLower, ""},
    {"format", TextMethod::Format, "*"},
    {"removeprefix", TextMethod::RemovePrefix, "prefix", 1},
    {"removesuffix", TextMethod::RemoveSuffix, "suffix", 1},
    {"zfill", TextMethod::ZeroFill, "width", 1},
    {"center", TextMethod::Center, "width fillchar", 1},
    {"ljust", TextMethod::LeftJust, "width fillchar", 1},
    {"rjust", TextMethod::RightJust, "width fillchar", 1},
    {"partition", TextMethod::Partition, "sep", 1},
    {"rpartition", TextMethod::RightPartition, "sep", 1},
};

enum class ListMethod : uint8_t { Append, Extend, Insert, Pop, Remove, Reverse, Index, Count, Copy, Clear };
constexpr Callable<ListMethod> kListMethods[] = {
    {"append", ListMethod::Append, "object", 1},
    {"extend", ListMethod::Extend, "iterable", 1},
    {"insert", ListMethod::Insert, "index object", 2},
    {"pop", ListMethod::Pop, "index"},
    {"remove", ListMethod::Remove, "value", 1},
    {"reverse", ListMethod::Reverse, ""},
    {"index", ListMethod::Index, "value", 1},
    {"count", ListMethod::Count, "value", 1},
    {"copy", ListMethod::Copy, ""},
    {"clear", ListMethod::Clear, ""},
};

enum class DictMethod : uint8_t { Items, Keys, Values, Get, Pop, SetDefault, Update, Copy, Clear };
constexpr Callable<DictMethod> kDictMethods[] = {
    {"items", DictMethod::Items, ""},           {"keys", DictMethod::Keys, ""},
    {"values", DictMethod::Values, ""},         {"get", DictMethod::Get, "key default", 1},
    {"pop", DictMethod::Pop, "key default", 1}, {"setdefault", DictMethod::SetDefault, "key default", 1},
    {"update", DictMethod::Update, "*"},        {"copy", DictMethod::Copy, ""},
    {"clear", DictMethod::Clear, ""},
};

enum class FilterId : uint8_t {
  Abs,
  Attr,
  Batch,
  Capitalize,
  Center,
  Default,
  DictSort,
  Escape,
  First,
  Float,
  Format,
  GroupBy,
  Indent,
  Int,
  Items,
  Join,
  Last,
  Length,
  List,
  Lower,
  Map,
  Max,
  Min,
  Reject,
  RejectAttr,
  Replace,
  Reverse,
  Round,
  Safe,
  Select,
  SelectAttr,
  Slice,
  Sort,
  String,
  Sum,
  Title,
  ToJson,
  Trim,
  Truncate,
  Unique,
  Upper,
  WordCount,
};
// (the parameters are those after the value itself)
constexpr Callable<FilterId> kFilters[] = {
    {"tojson", FilterId::ToJson, "ensure_ascii indent separators sort_keys"},      // (Hugging Face's, not Jinja's, whose first one is indent)
    {"trim", FilterId::Trim, "chars"},
    {"length", FilterId::Length, ""},
    {"count", FilterId::Length, ""},
    {"default", FilterId::Default, "default_value boolean"},
    {"d", FilterId::Default, "default_value boolean"},
    {"join", FilterId::Join, "d attribute"},
    {"string", FilterId::String, ""},
    {"safe", FilterId::Safe, ""},
    {"upper", FilterId::Upper, ""},
    {"lower", FilterId::Lower, ""},
    {"title", FilterId::Title, ""},
    {"capitalize", FilterId::Capitalize, ""},
    {"first", FilterId::First, ""},
    {"last", FilterId::Last, ""},
    {"list", FilterId::List, ""},
    {"int", FilterId::Int, "default base"},
    {"float", FilterId::Float, "default"},
    {"round", FilterId::Round, "precision method"},
    {"abs", FilterId::Abs, ""},
    {"replace", FilterId::Replace, "old new count", 2},
    {"reverse", FilterId::Reverse, ""},
    {"sort", FilterId::Sort, "reverse case_sensitive attribute"},
    {"unique", FilterId::Unique, "case_sensitive attribute"},
    {"map", FilterId::Map, "*"},
    {"select", FilterId::Select, "*"},
    {"reject", FilterId::Reject, "*"},
    {"selectattr", FilterId::SelectAttr, "*"},
    {"rejectattr", FilterId::RejectAttr, "*"},
    {"items", FilterId::Items, ""},
    {"dictsort", FilterId::DictSort, "case_sensitive by reverse"},
    {"batch", FilterId::Batch, "linecount fill_with", 1},
    {"slice", FilterId::Slice, "slices fill_with", 1},
    {"groupby", FilterId::GroupBy, "attribute default case_sensitive", 1},
    {"escape", FilterId::Escape, ""},
    {"e", FilterId::Escape, ""},
    {"forceescape", FilterId::Escape, ""},
    {"indent", FilterId::Indent, "width first blank"},
    {"min", FilterId::Min, "case_sensitive attribute"},
    {"max", FilterId::Max, "case_sensitive attribute"},
    {"sum", FilterId::Sum, "attribute start"},
    {"attr", FilterId::Attr, "name", 1},
    {"center", FilterId::Center, "width"},
    {"format", FilterId::Format, "*"},
    {"truncate", FilterId::Truncate, "length killwords end leeway"},
    {"wordcount", FilterId::WordCount, ""},
};

enum class TestId : uint8_t {
  Defined,
  Undefined,
  None,
  Text,
  Number,
  Integer,
  Float,
  Boolean,
  Mapping,
  Sequence,
  Iterable,
  Callable,
  True,
  False,
  Equal,
  NotEqual,
  Less,
  LessEqual,
  Greater,
  GreaterEqual,
  In,
  Same,
  Even,
  Odd,
  DivisibleBy,
  Lower,
  Upper,
};
constexpr Callable<TestId> kTests[] = {
    {"defined", TestId::Defined, ""},
    {"undefined", TestId::Undefined, ""},
    {"none", TestId::None, ""},
    {"string", TestId::Text, ""},
    {"number", TestId::Number, ""},
    {"integer", TestId::Integer, ""},
    {"float", TestId::Float, ""},
    {"boolean", TestId::Boolean, ""},
    {"mapping", TestId::Mapping, ""},
    {"sequence", TestId::Sequence, ""},
    {"iterable", TestId::Iterable, ""},
    {"callable", TestId::Callable, ""},
    {"true", TestId::True, ""},
    {"false", TestId::False, ""},
    {"equalto", TestId::Equal, "other", 1},
    {"eq", TestId::Equal, "other", 1},
    {"==", TestId::Equal, "other", 1},
    {"ne", TestId::NotEqual, "other", 1},
    {"!=", TestId::NotEqual, "other", 1},
    {"lt", TestId::Less, "other", 1},
    {"lessthan", TestId::Less, "other", 1},
    {"<", TestId::Less, "other", 1},
    {"le", TestId::LessEqual, "other", 1},
    {"<=", TestId::LessEqual, "other", 1},
    {"gt", TestId::Greater, "other", 1},
    {"greaterthan", TestId::Greater, "other", 1},
    {">", TestId::Greater, "other", 1},
    {"ge", TestId::GreaterEqual, "other", 1},
    {">=", TestId::GreaterEqual, "other", 1},
    {"in", TestId::In, "seq", 1},
    {"sameas", TestId::Same, "other", 1},
    {"even", TestId::Even, ""},
    {"odd", TestId::Odd, ""},
    {"divisibleby", TestId::DivisibleBy, "num", 1},
    {"lower", TestId::Lower, ""},
    {"upper", TestId::Upper, ""},
};

// ---- numbers -----------------------------------------------------------------------------------------------------------------------------------------

double floor_of(double v) {
  if (!(v > -4503599627370496.0 && v < 4503599627370496.0)) return v;      // (from 2^52 on there are no fractions; NaN stays)
  const double whole = static_cast<double>(static_cast<int64_t>(v));
  return whole > v ? whole - 1 : whole;
}

// The remainder of a / b with the sign of b, as Python's %. b is not 0.
double modulo(double a, double b) {
  if (a - a != 0 || b != b) return a - a + b;      // (infinite or not a number: not a number)
  const double size = b < 0 ? -b : b;
  double left = a < 0 ? -a : a;
  if (size - size == 0) {
    double step = size;
    while (step <= left / 2) step *= 2;
    for (; step >= size; step /= 2)      // (each subtraction is exact)
      if (left >= step) left -= step;
  }
  if (a < 0) left = -left;
  return left != 0 && (left < 0) != (b < 0) ? left + b : left;
}

// base ** exponent for doubles; false if the result is not a real number.
bool power(double base, double exponent, double* out) {
  if (floor_of(exponent) == exponent && exponent > -1025 && exponent < 1025) {
    if (base == 0 && exponent < 0) return false;
    double result = 1, square = base;
    for (uint32_t left = static_cast<uint32_t>(exponent < 0 ? -exponent : exponent); left; left >>= 1, square *= square)
      if (left & 1) result *= square;
    *out = exponent < 0 ? 1 / result : result;
    return true;
  }
  if (base <= 0) {
    *out = 0;
    return base == 0 && exponent > 0;
  }
  *out = base == 1 ? 1 : fmath::pow(base, exponent);
  return true;
}

// A number the way Python writes it: 1.0, 0.1, 1e-05, 1e+16, inf.
[[nodiscard]] bool append_float(double v, String* out) {
  if (v != v) return out->append("nan");
  if (v - v != 0) return out->append(v < 0 ? "-inf" : "inf");
  if (v == 0) return out->append(__builtin_signbit(v) ? "-0.0" : "0.0");
  if (v < 0 && !out->push_back('-')) [[unlikely]] return false;
  String text(out->allocator());
  script::number_to_string(v < 0 ? -v : v, &text);
  // JavaScript's form taken apart: v = 0.DIGITS * 10^point.
  char digits[32];
  uint32_t count = 0, zeros = 0;
  int32_t point = 0;
  bool fraction = false;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '.') {
      fraction = true;
    } else if (c == 'e') {
      int32_t exponent = 0;
      for (uint64_t k = i + 2; k < text.size(); ++k) exponent = exponent * 10 + (text[k] - '0');
      point += text[i + 1] == '-' ? -exponent : exponent;
      break;
    } else {
      if (count == 0 && c == '0') {
        point -= fraction;
        continue;
      }
      point += !fraction;
      if (c == '0') {
        ++zeros;
        continue;
      }
      for (; zeros; --zeros)
        if (count < sizeof digits) digits[count++] = '0';
      if (count < sizeof digits) digits[count++] = c;
    }
  }
  if (count == 0) [[unlikely]] return false;      // (no memory for `text`)
  const StringView all(digits, count);
  const int32_t exponent = point - 1;
  if (exponent < -4 || exponent >= 16) {
    const uint32_t size = static_cast<uint32_t>(exponent < 0 ? -exponent : exponent);
    return out->append(all.first(1)) && (count == 1 || (out->push_back('.') && out->append(all.substr(1)))) && out->append(exponent < 0 ? "e-" : "e+") &&
           (size >= 10 || out->push_back('0')) && out->append_uint(size);
  }
  if (point <= 0) {
    if (!out->append("0.")) [[unlikely]] return false;
    for (; point < 0; ++point)
      if (!out->push_back('0')) [[unlikely]] return false;
    return out->append(all);
  }
  const uint32_t whole = static_cast<uint32_t>(point);
  if (count > whole) return out->append(all.first(whole)) && out->push_back('.') && out->append(all.substr(whole));
  if (!out->append(all)) [[unlikely]] return false;
  for (uint32_t i = count; i < whole; ++i)
    if (!out->push_back('0')) [[unlikely]] return false;
  return out->append(".0");
}

constexpr uint32_t kMaxPlaces = 18;

// v (0 <= v < 2^63) with `places` (at most kMaxPlaces) digits after the point, rounded from its exact value, a tie to the even digit.
[[nodiscard]] bool append_fixed(double v, uint32_t places, String* out) {
  uint64_t whole = static_cast<uint64_t>(v), scale = 1;
  for (uint32_t i = 0; i < places; ++i) scale *= 10;
  const double scaled = (v - static_cast<double>(whole)) * 18446744073709551616.0;      // the fraction in 2^-64; exact unless it is tiny
  const uint64_t fraction = static_cast<uint64_t>(scaled);
  const bool more = static_cast<double>(fraction) != scaled;
  const unsigned __int128 product = static_cast<unsigned __int128>(fraction) * scale;
  uint64_t digits = static_cast<uint64_t>(product >> 64);
  const uint64_t rest = static_cast<uint64_t>(product), half = uint64_t{1} << 63;
  const bool odd = (places ? digits : whole) & 1;
  digits += rest > half || (rest == half && (more || odd));
  if (digits >= scale) {
    digits -= scale;
    ++whole;
  }
  if (!out->append_uint(whole)) [[unlikely]] return false;
  if (places == 0) return true;
  if (!out->push_back('.')) [[unlikely]] return false;
  for (scale /= 10; scale > 1 && digits < scale; scale /= 10)
    if (!out->push_back('0')) [[unlikely]] return false;
  return out->append_uint(digits);
}

StringView type_name(Type type) {
  switch (type) {
    case Type::Undefined: return "Undefined";
    case Type::None: return "NoneType";
    case Type::Bool: return "bool";
    case Type::Int: return "int";
    case Type::Float: return "float";
    case Type::Text: return "str";
    case Type::List: return "list";
    case Type::Tuple: return "tuple";
    case Type::Dict: return "dict";
    case Type::Namespace: return "Namespace";
    case Type::Loop: return "LoopContext";
    case Type::Macro: return "Macro";
    case Type::Function: return "function";
    case Type::Method: return "method";
    case Type::Joiner: return "Joiner";
    case Type::Cycler: return "Cycler";
  }
  return "";
}

// ---- rendering ---------------------------------------------------------------------------------------------------------------------------------------

template <class Program>
class Renderer {
 public:
  Renderer(const Program& program, allocators::IAllocator& allocator, const TemplateClock& now, String* out)
      : program_(program),
        memory_(allocator, ChatTemplate::kMaxMemory),
        now_(now),
        out_(out),
        containers_(memory_),
        scopes_(memory_),
        free_scopes_(memory_),
        letters_(memory_) {}

  bool run(const Value& variables) {
    scope_ = new_scope(nullptr);
    if (!scope_) [[unlikely]] return false;
    // (only what the template mentions)
    for (uint32_t i = 0; i < program_.names.count(); ++i) {
      const Value& value = variables.get(program_.name(i));
      Item item;
      if (value.defined() && (!convert(value, 0, &item) || !define(scope_, i, util::move(item)))) [[unlikely]] return false;
    }
    return run_block(program_.root) == Flow::Next;
  }
  void report(String* error) const {
    if (!error) return;
    error->clear();
    if (!raised_ && error_line_) (void)(error->append("line ") && error->append_uint(error_line_) && error->append(": "));
    (void)error->append(failed_ && !message_.empty() ? message_.view() : StringView("out of memory"));
  }

 private:
  enum class Flow : uint8_t { Next, Break, Continue, Failed };

  // ---- limits and errors

  // Remembers the first error. Returning false without one means that memory ran out.
  bool fail(StringView a, StringView b = StringView(), StringView c = StringView(), StringView d = StringView(), StringView e = StringView(), StringView f = StringView()) {
    if (failed_) return false;
    failed_ = true;
    for (StringView part : {a, b, c, d, e, f}) {
      const uint64_t room = kMaxMessage - message_.size();
      if (!message_.append(part.first(part.size() < room ? part.size() : room))) [[unlikely]] break;
    }
    return false;
  }
  // Counts work, so that no template runs for long.
  bool step(uint64_t count = 1) {
    steps_ += count < ChatTemplate::kMaxSteps ? count : ChatTemplate::kMaxSteps;
    return steps_ <= ChatTemplate::kMaxSteps || fail("the template takes too many steps");
  }
  bool work(uint64_t bytes) { return step(bytes / 64); }
  struct Nesting {
    explicit Nesting(uint32_t* depth) : depth_(depth) { ++*depth_; }
    ~Nesting() { --*depth_; }
    Nesting(const Nesting&) = delete;
    uint32_t* depth_;
  };

  // ---- making values

  Container* new_container() {
    UniquePointer<Container> made = UniquePointer<Container>::make(memory_, memory_);
    Container* container = made.get();
    return container && containers_.push_back(util::move(made)) ? container : nullptr;
  }
  // An empty one of `type`; *container is it.
  bool make(Type type, Item* out, Container** container) {
    *container = new_container();
    if (!*container) [[unlikely]] return false;
    *out = Item(type, *container);
    return true;
  }
  bool make_text(String&& text, Item* out) {
    const uint64_t size = text.size();
    TextPointer made = TextPointer::make(memory_, util::move(text));
    if (!made || !work(size)) [[unlikely]] return false;
    *out = Item(util::move(made));
    return true;
  }
  bool make_text(StringView text, Item* out) {
    if (text.size() == 1 && static_cast<uint8_t>(text[0]) < 0x80) return letter(text[0], out);
    String copy(memory_);
    return copy.assign(text) && make_text(util::move(copy), out);
  }
  // A text of one ASCII character: shared, as going through a text makes many.
  bool letter(char c, Item* out) {
    if (letters_.count() == 0 && !letters_.resize(128)) [[unlikely]] return false;
    Item& kept = letters_[static_cast<uint8_t>(c) & 127];
    if (!kept.is_text()) {
      String text(memory_);
      if (!text.push_back(c)) [[unlikely]] return false;
      TextPointer made = TextPointer::make(memory_, util::move(text));
      if (!made) [[unlikely]] return false;
      kept = Item(util::move(made));
    }
    *out = kept;
    return true;
  }
  // What a lookup of `name` that found nothing gives.
  static Item missing(const TextPointer& name, Type where) {
    Item item;
    item.text = name;
    item.integer = static_cast<int64_t>(where);
    return item;
  }
  bool undefined(const Item& item) {
    if (!item.text) return fail("a value is undefined");
    if (item.integer == 0) return fail("'", item.view(), "' is undefined");
    return fail("'", type_name(static_cast<Type>(item.integer)), " object' has no attribute '", item.view(), "'");
  }

  bool convert(const Value& value, uint32_t depth, Item* out) {
    if (depth > kMaxValueDepth) return fail("a variable is nested too deeply");
    if (!step()) return false;
    switch (value.kind()) {
      case Value::Kind::Undefined: *out = Item(); return true;
      case Value::Kind::Null: *out = Item::none(); return true;
      case Value::Kind::Bool: *out = Item::boolean(value.as_bool()); return true;
      case Value::Kind::Int: *out = Item::whole(value.as_int()); return true;
      case Value::Kind::Float: *out = Item(value.as_number()); return true;
      case Value::Kind::Text: return make_text(value.as_text(), out);
      case Value::Kind::Array:
      case Value::Kind::Object: break;
    }
    Container* container;
    if (!make(value.is_array() ? Type::List : Type::Dict, out, &container)) [[unlikely]] return false;
    for (uint64_t i = 0; i < value.size(); ++i) {
      Item item, key;
      if (!convert(value.at(i), depth + 1, &item) || !container->items.push_back(util::move(item))) [[unlikely]] return false;
      if (value.is_object() && (!make_text(value.key_at(i), &key) || !container->keys.push_back(util::move(key)))) [[unlikely]] return false;
    }
    return true;
  }

  // ---- scopes

  Scope* new_scope(Scope* parent) {
    if (free_scopes_.count()) {
      Scope* scope = free_scopes_[free_scopes_.count() - 1];
      (void)free_scopes_.remove_at(free_scopes_.count() - 1);
      scope->parent = parent;
      return scope;
    }
    UniquePointer<Scope> made = UniquePointer<Scope>::make(memory_, memory_);
    Scope* scope = made.get();
    if (!scope || !scopes_.push_back(util::move(made))) [[unlikely]] return nullptr;
    scope->parent = parent;
    return scope;
  }
  // Makes a scope the current one while it exists.
  struct Scoped {
    Scoped(Renderer* renderer, Scope* parent) : renderer_(*renderer), before_(renderer->scope_), scope(renderer->new_scope(parent)) {
      if (scope) renderer_.scope_ = scope;
    }
    ~Scoped() {
      renderer_.scope_ = before_;
      if (!scope || scope->kept) return;
      scope->variables.clear();
      (void)renderer_.free_scopes_.push_back(scope);      // (if that fails it is only not used again)
    }
    Scoped(const Scoped&) = delete;
    Renderer& renderer_;
    Scope* before_;
    Scope* scope;
  };
  // The current scope and those around it stay as they are for a macro.
  void keep_scopes() {
    for (Scope* scope = scope_; scope && !scope->kept; scope = scope->parent) scope->kept = true;
  }
  static bool define(Scope* scope, uint32_t name, Item&& value) {
    for (Variable& variable : scope->variables)
      if (variable.name == name) {
        variable.value = util::move(value);
        return true;
      }
    return scope->variables.push_back(Variable{name, util::move(value)});
  }
  Item lookup(uint32_t name) const {
    for (const Scope* scope = scope_; scope; scope = scope->parent)
      for (const Variable& variable : scope->variables)
        if (variable.name == name) return variable.value;
    const Callable<FunctionId>* function = find_callable(kFunctions, program_.name(name));
    return function ? Item(Type::Function, static_cast<int64_t>(function->id)) : missing(program_.names[name], Type::Undefined);
  }
  // Puts `value` where a target of `set` or `for` says.
  bool assign(uint32_t target, const Item& value) {
    const Node& n = program_.nodes[target];
    if (n.kind == Kind::Name) return define(scope_, n.name, Item(value));
    if (n.kind == Kind::Attribute) {
      const Item space = lookup(program_.nodes[n.a].name);
      if (!space.is(Type::Namespace)) return fail("only the attributes of a namespace can be set");
      return dict_set(space.container, Item(program_.names[n.name]), value);
    }
    Container* parts;
    if (!sequence(value, &parts)) return false;
    if (parts->items.count() != n.count) return fail(parts->items.count() < n.count ? "not enough values to unpack" : "too many values to unpack");
    for (uint32_t i = 0; i < n.count; ++i) {
      const Item part = parts->items[i];
      if (!assign(program_.child(n, i), part)) return false;
    }
    return true;
  }

  // ---- what values are

  static bool truthy(const Item& item) {
    switch (item.type) {
      case Type::Undefined:
      case Type::None: return false;
      case Type::Bool:
      case Type::Int: return item.integer != 0;
      case Type::Float: return item.number != 0;
      case Type::Text: return !item.view().empty();
      case Type::List:
      case Type::Tuple:
      case Type::Dict: return item.container->items.count() != 0;
      default: return true;
    }
  }
  bool length(const Item& item, uint64_t* out) {
    *out = 0;
    if (item.is(Type::Undefined)) return true;
    if (item.is_text()) *out = item.text->length;
    else if (item.is_sequence() || item.is_dict()) *out = item.container->items.count();
    else if (item.is(Type::Loop)) *out = item.container->items[0].container->items.count();
    else return fail("object of type '", type_name(item.type), "' has no len()");
    return true;
  }
  // What going through `item` gives: the characters of a text, the keys of a dictionary. The container of a list itself, not to be changed.
  bool sequence(const Item& item, Container** out) {
    if (item.is_sequence()) {
      *out = item.container;
      return true;
    }
    if (!item.is(Type::Undefined) && !item.is_text() && !item.is_dict()) return fail("'", type_name(item.type), "' object is not iterable");
    *out = new_container();
    if (!*out) [[unlikely]] return false;
    if (item.is_dict()) return append_items(item.container->keys, &(*out)->items);
    for (uint64_t at = 0; item.is_text() && at < item.view().size();) {      // (nothing for an undefined one)
      const uint64_t start = at;
      next_code(item.view(), &at);
      Item part;
      if (!step() || !make_text(item.view().substr(start, at - start), &part) || !(*out)->items.push_back(util::move(part))) return false;
    }
    return true;
  }
  bool append_items(const List<Item>& from, List<Item>* to) { return step(from.count() / 4) && to->append(from.view()); }

  bool equal(const Item& a, const Item& b, bool* out, uint32_t depth = 0) {
    *out = false;
    if (a.is_number() && b.is_number()) {
      *out = a.is_integral() && b.is_integral() ? a.integer == b.integer : a.as_number() == b.as_number();
      return true;
    }
    if (a.type != b.type) return true;
    if (a.is_text()) {
      *out = a.text == b.text || a.view() == b.view();
      return a.view().size() != b.view().size() || work(a.view().size());
    }
    if (!a.has_container()) {
      *out = !a.is(Type::Function) || a.integer == b.integer;      // (None; anything undefined equals anything undefined)
      return true;
    }
    if (a.container == b.container) {
      *out = true;
      return true;
    }
    if ((!a.is_sequence() && !a.is_dict()) || a.container->items.count() != b.container->items.count()) return true;
    if (depth > kMaxValueDepth) return fail("values nested too deeply to compare");
    for (uint64_t i = 0; i < a.container->items.count(); ++i) {
      uint64_t at = i;
      if (!step() || (a.is_dict() && !dict_find(b.container, a.container->keys[i], &at))) return false;
      if (at == kNowhere) {
        *out = false;
        return true;
      }
      if (!equal(a.container->items[i], b.container->items[at], out, depth + 1)) return false;
      if (!*out) return true;
    }
    *out = true;
    return true;
  }
  // -1, 0 or 1 as a is before, the same as or after b; 2 if they have no order (NaN). An error for what Python does not compare.
  bool order(const Item& a, const Item& b, int* out, uint32_t depth = 0) {
    if (a.is_integral() && b.is_integral()) {
      *out = (a.integer > b.integer) - (a.integer < b.integer);
      return true;
    }
    if (a.is_number() && b.is_number()) {
      const double x = a.as_number(), y = b.as_number();
      *out = x != x || y != y ? 2 : (x > y) - (x < y);
      return true;
    }
    if (a.is_text() && b.is_text()) {
      *out = a.view().compare(b.view());
      return work(a.view().size() < b.view().size() ? a.view().size() : b.view().size());
    }
    if (a.is(Type::Undefined)) return undefined(a);
    if (b.is(Type::Undefined)) return undefined(b);
    if (!a.is_sequence() || a.type != b.type) return fail("'", type_name(a.type), "' and '", type_name(b.type), "' cannot be compared");
    if (depth > kMaxValueDepth) return fail("values nested too deeply to compare");
    const List<Item>&x = a.container->items, &y = b.container->items;
    for (uint64_t i = 0; i < x.count() && i < y.count(); ++i) {
      bool same;
      if (!step() || !equal(x[i], y[i], &same, depth + 1)) return false;
      if (!same) return order(x[i], y[i], out, depth + 1);
    }
    *out = (x.count() > y.count()) - (x.count() < y.count());
    return true;
  }
  bool contains(const Item& where, const Item& what, bool* out) {
    *out = false;
    uint64_t at;
    if (where.is_text()) {
      if (what.is(Type::Undefined)) return undefined(what);
      if (!what.is_text()) return fail("'in <string>' requires string as left operand, not ", type_name(what.type));
      if (!find(where.view(), what.view(), 0, &at)) return false;
      *out = at != kNowhere;
      return true;
    }
    if (where.is_dict()) {
      if (!dict_find(where.container, what, &at)) return false;
      *out = at != kNowhere;
      return true;
    }
    if (where.is(Type::Undefined)) return true;
    if (!where.is_sequence()) return fail("argument of type '", type_name(where.type), "' is not iterable");
    for (uint64_t i = 0; i < where.container->items.count() && !*out; ++i)
      if (!step() || !equal(where.container->items[i], what, out)) return false;
    return true;
  }

  // ---- dictionaries

  bool hashable(const Item& key, uint32_t depth = 0) {
    if (key.is(Type::List) || key.is_dict() || depth > kMaxValueDepth) return fail("unhashable type: '", type_name(key.type), "'");
    if (key.is(Type::Tuple))
      for (const Item& part : key.container->items)
        if (!step() || !hashable(part, depth + 1)) return false;
    return true;
  }
  bool dict_find(const Container* dict, const Item& key, uint64_t* at) {
    *at = kNowhere;
    if (!hashable(key) || !step(dict->keys.count() / 8)) return false;
    for (uint64_t i = 0; i < dict->keys.count(); ++i) {
      const Item& here = dict->keys[i];
      bool same;
      if (key.is_text() ? !here.is_text() || here.view().size() != key.view().size() : here.is_text()) continue;
      if (!equal(here, key, &same)) return false;
      if (!same) continue;
      *at = i;
      return true;
    }
    return true;
  }
  bool dict_set(Container* dict, const Item& key, const Item& value) {
    uint64_t at;
    if (!dict_find(dict, key, &at)) return false;
    if (at != kNowhere) {
      dict->items[at] = value;
      return true;
    }
    return dict->items.push_back(value) && dict->keys.push_back(key);
  }
  bool dict_update(Container* dict, const Item& from) {
    if (from.is_dict()) {
      for (uint64_t i = 0; i < from.container->items.count(); ++i) {
        const Item key = from.container->keys[i], value = from.container->items[i];      // (copies: `from` may be `dict`)
        if (!step() || !dict_set(dict, key, value)) return false;
      }
      return true;
    }
    Container* pairs;
    if (!sequence(from, &pairs)) return false;
    for (uint64_t i = 0; i < pairs->items.count(); ++i) {
      const Item entry = pairs->items[i];
      Container* pair;
      if (!step() || !sequence(entry, &pair)) return false;
      if (pair->items.count() != 2) return fail("a dictionary is made of pairs");
      const Item key = pair->items[0], value = pair->items[1];
      if (!dict_set(dict, key, value)) return false;
    }
    return true;
  }
  // namespace(...), dict(...) and update(...).
  bool dict_fill(Container* dict, const Arguments& arguments) {
    for (uint64_t i = 0; i < arguments.values.count(); ++i) {
      const Item& name = arguments.names[i];
      if (!(name.is_text() ? dict_set(dict, name, arguments.values[i]) : dict_update(dict, arguments.values[i]))) return false;
    }
    return true;
  }
  // The (key, value) pairs.
  bool dict_items(const Container* dict, Item* out) {
    Container* list;
    if (!make(Type::List, out, &list)) [[unlikely]] return false;
    for (uint64_t i = 0; i < dict->items.count(); ++i) {
      Item pair;
      if (!step() || !make_pair(dict->keys[i], dict->items[i], &pair) || !list->items.push_back(util::move(pair))) return false;
    }
    return true;
  }
  bool make_pair(const Item& a, const Item& b, Item* out) {
    Container* pair;
    return make(Type::Tuple, out, &pair) && pair->items.push_back(a) && pair->items.push_back(b);
  }
  bool copy_list(const List<Item>& items, Type type, Item* out) {
    Container* list;
    return make(type, out, &list) && append_items(items, &list->items);
  }

  // ---- values as text

  // str(item)
  bool append_text(const Item& item, String* out) {
    if (item.is(Type::Undefined)) return true;
    if (item.is_text()) return work(item.view().size()) && out->append(item.view());
    return append_repr(item, out, 0);
  }
  // repr(item)
  bool append_repr(const Item& item, String* out, uint32_t depth) {
    if (!step()) return false;
    switch (item.type) {
      case Type::Undefined: return out->append("Undefined");
      case Type::None: return out->append("None");
      case Type::Bool: return out->append(item.integer ? "True" : "False");
      case Type::Int: return out->append_int(item.integer);
      case Type::Float: return append_float(item.number, out);
      case Type::Text: return append_quoted(item.view(), out);
      case Type::List:
      case Type::Tuple:
      case Type::Dict:
      case Type::Namespace: break;
      default: return out->push_back('<') && out->append(type_name(item.type)) && out->push_back('>');
    }
    if (depth > kMaxValueDepth) return fail("a value nested too deeply to write");
    const bool named = item.is_dict() || item.is(Type::Namespace);
    const uint64_t count = item.container->items.count();
    if (item.is(Type::Namespace) && !out->append("<Namespace ")) [[unlikely]] return false;
    if (!out->push_back(named ? '{' : item.is(Type::List) ? '[' : '(')) [[unlikely]] return false;
    for (uint64_t i = 0; i < count; ++i) {
      if (i && !out->append(", ")) [[unlikely]] return false;
      if (named && (!append_repr(item.container->keys[i], out, depth + 1) || !out->append(": "))) return false;
      if (!append_repr(item.container->items[i], out, depth + 1)) return false;
    }
    if (item.is(Type::Tuple) && count == 1 && !out->push_back(',')) [[unlikely]] return false;
    return out->push_back(named ? '}' : item.is(Type::List) ? ']' : ')') && (!item.is(Type::Namespace) || out->push_back('>'));
  }
  bool append_hex(uint32_t code, uint32_t digits, String* out) {
    while (digits)
      if (!out->push_back("0123456789abcdef"[code >> (4 * --digits) & 15])) [[unlikely]] return false;
    return true;
  }
  // A text as Python shows it in a list.
  bool append_quoted(StringView text, String* out) {
    const char quote = text.contains('\'') && !text.contains('"') ? '"' : '\'';
    if (!work(text.size()) || !out->push_back(quote)) return false;
    for (uint64_t at = 0; at < text.size();) {
      const uint32_t code = next_code(text, &at);
      const char escape = code == '\n' ? 'n' : code == '\t' ? 't' : code == '\r' ? 'r' : code == '\\' ? '\\' : code == static_cast<uint8_t>(quote) ? quote : '\0';
      bool ok;
      if (escape) ok = out->push_back('\\') && out->push_back(escape);
      else if (is_printable(code)) ok = append_code(code, out);
      else if (code < 0x100) ok = out->append("\\x") && append_hex(code, 2, out);
      else if (code < 0x10000) ok = out->append("\\u") && append_hex(code, 4, out);
      else ok = out->append("\\U") && append_hex(code, 8, out);
      if (!ok) [[unlikely]] return false;
    }
    return out->push_back(quote);
  }
  // The text of `item` as an Item.
  bool as_text(const Item& item, Item* out) {
    if (item.is_text()) {
      *out = item;
      return true;
    }
    String text(memory_);
    return append_text(item, &text) && make_text(util::move(text), out);
  }

  struct Json {
    explicit Json(allocators::IAllocator& allocator) : indent(allocator), between(allocator), after_key(allocator) {}
    String indent;                 // of one level
    bool lines = false;            // each item on a line of its own
    String between, after_key;
    bool ascii = false, sorted = false;
  };
  bool json_text(StringView text, bool ascii, String* out) {
    if (!work(text.size()) || !out->push_back('"')) return false;
    for (uint64_t at = 0; at < text.size();) {
      const uint32_t code = next_code(text, &at);
      const char escape = code == '\n'   ? 'n'
                          : code == '\t' ? 't'
                          : code == '\r' ? 'r'
                          : code == '\b' ? 'b'
                          : code == '\f' ? 'f'
                          : code == '\\' ? '\\'
                          : code == '"'  ? '"'
                                         : '\0';
      bool ok;
      if (escape) ok = out->push_back('\\') && out->push_back(escape);
      else if (code >= 0x20 && (!ascii || code < 0x7F)) ok = append_code(code, out);
      else if (code < 0x10000) ok = out->append("\\u") && append_hex(code, 4, out);
      else ok = out->append("\\u") && append_hex(0xD7C0 + (code >> 10), 4, out) && out->append("\\u") && append_hex(0xDC00 + (code & 0x3FF), 4, out);
      if (!ok) [[unlikely]] return false;
    }
    return out->push_back('"');
  }
  bool json_line(const Json& style, uint32_t depth, String* out) {
    if (!style.lines) return true;
    if (!out->push_back('\n')) [[unlikely]] return false;
    for (uint32_t i = 0; i < depth; ++i)
      if (!out->append(style.indent)) [[unlikely]] return false;
    return true;
  }
  bool json_number(double v, String* out) { return v != v ? out->append("NaN") : v - v != 0 ? out->append(v < 0 ? "-Infinity" : "Infinity") : append_float(v, out); }
  // json.dumps(item)
  bool append_json(const Item& item, const Json& style, uint32_t depth, String* out) {
    if (!step()) return false;
    switch (item.type) {
      case Type::None: return out->append("null");
      case Type::Bool: return out->append(item.integer ? "true" : "false");
      case Type::Int: return out->append_int(item.integer);
      case Type::Float: return json_number(item.number, out);
      case Type::Text: return json_text(item.view(), style.ascii, out);
      case Type::List:
      case Type::Tuple:
      case Type::Dict: break;
      case Type::Undefined:
        if (item.text) return undefined(item);
        [[fallthrough]];
      default: return fail("Object of type ", type_name(item.type), " is not JSON serializable");
    }
    if (depth > kMaxValueDepth) return fail("a value nested too deeply to write");
    const Container& c = *item.container;
    const uint64_t count = c.items.count();
    if (count == 0) return out->append(item.is_dict() ? "{}" : "[]");
    List<uint32_t> sorted(memory_);
    if (item.is_dict() && style.sorted && !sort_order(c.keys, false, &sorted)) return false;
    if (!out->push_back(item.is_dict() ? '{' : '[')) [[unlikely]] return false;
    for (uint64_t i = 0; i < count; ++i) {
      const uint64_t k = sorted.count() ? sorted[i] : i;
      if ((i && !out->append(style.between)) || !json_line(style, depth + 1, out)) [[unlikely]] return false;
      if (item.is_dict()) {
        const Item& key = c.keys[k];
        if (!key.is_text() && !key.is_number() && !key.is(Type::None)) return fail("keys must be str, int, float, bool or None, not ", type_name(key.type));
        const bool quote = !key.is_text();
        if ((quote && !out->push_back('"')) || !append_json(key, style, depth + 1, out) || (quote && !out->push_back('"')) || !out->append(style.after_key)) return false;
      }
      if (!append_json(c.items[k], style, depth + 1, out)) return false;
    }
    return json_line(style, depth, out) && out->push_back(item.is_dict() ? '}' : ']');
  }

  // ---- searching and cutting text

  // The first `needle` at or after `from`, or kNowhere.
  bool find(StringView text, StringView needle, uint64_t from, uint64_t* at) {
    *at = kNowhere;
    if (needle.size() > text.size() || from > text.size() - needle.size()) return true;
    if (needle.empty()) {
      *at = from;
      return true;
    }
    const uint64_t last = text.size() - needle.size();
    uint64_t compared = 0, i = from;
    for (; i <= last; ++i) {
      if (text[i] != needle[0]) continue;
      uint64_t same = 1;
      while (same < needle.size() && text[i + same] == needle[same]) ++same;
      compared += same;
      if (same == needle.size()) {
        *at = i;
        break;
      }
      if (compared >= 1 << 16) {      // (a text made so that every place nearly matches)
        if (!work(compared)) return false;
        compared = 0;
      }
    }
    return work(compared + i - from);
  }
  bool find_last(StringView text, StringView needle, uint64_t* at) {
    *at = kNowhere;
    if (needle.size() > text.size()) return true;
    uint64_t compared = 0;
    for (uint64_t i = text.size() - needle.size() + 1; i > 0; --i) {
      uint64_t same = 0;
      while (same < needle.size() && text[i - 1 + same] == needle[same]) ++same;
      compared += same + 1;
      if (same == needle.size()) {
        *at = i - 1;
        break;
      }
      if (compared >= 1 << 16) {
        if (!work(compared)) return false;
        compared = 0;
      }
    }
    return work(compared);
  }
  // Where character `index` (at most the length) starts.
  bool offset_of(const Text& text, uint64_t index, uint64_t* offset) {
    if (text.ascii() || index >= text.length) {
      *offset = index < text.length ? index : text.chars.size();
      return true;
    }
    uint64_t at = 0;
    for (uint64_t i = 0; i < index; ++i) next_code(text.view(), &at);
    *offset = at;
    return work(at);
  }
  // An index as Python takes it in a slice: from the end if negative, and never outside.
  static uint64_t clamp_index(int64_t index, uint64_t count) {
    const int64_t n = static_cast<int64_t>(count);
    if (index < 0) return index < -n ? 0 : static_cast<uint64_t>(index + n);
    return index < n ? static_cast<uint64_t>(index) : count;
  }
  // Characters start..end of `text` (either may be missing).
  bool clip(const Text& text, const Item* start, const Item* end, uint64_t* first, StringView* out) {
    int64_t a, b;
    if (!whole(start, 0, &a) || !whole(end, INT64_MAX, &b)) return false;
    *first = clamp_index(a, text.length);
    const uint64_t last = clamp_index(b, text.length);
    uint64_t from, to;
    if (a > static_cast<int64_t>(text.length) || last < *first) {
      *out = StringView();
      *first = kNowhere;      // (nothing is found there, not even "")
      return true;
    }
    if (!offset_of(text, *first, &from) || !offset_of(text, last, &to)) return false;
    *out = text.view().substr(from, to - from);
    return true;
  }
  // `text` without what is in `set` (blanks if null) at its ends.
  bool strip(StringView text, const Item* set, bool left, bool right, StringView* out) {
    const StringView chars = set ? set->view() : StringView();
    const auto drops = [&](uint32_t code) {
      if (!set) return is_space(code);
      for (uint64_t at = 0; at < chars.size();)
        if (next_code(chars, &at) == code) return true;
      return false;
    };
    uint64_t start = 0, end = text.size();
    while (left && start < end) {
      uint64_t next = start;
      if (!drops(next_code(text, &next))) break;
      start = next;
    }
    while (right && end > start) {
      uint64_t last = end - 1;
      while (last > start && end - last < 4 && (static_cast<uint8_t>(text[last]) & 0xC0) == 0x80) --last;
      uint64_t next = last;
      uint32_t code = next_code(text, &next);
      if (next != end) {      // (stray bytes: one at a time)
        last = end - 1;
        next = last;
        code = next_code(text, &next);
      }
      if (!drops(code)) break;
      end = last;
    }
    *out = text.substr(start, end - start);
    return work((text.size() - (end - start)) * (chars.size() + 1));
  }

  enum class Case : uint8_t { Lower, Upper, Swap, Capitalize, Title, HeadlineTitle };
  bool recase(StringView text, Case how, Item* out) {
    String result(memory_);
    if (!result.reserve(text.size())) [[unlikely]] return false;
    bool start = true;      // of a word
    for (uint64_t at = 0; at < text.size();) {
      const uint32_t code = next_code(text, &at), lower = to_lower(code), upper = to_upper(code);
      uint32_t c = lower;
      if (how == Case::Upper || (how == Case::Swap ? code == lower : start && how != Case::Lower)) c = upper;
      if (how == Case::Title) start = lower == upper;                                                           // str.title(): after anything that is no letter
      else if (how == Case::HeadlineTitle) start = is_space(code) || (code < 0x80 && StringView("-({[<").contains(static_cast<char>(code)));      // the filter
      else start = false;
      const bool sharp_s = how == Case::Upper && code == 0xDF;      // (the one common letter whose upper case is two)
      if (!(sharp_s ? result.append("SS") : append_code(c, &result))) [[unlikely]] return false;
    }
    return make_text(util::move(result), out);
  }
  static bool has_case(StringView text, bool want_upper) {
    bool any = false;
    for (uint64_t at = 0; at < text.size();) {
      const uint32_t code = next_code(text, &at);
      const bool upper = to_lower(code) != code, lower = to_upper(code) != code;
      if (want_upper ? lower : upper) return false;
      any |= upper || lower;
    }
    return any;
  }
  bool replace(StringView text, StringView from, StringView to, int64_t limit, Item* out) {
    String result(memory_);
    uint64_t done = 0, at = 0;
    for (; limit != 0; --limit) {
      if (!step() || !find(text, from, at, &at)) return false;
      if (at == kNowhere) break;
      if (!result.append(text.substr(done, at - done)) || !result.append(to)) [[unlikely]] return false;
      done = at + from.size();
      at = done;
      if (from.empty()) {      // ("" is found before every character and at the end)
        if (at == text.size()) break;
        next_code(text, &at);
      }
    }
    return result.append(text.substr(done)) && make_text(util::move(result), out);
  }
  bool push_text(StringView text, Container* list) {
    Item item;
    return step() && make_text(text, &item) && list->items.push_back(util::move(item));
  }
  // `limit` < 0: no limit.
  bool split(StringView text, const Item* separator, int64_t limit, bool from_right, Item* out) {
    Container* list;
    if (!make(Type::List, out, &list)) [[unlikely]] return false;
    if (separator && separator->view().empty()) return fail("empty separator");
    uint64_t at;
    if (separator && !from_right) {
      const StringView mark = separator->view();
      for (uint64_t start = 0;; start = at + mark.size()) {
        at = kNowhere;
        if (limit != 0 && !find(text, mark, start, &at)) return false;
        if (!push_text(at == kNowhere ? text.substr(start) : text.substr(start, at - start), list)) return false;
        if (at == kNowhere) return true;
        limit -= limit > 0;
      }
    }
    if (separator) {
      for (StringView rest = text;; rest = rest.first(at)) {
        at = kNowhere;
        if (limit != 0 && !find_last(rest, separator->view(), &at)) return false;
        if (!push_text(at == kNowhere ? rest : rest.substr(at + separator->view().size()), list)) return false;
        if (at == kNowhere) break;
        limit -= limit > 0;
      }
      return reverse(&list->items);
    }
    // At runs of blanks. Those at the far end stay if the limit is reached before.
    StringView rest;
    if (!strip(text, nullptr, !from_right, from_right, &rest)) return false;
    while (!rest.empty()) {
      StringView word = rest;
      if (limit != 0) {
        if (from_right) {
          uint64_t start = rest.size();
          while (start > 0 && !is_space(code_before(rest, start))) start = character_before(rest, start);
          word = rest.substr(start);
          if (!strip(rest.first(start), nullptr, false, true, &rest)) return false;
        } else {
          uint64_t end = 0, next = 0;
          while (next < rest.size() && !is_space(next_code(rest, &next))) end = next;
          word = rest.first(end);
          if (!strip(rest.substr(end), nullptr, true, false, &rest)) return false;
        }
        limit -= limit > 0;
      } else {
        rest = StringView();
      }
      if (!push_text(word, list)) return false;
    }
    return !from_right || reverse(&list->items);
  }
  // The start of the character that ends at `end` (> 0).
  static uint64_t character_before(StringView text, uint64_t end) {
    uint64_t start = end - 1;
    while (start > 0 && end - start < 4 && (static_cast<uint8_t>(text[start]) & 0xC0) == 0x80) --start;
    uint64_t next = start;
    next_code(text, &next);
    return next == end ? start : end - 1;
  }
  static uint32_t code_before(StringView text, uint64_t end) {
    uint64_t start = character_before(text, end);
    return next_code(text, &start);
  }
  static bool reverse(List<Item>* items) {
    for (uint64_t i = 0, k = items->count(); i + 1 < k; ++i) {
      --k;
      Item kept = util::move((*items)[i]);
      (*items)[i] = util::move((*items)[k]);
      (*items)[k] = util::move(kept);
    }
    return true;
  }
  // Takes the next line off *rest; with its end if `ends`.
  static bool next_line(StringView* rest, bool ends, StringView* line) {
    if (rest->empty()) return false;
    uint64_t size = 0;
    while (size < rest->size() && (*rest)[size] != '\n' && (*rest)[size] != '\r') ++size;
    uint64_t next = size;
    if (next < rest->size()) next += 1 + ((*rest)[size] == '\r' && next + 1 < rest->size() && (*rest)[next + 1] == '\n');
    *line = rest->first(ends ? next : size);
    *rest = rest->substr(next);
    return true;
  }
  // `text` with `fill` around it until it is `width` characters. align: '<', '>' or '^' ('=': after a sign). Python's centre puts the odd one where it does.
  bool pad(StringView text, uint64_t width, uint32_t fill, char align, bool odd_left, String* out) {
    uint64_t length = 0;
    for (uint64_t at = 0; at < text.size(); ++length) next_code(text, &at);
    const uint64_t total = width > length ? width - length : 0;
    if (!step(total / 8)) return false;
    const uint64_t left = align == '<' ? 0 : align == '^' ? total / 2 + (odd_left & total) : total;
    uint64_t sign = align == '=' && !text.empty() && (text[0] == '-' || text[0] == '+' || text[0] == ' ');
    if (!out->append(text.first(sign))) [[unlikely]] return false;
    for (uint64_t i = 0; i < left; ++i)
      if (!append_code(fill, out)) [[unlikely]] return false;
    if (!out->append(text.substr(sign))) [[unlikely]] return false;
    for (uint64_t i = left; i < total; ++i)
      if (!append_code(fill, out)) [[unlikely]] return false;
    return true;
  }

  // ---- arguments

  // An optional whole number.
  bool whole(const Item* item, int64_t fallback, int64_t* out) {
    *out = fallback;
    if (!item || item->is(Type::None)) return true;
    if (item->is(Type::Undefined)) return undefined(*item);
    if (!item->is_integral()) return fail("'", type_name(item->type), "' object cannot be interpreted as an integer");
    *out = item->integer;
    return true;
  }
  bool text_argument(const Item* item, StringView what) {
    if (item->is(Type::Undefined)) return undefined(*item);
    return item->is_text() || fail(what, " takes a str, not ", type_name(item->type));
  }
  static bool flag(const Item* item, bool fallback) { return item ? truthy(*item) : fallback; }
  static const Item* given(const Item* item) { return item && !item->is(Type::None) ? item : nullptr; }

  // Finds which argument belongs to which parameter. slots[i] is null for one that was not given.
  template <class Id>
  bool bind(const Callable<Id>& callable, const Arguments& arguments, const Item* (&slots)[kMaxParameters]) {
    for (const Item*& slot : slots) slot = nullptr;
    if (callable.parameters == "*") return true;
    uint64_t position = 0;
    for (uint64_t i = 0; i < arguments.values.count(); ++i) {
      const Item& name = arguments.names[i];
      StringView rest = callable.parameters, parameter;
      uint64_t at = 0;
      if (!name.is_text()) {
        at = position++;
        uint64_t before = at;
        while (before > 0 && rest.next_token(' ', &parameter)) --before;
        if (before > 0 || rest.empty()) return fail(callable.name, "() was given too many arguments");
      } else {
        while (rest.next_token(' ', &parameter) && parameter != name.view()) ++at;
        if (parameter != name.view()) return fail(callable.name, "() got an unexpected argument '", name.view(), "'");
      }
      if (at >= kMaxParameters || slots[at]) return fail(callable.name, "() got an argument twice");
      slots[at] = &arguments.values[i];
    }
    for (uint32_t i = 0; i < callable.required; ++i)
      if (!slots[i]) return fail(callable.name, "() is missing an argument");
    return true;
  }
  static bool push_argument(const Item& name, const Item& value, Arguments* out) { return out->values.push_back(value) && out->names.push_back(name); }
  // Evaluates the arguments of a call, filter or test.
  bool gather(const Node& n, Arguments* out) {
    bool named = false;
    for (uint32_t i = 0; i < n.count; ++i) {
      const Node& argument = program_.nodes[program_.child(n, i)];
      Item value, name;
      if (argument.kind == Kind::Keyword) {
        if (!evaluate(argument.a, &value)) return false;
        name = Item(program_.names[argument.name]);
        named = true;
      } else if (argument.kind == Kind::Splat) {
        if (!evaluate(argument.a, &value)) return false;
        if (argument.op == 2 && !value.is_dict()) return fail("what follows ** must be a dictionary");
        Container* items = value.container;
        if (argument.op == 1 && !sequence(value, &items)) return false;
        named |= argument.op == 2;
        for (uint64_t k = 0; k < items->items.count(); ++k) {
          if (argument.op == 2 && !items->keys[k].is_text()) return fail("keywords must be strings");
          if (!step() || !push_argument(argument.op == 2 ? items->keys[k] : Item(), items->items[k], out)) return false;
        }
        continue;
      } else {
        if (named) return fail("an argument without a name follows one with a name");
        if (!evaluate(program_.child(n, i), &value)) return false;
      }
      if (!push_argument(name, value, out)) [[unlikely]] return false;
    }
    return true;
  }

  // ---- lists

  // The order in which `keys` are sorted; equal ones stay in the order they are in. (A merge sort, from short runs to long ones.)
  bool sort_order(const List<Item>& keys, bool reversed, List<uint32_t>* out) {
    const uint64_t count = keys.count();
    List<uint32_t> other(memory_);
    if (!out->resize(count) || !other.resize(count)) [[unlikely]] return false;
    for (uint64_t i = 0; i < count; ++i) (*out)[i] = static_cast<uint32_t>(i);
    for (uint64_t run = 1; run < count; run *= 2) {
      if (!step(count)) return false;
      for (uint64_t start = 0; start < count; start += 2 * run) {
        const uint64_t middle = start + run < count ? start + run : count, end = middle + run < count ? middle + run : count;
        uint64_t a = start, b = middle;
        for (uint64_t to = start; to < end; ++to) {
          bool take_b = a == middle;
          if (!take_b && b < end) {
            int c;
            if (!order(keys[(*out)[b]], keys[(*out)[a]], &c)) return false;
            take_b = c == (reversed ? 1 : -1);
          }
          other[to] = (*out)[take_b ? b++ : a++];
        }
      }
      (void)out->view().copy_from(ArrayView<const uint32_t>(other.view()));
    }
    return true;
  }

  // What "a.b" (or a number) finds in `item`, as the attribute= of filters. Null: the item itself.
  bool follow(const Item& item, const Item* path, Item* out) {
    *out = item;
    if (!path) return true;
    if (!path->is_text()) return path->is_integral() ? subscript(item, *path, out) : fail("an attribute must be a name");
    StringView rest = path->view(), name;
    while (rest.next_token('.', &name)) {
      uint64_t number;
      Item key;
      const Item from = *out;
      if (name.parse_uint(&number) && number < 1 << 30) key = Item::whole(static_cast<int64_t>(number));
      else if (!make_text(name, &key)) return false;
      if (!subscript(from, key, out)) return false;
    }
    return true;
  }
  // What an item is compared by: its attribute, in lower case unless case counts.
  bool sort_key(const Item& item, const Item* path, bool case_sensitive, Item* out) {
    if (path && path->is_text() && path->view().contains(',')) {
      Container* parts;
      if (!make(Type::Tuple, out, &parts)) [[unlikely]] return false;
      StringView rest = path->view(), name;
      while (rest.next_token(',', &name)) {
        Item part, key;
        if (!make_text(name, &part) || !sort_key(item, &part, case_sensitive, &key) || !parts->items.push_back(util::move(key))) return false;
      }
      return true;
    }
    if (!follow(item, path, out)) return false;
    const Item found = *out;
    return case_sensitive || !found.is_text() || recase(found.view(), Case::Lower, out);
  }
  bool sort_keys(const List<Item>& items, const Item* path, bool case_sensitive, List<Item>* out) {
    for (const Item& item : items) {
      Item key;
      if (!step() || !sort_key(item, path, case_sensitive, &key) || !out->push_back(util::move(key))) return false;
    }
    return true;
  }
  // `items` put in the order of their keys, as a new list.
  bool sorted(const List<Item>& items, const List<Item>& keys, bool reversed, Item* out) {
    List<uint32_t> order(memory_);
    Container* list;
    if (!sort_order(keys, reversed, &order) || !make(Type::List, out, &list) || !list->items.reserve(items.count())) return items.count() == 0 && !failed_;
    for (uint32_t i : order)
      if (!list->items.push_back(items[i])) [[unlikely]] return false;
    return true;
  }

  // ---- formatting

  struct Format {
    uint32_t fill = ' ';
    char align = '\0', sign = '\0', type = '\0';
    bool zeros = false, commas = false;
    int64_t width = 0, places = -1;
  };
  // A number of a format, at most a million.
  static bool format_number(StringView text, uint64_t* at, int64_t* out) {
    bool any = false;
    for (*out = 0; *at < text.size() && is_digit(text[*at]) && *out < 100'000; ++*at, any = true) *out = *out * 10 + (text[*at] - '0');
    return any;
  }
  // One value as "%...d" or "{:...}" asks for.
  bool append_formatted(const Item& item, const Format& format, String* out) {
    String text(memory_);
    const char type = format.type;
    bool number = item.is_number();
    if (type == 's' || type == 'r' || (type == '\0' && (!number || item.is(Type::Bool)))) {
      if (!(type == 'r' ? append_repr(item, &text, 0) : append_text(item, &text))) return false;
      if (format.places >= 0) {
        uint64_t end = 0;
        for (int64_t i = 0; i < format.places && end < text.size(); ++i) next_code(text, &end);
        text.truncate(end);
      }
      number = false;
    } else if (!number) {
      return item.is(Type::Undefined) ? undefined(item) : fail("a format for numbers was given a value of type ", type_name(item.type));
    } else {
      const bool real = type == 'f' || type == 'F' || type == '%' || (type == '\0' && item.is(Type::Float));
      if (!real && item.is(Type::Float) && item.number - item.number != 0) return fail("cannot convert this float to an integer");
      const double v = type == '%' ? item.as_number() * 100 : item.as_number();
      const bool negative = item.is(Type::Float) ? __builtin_signbit(v) && (real || v <= -1) : item.integer < 0;
      if (negative) (void)text.push_back('-');
      else if (format.sign) (void)text.push_back(format.sign);
      const double size = v < 0 || (v == 0 && negative) ? -v : v;
      const uint64_t sign = text.size();
      if (real) {
        if (type == '\0' && format.places < 0) {
          if (!append_float(size, &text)) [[unlikely]] return false;
        } else if (v - v != 0) {
          if (!text.append(v != v ? "nan" : "inf")) [[unlikely]] return false;
        } else {
          if (type == '\0' || format.places > kMaxPlaces || size >= kInt64Limit) return fail("a number format that is not supported");
          if (!append_fixed(size, format.places < 0 ? 6 : static_cast<uint32_t>(format.places), &text)) [[unlikely]] return false;
        }
        if (type == '%' && !text.push_back('%')) [[unlikely]] return false;
      } else {
        if (!item.is_integral() && size >= kInt64Limit) return fail("a number that is too large");
        const uint64_t magnitude = !item.is_integral() ? static_cast<uint64_t>(size)
                                   : item.integer < 0  ? 0 - static_cast<uint64_t>(item.integer)
                                                       : static_cast<uint64_t>(item.integer);
        const uint32_t base = type == 'x' || type == 'X' ? 16 : type == 'o' ? 8 : type == 'b' ? 2 : 10;
        char digits[64];
        uint32_t count = 0;
        const StringView letters = type == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
        uint64_t left = magnitude;
        do {
          digits[count++] = letters[left % base];
          left /= base;
        } while (left);
        for (int64_t i = count; i < format.places; ++i)
          if (!text.push_back('0')) [[unlikely]] return false;
        while (count)
          if (!text.push_back(digits[--count])) [[unlikely]] return false;
      }
      if (format.commas) {
        uint64_t end = text.view().find('.');
        if (end == StringView::npos) end = text.size();
        for (; end > sign + 3; end -= 3)
          if (!text.insert(end - 3, ",")) [[unlikely]] return false;
      }
    }
    const char align = format.align ? format.align : format.zeros && number ? '=' : number ? '>' : '<';
    return pad(text, static_cast<uint64_t>(format.width), format.zeros && number && !format.align ? '0' : format.fill, align, false, out);
  }
  // "... %s ..." % values: a tuple, a dictionary for %(name)s, or one value.
  bool format_percent(StringView pattern, const Item& values, Item* out) {
    String text(memory_);
    uint64_t used = 0, at = 0;
    const uint64_t count = values.is(Type::Tuple) ? values.container->items.count() : 1;
    bool named = false;
    while (at < pattern.size()) {
      uint64_t mark = pattern.find('%', at);
      if (mark == StringView::npos) mark = pattern.size();
      if (!step() || !text.append(pattern.substr(at, mark - at))) return false;
      if (mark == pattern.size()) break;
      at = mark + 1;
      Format format;
      Item value;
      char c = '\0';
      if (pattern.try_get(at, &c) && c == '(') {
        uint64_t close = pattern.find(')', at);
        if (close == StringView::npos || !values.is_dict()) return fail("a format with names needs a dictionary");
        Item key;
        if (!make_text(pattern.substr(at + 1, close - at - 1), &key) || !subscript(values, key, &value)) return false;
        if (value.is(Type::Undefined)) return fail("a format names '", key.view(), "', which there is not");
        at = close + 1;
        named = true;
      }
      for (; pattern.try_get(at, &c) && StringView("-+ 0#").contains(c); ++at) {
        if (c == '-') format.align = '<';
        if (c == '+' || (c == ' ' && !format.sign)) format.sign = c;
        if (c == '0') format.zeros = true;
      }
      (void)format_number(pattern, &at, &format.width);
      if (pattern.try_get(at, &c) && c == '.') {
        ++at;
        (void)format_number(pattern, &at, &format.places);      // ("%.f" is "%.0f")
      }
      if (!pattern.try_get(at, &c)) return fail("incomplete format");
      ++at;
      if (c == '%') {
        if (!text.push_back('%')) [[unlikely]] return false;
        continue;
      }
      if (!StringView("srdiufFxXo").contains(c)) return fail("a format that is not supported: %", pattern.substr(at - 1, 1));
      if (!named) {
        if (used >= count) return fail("not enough arguments for format string");
        value = values.is(Type::Tuple) ? values.container->items[used] : values;
        ++used;
      }
      format.type = c == 'i' || c == 'u' ? 'd' : c;
      if (c == 's' || c == 'r') format.zeros = false;
      if (!format.align && !format.zeros) format.align = '>';
      if (!append_formatted(value, format, &text)) return false;
    }
    if (!named && used < count && !values.is_dict()) return fail("not all arguments converted during string formatting");
    return make_text(util::move(text), out);
  }
  // "{} {0} {name} {x.y[0]!r} {:>8.2f}".format(...)
  bool format_braces(StringView pattern, const Arguments& arguments, Item* out) {
    String text(memory_);
    uint64_t next = 0;
    for (uint64_t at = 0; at < pattern.size();) {
      const char c = pattern[at++];
      char after = '\0';
      (void)pattern.try_get(at, &after);
      if ((c == '{' || c == '}') && after == c) ++at;
      else if (c == '}') return fail("Single '}' encountered in format string");
      if (c != '{' || after == '{') {
        if (!text.push_back(c)) [[unlikely]] return false;
        continue;
      }
      const uint64_t close = pattern.find('}', at);
      if (close == StringView::npos) return fail("Single '{' encountered in format string");
      StringView field = pattern.substr(at, close - at), name = field, spec;
      at = close + 1;
      (void)field.split_once(':', &name, &spec);
      Format format;
      StringView conversion;
      if (name.split_once('!', &name, &conversion)) {
        if (conversion != "r" && conversion != "s") return fail("a conversion that is not supported: ", conversion);
        format.type = conversion[0];
      }
      uint64_t size = 0, index = 0;
      while (size < name.size() && name[size] != '.' && name[size] != '[') ++size;
      const StringView argument = name.first(size);
      StringView path = name.substr(size);
      Item value;
      bool found = false;
      if (argument.empty() || argument.parse_uint(&index)) {
        if (argument.empty()) index = next++;
        for (uint64_t i = 0; i < arguments.values.count() && !found; ++i) {
          if (arguments.names[i].is_text()) continue;
          found = index-- == 0;
          if (found) value = arguments.values[i];
        }
      } else {
        for (uint64_t i = 0; i < arguments.values.count() && !found; ++i) {
          found = arguments.names[i].is_text() && arguments.names[i].view() == argument;
          if (found) value = arguments.values[i];
        }
      }
      if (!step(1 + arguments.values.count() / 8)) return false;
      if (!found) return fail("format() was not given '", argument, "'");
      while (!path.empty()) {
        const bool bracket = path[0] == '[';
        uint64_t end = 1;
        while (end < path.size() && (bracket ? path[end] != ']' : path[end] != '.' && path[end] != '[')) ++end;
        if (end == 1 || (bracket && end == path.size())) return fail("a field name in a format string that is not valid");
        Item key;
        uint64_t number;
        const Item from = value;
        const StringView part = path.substr(1, end - 1);
        if (bracket && part.parse_uint(&number) && number < 1 << 30) key = Item::whole(static_cast<int64_t>(number));
        else if (!make_text(part, &key)) return false;
        if (!subscript(from, key, &value)) return false;
        if (value.is(Type::Undefined)) return undefined(value);
        path = path.substr(end + bracket);
      }
      if (!read_format(spec, &format) || !append_formatted(value, format, &text)) return false;
    }
    return make_text(util::move(text), out);
  }
  // [[fill]align][sign][0][width][,][.places][type]
  bool read_format(StringView spec, Format* out) {
    constexpr StringView kAligns = "<>^=";
    uint64_t at = 0;
    char c = '\0';
    if (!spec.empty()) {
      uint64_t second = 0;
      const uint32_t fill = next_code(spec, &second);
      if (spec.try_get(second, &c) && kAligns.contains(c)) {
        out->fill = fill;
        out->align = c;
        at = second + 1;
      } else if (kAligns.contains(spec[0])) {
        out->align = spec[0];
        at = 1;
      }
    }
    if (spec.try_get(at, &c) && (c == '+' || c == '-' || c == ' ')) {
      if (c != '-') out->sign = c;
      ++at;
    }
    if (spec.try_get(at, &c) && c == '0') {
      out->zeros = true;
      if (out->align) out->fill = out->fill == ' ' ? '0' : out->fill;
      ++at;
    }
    (void)format_number(spec, &at, &out->width);
    if (spec.try_get(at, &c) && c == ',') {
      out->commas = true;
      ++at;
    }
    if (spec.try_get(at, &c) && c == '.' && !format_number(spec, &++at, &out->places)) return fail("a format without its precision");
    if (spec.try_get(at, &c)) {
      if (!StringView("sdfFxXob%").contains(c)) return fail("a format that is not supported: ", spec);
      if (!out->type) out->type = c;
      ++at;
    }
    return at == spec.size() || fail("a format that is not supported: ", spec);
  }

  // ---- functions

  bool call_function(FunctionId id, const Arguments& arguments, Item* out) {
    const Item* a[kMaxParameters];
    for (const Callable<FunctionId>& entry : kFunctions)
      if (entry.id == id && !bind(entry, arguments, a)) return false;
    Container* made;
    switch (id) {
      case FunctionId::Range: {
        int64_t start, stop, stride;
        if (!whole(a[0], 0, &start) || !whole(a[1], 0, &stop) || !whole(a[2], 1, &stride)) return false;
        if (!a[1]) {
          stop = start;
          start = 0;
        }
        if (stride == 0) return fail("range() arg 3 must not be zero");
        uint64_t count = 0;
        if (stride > 0 ? start < stop : start > stop) {
          const uint64_t distance = stride > 0 ? static_cast<uint64_t>(stop) - static_cast<uint64_t>(start) : static_cast<uint64_t>(start) - static_cast<uint64_t>(stop);
          count = (distance - 1) / (stride > 0 ? static_cast<uint64_t>(stride) : 0 - static_cast<uint64_t>(stride)) + 1;
        }
        if (count > kMaxRange) return fail("range() is too long");
        if (!step(count / 4) || !make(Type::List, out, &made) || (count && !made->items.reserve(count))) return false;
        for (uint64_t i = 0; i < count; ++i)
          if (!made->items.push_back(Item::whole(static_cast<int64_t>(static_cast<uint64_t>(start) + i * static_cast<uint64_t>(stride))))) [[unlikely]] return false;
        return true;
      }
      case FunctionId::Namespace: return make(Type::Namespace, out, &made) && dict_fill(made, arguments);
      case FunctionId::Dict: return make(Type::Dict, out, &made) && dict_fill(made, arguments);
      case FunctionId::Raise: {
        Item message;
        if (!as_text(*a[0], &message)) return false;
        if (!failed_) raised_ = true;
        return fail(message.view());
      }
      case FunctionId::Now: return text_argument(a[0], "strftime_now()") && format_time(a[0]->view(), out);
      case FunctionId::Joiner: {
        Item separator;
        return (a[0] ? as_text(*a[0], &separator) : make_text(", ", &separator)) && make(Type::Joiner, out, &made) && made->items.push_back(separator);
      }
      case FunctionId::Cycler:
        if (arguments.values.count() == 0) return fail("at least one item has to be provided");
        return make(Type::Cycler, out, &made) && append_items(arguments.values, &made->items);
    }
    return false;
  }

  bool two_digits(int32_t value, char fill, String* out) { return (value >= 10 || fill == '\0' || out->push_back(fill)) && out->append_int(value); }
  bool format_time(StringView pattern, Item* out) {
    static constexpr StringView kDays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static constexpr StringView kMonths[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    static constexpr uint16_t kDaysBefore[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const TemplateClock& t = now_;
    const uint32_t month = static_cast<uint32_t>(t.month - 1) % 12, weekday = static_cast<uint32_t>(t.weekday) % 7;
    const bool leap = (t.year % 4 == 0 && t.year % 100 != 0) || t.year % 400 == 0;
    const int32_t day_of_year = kDaysBefore[month] + (leap && month > 1) + t.day, hour = t.hour % 12 ? t.hour % 12 : 12;
    String text(memory_);
    if (!work(pattern.size() * 8)) return false;
    for (uint64_t at = 0; at < pattern.size(); ++at) {
      char c = pattern[at];
      if (c != '%' || at + 1 == pattern.size()) {
        if (!text.push_back(c)) [[unlikely]] return false;
        continue;
      }
      const uint64_t start = at;
      c = pattern[++at];
      const bool plain = c == '-' && at + 1 < pattern.size();      // (%-d: without the leading zero)
      if (plain) c = pattern[++at];
      const char zero = plain ? '\0' : '0', blank = plain ? '\0' : ' ';
      const auto time = [&](bool seconds) {
        return two_digits(t.hour, '0', &text) && text.push_back(':') && two_digits(t.minute, '0', &text) &&
               (!seconds || (text.push_back(':') && two_digits(t.second, '0', &text)));
      };
      const auto date = [&] {
        return two_digits(t.month, '0', &text) && text.push_back('/') && two_digits(t.day, '0', &text) && text.push_back('/') && two_digits(t.year % 100, '0', &text);
      };
      bool ok;
      switch (c) {
        case 'Y': ok = text.append_int(t.year); break;
        case 'C': ok = two_digits(t.year / 100, zero, &text); break;
        case 'y': ok = two_digits(t.year % 100, zero, &text); break;
        case 'm': ok = two_digits(t.month, zero, &text); break;
        case 'd': ok = two_digits(t.day, zero, &text); break;
        case 'e': ok = two_digits(t.day, blank, &text); break;
        case 'H': ok = two_digits(t.hour, zero, &text); break;
        case 'k': ok = two_digits(t.hour, blank, &text); break;
        case 'I': ok = two_digits(hour, zero, &text); break;
        case 'l': ok = two_digits(hour, blank, &text); break;
        case 'M': ok = two_digits(t.minute, zero, &text); break;
        case 'S': ok = two_digits(t.second, zero, &text); break;
        case 'j': ok = (plain || day_of_year >= 100 || text.push_back('0')) && two_digits(day_of_year, zero, &text); break;
        case 'U': ok = two_digits((day_of_year + 6 - static_cast<int32_t>(weekday)) / 7, zero, &text); break;
        case 'W': ok = two_digits((day_of_year + 6 - static_cast<int32_t>((weekday + 6) % 7)) / 7, zero, &text); break;
        case 'w': ok = text.append_uint(weekday); break;
        case 'u': ok = text.append_uint(weekday ? weekday : 7); break;
        case 'p': ok = text.append(t.hour < 12 ? "AM" : "PM"); break;
        case 'A': ok = text.append(kDays[weekday]); break;
        case 'a': ok = text.append(kDays[weekday].first(3)); break;
        case 'B': ok = text.append(kMonths[month]); break;
        case 'b':
        case 'h': ok = text.append(kMonths[month].first(3)); break;
        case 'F': ok = text.append_int(t.year) && text.push_back('-') && two_digits(t.month, '0', &text) && text.push_back('-') && two_digits(t.day, '0', &text); break;
        case 'D':
        case 'x': ok = date(); break;
        case 'T':
        case 'X': ok = time(true); break;
        case 'R': ok = time(false); break;
        case 'c':
          ok = text.append(kDays[weekday].first(3)) && text.push_back(' ') && text.append(kMonths[month].first(3)) && text.push_back(' ') &&
               two_digits(t.day, ' ', &text) && text.push_back(' ') && time(true) && text.push_back(' ') && text.append_int(t.year);
          break;
        case 'f': ok = text.append("000000"); break;
        case 'z':
        case 'Z': ok = true; break;      // (a time without a zone)
        case 'n': ok = text.push_back('\n'); break;
        case 't': ok = text.push_back('\t'); break;
        case '%': ok = text.push_back('%'); break;
        default: ok = text.append(pattern.substr(start, at + 1 - start)); break;
      }
      if (!ok) [[unlikely]] return false;
    }
    return make_text(util::move(text), out);
  }

  // Calls whatever can be called.
  bool call(const Item& callee, const Arguments& arguments, Item* out) {
    switch (callee.type) {
      case Type::Function: return call_function(static_cast<FunctionId>(callee.integer), arguments, out);
      case Type::Macro: return call_macro(callee.container, arguments, out);
      case Type::Method: {
        const Item self = callee.container->items[0];
        return call_method(self, callee.view(), arguments, out);
      }
      case Type::Loop: {
        if (callee.container->scope == nullptr) return fail("the loop must have the 'recursive' marker to be called recursively");
        if (arguments.values.count() != 1) return fail("loop() takes what to go through");
        const Nesting nesting(&depth_);
        String text(memory_);
        String* const outer = out_;
        Scope* const before = scope_;
        const Container* const loop = callee.container;
        out_ = &text;
        scope_ = loop->scope;
        const Item over = arguments.values[0];
        const bool ok = run_loop(program_.nodes[loop->node], loop->node, over, loop->level + 1) == Flow::Next;
        out_ = outer;
        scope_ = before;
        return ok && make_text(util::move(text), out);
      }
      case Type::Joiner: {
        if (callee.container->at == 0) {
          callee.container->at = 1;
          return make_text(StringView(), out);
        }
        *out = callee.container->items[0];
        return true;
      }
      case Type::Undefined: return undefined(callee);
      default: return fail("'", type_name(callee.type), "' object is not callable");
    }
  }

  // A parameter that the template names but the macro does not have.
  bool define_extra(Scope* scope, StringView name, const Item& value) {
    const uint32_t id = program_.find_name(name);
    return id == kNone || define(scope, id, Item(value));
  }
  bool call_macro(const Container* macro, const Arguments& arguments, Item* out) {
    const Node& n = program_.nodes[macro->node];
    Scoped inner(this, macro->scope);
    if (!inner.scope) [[unlikely]] return false;
    Item extra, extra_named;
    Container *positional, *named;
    if (!make(Type::Tuple, &extra, &positional) || !make(Type::Dict, &extra_named, &named)) [[unlikely]] return false;
    uint64_t position = 0;
    for (uint64_t i = 0; i < arguments.values.count(); ++i) {
      const Item &name = arguments.names[i], &value = arguments.values[i];
      uint32_t parameter = kNone;
      if (!step(1 + n.count / 8)) return false;
      if (name.is_text()) {
        for (uint32_t k = 0; k < n.count && parameter == kNone; ++k) {
          const uint32_t id = program_.nodes[program_.child(n, k)].name;
          if (program_.name(id) == name.view()) parameter = id;
        }
        if (parameter == kNone && name.view() == "caller") {
          if (!define_extra(inner.scope, "caller", value)) [[unlikely]] return false;
          continue;
        }
      } else if (position < n.count) {
        parameter = program_.nodes[program_.child(n, static_cast<uint32_t>(position++))].name;
      }
      if (parameter != kNone) {
        for (const Variable& variable : inner.scope->variables)
          if (variable.name == parameter) return fail("macro '", program_.name(n.name), "' got the argument '", program_.name(parameter), "' twice");
        if (!define(inner.scope, parameter, Item(value))) [[unlikely]] return false;
        continue;
      }
      if (program_.find_name(name.is_text() ? "kwargs" : "varargs") == kNone) return fail("macro '", program_.name(n.name), "' was given an argument it does not take");
      if (!(name.is_text() ? dict_set(named, name, value) : positional->items.push_back(value))) return false;
    }
    for (uint32_t i = 0; i < n.count; ++i) {
      const Node& parameter = program_.nodes[program_.child(n, i)];
      bool set = false;
      for (const Variable& variable : inner.scope->variables) set |= variable.name == parameter.name;
      if (set) continue;
      Item value = missing(program_.names[parameter.name], Type::Undefined);
      if ((parameter.a != kNone && !evaluate(parameter.a, &value)) || !define(inner.scope, parameter.name, util::move(value))) return false;
    }
    if (!define_extra(inner.scope, "varargs", extra) || !define_extra(inner.scope, "kwargs", extra_named)) [[unlikely]] return false;
    return capture(n.b, out);
  }
  // Runs a block and gives what it wrote.
  bool capture(uint32_t block, Item* out) {
    String text(memory_);
    String* const outer = out_;
    out_ = &text;
    const bool ok = run_block(block) == Flow::Next;
    out_ = outer;
    return ok && make_text(util::move(text), out);
  }

  // ---- attributes and methods

  static bool has_method(const Item& self, StringView name) {
    switch (self.type) {
      case Type::Text: return find_callable(kTextMethods, name) != nullptr;
      case Type::List: return find_callable(kListMethods, name) != nullptr;
      case Type::Tuple: return name == "index" || name == "count";
      case Type::Dict: return find_callable(kDictMethods, name) != nullptr;
      case Type::Loop: return name == "cycle" || name == "changed";
      case Type::Cycler: return name == "next" || name == "reset";
      default: return false;
    }
  }
  bool call_method(const Item& self, StringView name, const Arguments& arguments, Item* out) {
    const Item* a[kMaxParameters];
    switch (self.type) {
      case Type::Text: {
        const Callable<TextMethod>* method = find_callable(kTextMethods, name);
        return method && bind(*method, arguments, a) && call_text_method(*self.text, method->id, name, a, arguments, out);
      }
      case Type::List:
      case Type::Tuple: {
        const Callable<ListMethod>* method = find_callable(kListMethods, name);
        return method && bind(*method, arguments, a) && call_list_method(self.container, method->id, a, out);
      }
      case Type::Dict: {
        const Callable<DictMethod>* method = find_callable(kDictMethods, name);
        return method && bind(*method, arguments, a) && call_dict_method(self.container, method->id, a, arguments, out);
      }
      case Type::Cycler: {
        Container* cycler = self.container;
        *out = name == "next" ? cycler->items[cycler->at] : Item::none();
        cycler->at = name == "next" ? (cycler->at + 1) % cycler->items.count() : 0;
        return true;
      }
      case Type::Loop: {
        Container* loop = self.container;
        if (name == "cycle") {
          if (arguments.values.count() == 0) return fail("no items for cycling given");
          *out = arguments.values[loop->at % arguments.values.count()];
          return true;
        }
        // changed(): whether it was called with other values the last time.
        bool same = loop->keys.count() == arguments.values.count();
        for (uint64_t i = 0; same && i < arguments.values.count(); ++i)
          if (!equal(loop->keys[i], arguments.values[i], &same)) return false;
        loop->keys.clear();
        *out = Item::boolean(!same);
        return append_items(arguments.values, &loop->keys);
      }
      default: return false;
    }
  }

  bool call_text_method(const Text& self, TextMethod method, StringView name, const Item* const (&a)[kMaxParameters], const Arguments& arguments, Item* out) {
    const StringView text = self.view();
    StringView part;
    uint64_t first, at;
    int64_t number;
    switch (method) {
      case TextMethod::Strip:
      case TextMethod::LeftStrip:
      case TextMethod::RightStrip:
        if (given(a[0]) && !text_argument(a[0], name)) return false;
        return strip(text, given(a[0]), method != TextMethod::RightStrip, method != TextMethod::LeftStrip, &part) && make_text(part, out);
      case TextMethod::Split:
      case TextMethod::RightSplit:
        if (given(a[0]) && !text_argument(a[0], name)) return false;
        return whole(a[1], -1, &number) && split(text, given(a[0]), number, method == TextMethod::RightSplit, out);
      case TextMethod::SplitLines: {
        Container* list;
        if (!make(Type::List, out, &list) || !work(text.size())) return false;
        for (StringView rest = text; next_line(&rest, flag(a[0], false), &part);)
          if (!push_text(part, list)) return false;
        return true;
      }
      case TextMethod::StartsWith:
      case TextMethod::EndsWith: {
        if (!clip(self, given(a[1]), given(a[2]), &first, &part)) return false;
        const bool several = a[0]->is(Type::Tuple);
        bool found = false;
        for (uint64_t i = 0; i < (several ? a[0]->container->items.count() : 1); ++i) {
          const Item& wanted = several ? a[0]->container->items[i] : *a[0];
          if (!text_argument(&wanted, name) || !work(wanted.view().size()) || !step()) return false;
          found |= first != kNowhere && (method == TextMethod::StartsWith ? part.starts_with(wanted.view()) : part.ends_with(wanted.view()));
        }
        *out = Item::boolean(found);
        return true;
      }
      case TextMethod::Upper: return recase(text, Case::Upper, out);
      case TextMethod::Lower: return recase(text, Case::Lower, out);
      case TextMethod::Title: return recase(text, Case::Title, out);
      case TextMethod::Capitalize: return recase(text, Case::Capitalize, out);
      case TextMethod::SwapCase: return recase(text, Case::Swap, out);
      case TextMethod::Replace:
        return text_argument(a[0], name) && text_argument(a[1], name) && whole(a[2], -1, &number) && replace(text, a[0]->view(), a[1]->view(), number, out);
      case TextMethod::Join: {
        Container* items;
        if (!sequence(*a[0], &items)) return false;
        for (const Item& item : items->items)
          if (!item.is_text()) return item.is(Type::Undefined) ? undefined(item) : fail("sequence item: expected str instance, ", type_name(item.type), " found");
        return join(items->items, text, nullptr, out);
      }
      case TextMethod::Find:
      case TextMethod::RightFind:
      case TextMethod::Index:
      case TextMethod::Count: {
        if (!text_argument(a[0], name) || !clip(self, given(a[1]), given(a[2]), &first, &part)) return false;
        const StringView wanted = a[0]->view();
        at = kNowhere;
        if (method == TextMethod::Count) {
          int64_t count = 0;
          if (wanted.empty()) {
            if (first != kNowhere) {
              uint64_t length = 0;
              for (uint64_t i = 0; i < part.size(); ++length) next_code(part, &i);
              count = static_cast<int64_t>(length) + 1;
            }
          } else {
            for (uint64_t from = 0; find(part, wanted, from, &at) && at != kNowhere; from = at + wanted.size()) ++count;
            if (failed_) return false;
          }
          *out = Item::whole(count);
          return true;
        }
        if (first != kNowhere && !(method == TextMethod::RightFind ? find_last(part, wanted, &at) : find(part, wanted, 0, &at))) return false;
        if (at == kNowhere && method == TextMethod::Index) return fail("substring not found");
        uint64_t index = first;
        for (uint64_t i = 0; at != kNowhere && i < at; ++index) next_code(part, &i);
        *out = Item::whole(at == kNowhere ? -1 : static_cast<int64_t>(index));
        return work(part.size());
      }
      case TextMethod::IsDigit:
      case TextMethod::IsAlpha:
      case TextMethod::IsAlnum:
      case TextMethod::IsSpace: {
        bool all = !text.empty();
        for (uint64_t i = 0; all && i < text.size();) {
          const uint32_t code = next_code(text, &i);
          all = method == TextMethod::IsSpace ? is_space(code)
                                              : (method != TextMethod::IsAlpha && is_decimal(code)) || (method != TextMethod::IsDigit && is_alphabetic(code));
        }
        *out = Item::boolean(all);
        return work(text.size());
      }
      case TextMethod::IsUpper:
      case TextMethod::IsLower: *out = Item::boolean(has_case(text, method == TextMethod::IsUpper)); return work(text.size());
      case TextMethod::Format: return format_braces(text, arguments, out);
      case TextMethod::RemovePrefix: return text_argument(a[0], name) && make_text(text.starts_with(a[0]->view()) ? text.without_prefix(a[0]->view().size()) : text, out);
      case TextMethod::RemoveSuffix: return text_argument(a[0], name) && make_text(text.ends_with(a[0]->view()) ? text.without_suffix(a[0]->view().size()) : text, out);
      case TextMethod::ZeroFill:
      case TextMethod::Center:
      case TextMethod::LeftJust:
      case TextMethod::RightJust: {
        if (!whole(a[0], 0, &number) || (a[1] && !text_argument(a[1], name))) return false;
        if (a[1] && a[1]->text->length != 1) return fail("The fill character must be exactly one character long");
        at = 0;
        const uint32_t fill = method == TextMethod::ZeroFill ? '0' : a[1] ? next_code(a[1]->view(), &at) : ' ';
        const char align = method == TextMethod::ZeroFill ? '=' : method == TextMethod::Center ? '^' : method == TextMethod::LeftJust ? '<' : '>';
        String padded(memory_);
        return pad(text, number < 0 ? 0 : static_cast<uint64_t>(number), fill, align, number & 1, &padded) && make_text(util::move(padded), out);
      }
      case TextMethod::Partition:
      case TextMethod::RightPartition: {
        const bool right = method == TextMethod::RightPartition;
        if (!text_argument(a[0], name)) return false;
        const StringView mark = a[0]->view();
        if (mark.empty()) return fail("empty separator");
        if (!(right ? find_last(text, mark, &at) : find(text, mark, 0, &at))) return false;
        const bool found = at != kNowhere;
        Container* parts;
        return make(Type::Tuple, out, &parts) && push_text(found ? text.first(at) : right ? StringView() : text, parts) && push_text(found ? mark : StringView(), parts) &&
               push_text(found ? text.substr(at + mark.size()) : right ? text : StringView(), parts);
      }
    }
    return false;
  }

  bool call_list_method(Container* self, ListMethod method, const Item* const (&a)[kMaxParameters], Item* out) {
    List<Item>& items = self->items;
    int64_t number;
    *out = Item::none();
    switch (method) {
      case ListMethod::Append: return items.push_back(*a[0]);
      case ListMethod::Extend: {
        Container* more;
        Item copy;
        return sequence(*a[0], &more) && copy_list(more->items, Type::List, &copy) && append_items(copy.container->items, &items);      // (a copy: it may be this list)
      }
      case ListMethod::Insert: return whole(a[0], 0, &number) && step(items.count() / 8) && items.insert(clamp_index(number, items.count()), *a[1]);
      case ListMethod::Pop: {
        if (!whole(a[0], -1, &number)) return false;
        if (number < 0) number += static_cast<int64_t>(items.count());
        if (number < 0 || static_cast<uint64_t>(number) >= items.count()) return fail(items.count() ? "pop index out of range" : "pop from empty list");
        *out = items[static_cast<uint64_t>(number)];
        return step((items.count() - static_cast<uint64_t>(number)) / 8) && items.remove_at(static_cast<uint64_t>(number));
      }
      case ListMethod::Remove:
      case ListMethod::Index:
      case ListMethod::Count: {
        int64_t count = 0;
        for (uint64_t i = 0; i < items.count(); ++i) {
          bool same;
          if (!step() || !equal(items[i], *a[0], &same)) return false;
          if (!same) continue;
          if (method == ListMethod::Remove) return items.remove_at(i);
          if (method == ListMethod::Index) {
            *out = Item::whole(static_cast<int64_t>(i));
            return true;
          }
          ++count;
        }
        *out = Item::whole(count);
        return method == ListMethod::Count || fail("the value is not in the list");
      }
      case ListMethod::Reverse: return step(items.count() / 4) && reverse(&items);
      case ListMethod::Copy: return copy_list(items, Type::List, out);
      case ListMethod::Clear: items.clear(); return true;
    }
    return false;
  }

  bool call_dict_method(Container* self, DictMethod method, const Item* const (&a)[kMaxParameters], const Arguments& arguments, Item* out) {
    uint64_t at;
    Container* made;
    *out = Item::none();
    switch (method) {
      case DictMethod::Items: return dict_items(self, out);
      case DictMethod::Keys: return copy_list(self->keys, Type::List, out);
      case DictMethod::Values: return copy_list(self->items, Type::List, out);
      case DictMethod::Get:
      case DictMethod::Pop:
      case DictMethod::SetDefault:
        if (!dict_find(self, *a[0], &at)) return false;
        if (at != kNowhere) {
          *out = self->items[at];
          return method != DictMethod::Pop || (step(self->items.count() / 4) && self->items.remove_at(at) && self->keys.remove_at(at));
        }
        if (method == DictMethod::Pop && !a[1]) return fail("pop(): the key is not in the dictionary");
        if (a[1]) *out = *a[1];
        return method != DictMethod::SetDefault || dict_set(self, *a[0], *out);
      case DictMethod::Update: return dict_fill(self, arguments);
      case DictMethod::Copy: return make(Type::Dict, out, &made) && dict_update(made, Item(Type::Dict, self));
      case DictMethod::Clear:
        self->items.clear();
        self->keys.clear();
        return true;
    }
    return false;
  }

  bool loop_attribute(const Container* loop, StringView name, Item* out) {
    const List<Item>& items = loop->items[0].container->items;
    const uint64_t at = loop->at, count = items.count();
    if (name == "index") *out = Item::whole(static_cast<int64_t>(at + 1));
    else if (name == "index0") *out = Item::whole(static_cast<int64_t>(at));
    else if (name == "revindex") *out = Item::whole(static_cast<int64_t>(count) - static_cast<int64_t>(at));
    else if (name == "revindex0") *out = Item::whole(static_cast<int64_t>(count) - static_cast<int64_t>(at) - 1);
    else if (name == "first") *out = Item::boolean(at == 0);
    else if (name == "last") *out = Item::boolean(at + 1 >= count);
    else if (name == "length") *out = Item::whole(static_cast<int64_t>(count));
    else if (name == "depth") *out = Item::whole(int64_t{loop->level} + 1);
    else if (name == "depth0") *out = Item::whole(loop->level);
    else if (name == "previtem" && at > 0 && at <= count) *out = items[at - 1];
    else if (name == "nextitem" && at + 1 < count) *out = items[at + 1];
    else return false;
    return true;
  }
  // item.name: what Python calls an attribute first, then a member.
  bool attribute(const Item& item, const TextPointer& name, Item* out) {
    const StringView view = name->view();
    if (item.is(Type::Undefined)) return undefined(item);
    if (has_method(item, view)) {
      Container* method;
      if (!make(Type::Method, out, &method) || !method->items.push_back(item)) [[unlikely]] return false;
      out->text = name;
      return true;
    }
    if (item.is_dict() || item.is(Type::Namespace)) return member(item, Item(name), name, out);
    if (item.is(Type::Loop) && loop_attribute(item.container, view, out)) return true;
    if (item.is(Type::Cycler) && view == "current") {
      *out = item.container->items[item.container->at];
      return true;
    }
    *out = missing(name, item.type);
    return true;
  }
  bool member(const Item& dict, const Item& key, const TextPointer& name, Item* out) {
    uint64_t at;
    if (!dict_find(dict.container, key, &at)) return false;
    *out = at != kNowhere ? Item(dict.container->items[at]) : missing(name, dict.type);
    return true;
  }
  // item[key]: a member first, then an attribute.
  bool subscript(const Item& item, const Item& key, Item* out) {
    if (item.is(Type::Undefined)) return undefined(item);
    if (item.is_dict()) {
      if (key.is(Type::List) || key.is_dict()) {
        *out = Item();
        return true;
      }
      if (!member(item, key, key.text, out)) return false;
      return !out->is(Type::Undefined) || !key.is_text() || !has_method(item, key.view()) || attribute(item, key.text, out);
    }
    if (key.is_text()) return attribute(item, key.text, out);
    *out = missing(TextPointer(), item.type);
    if (!key.is_integral() || (!item.is_sequence() && !item.is_text())) return true;
    const uint64_t count = item.is_text() ? item.text->length : item.container->items.count();
    const uint64_t index =
        key.integer < 0 ? static_cast<uint64_t>(key.integer) + count : static_cast<uint64_t>(key.integer);      // (a negative one before the start wraps to a large one)
    if (index >= count) return true;
    if (item.is_sequence()) {
      *out = Item(item.container->items[index]);
      return true;
    }
    uint64_t start;
    if (!offset_of(*item.text, index, &start)) return false;
    uint64_t end = start;
    next_code(item.view(), &end);
    return make_text(item.view().substr(start, end - start), out);
  }
  // item[a:b:c]
  bool slice(const Item& item, const Node& n, Item* out) {
    Item a, b, c;
    int64_t start, stop, stride;
    if ((n.a != kNone && !evaluate(n.a, &a)) || (n.b != kNone && !evaluate(n.b, &b)) || (n.c != kNone && !evaluate(n.c, &c))) return false;
    if (item.is(Type::Undefined)) return undefined(item);
    if (!item.is_sequence() && !item.is_text()) {
      *out = missing(TextPointer(), item.type);
      return true;
    }
    if (!whole(n.c != kNone ? &c : nullptr, 1, &stride)) return false;
    if (stride == 0) return fail("slice step cannot be zero");
    if (!whole(n.a != kNone ? &a : nullptr, stride > 0 ? 0 : INT64_MAX, &start) || !whole(n.b != kNone ? &b : nullptr, stride > 0 ? INT64_MAX : INT64_MIN, &stop))
      return false;
    const uint64_t count = item.is_text() ? item.text->length : item.container->items.count();
    const uint64_t size = stride > 0 ? static_cast<uint64_t>(stride) : 0 - static_cast<uint64_t>(stride);
    uint64_t at = 0, left = 0;      // the first one, how many
    if (stride > 0) {
      at = clamp_index(start, count);
      const uint64_t end = clamp_index(stop, count);
      if (at < end) left = (end - at - 1) / size + 1;
    } else {
      // Counted as places after the start, 0 being "before the first".
      const uint64_t from = start >= 0                             ? (static_cast<uint64_t>(start) < count ? static_cast<uint64_t>(start) + 1 : count)
                            : start < -static_cast<int64_t>(count) ? 0
                                                                   : count - (0 - static_cast<uint64_t>(start)) + 1;
      const uint64_t to = stop >= 0                             ? (static_cast<uint64_t>(stop) < count ? static_cast<uint64_t>(stop) + 1 : count)
                          : stop < -static_cast<int64_t>(count) ? 0
                                                                : count - (0 - static_cast<uint64_t>(stop)) + 1;
      if (from > to) {
        at = from - 1;
        left = (from - to - 1) / size + 1;
      }
    }
    if (item.is_text()) {
      if (stride == 1) {
        uint64_t from, to;
        return offset_of(*item.text, at, &from) && offset_of(*item.text, at + left, &to) && make_text(item.view().substr(from, to - from), out);
      }
      List<uint32_t> codes(memory_);
      String text(memory_);
      if (!step(count / 16)) return false;
      for (uint64_t i = 0; i < item.view().size();)
        if (!codes.push_back(next_code(item.view(), &i))) [[unlikely]] return false;
      for (; left; --left, at += static_cast<uint64_t>(stride))
        if (!append_code(codes[at], &text)) [[unlikely]] return false;
      return make_text(util::move(text), out);
    }
    Container* list;
    if (!step(left / 4) || !make(item.type, out, &list)) return false;
    for (; left; --left, at += static_cast<uint64_t>(stride))
      if (!list->items.push_back(item.container->items[at])) [[unlikely]] return false;
    return true;
  }

  // ---- filters

  bool join(const List<Item>& items, StringView separator, const Item* path, Item* out) {
    String text(memory_);
    bool first = true;
    for (const Item& item : items) {
      Item part;
      if (!step() || (!first && !text.append(separator)) || !follow(item, path, &part) || !append_text(part, &text)) return false;
      first = false;
    }
    return make_text(util::move(text), out);
  }
  // Text as a number, as int("...") and float("...") read it. *out stays Undefined if it is none.
  bool parse_number(StringView text, int64_t base, bool whole_only, Item* out) {
    *out = Item();
    StringView rest;
    if (!strip(text, nullptr, true, true, &rest)) return false;
    const bool negative = rest.starts_with('-');
    if (negative || rest.starts_with('+')) rest = rest.substr(1);
    if (whole_only) {
      if (base < 2 || base > 36) return true;
      const char prefix = rest.size() > 2 && rest[0] == '0' ? static_cast<char>(rest[1] | 0x20) : '\0';
      if ((base == 16 && prefix == 'x') || (base == 8 && prefix == 'o') || (base == 2 && prefix == 'b')) rest = rest.substr(2);
      int64_t value = 0;
      bool digit_before = false;
      for (char c : rest) {
        if (c == '_' && digit_before) {
          digit_before = false;
          continue;
        }
        const int64_t digit = is_digit(c) ? c - '0' : is_letter(c) ? (c | 0x20) - 'a' + 10 : 99;
        if (digit >= base) return true;
        digit_before = true;
        if (__builtin_mul_overflow(value, base, &value) || __builtin_add_overflow(value, negative ? -digit : digit, &value)) [[unlikely]]
          return fail("a number that is too large: ", rest);
      }
      if (digit_before) *out = Item::whole(value);
      return true;
    }
    double value = 0;
    if (rest.equals_ignore_case("inf") || rest.equals_ignore_case("infinity")) value = __builtin_inf();
    else if (rest.equals_ignore_case("nan")) value = __builtin_nan("");
    else if (!script::parse_decimal(rest, &value)) return true;
    *out = Item(negative ? -value : value);
    return true;
  }
  bool truncated(double v, Item* out) {
    if (!(v > -kInt64Limit && v < kInt64Limit)) return fail("cannot convert this float to an integer");
    *out = Item::whole(static_cast<int64_t>(v));
    return true;
  }
  bool round(const Item& value, const Item* precision, const Item* method, Item* out) {
    int64_t places;
    if (!whole(precision, 0, &places)) return false;
    const StringView how = method ? method->view() : StringView("common");
    if (how != "common" && how != "ceil" && how != "floor") return fail("method must be common, ceil or floor");
    if (value.is(Type::Undefined)) return undefined(value);
    if (!value.is_number()) return fail("type ", type_name(value.type), " cannot be rounded");
    const double v = value.as_number();
    if (places < -300 || places > 300) places = places < 0 ? -300 : 300;
    const double scale = script::power_of_ten(static_cast<int>(places < 0 ? -places : places));
    if (how != "common") {
      const double scaled = places < 0 ? v / scale : v * scale;
      const double whole_part = how == "floor" ? floor_of(scaled) : -floor_of(-scaled);
      *out = Item(places < 0 ? whole_part * scale : whole_part / scale);
      return true;
    }
    if (value.is_integral() && places >= 0) {
      *out = Item::whole(value.integer);
      return true;
    }
    const double size = v < 0 ? -v : v;
    if (places >= 0) {
      double result = size;
      if (size < kInt64Limit && places <= kMaxPlaces) {
        String text(memory_);
        if (!append_fixed(size, static_cast<uint32_t>(places), &text) || !script::parse_decimal(text, &result)) [[unlikely]] return false;
      }
      *out = Item(__builtin_signbit(v) ? -result : result);
      return true;
    }
    // Tens, hundreds, ...: the nearest, a tie to the even one.
    const double scaled = size / scale, below = floor_of(scaled), rest = scaled - below;
    const double nearest = below + (rest > 0.5 || (rest == 0.5 && modulo(below, 2) != 0));
    const double result = v < 0 ? -(nearest * scale) : nearest * scale;
    if (value.is_integral()) return truncated(result, out);
    *out = Item(result);
    return true;
  }
  bool indent(const Item& value, const Item* width, bool first, bool blank, Item* out) {
    String margin(memory_), text(memory_);
    int64_t count = 4;
    if (width && width->is_text()) {
      if (!margin.append(width->view())) [[unlikely]] return false;
    } else {
      if (!whole(width, 4, &count)) return false;
      if (count > 10'000) return fail("indent() by too much");
      for (; count > 0; --count)
        if (!margin.push_back(' ')) [[unlikely]] return false;
    }
    Item source;
    if (!as_text(value, &source)) return false;
    StringView rest = source.view(), line;
    for (bool start = true, more = true; more; start = false) {
      const uint64_t before = rest.size();
      const StringView all = rest;
      more = next_line(&rest, true, &line) && (line.ends_with('\n') || line.ends_with('\r'));      // (a text that ends with a line end has an empty last line)
      const uint64_t ending = !more ? 0 : line.ends_with(StringView("\r\n")) ? 2 : 1;
      line = all.first(before - rest.size() - ending);
      if (!step() || (!start && !text.push_back('\n'))) return false;
      if ((start ? first : blank || !line.empty()) && !text.append(margin)) [[unlikely]] return false;
      if (!text.append(line)) [[unlikely]] return false;
    }
    return make_text(util::move(text), out);
  }
  // map, select, reject, selectattr and rejectattr.
  bool pick(FilterId id, const Item& value, const Arguments& arguments, Item* out) {
    Container *items, *list;
    if (!sequence(value, &items) || !make(Type::List, out, &list)) return false;
    const bool by_attribute = id == FilterId::SelectAttr || id == FilterId::RejectAttr, wanted = id == FilterId::Select || id == FilterId::SelectAttr;
    const Item *path = nullptr, *fallback = nullptr, *name = nullptr;
    Arguments rest(memory_);
    for (uint64_t i = 0; i < arguments.values.count(); ++i) {
      const Item &key = arguments.names[i], &argument = arguments.values[i];
      if (id == FilterId::Map && key.is_text() && !name) {
        if (key.view() == "attribute") path = &argument;
        else if (key.view() == "default") fallback = &argument;
        else return fail("map() got an unexpected argument '", key.view(), "'");
      } else if (by_attribute && !path) {
        path = &argument;
      } else if (!name) {
        name = &argument;
      } else if (!push_argument(key, argument, &rest)) [[unlikely]] {
        return false;
      }
    }
    if (by_attribute && !path) return fail("selectattr() and rejectattr() need the name of an attribute");
    if (id == FilterId::Map && !path && !name) return fail("map() needs a filter or an attribute");
    if (name && !name->is_text()) return fail("the name of a filter or test must be a str");
    for (uint64_t i = 0; i < items->items.count(); ++i) {
      const Item item = items->items[i];
      Item found;
      if (!step() || !follow(item, path, &found)) return false;
      if (id == FilterId::Map) {
        if (found.is(Type::Undefined) && fallback) found = *fallback;
        const Item from = found;
        if (name && !apply_filter(name->view(), from, rest, &found)) return false;
        if (!list->items.push_back(found)) [[unlikely]] return false;
        continue;
      }
      bool yes = truthy(found);
      if (name && !apply_test(name->view(), found, rest, &yes)) return false;
      if (yes == wanted && !list->items.push_back(item)) [[unlikely]] return false;
    }
    return true;
  }

  bool apply_filter(StringView name, const Item& value, const Arguments& arguments, Item* out) {
    const Callable<FilterId>* filter = find_callable(kFilters, name);
    if (!filter) return fail("No filter named '", name, "'");
    const Nesting nesting(&depth_);
    const Item* a[kMaxParameters];
    if (depth_ > kMaxRenderDepth) return fail("nested too deeply");
    if (!bind(*filter, arguments, a)) return false;
    switch (filter->id) {
      case FilterId::Trim:
      case FilterId::Upper:
      case FilterId::Lower:
      case FilterId::Title:
      case FilterId::Capitalize:
      case FilterId::Replace:
      case FilterId::Escape:
      case FilterId::Center:
      case FilterId::Truncate:
      case FilterId::WordCount:
      case FilterId::Format: {
        Item text;
        return as_text(value, &text) && text_filter(filter->id, text, a, arguments, out);
      }
      case FilterId::Safe:
      case FilterId::String: return as_text(value, out);
      case FilterId::Int:
      case FilterId::Float:
      case FilterId::Abs:
      case FilterId::Round: return number_filter(filter->id, value, a, out);
      case FilterId::Map:
      case FilterId::Select:
      case FilterId::Reject:
      case FilterId::SelectAttr:
      case FilterId::RejectAttr: return pick(filter->id, value, arguments, out);
      case FilterId::ToJson: return to_json(value, a, out);
      case FilterId::Indent: return indent(value, a[0], flag(a[1], false), flag(a[2], false), out);
      case FilterId::Default:
        if (!value.is(Type::Undefined) && (!flag(a[1], false) || truthy(value))) *out = value;
        else if (a[0]) *out = *a[0];
        else return make_text(StringView(), out);
        return true;
      case FilterId::Length: {
        uint64_t count;
        if (!length(value, &count)) return false;
        *out = Item::whole(static_cast<int64_t>(count));
        return true;
      }
      case FilterId::Items:
        if (value.is(Type::Undefined)) return copy_list(List<Item>(memory_), Type::List, out);
        return value.is_dict() ? dict_items(value.container, out) : fail("Can only get item pairs from a mapping.");
      case FilterId::Attr:
        if (!text_argument(a[0], "attr()")) return false;
        if (value.is_dict() && !has_method(value, a[0]->view())) {      // (only attributes, not members)
          *out = missing(a[0]->text, Type::Dict);
          return true;
        }
        return attribute(value, a[0]->text, out);
      case FilterId::Join: {
        Container* items;
        Item separator;
        return sequence(value, &items) && (!a[0] || as_text(*a[0], &separator)) && join(items->items, separator.view(), given(a[1]), out);
      }
      case FilterId::DictSort: {
        if (!value.is_dict()) return value.is(Type::Undefined) ? undefined(value) : fail("dictsort() takes a dictionary");
        const bool by_value = a[1] && a[1]->view() == "value";
        if (a[1] && !by_value && a[1]->view() != "key") return fail("You can only sort by either \"key\" or \"value\"");
        List<Item> keys(memory_);
        Item pairs;
        return dict_items(value.container, &pairs) && sort_keys(by_value ? value.container->items : value.container->keys, nullptr, flag(a[0], false), &keys) &&
               sorted(pairs.container->items, keys, flag(a[2], false), out);
      }
      default: return list_filter(filter->id, value, a, out);
    }
  }

  bool text_filter(FilterId id, const Item& text, const Item* const (&a)[kMaxParameters], const Arguments& arguments, Item* out) {
    StringView part;
    int64_t number, leeway;
    switch (id) {
      case FilterId::Trim: return (!given(a[0]) || text_argument(a[0], "trim()")) && strip(text.view(), given(a[0]), true, true, &part) && make_text(part, out);
      case FilterId::Upper: return recase(text.view(), Case::Upper, out);
      case FilterId::Lower: return recase(text.view(), Case::Lower, out);
      case FilterId::Title: return recase(text.view(), Case::HeadlineTitle, out);
      case FilterId::Capitalize: return recase(text.view(), Case::Capitalize, out);
      case FilterId::Replace: {
        Item from, to;
        return as_text(*a[0], &from) && as_text(*a[1], &to) && whole(a[2], -1, &number) && replace(text.view(), from.view(), to.view(), number, out);
      }
      case FilterId::Escape: {
        String result(memory_);
        for (char c : text.view()) {
          const StringView entity = c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '\'' ? "&#39;" : c == '"' ? "&#34;" : "";
          if (!(entity.empty() ? result.push_back(c) : result.append(entity))) [[unlikely]] return false;
        }
        return make_text(util::move(result), out);
      }
      case FilterId::Center: {
        String result(memory_);
        return whole(a[0], 80, &number) && pad(text.view(), number < 0 ? 0 : static_cast<uint64_t>(number), ' ', '^', number & 1, &result) &&
               make_text(util::move(result), out);
      }
      case FilterId::Truncate: {
        if (!whole(a[0], 255, &number) || !whole(a[3], 5, &leeway) || (a[2] && !text_argument(a[2], "truncate()"))) return false;
        Item end;
        if (a[2]) end = *a[2];
        else if (!make_text("...", &end)) return false;
        if (number < static_cast<int64_t>(end.text->length) || leeway < 0) return fail("truncate() to less than the length of its end");
        const uint64_t length = static_cast<uint64_t>(number);
        if (text.text->length <= length || text.text->length - length <= static_cast<uint64_t>(leeway)) {
          *out = text;
          return true;
        }
        uint64_t to, space;
        if (!offset_of(*text.text, length - end.text->length, &to)) return false;
        part = text.view().first(to);
        if (!flag(a[1], false)) {
          space = part.rfind(' ');
          if (space != StringView::npos) part = part.first(space);
        }
        String result(memory_);
        return result.append(part) && result.append(end.view()) && make_text(util::move(result), out);
      }
      case FilterId::WordCount: {
        int64_t count = 0;
        bool inside = false;
        for (uint64_t at = 0; at < text.view().size();) {
          const uint32_t code = next_code(text.view(), &at);
          const bool word = code == '_' || is_alphabetic(code) || is_decimal(code);
          count += word && !inside;
          inside = word;
        }
        *out = Item::whole(count);
        return true;
      }
      case FilterId::Format: {
        // Names make a dictionary, the others a tuple.
        Item values;
        Container* made;
        const bool named = arguments.names.count() && arguments.names[0].is_text();
        for (const Item& name : arguments.names)
          if (name.is_text() != named) return fail("can't handle positional and keyword arguments at the same time");
        return make(named ? Type::Dict : Type::Tuple, &values, &made) && (named ? dict_fill(made, arguments) : append_items(arguments.values, &made->items)) &&
               format_percent(text.view(), values, out);
      }
      default: return false;
    }
  }

  bool number_filter(FilterId id, const Item& value, const Item* const (&a)[kMaxParameters], Item* out) {
    if (value.is(Type::Undefined)) return undefined(value);
    if (id == FilterId::Round) return round(value, a[0], a[1], out);
    if (id == FilterId::Abs) {
      if (!value.is_number()) return fail("bad operand type for abs(): '", type_name(value.type), "'");
      if (!value.is_integral()) *out = Item(value.number < 0 || value.number == 0 ? 0.0 - value.number : value.number);
      else if (value.integer == INT64_MIN) return fail("a number that is too large");
      else *out = Item::whole(value.integer < 0 ? -value.integer : value.integer);
      return true;
    }
    Item found;
    if (id == FilterId::Int) {
      int64_t base;
      if (!whole(a[1], 10, &base)) return false;
      if (value.is_text() && (!parse_number(value.view(), base, true, &found) || (found.is(Type::Undefined) && !parse_number(value.view(), 10, false, &found))))
        return false;
      if (value.is_number()) found = value;
      if (found.is(Type::Float) && found.number == found.number) return truncated(Item(found).number, out);
      if (found.is_integral()) {
        *out = Item::whole(found.integer);
        return true;
      }
      *out = a[0] ? *a[0] : Item::whole(0);
      return true;
    }
    if (value.is_text() && !parse_number(value.view(), 10, false, &found)) return false;
    if (value.is_number()) found = Item(value.as_number());
    *out = !found.is(Type::Undefined) ? found : a[0] ? *a[0] : Item(0.0);
    return true;
  }

  bool to_json(const Item& value, const Item* const (&a)[kMaxParameters], Item* out) {
    Json style(memory_);
    style.ascii = flag(a[0], false);
    style.sorted = flag(a[3], false);
    style.lines = given(a[1]) != nullptr;
    if (style.lines && a[1]->is_text()) {
      if (!style.indent.append(a[1]->view())) [[unlikely]] return false;
    } else {
      int64_t width;
      if (!whole(a[1], 0, &width)) return false;
      if (width > 1000) return fail("tojson() with too much indent");
      for (; width > 0; --width)
        if (!style.indent.push_back(' ')) [[unlikely]] return false;
    }
    StringView between = style.lines ? "," : ", ", after_key = ": ";
    if (given(a[2])) {
      if (!a[2]->is_sequence() || a[2]->container->items.count() != 2) return fail("separators must be two texts");
      for (const Item& part : a[2]->container->items)
        if (!text_argument(&part, "separators")) return false;
      between = a[2]->container->items[0].view();
      after_key = a[2]->container->items[1].view();
    }
    String text(memory_);
    return style.between.append(between) && style.after_key.append(after_key) && append_json(value, style, 0, &text) && make_text(util::move(text), out);
  }

  // The filters of anything that can be gone through.
  bool list_filter(FilterId id, const Item& value, const Item* const (&a)[kMaxParameters], Item* out) {
    Container *items, *list;
    if (!sequence(value, &items)) return false;
    const List<Item>& all = items->items;
    const uint64_t count = all.count();
    switch (id) {
      case FilterId::First:
      case FilterId::Last:
        *out = count ? all[id == FilterId::First ? 0 : count - 1] : Item();
        return true;
      case FilterId::List: return copy_list(all, Type::List, out);
      case FilterId::Reverse: {
        if (!copy_list(all, Type::List, out) || !reverse(&out->container->items)) [[unlikely]] return false;
        const Item reversed = *out;
        return !value.is_text() || join(reversed.container->items, StringView(), nullptr, out);
      }
      case FilterId::Sort: {
        List<Item> keys(memory_);
        return sort_keys(all, given(a[2]), flag(a[1], false), &keys) && sorted(all, keys, flag(a[0], false), out);
      }
      case FilterId::Unique: {
        if (!make(Type::List, out, &list)) [[unlikely]] return false;
        Container* seen = new_container();
        if (!seen) [[unlikely]] return false;
        for (const Item& item : all) {
          Item key;
          uint64_t at;
          if (!step() || !sort_key(item, given(a[1]), flag(a[0], false), &key) || !dict_find(seen, key, &at)) return false;
          if (at == kNowhere && (!dict_set(seen, key, Item()) || !list->items.push_back(item))) return false;
        }
        return true;
      }
      case FilterId::Min:
      case FilterId::Max: {
        List<Item> keys(memory_);
        if (!sort_keys(all, given(a[1]), flag(a[0], false), &keys)) return false;
        uint64_t best = 0;
        for (uint64_t i = 1; i < count; ++i) {
          int c;
          if (!step() || !order(keys[i], keys[best], &c)) return false;
          if (c == (id == FilterId::Min ? -1 : 1)) best = i;
        }
        *out = count ? all[best] : Item();
        return true;
      }
      case FilterId::Sum: {
        Item total = a[1] ? *a[1] : Item::whole(0);
        for (const Item& item : all) {
          Item part;
          const Item before = total;
          if (!step() || !follow(item, given(a[0]), &part) || !arithmetic(op('+'), before, part, &total)) return false;
        }
        *out = total;
        return true;
      }
      case FilterId::Batch:
      case FilterId::Slice: {
        // Batch: lists of `number` items. Slice: `number` lists, as even as they can be.
        int64_t number;
        if (!whole(a[0], 1, &number) || !make(Type::List, out, &list)) return false;
        if (number < 1 || static_cast<uint64_t>(number) > kMaxRange) return fail("a number of items that is not valid");
        const uint64_t size = static_cast<uint64_t>(number), groups = id == FilterId::Slice ? size : (count + size - 1) / size;
        for (uint64_t i = 0, at = 0; i < groups; ++i) {
          const uint64_t share = id == FilterId::Batch ? size : count / size + (i < count % size);
          const bool fills = given(a[1]) && (id == FilterId::Batch || i >= count % size) && (id == FilterId::Batch || count % size != 0);
          Item group;
          Container* part;
          if (!step(1 + share / 4) || !make(Type::List, &group, &part)) return false;
          for (uint64_t k = 0; k < share && at < count; ++k)
            if (!part->items.push_back(all[at++])) [[unlikely]] return false;
          for (uint64_t k = part->items.count(); fills && k < share + (id == FilterId::Slice); ++k)
            if (!part->items.push_back(*a[1])) [[unlikely]] return false;
          if (!list->items.push_back(group)) [[unlikely]] return false;
        }
        return true;
      }
      case FilterId::GroupBy: {
        List<Item> keys(memory_), sorted_keys(memory_);
        List<uint32_t> order_of(memory_);
        for (const Item& item : all) {
          Item found, key;
          if (!step() || !follow(item, a[0], &found)) return false;
          if (found.is(Type::Undefined) && a[1]) found = *a[1];
          if (!sort_key(found, nullptr, flag(a[2], false), &key) || !keys.push_back(key) || !sorted_keys.push_back(found)) return false;
        }
        if (!sort_order(keys, false, &order_of) || !make(Type::List, out, &list)) return false;
        Container* group = nullptr;
        for (uint64_t i = 0; i < count; ++i) {
          bool same = false;
          if (i && !equal(keys[order_of[i]], keys[order_of[i - 1]], &same)) return false;
          if (!same) {
            Item pair, part;
            if (!make(Type::List, &part, &group) || !make_pair(sorted_keys[order_of[i]], part, &pair) || !list->items.push_back(pair)) [[unlikely]] return false;
          }
          if (!group->items.push_back(all[order_of[i]])) [[unlikely]] return false;
        }
        return true;
      }
      default: return false;
    }
  }

  // ---- tests

  bool apply_test(StringView name, const Item& value, const Arguments& arguments, bool* out) {
    const Callable<TestId>* test = find_callable(kTests, name);
    if (!test) return fail("No test named '", name, "'");
    const Item* a[kMaxParameters];
    if (!bind(*test, arguments, a)) return false;
    const bool sized = value.is_text() || value.is_sequence() || value.is_dict() || value.is(Type::Undefined);
    switch (test->id) {
      case TestId::Defined: *out = !value.is(Type::Undefined); return true;
      case TestId::Undefined: *out = value.is(Type::Undefined); return true;
      case TestId::None: *out = value.is(Type::None); return true;
      case TestId::Text: *out = value.is_text(); return true;
      case TestId::Number: *out = value.is_number(); return true;
      case TestId::Integer: *out = value.is(Type::Int); return true;
      case TestId::Float: *out = value.is(Type::Float); return true;
      case TestId::Boolean: *out = value.is(Type::Bool); return true;
      case TestId::Mapping: *out = value.is_dict(); return true;
      case TestId::Sequence: *out = sized; return true;
      case TestId::Iterable: *out = sized || value.is(Type::Loop); return true;
      case TestId::Callable: *out = value.type >= Type::Macro && !value.is(Type::Cycler); return true;
      case TestId::True: *out = value.is(Type::Bool) && value.integer; return true;
      case TestId::False: *out = value.is(Type::Bool) && !value.integer; return true;
      case TestId::Equal: return compare(op('=', '='), value, *a[0], out);
      case TestId::NotEqual: return compare(op('!', '='), value, *a[0], out);
      case TestId::Less: return compare(op('<'), value, *a[0], out);
      case TestId::LessEqual: return compare(op('<', '='), value, *a[0], out);
      case TestId::Greater: return compare(op('>'), value, *a[0], out);
      case TestId::GreaterEqual: return compare(op('>', '='), value, *a[0], out);
      case TestId::In: return contains(*a[0], value, out);
      case TestId::Same:
        *out = value.type == a[0]->type && (value.is_text()         ? value.text == a[0]->text
                                            : value.is(Type::Float) ? value.number == a[0]->number
                                            : value.has_container() ? value.container == a[0]->container
                                                                    : value.integer == a[0]->integer);
        return true;
      case TestId::Even:
      case TestId::Odd:
      case TestId::DivisibleBy: {
        Item rest;
        if (!arithmetic(op('%'), value, test->id == TestId::DivisibleBy ? *a[0] : Item::whole(2), &rest)) return false;
        if (!rest.is_number()) return fail("a test for numbers was given a value of type ", type_name(value.type));
        *out = rest.as_number() == (test->id == TestId::Odd ? 1 : 0);
        return true;
      }
      case TestId::Lower:
      case TestId::Upper: {
        Item text;
        if (!as_text(value, &text)) return false;
        *out = has_case(text.view(), test->id == TestId::Upper);
        return work(text.view().size());
      }
    }
    return false;
  }

  // ---- operators

  bool compare(uint16_t what, const Item& a, const Item& b, bool* out) {
    int c = 2;
    switch (what) {
      case kOpIn: return contains(b, a, out);
      case kOpNotIn:
        if (!contains(b, a, out)) return false;
        *out = !*out;
        return true;
      case op('=', '='): return equal(a, b, out);
      case op('!', '='):
        if (!equal(a, b, out)) return false;
        *out = !*out;
        return true;
      default: break;
    }
    if (!order(a, b, &c)) return false;
    *out = what == op('<') ? c == -1 : what == op('>') ? c == 1 : what == op('<', '=') ? c <= 0 : c == 0 || c == 1;
    return true;
  }

  // list * n or text * n
  bool repeat(const Item& value, int64_t count, Item* out) {
    const uint64_t size = value.is_text() ? value.view().size() : value.container->items.count();
    const uint64_t times = count > 0 && size ? static_cast<uint64_t>(count) : 0;
    if (times > ChatTemplate::kMaxMemory / (size ? size : 1) || !step(times * size / 16)) return fail("a result that is too long");
    if (value.is_text()) {
      String text(memory_);
      if (!text.reserve(times * size)) [[unlikely]] return false;
      for (uint64_t i = 0; i < times; ++i)
        if (!text.append(value.view())) [[unlikely]] return false;
      return make_text(util::move(text), out);
    }
    Container* list;
    if (!make(value.type, out, &list)) [[unlikely]] return false;
    for (uint64_t i = 0; i < times; ++i)
      if (!list->items.append(value.container->items.view())) [[unlikely]] return false;
    return true;
  }

  bool arithmetic(uint16_t what, const Item& a, const Item& b, Item* out) {
    if (what == op('~')) {
      String text(memory_);
      return append_text(a, &text) && append_text(b, &text) && make_text(util::move(text), out);
    }
    if (a.is(Type::Undefined)) return undefined(a);
    if (what == op('%') && a.is_text()) return format_percent(a.view(), b, out);
    if (b.is(Type::Undefined)) return undefined(b);
    if (what == op('+') && a.is_text() && b.is_text()) {
      String text(memory_);
      return text.reserve(a.view().size() + b.view().size()) && text.append(a.view()) && text.append(b.view()) && make_text(util::move(text), out);
    }
    if (what == op('+') && a.is_sequence() && a.type == b.type)
      return copy_list(a.container->items, a.type, out) && append_items(b.container->items, &out->container->items);
    if (what == op('*') && (a.is_text() || a.is_sequence()) && b.is_integral()) return repeat(a, b.integer, out);
    if (what == op('*') && (b.is_text() || b.is_sequence()) && a.is_integral()) return repeat(b, a.integer, out);
    if (!a.is_number() || !b.is_number()) {
      const char characters[2] = {static_cast<char>(what & 0xFF), static_cast<char>(what >> 8)};
      String message(memory_);
      return message.append("unsupported operand types for ") && message.append(StringView(characters, characters[1] ? 2 : 1)) &&
             fail(message, ": '", type_name(a.type), "' and '", type_name(b.type), "'");
    }
    const bool divides = what == op('/') || what == op('/', '/') || what == op('%');
    if (divides && b.as_number() == 0) return fail("division by zero");
    if (a.is_integral() && b.is_integral() && what != op('/')) {
      const int64_t x = a.integer, y = b.integer;
      int64_t result = 0;
      bool overflow = false;
      switch (what) {
        case op('+'): overflow = __builtin_add_overflow(x, y, &result); break;
        case op('-'): overflow = __builtin_sub_overflow(x, y, &result); break;
        case op('*'): overflow = __builtin_mul_overflow(x, y, &result); break;
        case op('/', '/'):
        case op('%'): {
          overflow = y == -1 && x == INT64_MIN && what != op('%');
          if (y == -1) {      // (the processor traps for INT64_MIN / -1)
            result = what == op('%') || overflow ? 0 : -x;
            break;
          }
          const int64_t rest = x % y;
          const bool down = rest != 0 && (rest < 0) != (y < 0);      // (Python rounds down, C towards zero)
          result = what == op('%') ? rest + (down ? y : 0) : x / y - down;
          break;
        }
        case op('*', '*'): {
          if (y < 0) {
            double real;
            if (!power(a.as_number(), b.as_number(), &real)) return fail("0.0 cannot be raised to a negative power");
            *out = Item(real);
            return true;
          }
          result = 1;
          int64_t square = x;
          for (uint64_t left = static_cast<uint64_t>(y); left && !overflow;) {
            if (left & 1) overflow = __builtin_mul_overflow(result, square, &result);
            left >>= 1;
            if (left) overflow |= __builtin_mul_overflow(square, square, &square);
          }
          break;
        }
        default: return false;
      }
      if (overflow) return fail("a number that is too large");
      *out = Item::whole(result);
      return true;
    }
    const double x = a.as_number(), y = b.as_number();
    double result = 0;
    switch (what) {
      case op('+'): result = x + y; break;
      case op('-'): result = x - y; break;
      case op('*'): result = x * y; break;
      case op('/'): result = x / y; break;
      case op('%'): result = modulo(x, y); break;
      case op('/', '/'): {
        const double quotient = (x - modulo(x, y)) / y, below = floor_of(quotient);
        result = quotient - below > 0.5 ? below + 1 : below;      // (the quotient is whole but for its rounding)
        break;
      }
      case op('*', '*'):
        if (!power(x, y, &result)) return fail(x == 0 ? "0.0 cannot be raised to a negative power" : "a power that is not a real number");
        break;
      default: return false;
    }
    *out = Item(result);
    return true;
  }

  // ---- expressions

  bool evaluate(uint32_t id, Item* out) {
    const Node& n = program_.nodes[id];
    const Nesting nesting(&depth_);
    const bool ok = depth_ > kMaxRenderDepth ? fail("nested too deeply") : step() && evaluate_node(n, out);
    if (!ok && error_line_ == 0) [[unlikely]] error_line_ = n.line;
    return ok;
  }
  bool evaluate_node(const Node& n, Item* out) {
    switch (n.kind) {
      case Kind::TextConstant: *out = Item(program_.texts[n.name]); return true;
      case Kind::None: *out = Item::none(); return true;
      case Kind::True:
      case Kind::False: *out = Item::boolean(n.kind == Kind::True); return true;
      case Kind::Int: *out = Item::whole(n.integer); return true;
      case Kind::Float: *out = Item(n.number); return true;
      case Kind::Name: *out = lookup(n.name); return true;
      case Kind::BlockInput: *out = block_input_; return true;
      case Kind::List:
      case Kind::Tuple:
      case Kind::Dict: return evaluate_items(n, out);
      case Kind::Attribute:
      case Kind::Index: return evaluate_lookup(n, out);
      case Kind::Call: return evaluate_call(n, nullptr, out);
      case Kind::Filter:
      case Kind::Test: return evaluate_filter(n, out);
      case Kind::Compare: return evaluate_compare(n, out);
      case Kind::And:
      case Kind::Or:
        if (!evaluate(n.a, out)) return false;
        return truthy(*out) == (n.kind == Kind::Or) || evaluate(n.b, out);
      case Kind::Not:
        if (!evaluate(n.a, out)) return false;
        *out = Item::boolean(!truthy(*out));
        return true;
      case Kind::Condition:
        if (!evaluate(n.a, out)) return false;
        if (truthy(*out)) return evaluate(n.b, out);
        if (n.c != kNone) return evaluate(n.c, out);
        *out = Item();
        return true;
      case Kind::Arithmetic: {
        Item a, b;
        return evaluate(n.a, &a) && evaluate(n.b, &b) && arithmetic(n.op, a, b, out);
      }
      case Kind::Negative:
      case Kind::Positive: {
        Item a;
        if (!evaluate(n.a, &a)) return false;
        if (a.is(Type::Undefined)) return undefined(a);
        if (!a.is_number()) return fail("bad operand type for unary ", n.kind == Kind::Negative ? "-: '" : "+: '", type_name(a.type), "'");
        if (!a.is_integral()) *out = Item(n.kind == Kind::Negative ? -a.number : a.number);
        else if (n.kind == Kind::Positive) *out = Item::whole(a.integer);
        else return arithmetic(op('-'), Item::whole(0), a, out);
        return true;
      }
      default: return fail("an expression that is not valid");
    }
  }
  bool evaluate_items(const Node& n, Item* out) {
    Container* made;
    if (!make(n.kind == Kind::List ? Type::List : n.kind == Kind::Tuple ? Type::Tuple : Type::Dict, out, &made)) [[unlikely]] return false;
    const bool dict = n.kind == Kind::Dict;
    for (uint32_t i = 0; i < n.count; ++i) {
      Item item, value;
      if (!evaluate(program_.child(n, i), &item)) return false;
      if (dict ? !evaluate(program_.child(n, ++i), &value) || !dict_set(made, item, value) : !made->items.push_back(item)) return false;
    }
    return true;
  }
  bool evaluate_lookup(const Node& n, Item* out) {
    Item item, key;
    if (!evaluate(n.a, &item)) return false;
    if (n.kind == Kind::Attribute) return attribute(item, program_.names[n.name], out);
    const Node& index = program_.nodes[n.b];
    if (index.kind == Kind::Slice) return slice(item, index, out);
    return evaluate(n.b, &key) && subscript(item, key, out);
  }
  bool evaluate_call(const Node& n, const Item* caller, Item* out) {
    Item callee;
    Arguments arguments(memory_);
    const Node& what = program_.nodes[n.a];
    bool method = what.kind == Kind::Attribute;
    if (!evaluate(method ? what.a : n.a, &callee)) return false;
    if (method && !has_method(callee, program_.name(what.name))) {
      const Item self = callee;
      method = false;
      if (!attribute(self, program_.names[what.name], &callee)) return false;
    }
    if (callee.is(Type::Undefined)) return undefined(callee);
    if (!gather(n, &arguments)) return false;
    if (caller) {
      Item name;
      if (!make_text("caller", &name) || !push_argument(name, *caller, &arguments)) [[unlikely]] return false;
    }
    return method ? call_method(callee, program_.name(what.name), arguments, out) : call(callee, arguments, out);
  }
  bool evaluate_filter(const Node& n, Item* out) {
    Item value;
    Arguments arguments(memory_);
    if (!evaluate(n.a, &value) || !gather(n, &arguments)) return false;
    if (n.kind == Kind::Filter) return apply_filter(program_.name(n.name), value, arguments, out);
    bool yes = false;
    if (!apply_test(program_.name(n.name), value, arguments, &yes)) return false;
    *out = Item::boolean(yes != (n.op == 1));
    return true;
  }
  bool evaluate_compare(const Node& n, Item* out) {
    Item left, right;
    bool yes = true;
    if (!evaluate(n.a, &left)) return false;
    for (uint32_t i = 0; i < n.count && yes; ++i) {
      const Node& next = program_.nodes[program_.child(n, i)];
      if (!evaluate(next.a, &right) || !compare(next.op, left, right, &yes)) return false;
      left = util::move(right);
    }
    *out = Item::boolean(yes);
    return true;
  }

  // ---- statements

  bool write(StringView text) {
    if (text.size() > ChatTemplate::kMaxOutput - out_->size()) return fail("the text is too long");
    return work(text.size()) && out_->append(text);
  }
  Flow run_block(uint32_t id) {
    const Node& n = program_.nodes[id];
    if (n.op == 0) return run_range(n);
    const Scoped inner(this, scope_);
    return inner.scope ? run_range(n) : Flow::Failed;
  }
  Flow run_range(const Node& n) {
    for (uint32_t i = 0; i < n.count; ++i) {
      const Flow flow = run(program_.child(n, i));
      if (flow != Flow::Next) return flow;
    }
    return Flow::Next;
  }
  Flow run(uint32_t id) {
    const Node& n = program_.nodes[id];
    const Nesting nesting(&depth_);
    const Flow flow = depth_ > kMaxRenderDepth ? result(fail("nested too deeply")) : step() ? run_node(n, id) : Flow::Failed;
    if (flow == Flow::Failed && error_line_ == 0) [[unlikely]] error_line_ = n.line;
    return flow;
  }
  static Flow result(bool ok) { return ok ? Flow::Next : Flow::Failed; }
  Flow run_node(const Node& n, uint32_t id) {
    switch (n.kind) {
      case Kind::Output: return result(write(program_.texts[n.name]->view()));
      case Kind::Print: {
        Item value;
        if (!evaluate(n.a, &value)) return Flow::Failed;
        if (value.is_text()) return result(write(value.view()));
        return result(as_text(value, &value) && write(value.view()));
      }
      case Kind::If:
        for (uint32_t i = 0; i < n.count; ++i) {
          const Node& branch = program_.nodes[program_.child(n, i)];
          Item value;
          if (branch.a != kNone && !evaluate(branch.a, &value)) return Flow::Failed;
          if (branch.a == kNone || truthy(value)) return run_block(branch.b);
        }
        return Flow::Next;
      case Kind::For: {
        Item over;
        return evaluate(n.b, &over) ? run_loop(n, id, over, 0) : Flow::Failed;
      }
      case Kind::Set: {
        Item value;
        return result(evaluate(n.b, &value) && assign(n.a, value));
      }
      case Kind::SetBlock: {
        Item value;
        return result(filtered_block(n, &value) && assign(n.a, value));
      }
      case Kind::FilterBlock: {
        Item value;
        return result(filtered_block(n, &value) && as_text(value, &value) && write(value.view()));
      }
      case Kind::Block: return run_block(id);
      case Kind::Macro: {
        Item macro;
        return result(make_macro(id, &macro) && define(scope_, n.name, util::move(macro)));
      }
      case Kind::CallBlock: {
        Item caller, value;
        return result(make_macro(n.b, &caller) && evaluate_call(program_.nodes[n.a], &caller, &value) && as_text(value, &value) && write(value.view()));
      }
      case Kind::With: {
        List<Item> values(memory_);      // (all are found before any is set)
        for (uint32_t i = 0; i < n.count; ++i) {
          Item value;
          if (!evaluate(program_.nodes[program_.child(n, i)].b, &value) || !values.push_back(value)) return Flow::Failed;
        }
        const Scoped inner(this, scope_);
        if (!inner.scope) [[unlikely]] return Flow::Failed;
        for (uint32_t i = 0; i < n.count; ++i)
          if (!assign(program_.nodes[program_.child(n, i)].a, values[i])) return Flow::Failed;
        return run_block(n.c);
      }
      case Kind::Break: return Flow::Break;
      case Kind::Continue: return Flow::Continue;
      case Kind::Do: {
        Item value;
        return result(evaluate(n.a, &value));
      }
      default: return result(fail("a statement that is not valid"));
    }
  }
  bool make_macro(uint32_t id, Item* out) {
    Container* macro;
    if (!make(Type::Macro, out, &macro)) [[unlikely]] return false;
    macro->node = id;
    macro->scope = scope_;
    keep_scopes();
    return true;
  }
  // What block c wrote, through the filters b.
  bool filtered_block(const Node& n, Item* out) {
    if (!capture(n.c, out)) return false;
    if (n.b == kNone) return true;
    const Item before = block_input_;
    block_input_ = *out;
    const bool ok = evaluate(n.b, out);
    block_input_ = before;
    return ok;
  }

  Flow run_loop(const Node& n, uint32_t id, const Item& over, uint32_t level) {
    Container *all, *loop;
    Item items, loop_item;
    if (depth_ > kMaxRenderDepth) return result(fail("nested too deeply"));
    if (!sequence(over, &all)) return Flow::Failed;
    Scope* const outer = scope_;
    if (n.c != kNone) {      // the condition counts before the loop does: loop.index and loop.last are about what is left
      Container* left;
      if (!make(Type::List, &items, &left)) [[unlikely]] return Flow::Failed;
      for (uint64_t i = 0; i < all->items.count(); ++i) {
        const Scoped inner(this, outer);
        const Item item = all->items[i];
        Item yes;
        if (!inner.scope || !step() || !assign(n.a, item) || !evaluate(n.c, &yes)) return Flow::Failed;
        if (truthy(yes) && !left->items.push_back(item)) [[unlikely]] return Flow::Failed;
      }
    } else {
      items = Item(Type::List, all);
    }
    if (items.container->items.count() == 0) return n.d != kNone ? run_block(n.d) : Flow::Next;
    if (!make(Type::Loop, &loop_item, &loop) || !loop->items.push_back(items)) [[unlikely]] return Flow::Failed;
    loop->node = id;
    loop->level = level;
    if (n.op == 1) {      // recursive: loop(...) runs it again
      loop->scope = outer;
      keep_scopes();
    }
    for (uint64_t i = 0; i < items.container->items.count(); ++i) {
      const Scoped inner(this, outer);      // (what an iteration sets is gone in the next)
      const Item item = items.container->items[i];
      loop->at = i;
      if (!inner.scope || !step() || (loop_name_ != kNone && !define(inner.scope, loop_name_, Item(loop_item))) || !assign(n.a, item)) return Flow::Failed;
      const Flow flow = run_range(n);
      if (flow == Flow::Failed) return flow;
      if (flow == Flow::Break) break;
    }
    return Flow::Next;
  }

  const Program& program_;
  LimitedMemory memory_;      // (before everything that takes memory from it)
  const TemplateClock& now_;
  String* out_;               // where statements write
  List<UniquePointer<Container>> containers_;
  List<UniquePointer<Scope>> scopes_;
  List<Scope*> free_scopes_;
  List<Item> letters_;
  Item block_input_;
  Scope* scope_ = nullptr;
  uint32_t loop_name_ = program_.find_name("loop");
  uint32_t depth_ = 0;
  uint64_t steps_ = 0;
  bool failed_ = false;
  bool raised_ = false;       // by raise_exception
  uint32_t error_line_ = 0;
  String message_{memory_};
};

}  // namespace

bool ChatTemplate::parse(StringView source, String* error) {
  program_.reset();
  if (source.size() > kMaxSource) [[unlikely]] {
    if (error) (void)error->assign("the template is too long");
    return false;
  }
  // As Jinja does: line ends are line feeds, and one at the very end does not count.
  String text(allocator_);
  bool ok = text.reserve(source.size());
  for (uint64_t i = 0; ok && i < source.size(); ++i) {
    const bool pair = source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n';
    if (!pair) ok = text.push_back(source[i] == '\r' ? '\n' : source[i]);
  }
  if (text.view().ends_with('\n')) text.truncate(text.size() - 1);
  UniquePointer<Program> program = UniquePointer<Program>::make(allocator_, allocator_);
  if (!ok || !program) [[unlikely]] {
    if (error) (void)error->assign("out of memory");
    return false;
  }
  Parser<Program> parser(allocator_, text, program.get(), error);
  if (!parser.run()) {
    parser.report();
    return false;
  }
  program_ = util::move(program);
  return true;
}

bool ChatTemplate::render(const Value& variables, const TemplateClock& now, String* out, String* error) const {
  out->clear();
  if (!program_) {
    if (error) (void)error->assign("there is no template");
    return false;
  }
  Renderer<Program> renderer(*program_, allocator_, now, out);
  if (renderer.run(variables)) return true;
  renderer.report(error);
  out->clear();
  return false;
}

}  // namespace ai
