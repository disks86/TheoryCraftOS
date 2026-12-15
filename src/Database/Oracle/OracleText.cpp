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
#include "Database/Oracle/OracleText.hpp"

namespace database::oracle {

namespace {

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_letter(char c) { return (upper(c) >= 'A' && upper(c) <= 'Z') || static_cast<unsigned char>(c) >= 0x80; }
bool is_word(char c) { return is_letter(c) || is_digit(c) || c == '_' || c == '$' || c == '#'; }
bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; }

enum class TokenKind : uint8_t { End, Word, QuotedName, Literal, Marker, QuestionMark, Symbol };
struct Token {
  TokenKind kind = TokenKind::End;
  uint64_t begin = 0, end = 0;
  StringView text;
  bool is(const char* word) const { return kind == TokenKind::Word && text.equals_ignore_case(word); }
};

// Goes over a statement word by word; blanks and comments are left out.
class Tokens {
 public:
  explicit Tokens(StringView sql) : sql_(sql) {}

  Token next() {
    const uint64_t n = sql_.size();
    while (at_ < n) {
      const char c = sql_[at_], d = at_ + 1 < n ? sql_[at_ + 1] : '\0';
      if (is_blank(c)) ++at_;
      else if (c == '-' && d == '-') at_ = behind("\n", at_ + 2);
      else if (c == '/' && d == '*') at_ = behind("*/", at_ + 2);
      else return token(c, d);
    }
    return Token{TokenKind::End, n, n, StringView()};
  }

 private:
  uint64_t behind(StringView what, uint64_t from) const {
    const uint64_t at = from < sql_.size() ? sql_.find(what, from) : StringView::npos;
    return at == StringView::npos ? sql_.size() : at + what.size();
  }
  // Behind a text that ends at `quote`, which stands for itself when it is there twice.
  uint64_t behind_quoted(char quote, uint64_t from) const {
    uint64_t i = from;
    while (i < sql_.size()) {
      if (sql_[i++] != quote) continue;
      if (i == sql_.size() || sql_[i] != quote) return i;
      ++i;
    }
    return i;
  }
  Token token(char c, char d) {
    const uint64_t n = sql_.size(), begin = at_;
    TokenKind kind = TokenKind::Symbol;
    if (is_letter(c) || is_digit(c)) {
      kind = TokenKind::Word;
      // q'[it's]': any character after the quote, brackets close with their partners. With an n before it it is of the national character set.
      const uint64_t quote = begin + (lower(c) == 'q' ? 1 : lower(c) == 'n' && lower(d) == 'q' ? 2 : n);
      if (quote < n && n - quote > 1 && sql_[quote] == '\'' && !is_blank(sql_[quote + 1])) {
        const char open = sql_[quote + 1];
        const char ending[2] = {open == '[' ? ']' : open == '(' ? ')' : open == '{' ? '}' : open == '<' ? '>' : open, '\''};
        at_ = behind(StringView(ending, 2), quote + 2);
        kind = TokenKind::Literal;
      } else {
        while (at_ < n && is_word(sql_[at_])) ++at_;
      }
    } else if (c == '\'' || c == '"') {
      at_ = behind_quoted(c, begin + 1);
      kind = c == '"' ? TokenKind::QuotedName : TokenKind::Literal;
    } else if (c == '?') {
      at_ += d == '?' ? 2 : 1;
      kind = d == '?' ? TokenKind::QuestionMark : TokenKind::Marker;
    } else {
      ++at_;
    }
    return Token{kind, begin, at_, sql_.substr(begin, at_ - begin)};
  }

  StringView sql_;
  uint64_t at_ = 0;
};

bool is_name(const Token& t) { return t.kind == TokenKind::Word || t.kind == TokenKind::QuotedName; }

// Behind CREATE or ALTER.
CompiledObject find_compiled(Tokens tokens, bool alter) {
  CompiledObject object;
  Token t = tokens.next();
  constexpr const char* kSkipped[] = {"or", "replace", "editionable", "noneditionable", "force", "noforce", "no", "editioning", "bequeath"};
  const auto skipped = [&] {
    for (const char* word : kSkipped)
      if (t.is(word)) return true;
    return false;
  };
  while (skipped()) t = tokens.next();
  struct Kind {
    const char* word;
    StringView type, body;
  };
  static constexpr Kind kKinds[] = {{"function", "FUNCTION", ""}, {"procedure", "PROCEDURE", ""}, {"package", "PACKAGE", "PACKAGE BODY"}, {"trigger", "TRIGGER", ""}, {"type", "TYPE", "TYPE BODY"}, {"view", "VIEW", ""}};
  const Kind* kind = nullptr;
  for (const Kind& k : kKinds)
    if (t.is(k.word)) kind = &k;
  if (!kind) return object;
  StringView type = kind->type;
  t = tokens.next();
  if (!kind->body.empty() && t.is("body")) {
    type = kind->body;
    t = tokens.next();
  }
  if (t.is("if")) {   // (IF [NOT] EXISTS)
    t = tokens.next();
    if (t.is("not")) t = tokens.next();
    if (t.is("exists")) t = tokens.next();
  }
  if (!is_name(t)) return object;
  object.name = t.text;
  t = tokens.next();
  if (t.kind == TokenKind::Symbol && t.text.equals(".")) {
    t = tokens.next();
    if (!is_name(t)) return object;
    object.schema = object.name;
    object.name = t.text;
    t = tokens.next();
  }
  if (alter && !t.is("compile")) return CompiledObject();
  object.with_body = alter && !kind->body.empty();
  object.type = type;
  return object;
}

}  // namespace

StatementInfo examine(StringView sql) {
  StatementInfo info;
  Tokens tokens(sql);
  Token t = tokens.next();
  while (t.kind == TokenKind::Symbol && t.text.equals("(")) t = tokens.next();   // (SELECT ...) UNION ...
  if (t.kind == TokenKind::Symbol && t.text.equals("<")) {                       // <<label>> before a block
    info.kind = StatementKind::Block;
    return info;
  }
  if (t.is("select") || t.is("with")) info.kind = StatementKind::Query;
  else if (t.is("begin") || t.is("declare") || t.is("call")) info.kind = StatementKind::Block;
  else if (t.is("insert") || t.is("update") || t.is("delete") || t.is("merge")) info.kind = StatementKind::Change;
  if (info.kind == StatementKind::Change) {
    bool behind_returning = false;
    for (uint32_t markers = 0; t.kind != TokenKind::End && !info.returning; t = tokens.next()) {
      markers += t.kind == TokenKind::Marker;
      if (t.is("returning") || t.is("return")) behind_returning = true;
      else if (behind_returning && t.is("into")) info.returning = true, info.first_returned = markers;
    }
    return info;
  }
  if (info.kind != StatementKind::Other) return info;
  constexpr const char* kDefinitions[] = {"create", "alter", "drop", "grant", "revoke", "analyze", "audit", "noaudit", "comment", "truncate", "rename", "purge", "flashback", "associate", "disassociate", "administer"};
  for (const char* word : kDefinitions)
    if (t.is(word)) info.kind = StatementKind::Definition;
  const bool create = t.is("create"), alter = t.is("alter");
  if (create || alter) {
    info.compiled = find_compiled(tokens, alter);
    Token second = tokens.next();
    if (alter && (second.is("session") || second.is("system"))) info.kind = StatementKind::Other;   // (these do not end a transaction)
    return info;
  }
  if (t.is("commit")) info.transaction = TransactionWord::Ends;
  if (t.is("rollback")) {
    Token second = tokens.next();
    if (second.is("work")) second = tokens.next();
    info.transaction = second.is("to") ? TransactionWord::None : TransactionWord::Ends;
  }
  if (t.is("set") && tokens.next().is("transaction")) info.transaction = TransactionWord::Starts;
  return info;
}

bool translate_markers(StringView sql, String* out, uint32_t* count, uint64_t* offset) {
  out->clear();
  *count = 0;
  const uint64_t wanted = offset ? *offset : 0;
  bool found = offset == nullptr;
  uint64_t copied = 0;   // what is in `out` already
  // The text up to `end` goes out as it is.
  const auto copy = [&](uint64_t end) {
    const uint64_t length = end - copied;
    if (!found && wanted < out->size() + length) {
      *offset = wanted < out->size() ? copied : copied + (wanted - out->size());
      found = true;
    }
    const bool fitted = out->append(sql.substr(copied, length));
    copied = end;
    return fitted;
  };
  Tokens tokens(sql);
  for (Token t = tokens.next(); t.kind != TokenKind::End; t = tokens.next()) {
    if (t.kind != TokenKind::Marker && t.kind != TokenKind::QuestionMark) continue;
    if (!copy(t.begin)) [[unlikely]] return false;
    const bool marker = t.kind == TokenKind::Marker;
    if (marker ? !out->push_back(':') || !out->append_uint(++*count) : !out->push_back('?')) [[unlikely]] return false;
    if (marker && t.end < sql.size() && is_word(sql[t.end]) && !out->push_back(' ')) [[unlikely]] return false;
    if (!found && wanted < out->size()) {
      *offset = t.begin;
      found = true;
    }
    copied = t.end;
  }
  if (!copy(sql.size())) [[unlikely]] return false;
  if (!found) *offset = sql.size();
  return true;
}

bool append_statement_name(String* out, StringView sql) {
  Tokens tokens(sql);
  Token t = tokens.next();
  while (t.kind == TokenKind::Symbol && t.text.equals("(")) t = tokens.next();
  for (uint32_t words = 0; t.kind == TokenKind::Word && words < 6; ++words, t = tokens.next()) {
    if (words && !out->push_back(' ')) [[unlikely]] return false;
    for (const char c : t.text)
      if (!out->push_back(upper(c))) [[unlikely]] return false;
    constexpr const char* kGoesOn[] = {"create", "alter", "drop", "truncate", "or", "unique", "bitmap", "public", "materialized", "global", "private", "temporary", "editionable", "noneditionable", "force", "set"};
    bool more = t.is("replace");
    for (const char* word : kGoesOn) more = more || t.is(word);
    if (!more) break;
  }
  return true;
}

bool append_catalog_name(String* out, StringView written) {
  if (written.size() >= 2 && written.starts_with('"') && written.ends_with('"')) return out->append(written.substr(1, written.size() - 2));   // (a name cannot have a quote in it)
  for (const char c : written)
    if (!out->push_back(upper(c))) [[unlikely]] return false;
  return true;
}

StringView sqlstate_of(uint32_t error) {
  switch (error) {
    case 1: case 1400: case 1407: case 2290: case 2291: case 2292: return "23000";             // duplicate keys, NULL, a check, foreign keys
    case 942: case 2289: case 4043: return "42S02";                                            // no such table, sequence, object
    case 904: return "42S22";                                                                  // no such column
    case 955: return "42S01";                                                                  // the name is taken
    case 1408: case 1418: return "42S12";
    case 1430: return "42S21";
    case 900: case 901: case 902: case 903: case 905: case 906: case 907: case 908: case 909: case 911: case 913: case 917: case 920: case 921: case 922: case 923: case 924: case 925: case 926:
    case 927: case 928: case 929: case 930: case 931: case 932: case 933: case 934: case 935: case 936: case 937: case 938: case 939: case 947: case 969: case 970: case 971: case 972: case 975:
    case 979: case 1031: case 1747: case 1756: case 3048: case 3049: case 3050: case 6550: case 6553: return "42000";   // syntax, rights, PL/SQL that does not compile
    case 918: return "42702";
    case 1008: return "07001";                                                                 // not all parameters have a value
    case 60: case 8177: case 12829: return "40001";                                            // deadlock, cannot serialize
    case 54: case 30006: return "HYT00";                                                       // waited too long for a lock
    case 1013: return "HY008";
    case 1005: case 1017: case 1045: case 28000: case 28001: case 28009: return "28000";
    case 1426: case 1438: case 1455: case 1456: return "22003";                                // out of range
    case 1476: return "22012";                                                                 // division by zero
    case 1722: case 6502: return "22018";                                                      // not a number
    case 1401: case 1480: case 12899: return "22001";                                          // text too long for its column
    case 1422: case 1427: return "21000";                                                      // more than one row where one belongs
    case 1830: case 1839: case 1840: case 1841: case 1843: case 1847: case 1850: case 1851: case 1852: case 1858: case 1861: case 1862: return "22007";   // not a date
    case 1403: case 100: return "02000";
    default: return StringView();
  }
}

}  // namespace database::oracle
