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

#include "Database/Sqlite/Parser.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

namespace {
// How tightly operators bind, from OR to ||.
enum Level : uint32_t { kOr = 1, kAnd, kNot, kEquality, kComparison, kEscape, kBits, kSum, kProduct, kConcat, kCollate };
constexpr uint32_t kMaxVariables = 250000;

struct Operator {
  Op op;
  uint32_t level;
};
Operator binary_operator(Tok type) {
  switch (type) {
    case Tok::Or: return {Op::Or, kOr};
    case Tok::And: return {Op::And, kAnd};
    case Tok::Equal: return {Op::Equal, kEquality};
    case Tok::NotEqual: return {Op::NotEqual, kEquality};
    case Tok::Less: return {Op::Less, kComparison};
    case Tok::LessEqual: return {Op::LessEqual, kComparison};
    case Tok::Greater: return {Op::Greater, kComparison};
    case Tok::GreaterEqual: return {Op::GreaterEqual, kComparison};
    case Tok::BitAnd: return {Op::BitAnd, kBits};
    case Tok::BitOr: return {Op::BitOr, kBits};
    case Tok::ShiftLeft: return {Op::ShiftLeft, kBits};
    case Tok::ShiftRight: return {Op::ShiftRight, kBits};
    case Tok::Plus: return {Op::Add, kSum};
    case Tok::Minus: return {Op::Subtract, kSum};
    case Tok::Star: return {Op::Multiply, kProduct};
    case Tok::Slash: return {Op::Divide, kProduct};
    case Tok::Percent: return {Op::Remainder, kProduct};
    case Tok::Concat: return {Op::Concat, kConcat};
    default: return {Op::Null, 0};
  }
}
}  // namespace

Parser::Parser(Arena& arena, Fault& fault, const StackLimit& stack, StringView sql, uint64_t at, uint32_t first_variable)
    : arena_(arena), fault_(fault), stack_(stack), sql_(sql), at_(at), token_start_(at), last_end_(at), variables_(first_variable) {
  advance();
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Tokens

void Parser::advance() {
  last_type_ = token_.type;
  last_end_ = token_start_ + token_.text.size();
  token_ = next_token(sql_, &at_);
  token_start_ = at_ - token_.text.size();
}

Tok Parser::peek_type(uint32_t ahead) {
  uint64_t at = at_;
  Tok type = Tok::End;
  for (; ahead; --ahead) type = next_token(sql_, &at).type;
  return type;
}

bool Parser::syntax_error() {
  if (is(Tok::End)) return fault_.set(Code::Error, "incomplete input");
  if (is(Tok::Illegal) && token_.text[0] != '#') return fault_.set(Code::Error, "unrecognized token: \"", token_.text, "\"");
  return fault_.set(Code::Error, "near \"", token_.text, "\": syntax error");
}

StringView Parser::text_from(uint64_t start) const { return last_end_ > start ? sql_.substr(start, last_end_ - start) : StringView("", 0); }

bool Parser::parse_name(Name* out) {
  if (!at_name()) return syntax_error();
  out->token = token_.text;
  if (!unquote(arena_, token_.text, &out->text)) [[unlikely]] return false;
  advance();
  return true;
}

bool Parser::parse_name_or_text(Name* out) {
  if (!is(Tok::String)) return parse_name(out);
  out->token = token_.text;
  if (!unquote(arena_, token_.text, &out->text)) [[unlikely]] return false;
  advance();
  return true;
}

// [schema.]name. (A name may also be 'x'.)
bool Parser::parse_qualified(Name* schema, Name* name) {
  if (!parse_name_or_text(name)) return false;
  if (!accept(Tok::Dot)) return true;
  *schema = *name;
  return parse_name_or_text(name);
}

StringView Parser::variable_name(uint32_t number) const {
  for (const NamedVariable& v : names_)
    if (v.number == number) return v.name;
  return StringView();
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Expressions

bool Parser::finish(Expr* e, uint64_t start) {
  if (!e) [[unlikely]] return false;
  for (Expr* x : e->list) e->height = x->height >= e->height ? x->height + 1 : e->height;
  if (e->height > kMaxExprDepth) return fault_.set(Code::Error, "Expression tree is too large (maximum depth 1000)");
  e->span = text_from(start);
  return true;
}

bool Parser::parse_expr(Expr** out, uint32_t level) {
  if (!stack_.enough()) [[unlikely]] return fault_.set(Code::Error, "Expression tree is too large (maximum depth 1000)");
  const uint64_t start = token_start_;
  Expr* left;
  if (is(Tok::Not) && level <= kNot) {
    advance();
    Expr* operand;
    if (!parse_expr(&operand, kNot)) return false;
    left = node(Op::Not, operand);
    if (!finish(left, start)) return false;
  } else if (!parse_prefix(&left)) {
    return false;
  }
  for (;;) {
    const Tok type = token_.type;
    const Operator binary = binary_operator(type);
    if (binary.level) {
      if (binary.level <= level) break;
      advance();
      Expr* right;
      // (NOT may stand behind any operator, and takes in all that binds tighter than itself)
      if (!parse_expr(&right, is(Tok::Not) ? kNot : binary.level)) return false;
      left = node(binary.op, left, right);
      if (!finish(left, start)) return false;
      continue;
    }
    if (type == Tok::Arrow || type == Tok::ArrowArrow) {
      if (kConcat <= level) break;
      advance();
      Expr* right;
      if (!parse_expr(&right, kConcat) || !make_function(&left, type == Tok::Arrow ? "->" : "->>", left, right) || !finish(left, start)) return false;
      continue;
    }
    if (type == Tok::Collate) {
      if (kCollate <= level) break;
      advance();
      left = node(Op::Collate, left);
      if (!left || !parse_name_or_text(&left->name) || !finish(left, start)) return false;
      continue;
    }
    if (kEquality <= level) break;
    if (type == Tok::IsNull || type == Tok::NotNull) {
      advance();
      left = node(type == Tok::IsNull ? Op::IsNull : Op::NotNull, left);
      if (!finish(left, start)) return false;
      continue;
    }
    if (type == Tok::Is) {
      advance();
      bool same = !accept(Tok::Not);
      if (is(Tok::Distinct)) {   // IS [NOT] DISTINCT FROM
        advance();
        if (!expect(Tok::From)) return false;
        same = !same;
      }
      Expr* right;
      if (!parse_expr(&right, is(Tok::Not) ? kNot : kEquality)) return false;
      if (right->op == Op::Null && right->span.size() == 4) left = node(same ? Op::IsNull : Op::NotNull, left);
      else left = node(same ? Op::Is : Op::IsNot, left, right);
      if (!finish(left, start)) return false;
      continue;
    }
    bool negated = false;
    Tok what = type;
    if (type == Tok::Not) {
      what = peek_type();
      if (what != Tok::Like && what != Tok::Glob && what != Tok::Regexp && what != Tok::Match && what != Tok::Between && what != Tok::In && what != Tok::Null) break;
      negated = true;
      advance();
    }
    if (what == Tok::Null && negated) {   // NOT NULL
      advance();
      left = node(Op::NotNull, left);
    } else if (what == Tok::Like || what == Tok::Glob || what == Tok::Regexp || what == Tok::Match) {
      advance();
      Expr* pattern;
      Expr* escape = nullptr;
      if (!parse_expr(&pattern, kEquality)) return false;
      if (accept(Tok::Escape) && !parse_expr(&escape, kEscape)) return false;
      const char* name = what == Tok::Like ? "like" : what == Tok::Glob ? "glob" : what == Tok::Regexp ? "regexp" : "match";
      if (!make_function(&left, name, pattern, left, escape)) return false;
      if (negated) {
        if (!finish(left, start)) return false;
        left = node(Op::Not, left);
      }
    } else if (what == Tok::Between) {
      advance();
      Expr* low;
      Expr* high;
      if (!parse_expr(&low, kAnd) || !expect(Tok::And) || !parse_expr(&high, kEquality)) return false;
      left = node(Op::Between, left);
      if (!left || !left->list.push(arena_, low) || !left->list.push(arena_, high)) [[unlikely]] return false;
      left->negated = negated;
    } else if (what == Tok::In) {
      advance();
      left = node(Op::In, left);
      if (!left) [[unlikely]] return false;
      left->negated = negated;
      if (accept(Tok::LeftParen)) {
        if (at_select()) {
          if (!parse_select(&left->select)) return false;
        } else if (!is(Tok::RightParen) && !parse_list(&left->list)) {
          return false;
        }
        if (!expect(Tok::RightParen)) return false;
        if (!left->select && left->list.empty()) {   // nothing is in nothing: TRUE or FALSE, whatever is on the left
          left = node(Op::Integer);
          if (!left) [[unlikely]] return false;
          left->integer = negated;
          left->star = true;
        }
      } else {
        // IN table, IN function(...)
        SourceItem* item = arena_.make<SourceItem>();
        Select* select = arena_.make<Select>();
        if (!item || !select) [[unlikely]] return false;
        if (!parse_qualified(&item->schema, &item->name)) return false;
        if (accept(Tok::LeftParen)) {
          item->has_arguments = true;
          if (!is(Tok::RightParen) && !parse_list(&item->arguments)) return false;
          if (!expect(Tok::RightParen)) return false;
        }
        ResultColumn all;
        all.star = true;
        if (!select->from.push(arena_, item) || !select->result.push(arena_, all)) [[unlikely]] return false;
        left->select = select;
      }
    } else {
      break;
    }
    if (!finish(left, start)) return false;
  }
  *out = left;
  return true;
}

bool Parser::parse_prefix(Expr** out) {
  if (!stack_.enough()) [[unlikely]] return fault_.set(Code::Error, "Expression tree is too large (maximum depth 1000)");
  const uint64_t start = token_start_;
  const Op op = is(Tok::Minus) ? Op::Negate : is(Tok::Plus) ? Op::Plus : is(Tok::BitNot) ? Op::BitNot : Op::Null;
  if (op == Op::Null) return parse_primary(out);
  advance();
  Expr* operand;
  if (!parse_prefix(&operand)) return false;
  // A sign in front of a number is part of it: this is how -9223372036854775808 is written.
  if (op == Op::Negate && operand->op == Op::Integer && operand->integer != INT64_MIN && !operand->parenthesized) {
    operand->integer = -operand->integer;
    *out = operand;
    return finish(operand, start);
  }
  if (op == Op::Negate && operand->op == Op::Real && !operand->parenthesized) {
    if (operand->real == 9223372036854775808.0 && operand->text.size() == 19) {
      operand->op = Op::Integer;
      operand->integer = INT64_MIN;
    } else {
      operand->real = -operand->real;
    }
    *out = operand;
    return finish(operand, start);
  }
  *out = node(op, operand);
  return finish(*out, start);
}

bool Parser::parse_list(Vec<Expr*>* out) {
  do {
    Expr* e;
    if (!parse_expr(&e) || !out->push(arena_, e)) return false;
  } while (accept(Tok::Comma));
  return true;
}

bool Parser::parse_order_list(Vec<OrderTerm>* out) {
  do {
    OrderTerm term;
    if (!parse_expr(&term.expr)) return false;
    if (accept(Tok::Desc)) term.descending = true;
    else (void)accept(Tok::Asc);
    if (is(Tok::Nulls)) {
      advance();
      if (is(Tok::First)) term.nulls = 1;
      else if (is(Tok::Last)) term.nulls = 2;
      else return syntax_error();
      advance();
    }
    if (!out->push(arena_, term)) [[unlikely]] return false;
  } while (accept(Tok::Comma));
  return true;
}

bool Parser::make_function(Expr** out, const char* name, Expr* a, Expr* b, Expr* c) {
  Expr* e = node(Op::Function);
  if (!e) [[unlikely]] return false;
  e->name.text = StringView(name);
  Expr* const arguments[] = {a, b, c};
  for (Expr* x : arguments)
    if (x && !e->list.push(arena_, x)) [[unlikely]] return false;
  *out = e;
  return true;
}

bool Parser::parse_variable(Expr** out) {
  Expr* e = node(Op::Variable);
  if (!e) [[unlikely]] return false;
  const StringView text = token_.text;
  uint32_t number = 0;
  if (text.size() == 1) {
    number = ++variables_;
  } else {
    uint64_t n;
    if (text[0] == '?') {
      if (!text.substr(1).parse_uint(&n) || n == 0 || n > kMaxVariables) return fault_.set(Code::Error, "variable number must be between ?1 and ?250000");
      number = static_cast<uint32_t>(n);
    }
    for (const NamedVariable& v : names_)
      if (number == 0 && v.name.equals(text)) number = v.number;
    if (number == 0) number = variables_ + 1;
    variables_ = number > variables_ ? number : variables_;
    if (variable_name(number).empty() && !names_.push(arena_, NamedVariable{text, number})) [[unlikely]] return false;
  }
  if (variables_ > kMaxVariables) return fault_.set(Code::Error, "too many SQL variables");
  e->slot = number;
  advance();
  *out = e;
  return true;
}

bool Parser::parse_primary(Expr** out) {
  const uint64_t start = token_start_;
  Expr* e = nullptr;
  switch (token_.type) {
    case Tok::Null:
      e = node(Op::Null);
      advance();
      break;
    case Tok::Integer: case Tok::Float: {
      e = node(Op::Integer);
      if (!e) [[unlikely]] return false;
      StringView text = token_.text;
      if (text.contains('_')) {
        const ByteView plain = arena_.allocate(text.size());
        if (plain.empty()) [[unlikely]] return false;
        uint64_t n = 0;
        for (char c : text)
          if (c != '_') plain[n++] = static_cast<uint8_t>(c);
        text = StringView(ConstByteView(plain).first(n));
      }
      if (token_.type == Tok::Float) {
        e->op = Op::Real;
        (void)read_real(text, &e->real);
      } else if (text.size() > 2 && (text[1] == 'x' || text[1] == 'X')) {
        uint64_t v = 0, digits = 0;
        for (char c : text.substr(2)) {
          v = (v << 4) | static_cast<uint32_t>(hex_digit(c));
          digits += digits || c != '0';
        }
        if (digits > 16) return fault_.set(Code::Error, "hex literal too big: ", token_.text);
        e->integer = static_cast<int64_t>(v);
        e->parenthesized = v >> 63;   // (a sign in front of it is an operation then, not part of the number)
      } else if (read_integer(text, &e->integer) != IntegerText::Whole) {
        e->op = Op::Real;             // too big for a whole number
        (void)read_real(text, &e->real);
        while (text.size() > 1 && text[0] == '0') text = text.substr(1);
        e->text = text;
      }
      advance();
      break;
    }
    case Tok::String:
      e = node(Op::String);
      if (!e || !unquote(arena_, token_.text, &e->text)) [[unlikely]] return false;
      advance();
      break;
    case Tok::Blob: {
      e = node(Op::Blob);
      if (!e) [[unlikely]] return false;
      const StringView digits = token_.text.substr(2, token_.text.size() - 3);
      const ByteView bytes = arena_.allocate(digits.size() / 2);
      if (bytes.size() != digits.size() / 2) [[unlikely]] return false;
      for (uint64_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(hex_digit(digits[2 * i]) * 16 + hex_digit(digits[2 * i + 1]));
      e->text = StringView(ConstByteView(bytes));
      advance();
      break;
    }
    case Tok::Variable:
      if (!parse_variable(&e)) return false;
      break;
    case Tok::LeftParen: {
      advance();
      if (at_select()) {
        e = node(Op::Subquery);
        if (!e || !parse_select(&e->select) || !expect(Tok::RightParen)) return false;
        break;
      }
      if (!parse_expr(&e)) return false;
      if (is(Tok::Comma)) {
        Expr* vector = node(Op::Vector);
        if (!vector || !vector->list.push(arena_, e)) [[unlikely]] return false;
        advance();
        if (!parse_list(&vector->list)) return false;
        e = vector;
      }
      if (!expect(Tok::RightParen)) return false;
      e->parenthesized = true;
      break;
    }
    case Tok::Exists:
      advance();
      e = node(Op::Exists);
      if (!e || !expect(Tok::LeftParen) || !parse_select(&e->select) || !expect(Tok::RightParen)) return false;
      break;
    case Tok::Case:
      if (!parse_case(&e)) return false;
      break;
    case Tok::CurrentDate: case Tok::CurrentTime: case Tok::CurrentTimestamp:
      if (!make_function(&e, is(Tok::CurrentDate) ? "current_date" : is(Tok::CurrentTime) ? "current_time" : "current_timestamp", nullptr, nullptr)) [[unlikely]] return false;
      advance();
      break;
    default: {
      if (is(Tok::Cast) && peek_type() == Tok::LeftParen) {
        advance();
        advance();
        e = node(Op::Cast);
        StringView type;
        if (!e || !parse_expr(&e->left) || !expect(Tok::As) || !parse_type(&type) || !expect(Tok::RightParen)) return false;
        e->name.text = type;
        e->affinity = type.empty() ? Affinity::Numeric : affinity_of_type(type);
        e->height = e->left->height + 1;
        break;
      }
      if (is(Tok::Raise) && peek_type() == Tok::LeftParen) {
        if (!parse_raise(&e)) return false;
        break;
      }
      const bool quoted = is(Tok::QuotedId);
      Name name;
      if (!parse_name(&name)) return false;
      if (is(Tok::LeftParen) && !quoted) return parse_function(out, name, start);
      if (is(Tok::LeftParen)) return parse_function(out, name, start);
      e = node(Op::Name);
      if (!e) [[unlikely]] return false;
      e->quoted = quoted;
      if (accept(Tok::Dot)) {
        e->table = name;
        e->quoted = false;
        if (!parse_name_or_text(&name)) return false;
        if (accept(Tok::Dot)) {
          e->schema = e->table;
          e->table = name;
          if (!parse_name_or_text(&name)) return false;
        }
      }
      e->name = name;
      break;
    }
  }
  if (!finish(e, start)) return false;
  *out = e;
  return true;
}

bool Parser::parse_case(Expr** out) {
  advance();
  Expr* e = node(Op::Case);
  if (!e) [[unlikely]] return false;
  if (!is(Tok::When) && !parse_expr(&e->left)) return false;
  if (!is(Tok::When)) return syntax_error();
  while (accept(Tok::When)) {
    Expr* when;
    Expr* then;
    if (!parse_expr(&when) || !expect(Tok::Then) || !parse_expr(&then) || !e->list.push(arena_, when) || !e->list.push(arena_, then)) return false;
  }
  if (accept(Tok::Else) && !parse_expr(&e->right)) return false;
  if (!expect(Tok::EndKey)) return false;
  const uint32_t a = e->left ? e->left->height : 0, b = e->right ? e->right->height : 0;
  e->height = 1 + (a > b ? a : b);
  *out = e;
  return true;
}

bool Parser::parse_raise(Expr** out) {
  advance();
  advance();
  Expr* e = node(Op::Raise);
  if (!e) [[unlikely]] return false;
  if (accept(Tok::Ignore)) {
    e->raise = Conflict::Ignore;
  } else {
    e->raise = is(Tok::Rollback) ? Conflict::Rollback : is(Tok::Abort) ? Conflict::Abort : is(Tok::Fail) ? Conflict::Fail : Conflict::Default;
    if (e->raise == Conflict::Default) return syntax_error();
    advance();
    if (!expect(Tok::Comma) || !parse_name_or_text(&e->name)) return false;
  }
  *out = e;
  return expect(Tok::RightParen);
}

bool Parser::parse_function(Expr** out, const Name& name, uint64_t start) {
  advance();   // (
  Expr* e = node(Op::Function);
  if (!e) [[unlikely]] return false;
  e->name = name;
  if (accept(Tok::Star)) {
    e->star = true;
  } else if (!is(Tok::RightParen)) {
    if (accept(Tok::Distinct)) e->distinct = true;
    else (void)accept(Tok::All);
    if (!parse_list(&e->list)) return false;
    if (accept(Tok::Order) && (!expect(Tok::By) || !parse_order_list(&e->order))) return false;
  }
  if (!expect(Tok::RightParen)) return false;
  if (e->list.count() > 127) return fault_.set(Code::Error, "too many arguments on function ", name.text);
  if (is(Tok::Filter) && peek_type() == Tok::LeftParen) {
    advance();
    advance();
    if (!expect(Tok::Where) || !parse_expr(&e->filter) || !expect(Tok::RightParen)) return false;
  }
  if (is(Tok::Over)) {
    const Tok next = peek_type();
    if (next == Tok::LeftParen || next == Tok::Id || next == Tok::QuotedId || is_name_keyword(next)) {
      advance();
      e->window = arena_.make<WindowSpec>();
      if (!e->window) [[unlikely]] return false;
      if (is(Tok::LeftParen)) {
        if (!parse_window(e->window)) return false;
      } else {
        e->window->reference = true;
        if (!parse_name(&e->window->name)) return false;
      }
    }
  }
  if (!finish(e, start)) return false;
  *out = e;
  return true;
}

bool Parser::parse_bound(FrameBound* bound, Expr** offset, bool start) {
  if (is(Tok::Unbounded)) {
    advance();
    if (start ? is(Tok::Preceding) : is(Tok::Following)) {
      *bound = start ? FrameBound::UnboundedPreceding : FrameBound::UnboundedFollowing;
      advance();
      return true;
    }
    return syntax_error();
  }
  if (is(Tok::Current)) {
    advance();
    *bound = FrameBound::CurrentRow;
    return expect(Tok::Row);
  }
  if (!parse_expr(offset)) return false;
  if (is(Tok::Preceding)) *bound = FrameBound::Preceding;
  else if (is(Tok::Following)) *bound = FrameBound::Following;
  else return syntax_error();
  advance();
  return true;
}

// ( [base] [PARTITION BY ...] [ORDER BY ...] [frame] )
bool Parser::parse_window(WindowSpec* w) {
  if (!expect(Tok::LeftParen)) return false;
  const bool keyword = (is(Tok::Partition) && peek_type() == Tok::By) || is(Tok::Order) || is(Tok::Range) || is(Tok::Rows) || is(Tok::Groups);
  if (!keyword && !is(Tok::RightParen) && !parse_name(&w->base)) return false;
  if (accept(Tok::Partition) && (!expect(Tok::By) || !parse_list(&w->partition))) return false;
  if (accept(Tok::Order) && (!expect(Tok::By) || !parse_order_list(&w->order))) return false;
  if (is(Tok::Range) || is(Tok::Rows) || is(Tok::Groups)) {
    w->has_frame = true;
    w->type = is(Tok::Range) ? FrameType::Range : is(Tok::Rows) ? FrameType::Rows : FrameType::Groups;
    advance();
    if (accept(Tok::Between)) {
      if (!parse_bound(&w->start, &w->start_offset, true) || !expect(Tok::And) || !parse_bound(&w->end, &w->end_offset, false)) return false;
    } else if (!parse_bound(&w->start, &w->start_offset, true)) {
      return false;
    }
    if (static_cast<uint8_t>(w->end) < static_cast<uint8_t>(FrameBound::CurrentRow) && w->start == FrameBound::CurrentRow) return fault_.set(Code::Error, "unsupported frame specification");
    if ((w->start == FrameBound::Following && (w->end == FrameBound::Preceding || w->end == FrameBound::CurrentRow))) return fault_.set(Code::Error, "unsupported frame specification");
    if (is(Tok::Exclude)) {
      advance();
      if (accept(Tok::No)) {
        if (!expect(Tok::Others)) return false;
      } else if (accept(Tok::Current)) {
        if (!expect(Tok::Row)) return false;
        w->exclude = FrameExclude::CurrentRow;
      } else if (accept(Tok::Group)) {
        w->exclude = FrameExclude::Group;
      } else if (accept(Tok::Ties)) {
        w->exclude = FrameExclude::Ties;
      } else {
        return syntax_error();
      }
    }
  }
  return expect(Tok::RightParen);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// SELECT

bool Parser::parse_with(With** out) {
  *out = nullptr;
  if (!accept(Tok::With)) return true;
  With* with = arena_.make<With>();
  if (!with) [[unlikely]] return false;
  if (is(Tok::Recursive) && peek_type() != Tok::As && peek_type() != Tok::LeftParen) {
    advance();
    with->recursive = true;
  }
  do {
    CommonTable* table = arena_.make<CommonTable>();
    if (!table || !parse_name(&table->name)) return false;
    if (accept(Tok::LeftParen)) {
      do {
        Name column;
        if (!parse_name(&column) || !table->columns.push(arena_, column)) return false;
      } while (accept(Tok::Comma));
      if (!expect(Tok::RightParen)) return false;
    }
    if (!expect(Tok::As)) return false;
    if (accept(Tok::Not)) {
      if (!expect(Tok::Materialized)) return false;
      table->materialized = 2;
    } else if (accept(Tok::Materialized)) {
      table->materialized = 1;
    }
    if (!expect(Tok::LeftParen)) return false;
    table->first_variable = variables_;
    const uint64_t start = token_start_;
    Select* checked;   // only to see that it is right: it is parsed again where it is used
    if (!parse_select(&checked)) return false;
    table->body = text_from(start);
    if (!expect(Tok::RightParen)) return false;
    for (const CommonTable* other : with->tables)
      if (same_name(other->name.text, table->name.text)) return fault_.set(Code::Error, "duplicate WITH table name: ", table->name.text);
    if (!with->tables.push(arena_, table)) [[unlikely]] return false;
  } while (accept(Tok::Comma));
  *out = with;
  return true;
}

bool Parser::parse_limit(Expr** limit, Expr** offset) {
  if (!accept(Tok::Limit)) return true;
  if (!parse_expr(limit)) return false;
  if (accept(Tok::Offset)) return parse_expr(offset);
  if (accept(Tok::Comma)) {   // LIMIT offset, limit
    *offset = *limit;
    return parse_expr(limit);
  }
  return true;
}

bool Parser::parse_select(Select** out) {
  if (!stack_.enough()) [[unlikely]] return fault_.set(Code::Error, "parser stack overflow");
  With* with;
  Select* select;
  if (!parse_with(&with)) return false;
  if (!parse_select_core(&select)) return false;
  uint32_t parts = 1;
  while (is(Tok::Union) || is(Tok::Intersect) || is(Tok::Except)) {
    Compound how = is(Tok::Union) ? Compound::Union : is(Tok::Intersect) ? Compound::Intersect : Compound::Except;
    advance();
    if (how == Compound::Union && accept(Tok::All)) how = Compound::UnionAll;
    Select* next;
    if (!parse_select_core(&next)) return false;
    if (++parts > 500) return fault_.set(Code::Error, "too many terms in compound SELECT");
    next->compound = how;
    next->prior = select;
    select = next;
  }
  select->with = with;
  if (accept(Tok::Order) && (!expect(Tok::By) || !parse_order_list(&select->order_by))) return false;
  if (!parse_limit(&select->limit, &select->offset)) return false;
  if (is(Tok::Union) || is(Tok::Intersect) || is(Tok::Except)) {
    const char* clause = select->order_by.count() ? "ORDER BY" : "LIMIT";
    const char* how = is(Tok::Intersect) ? "INTERSECT" : is(Tok::Except) ? "EXCEPT" : peek_type() == Tok::All ? "UNION ALL" : "UNION";
    if (select->order_by.count() || select->limit) return fault_.set(Code::Error, clause, " clause should come after ", how, " not before");
  }
  *out = select;
  return true;
}

bool Parser::parse_select_core(Select** out) {
  Select* s = arena_.make<Select>();
  if (!s) [[unlikely]] return false;
  *out = s;
  if (accept(Tok::Values)) {
    s->values = true;
    do {
      Vec<Expr*> row;
      if (!expect(Tok::LeftParen) || !parse_list(&row) || !expect(Tok::RightParen)) return false;
      if (s->rows.count() && s->rows[0].count() != row.count()) return fault_.set(Code::Error, "all VALUES must have the same number of terms");
      if (!s->rows.push(arena_, row)) [[unlikely]] return false;
    } while (accept(Tok::Comma));
    for (Expr* e : s->rows[0]) {
      ResultColumn column;
      column.expr = e;
      column.span = e->span;
      if (!s->result.push(arena_, column)) [[unlikely]] return false;
    }
    if (s->rows.count() == 1) {   // nothing but a SELECT without a table
      s->values = false;
      s->rows = Vec<Vec<Expr*>>();
    }
    return true;
  }
  if (!expect(Tok::Select)) return false;
  if (accept(Tok::Distinct)) s->distinct = true;
  else (void)accept(Tok::All);
  if (!parse_result_columns(&s->result)) return false;
  if (accept(Tok::From) && !parse_from(&s->from)) return false;
  if (accept(Tok::Where) && !parse_expr(&s->where)) return false;
  if (accept(Tok::Group) && (!expect(Tok::By) || !parse_list(&s->group_by))) return false;
  if (accept(Tok::Having) && !parse_expr(&s->having)) return false;
  if (is(Tok::Window)) {
    const Tok name = peek_type();
    if ((name == Tok::Id || name == Tok::QuotedId || is_name_keyword(name)) && peek_type(2) == Tok::As) {
      advance();
      do {
        WindowSpec* w = arena_.make<WindowSpec>();
        if (!w || !parse_name(&w->name) || !expect(Tok::As) || !parse_window(w) || !s->windows.push(arena_, w)) return false;
      } while (accept(Tok::Comma));
    }
  }
  return true;
}

bool Parser::parse_result_columns(Vec<ResultColumn>* out) {
  do {
    ResultColumn column;
    const uint64_t start = token_start_;
    if (accept(Tok::Star)) {
      column.star = true;
    } else if (at_name() && peek_type() == Tok::Dot && peek_type(2) == Tok::Star) {
      column.star = true;
      if (!parse_name(&column.star_table)) return false;
      advance();
      advance();
    } else {
      if (!parse_expr(&column.expr)) return false;
      column.span = text_from(start);
      if (accept(Tok::As)) {
        if (!parse_name_or_text(&column.alias)) return false;
      } else if (is(Tok::Id) || is(Tok::QuotedId) || is(Tok::String) ||
                 (is_name_keyword(token_.type) && !is(Tok::Window) && !is(Tok::Filter) && !is(Tok::Over))) {
        if (!parse_name_or_text(&column.alias)) return false;
      }
    }
    if (!out->push(arena_, column)) [[unlikely]] return false;
  } while (accept(Tok::Comma));
  return true;
}

bool Parser::parse_source(SourceItem** out) {
  SourceItem* item = arena_.make<SourceItem>();
  if (!item) [[unlikely]] return false;
  *out = item;
  if (accept(Tok::LeftParen)) {
    if (at_select()) {
      if (!parse_select(&item->select)) return false;
    } else {
      // Joins in parentheses: what comes out of them is one source.
      Vec<SourceItem*> inner;
      if (!parse_from(&inner)) return false;
      if (inner.count() == 1 && !inner[0]->is_group) {
        *item = *inner[0];
        if (!expect(Tok::RightParen)) return false;
        Name alias;
        const bool as = accept(Tok::As);
        if (as || is(Tok::Id) || is(Tok::QuotedId) || is(Tok::String)) {
          if (!parse_name_or_text(&alias)) return false;
          item->alias = alias;
        }
        return true;
      }
      Select* select = arena_.make<Select>();
      ResultColumn all;
      all.star = true;
      if (!select || !select->result.push(arena_, all)) [[unlikely]] return false;
      select->from = inner;
      select->group = true;
      item->select = select;
      item->is_group = true;
    }
    if (!expect(Tok::RightParen)) return false;
  } else {
    if (!parse_qualified(&item->schema, &item->name)) return false;
    if (accept(Tok::LeftParen)) {
      item->has_arguments = true;
      if (!is(Tok::RightParen) && !parse_list(&item->arguments)) return false;
      if (!expect(Tok::RightParen)) return false;
    }
  }
  const bool as = accept(Tok::As);
  // (the words of a join are no alias, and neither is INDEXED BY)
  const bool join_word = is(Tok::Left) || is(Tok::Right) || is(Tok::Full) || is(Tok::Cross) || is(Tok::Inner) || is(Tok::Natural) || is(Tok::Outer);
  if (as || is(Tok::Id) || is(Tok::QuotedId) || is(Tok::String) ||
      (is_name_keyword(token_.type) && !join_word && !is(Tok::Indexed) && !(is(Tok::Window) && peek_type(2) == Tok::As))) {
    if (!parse_name_or_text(&item->alias)) return false;
    if (!item->alias.empty()) item->is_group = false;
  }
  if (is(Tok::Indexed)) {
    advance();
    return expect(Tok::By) && parse_name(&item->indexed_by);
  }
  if (is(Tok::Not) && peek_type() == Tok::Indexed) {
    advance();
    advance();
    item->not_indexed = true;
  }
  return true;
}

bool Parser::parse_from(Vec<SourceItem*>* out) {
  uint8_t join = kJoinInner;
  for (;;) {
    SourceItem* item;
    if (!stack_.enough()) [[unlikely]] return fault_.set(Code::Error, "parser stack overflow");
    if (!parse_source(&item)) return false;
    item->join = join;
    if (accept(Tok::On)) {
      if (!parse_expr(&item->on)) return false;
    } else if (accept(Tok::Using)) {
      if (!expect(Tok::LeftParen)) return false;
      do {
        Name column;
        if (!parse_name(&column) || !item->using_columns.push(arena_, column)) return false;
      } while (accept(Tok::Comma));
      if (!expect(Tok::RightParen)) return false;
    }
    if (out->count() == 0 && (item->on || item->using_columns.count())) return fault_.set(Code::Error, "a JOIN clause is required before ", item->on ? "ON" : "USING");
    if ((join & kJoinNatural) && (item->on || item->using_columns.count())) return fault_.set(Code::Error, "a NATURAL join may not have an ON or USING clause");
    if (!out->push(arena_, item)) [[unlikely]] return false;
    if (out->count() > 64) return fault_.set(Code::Error, "at most 64 tables in a join");
    if (accept(Tok::Comma)) {
      join = kJoinInner;
      continue;
    }
    if (accept(Tok::Join)) {
      join = kJoinInner;
      continue;
    }
    // Up to three words in front of JOIN.
    join = kJoinInner;
    bool inner = false, outer = false;
    StringView words[3];
    uint32_t count = 0;
    while (count < 3 && (is(Tok::Natural) || is(Tok::Left) || is(Tok::Right) || is(Tok::Full) || is(Tok::Cross) || is(Tok::Inner) || is(Tok::Outer))) {
      switch (token_.type) {
        case Tok::Natural: join |= kJoinNatural; break;
        case Tok::Left: join |= kJoinLeft; outer = true; break;
        case Tok::Right: join |= kJoinRight; outer = true; break;
        case Tok::Full: join |= kJoinLeft | kJoinRight; outer = true; break;
        case Tok::Cross: join |= kJoinCross; inner = true; break;
        case Tok::Inner: inner = true; break;
        default: outer = true; break;
      }
      words[count++] = token_.text;
      advance();
    }
    if (count == 0) return true;
    if ((inner && outer) || (outer && !(join & (kJoinLeft | kJoinRight)))) {
      if (count == 1) return fault_.set(Code::Error, "unknown join type: ", words[0]);
      if (count == 2) return fault_.set(Code::Error, "unknown join type: ", words[0], " ", words[1]);
      return fault_.set(Code::Error, "unknown join type: ", words[0], " ", words[1], " ", words[2]);
    }
    if (!expect(Tok::Join)) return false;
  }
}

bool Parser::parse_expression_text(Expr** out) { return parse_expr(out) && (is(Tok::End) || syntax_error()); }
bool Parser::parse_select_text(Select** out) { return parse_select(out) && (is(Tok::End) || syntax_error()); }

}  // namespace database::sqlite
