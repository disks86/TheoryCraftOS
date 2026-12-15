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

#include "Database/Sqlite/Token.hpp"

namespace database::sqlite {

namespace {
struct Keyword {
  const char* name;
  Tok type;
  bool usable_as_name;
};
// In the order of the alphabet.
constexpr Keyword kKeywords[] = {
    {"ABORT", Tok::Abort, true}, {"ACTION", Tok::Action, true}, {"ADD", Tok::Add, false}, {"AFTER", Tok::After, true}, {"ALL", Tok::All, false}, {"ALTER", Tok::Alter, false},
    {"ALWAYS", Tok::Always, true}, {"ANALYZE", Tok::Analyze, true}, {"AND", Tok::And, false}, {"AS", Tok::As, false}, {"ASC", Tok::Asc, true}, {"ATTACH", Tok::Attach, true},
    {"AUTOINCREMENT", Tok::Autoincrement, false}, {"BEFORE", Tok::Before, true}, {"BEGIN", Tok::Begin, true}, {"BETWEEN", Tok::Between, false}, {"BY", Tok::By, true},
    {"CASCADE", Tok::Cascade, true}, {"CASE", Tok::Case, false}, {"CAST", Tok::Cast, true}, {"CHECK", Tok::Check, false}, {"COLLATE", Tok::Collate, false}, {"COLUMN", Tok::Column, true},
    {"COMMIT", Tok::Commit, false}, {"CONFLICT", Tok::Conflict, true}, {"CONSTRAINT", Tok::Constraint, false}, {"CREATE", Tok::Create, false}, {"CROSS", Tok::Cross, true},
    {"CURRENT", Tok::Current, true}, {"CURRENT_DATE", Tok::CurrentDate, true}, {"CURRENT_TIME", Tok::CurrentTime, true}, {"CURRENT_TIMESTAMP", Tok::CurrentTimestamp, true},
    {"DATABASE", Tok::Database, true}, {"DEFAULT", Tok::Default, false}, {"DEFERRABLE", Tok::Deferrable, false}, {"DEFERRED", Tok::Deferred, true}, {"DELETE", Tok::Delete, false},
    {"DESC", Tok::Desc, true}, {"DETACH", Tok::Detach, true}, {"DISTINCT", Tok::Distinct, false}, {"DO", Tok::Do, true}, {"DROP", Tok::Drop, false}, {"EACH", Tok::Each, true},
    {"ELSE", Tok::Else, false}, {"END", Tok::EndKey, true}, {"ESCAPE", Tok::Escape, false}, {"EXCEPT", Tok::Except, false}, {"EXCLUDE", Tok::Exclude, true}, {"EXCLUSIVE", Tok::Exclusive, true},
    {"EXISTS", Tok::Exists, false}, {"EXPLAIN", Tok::Explain, true}, {"FAIL", Tok::Fail, true}, {"FILTER", Tok::Filter, true}, {"FIRST", Tok::First, true}, {"FOLLOWING", Tok::Following, true},
    {"FOR", Tok::For, true}, {"FOREIGN", Tok::Foreign, false}, {"FROM", Tok::From, false}, {"FULL", Tok::Full, true}, {"GENERATED", Tok::Generated, true}, {"GLOB", Tok::Glob, true},
    {"GROUP", Tok::Group, false}, {"GROUPS", Tok::Groups, true}, {"HAVING", Tok::Having, false}, {"IF", Tok::If, true}, {"IGNORE", Tok::Ignore, true}, {"IMMEDIATE", Tok::Immediate, true},
    {"IN", Tok::In, false}, {"INDEX", Tok::Index, false}, {"INDEXED", Tok::Indexed, true}, {"INITIALLY", Tok::Initially, true}, {"INNER", Tok::Inner, true}, {"INSERT", Tok::Insert, false},
    {"INSTEAD", Tok::Instead, true}, {"INTERSECT", Tok::Intersect, false}, {"INTO", Tok::Into, false}, {"IS", Tok::Is, false}, {"ISNULL", Tok::IsNull, false}, {"JOIN", Tok::Join, false},
    {"KEY", Tok::Key, true}, {"LAST", Tok::Last, true}, {"LEFT", Tok::Left, true}, {"LIKE", Tok::Like, true}, {"LIMIT", Tok::Limit, false}, {"MATCH", Tok::Match, true},
    {"MATERIALIZED", Tok::Materialized, true}, {"NATURAL", Tok::Natural, true}, {"NO", Tok::No, true}, {"NOT", Tok::Not, false}, {"NOTHING", Tok::Nothing, false}, {"NOTNULL", Tok::NotNull, false},
    {"NULL", Tok::Null, false}, {"NULLS", Tok::Nulls, true}, {"OF", Tok::Of, true}, {"OFFSET", Tok::Offset, true}, {"ON", Tok::On, false}, {"OR", Tok::Or, false}, {"ORDER", Tok::Order, false},
    {"OTHERS", Tok::Others, true}, {"OUTER", Tok::Outer, true}, {"OVER", Tok::Over, true}, {"PARTITION", Tok::Partition, true}, {"PLAN", Tok::Plan, true}, {"PRAGMA", Tok::Pragma, true},
    {"PRECEDING", Tok::Preceding, true}, {"PRIMARY", Tok::Primary, false}, {"QUERY", Tok::Query, true}, {"RAISE", Tok::Raise, true}, {"RANGE", Tok::Range, true}, {"RECURSIVE", Tok::Recursive, true},
    {"REFERENCES", Tok::References, false}, {"REGEXP", Tok::Regexp, true}, {"REINDEX", Tok::Reindex, true}, {"RELEASE", Tok::Release, true}, {"RENAME", Tok::Rename, true}, {"REPLACE", Tok::Replace, true},
    {"RESTRICT", Tok::Restrict, true}, {"RETURNING", Tok::Returning, false}, {"RIGHT", Tok::Right, true}, {"ROLLBACK", Tok::Rollback, true}, {"ROW", Tok::Row, true}, {"ROWS", Tok::Rows, true},
    {"SAVEPOINT", Tok::Savepoint, true}, {"SELECT", Tok::Select, false}, {"SET", Tok::Set, false}, {"TABLE", Tok::Table, false}, {"TEMP", Tok::Temp, true}, {"TEMPORARY", Tok::Temp, true},
    {"THEN", Tok::Then, false}, {"TIES", Tok::Ties, true}, {"TO", Tok::To, false}, {"TRANSACTION", Tok::Transaction, false}, {"TRIGGER", Tok::Trigger, true}, {"UNBOUNDED", Tok::Unbounded, true},
    {"UNION", Tok::Union, false}, {"UNIQUE", Tok::Unique, false}, {"UPDATE", Tok::Update, false}, {"USING", Tok::Using, false}, {"VACUUM", Tok::Vacuum, true}, {"VALUES", Tok::Values, false},
    {"VIEW", Tok::View, true}, {"VIRTUAL", Tok::Virtual, true}, {"WHEN", Tok::When, false}, {"WHERE", Tok::Where, false}, {"WINDOW", Tok::Window, true}, {"WITH", Tok::With, true},
    {"WITHOUT", Tok::Without, true},
};
constexpr uint32_t kKeywordCount = sizeof kKeywords / sizeof kKeywords[0];

const Keyword* find_keyword(StringView word) {
  uint32_t low = 0, high = kKeywordCount;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    const char* name = kKeywords[middle].name;
    int c = 0;
    uint64_t i = 0;
    for (; c == 0 && i < word.size() && name[i]; ++i) c = static_cast<uint8_t>(upper(word[i])) - static_cast<uint8_t>(name[i]);
    if (c == 0) {
      if (i < word.size()) c = 1;
      else if (name[i]) c = -1;
      else return &kKeywords[middle];
    }
    if (c < 0) high = middle;
    else low = middle + 1;
  }
  return nullptr;
}

constexpr bool is_id_char(char c) {
  const uint8_t u = static_cast<uint8_t>(c);
  return u >= 0x80 || static_cast<uint8_t>((u | 32) - 'a') < 26 || static_cast<uint8_t>(u - '0') < 10 || u == '_' || u == '$';
}
}  // namespace

bool is_name_keyword(Tok type) {
  for (const Keyword& k : kKeywords)
    if (k.type == type) return k.usable_as_name;
  return false;
}

bool needs_quotes(StringView name) {
  if (name.empty() || is_digit(name[0]) || name[0] == '$') return true;
  for (char c : name)
    if (!is_id_char(c)) return true;
  return find_keyword(name) != nullptr;
}

Token next_token(StringView sql, uint64_t* at) {
  const uint64_t n = sql.size();
  uint64_t i = *at;
  const auto peek = [&](uint64_t k) -> char { return k < n ? sql.data()[k] : '\0'; };
  // Blanks and comments.
  for (;;) {
    while (i < n && is_space(sql[i])) ++i;
    if (peek(i) == '-' && peek(i + 1) == '-') {
      while (i < n && sql[i] != '\n') ++i;
    } else if (peek(i) == '/' && peek(i + 1) == '*' && i + 2 < n) {
      i += 2;
      while (i < n && !(sql[i] == '*' && peek(i + 1) == '/')) ++i;
      i = i + 2 < n ? i + 2 : n;
    } else {
      break;
    }
  }
  const uint64_t start = i;
  const auto token = [&](Tok type, uint64_t length) {
    *at = start + length;
    return Token{type, sql.substr(start, length)};
  };
  if (i >= n) {
    *at = n;
    return Token{Tok::End, sql.substr(n, 0)};
  }
  const char c = sql[i], d = peek(i + 1);
  switch (c) {
    case '(': return token(Tok::LeftParen, 1);
    case ')': return token(Tok::RightParen, 1);
    case ';': return token(Tok::Semicolon, 1);
    case ',': return token(Tok::Comma, 1);
    case '+': return token(Tok::Plus, 1);
    case '-': return d == '>' ? (peek(i + 2) == '>' ? token(Tok::ArrowArrow, 3) : token(Tok::Arrow, 2)) : token(Tok::Minus, 1);
    case '*': return token(Tok::Star, 1);
    case '/': return token(Tok::Slash, 1);
    case '%': return token(Tok::Percent, 1);
    case '=': return token(Tok::Equal, d == '=' ? 2 : 1);
    case '<': return d == '=' ? token(Tok::LessEqual, 2) : d == '>' ? token(Tok::NotEqual, 2) : d == '<' ? token(Tok::ShiftLeft, 2) : token(Tok::Less, 1);
    case '>': return d == '=' ? token(Tok::GreaterEqual, 2) : d == '>' ? token(Tok::ShiftRight, 2) : token(Tok::Greater, 1);
    case '!': return d == '=' ? token(Tok::NotEqual, 2) : token(Tok::Illegal, 1);
    case '|': return d == '|' ? token(Tok::Concat, 2) : token(Tok::BitOr, 1);
    case '&': return token(Tok::BitAnd, 1);
    case '~': return token(Tok::BitNot, 1);
    case '\'': case '"': case '`': {
      for (++i; i < n; ++i) {
        if (sql[i] != c) continue;
        if (peek(i + 1) != c) return token(c == '\'' ? Tok::String : c == '"' ? Tok::QuotedId : Tok::Id, i + 1 - start);
        ++i;
      }
      return token(Tok::Illegal, n - start);
    }
    case '[': {
      while (i < n && sql[i] != ']') ++i;
      return i < n ? token(Tok::Id, i + 1 - start) : token(Tok::Illegal, n - start);
    }
    case '?':
      for (++i; is_digit(peek(i));) ++i;
      return token(Tok::Variable, i - start);
    case '@': case ':': case '$': case '#': {
      uint64_t names = 0;
      for (++i; i < n; ++i) {
        if (is_id_char(sql[i])) {
          ++names;
        } else if (c == '$' && sql[i] == '(' && names) {   // (a name of Tcl)
          do ++i; while (i < n && !is_space(sql[i]) && sql[i] != ')');
          if (peek(i) == ')') ++i;
          else names = 0;
          break;
        } else if (c == '$' && sql[i] == ':' && peek(i + 1) == ':') {
          ++i;
        } else {
          break;
        }
      }
      return token(names == 0 || c == '#' ? Tok::Illegal : Tok::Variable, i - start);
    }
    default: break;
  }
  if (is_digit(c) || (c == '.' && is_digit(d))) {
    Tok type = Tok::Integer;
    // (a '_' may stand between two digits)
    const auto digits = [&](auto accept) {
      while (accept(peek(i)) || (peek(i) == '_' && i > start && accept(sql[i - 1]) && accept(peek(i + 1)))) ++i;
    };
    if (c == '0' && (d == 'x' || d == 'X') && hex_digit(peek(i + 2)) >= 0) {
      i += 2;
      digits([](char x) { return hex_digit(x) >= 0; });
    } else {
      digits([](char x) { return is_digit(x); });
      if (peek(i) == '.') {
        type = Tok::Float;
        ++i;
        digits([](char x) { return is_digit(x); });
      }
      if ((peek(i) == 'e' || peek(i) == 'E') && (is_digit(peek(i + 1)) || ((peek(i + 1) == '+' || peek(i + 1) == '-') && is_digit(peek(i + 2))))) {
        type = Tok::Float;
        i += 2;
        digits([](char x) { return is_digit(x); });
      }
    }
    while (i < n && is_id_char(sql[i])) {
      type = Tok::Illegal;
      ++i;
    }
    return token(type, i - start);
  }
  if (c == '.') return token(Tok::Dot, 1);
  if ((c == 'x' || c == 'X') && d == '\'') {
    i += 2;
    while (hex_digit(peek(i)) >= 0) ++i;
    const bool good = peek(i) == '\'' && (i - start) % 2 == 0;
    while (i < n && sql[i] != '\'') ++i;
    if (i < n) ++i;
    return token(good ? Tok::Blob : Tok::Illegal, i - start);
  }
  if (!is_id_char(c)) return token(Tok::Illegal, 1);
  while (i < n && is_id_char(sql[i])) ++i;
  const Keyword* keyword = find_keyword(sql.substr(start, i - start));
  return token(keyword ? keyword->type : Tok::Id, i - start);
}

bool unquote(Arena& arena, StringView text, StringView* out) {
  if (text.size() < 2 || (text[0] != '\'' && text[0] != '"' && text[0] != '`' && text[0] != '[')) {
    *out = text;
    return true;
  }
  const char quote = text[0] == '[' ? ']' : text[0];
  const StringView inner = text.substr(1, text.size() - 2);
  if (quote == ']' || !inner.contains(quote)) {
    *out = inner;
    return true;
  }
  const ByteView made = arena.allocate(inner.size());
  if (made.empty()) [[unlikely]] return false;
  uint64_t n = 0;
  for (uint64_t i = 0; i < inner.size(); ++i) {
    made[n++] = static_cast<uint8_t>(inner[i]);
    if (inner[i] == quote) ++i;   // (the second of two)
  }
  *out = StringView(ConstByteView(made).first(n));
  return true;
}

}  // namespace database::sqlite
