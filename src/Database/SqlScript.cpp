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

#include "Database/SqlScript.hpp"

namespace database {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
bool is_digit(char c) { return static_cast<uint32_t>(c - '0') < 10; }
bool is_word_start(char c) { return static_cast<uint32_t>(lower(c) - 'a') < 26 || c == '_' || static_cast<unsigned char>(c) >= 0x80; }
bool is_word(char c) { return is_word_start(c) || is_digit(c) || c == '$'; }

// Goes through a script piece by piece: what is inside quotes and comments is one piece, so that nothing in it is taken for anything else.
class Scanner {
 public:
  enum class Piece : uint8_t { End, Blank, Comment, Quoted, Word, Other };

  Scanner(StringView text, SqlDialect dialect) : text_(text), dialect_(dialect) {}

  uint64_t position() const { return at_; }
  void seek(uint64_t at) { at_ = at < text_.size() ? at : text_.size(); }

  // The next piece is text[*begin, position()).
  Piece next(uint64_t* begin) {
    *begin = at_;
    const uint64_t n = text_.size();
    if (at_ >= n) return Piece::End;
    const char c = text_[at_];
    const char d = at_ + 1 < n ? text_[at_ + 1] : '\0';
    const bool mysql = dialect_ == SqlDialect::MySql, mongo = dialect_ == SqlDialect::Mongo;
    if (is_blank(c)) {
      while (at_ < n && is_blank(text_[at_])) ++at_;
      return Piece::Blank;
    }
    // Comments. MySQL wants a blank after "--" ("5--1" is arithmetic there); Mongo has the JavaScript ones.
    const bool dashes = !mongo && c == '-' && d == '-' && (!mysql || at_ + 2 >= n || is_blank(text_[at_ + 2]));
    if (dashes || (mysql && c == '#') || (mongo && c == '/' && d == '/')) {
      while (at_ < n && text_[at_] != '\n') ++at_;
      return Piece::Comment;
    }
    if (c == '/' && d == '*') {
      const bool nested = dialect_ == SqlDialect::Postgres || dialect_ == SqlDialect::SqlServer || dialect_ == SqlDialect::Db2;
      uint32_t depth = 1;
      at_ += 2;
      while (at_ < n && depth) {
        const char e = text_[at_], f = at_ + 1 < n ? text_[at_ + 1] : '\0';
        if (nested && e == '/' && f == '*') ++depth, at_ += 2;
        else if (e == '*' && f == '/') --depth, at_ += 2;
        else ++at_;
      }
      // (/*! ... */ is text for a comment only to other databases: MySQL runs what is in it)
      return mysql && *begin + 2 < n && text_[*begin + 2] == '!' ? Piece::Quoted : Piece::Comment;
    }
    // Oracle: q'[it's]', with any character after the quote; brackets close with their partners. nq'...' is the same in the national character set.
    if (dialect_ == SqlDialect::Oracle && (lower(c) == 'q' || (lower(c) == 'n' && lower(d) == 'q'))) {
      const uint64_t quote = at_ + (lower(c) == 'q' ? 1 : 2);
      if (quote + 1 < n && text_[quote] == '\'' && !is_blank(text_[quote + 1])) {
        const char open = text_[quote + 1];
        const char ending[2] = {open == '[' ? ']' : open == '(' ? ')' : open == '{' ? '}' : open == '<' ? '>' : open, '\''};
        const uint64_t end = text_.find(StringView(ending, 2), quote + 2);
        at_ = end == StringView::npos ? n : end + 2;
        return Piece::Quoted;
      }
    }
    // Quoted text and names.
    if (c == '\'' || c == '"' || (c == '`' && (mysql || dialect_ == SqlDialect::Sqlite))) {
      const bool escapes = mongo || (mysql && c != '`') || (dialect_ == SqlDialect::Postgres && c == '\'' && after_e_);
      skip_quoted(c, escapes);
      after_e_ = false;
      return Piece::Quoted;
    }
    if (c == '[' && (dialect_ == SqlDialect::SqlServer || dialect_ == SqlDialect::Sqlite)) {
      skip_quoted(']', false);
      return Piece::Quoted;
    }
    if (c == '$' && dialect_ == SqlDialect::Postgres) {   // $tag$ ... $tag$
      uint64_t j = at_ + 1;
      if (j < n && is_word_start(text_[j]))
        while (j < n && is_word(text_[j]) && text_[j] != '$') ++j;
      if (j < n && text_[j] == '$') {
        const StringView tag = text_.substr(at_, j + 1 - at_);
        const uint64_t end = text_.find(tag, j + 1);
        at_ = end == StringView::npos ? n : end + tag.size();
        return Piece::Quoted;
      }
    }
    if (is_word_start(c) || is_digit(c)) {
      while (at_ < n && is_word(text_[at_])) ++at_;
      after_e_ = at_ - *begin == 1 && lower(c) == 'e';   // (E'...')
      return Piece::Word;
    }
    ++at_;
    after_e_ = false;
    return Piece::Other;
  }

 private:
  // From the opening quote to behind the closing one (written twice it stands for itself).
  void skip_quoted(char close, bool escapes) {
    const uint64_t n = text_.size();
    ++at_;
    while (at_ < n) {
      if (escapes && text_[at_] == '\\') {
        at_ = n - at_ > 2 ? at_ + 2 : n;
        continue;
      }
      if (text_[at_++] != close) continue;
      if (at_ < n && text_[at_] == close) ++at_;
      else return;
    }
  }

  StringView text_;
  SqlDialect dialect_;
  uint64_t at_ = 0;
  bool after_e_ = false;   // the word just before was a lone E
};

using Piece = Scanner::Piece;

bool add_span(List<SqlSpan>* out, uint64_t begin, uint64_t end, uint32_t repeat = 1) {
  if (end <= begin) return true;
  SqlSpan span;
  span.begin = begin;
  span.end = end;
  span.repeat = repeat;
  return out->push_back(span);
}

// The end of the line `at` is in (at its '\n', or the end of the text).
uint64_t line_end(StringView text, uint64_t at) {
  const uint64_t end = text.find('\n', at);
  return end == StringView::npos ? text.size() : end;
}
bool at_line_start(StringView text, uint64_t at) {
  while (at > 0 && (text[at - 1] == ' ' || text[at - 1] == '\t' || text[at - 1] == '\r')) --at;
  return at == 0 || text[at - 1] == '\n';
}

bool split_lines(StringView script, List<SqlSpan>* out) {
  uint64_t at = 0;
  while (at < script.size()) {
    const uint64_t end = line_end(script, at);
    uint64_t from = at, to = end;
    while (from < to && is_blank(script[from])) ++from;
    while (to > from && is_blank(script[to - 1])) --to;
    if (from < to && script[from] != '#' && !add_span(out, from, to)) [[unlikely]] return false;
    at = end + 1;
  }
  return true;
}

// "GO" or "GO 5" alone on a line.
bool is_go(StringView script, uint64_t word_begin, uint64_t word_end, uint32_t* count) {
  if (!script.substr(word_begin, word_end - word_begin).equals_ignore_case("go") || !at_line_start(script, word_begin)) return false;
  StringView rest = script.substr(word_end, line_end(script, word_end) - word_end).trimmed();
  const uint64_t comment = rest.find(StringView("--"));
  if (comment != StringView::npos) rest = rest.first(comment).trimmed();
  *count = 1;
  if (rest.empty()) return true;
  uint64_t n = 0;
  if (!rest.parse_uint(&n) || n > 1000000) return false;
  *count = static_cast<uint32_t>(n);
  return true;
}

bool split_batches(StringView script, List<SqlSpan>* out) {
  Scanner scan(script, SqlDialect::SqlServer);
  uint64_t first = StringView::npos, last = 0;
  for (;;) {
    uint64_t begin;
    const Piece piece = scan.next(&begin);
    if (piece == Piece::End) break;
    if (piece == Piece::Blank || piece == Piece::Comment) continue;
    uint32_t count;
    if (piece == Piece::Word && is_go(script, begin, scan.position(), &count)) {
      if (first != StringView::npos && count && !add_span(out, first, last, count)) [[unlikely]] return false;
      first = StringView::npos;
      scan.seek(line_end(script, begin));
      continue;
    }
    if (first == StringView::npos) first = begin;
    last = scan.position();
  }
  return first == StringView::npos || add_span(out, first, last);
}

bool split_calls(StringView script, List<SqlSpan>* out) {
  Scanner scan(script, SqlDialect::Mongo);
  uint64_t first = StringView::npos, last = 0;
  uint32_t depth = 0;
  for (;;) {
    uint64_t begin;
    const Piece piece = scan.next(&begin);
    if (piece == Piece::End) break;
    if (piece == Piece::Comment) continue;
    const char c = script[begin];
    if (piece == Piece::Blank) {
      // A line break ends a statement whose brackets are all closed, unless the next line goes on with ".sort(...)".
      if (depth || first == StringView::npos || !script.substr(begin, scan.position() - begin).contains('\n')) continue;
      if (scan.position() < script.size() && script[scan.position()] == '.') continue;
      if (!add_span(out, first, last)) [[unlikely]] return false;
      first = StringView::npos;
      continue;
    }
    if (piece == Piece::Other) {
      if (c == ';' && !depth) {
        if (first != StringView::npos && !add_span(out, first, last)) [[unlikely]] return false;
        first = StringView::npos;
        continue;
      }
      if (c == '(' || c == '[' || c == '{') ++depth;
      else if ((c == ')' || c == ']' || c == '}') && depth) --depth;
    }
    if (first == StringView::npos) first = begin;
    last = scan.position();
  }
  return first == StringView::npos || add_span(out, first, last);
}

// Keeps track of the compound bodies that hold semicolons of their own: CREATE ... BEGIN ... END.
class BodyTracker {
 public:
  explicit BodyTracker(SqlDialect dialect) : dialect_(dialect) {}

  void reset() { *this = BodyTracker(dialect_); }
  bool inside() const { return depth_ > 0; }

  // `next` is the first character after the word that is not a blank (0 at the end).
  void word(StringView w, char next) {
    const uint32_t index = words_ < 1000 ? words_++ : words_;
    const bool after_end = after_end_;
    after_end_ = false;
    if (index == 0) {
      create_ = w.equals_ignore_case("create") || w.equals_ignore_case("alter");
      if (dialect_ == SqlDialect::Db2 && w.equals_ignore_case("begin")) create_ = routine_ = true, depth_ = 1;   // (a compound statement by itself)
      return;
    }
    if (!create_) return;
    if (!routine_) {
      // What is made decides it: only these have bodies.
      routine_ = w.equals_ignore_case("trigger") || (dialect_ != SqlDialect::Sqlite && (w.equals_ignore_case("procedure") || w.equals_ignore_case("function") ||
                                                                                        (dialect_ == SqlDialect::MySql && w.equals_ignore_case("event"))));
      if (!routine_ && (w.equals_ignore_case("table") || w.equals_ignore_case("view") || w.equals_ignore_case("index"))) create_ = false;
      return;
    }
    if (dialect_ == SqlDialect::Postgres) {   // only BEGIN ATOMIC has a body in plain SQL (the others are $$ text)
      if (w.equals_ignore_case("atomic") && after_begin_) depth_ = 1;
      after_begin_ = w.equals_ignore_case("begin");
      if (depth_ == 0) return;
    }
    if (w.equals_ignore_case("end")) {
      if (depth_) --depth_;
      after_end_ = true;
      return;
    }
    if (dialect_ != SqlDialect::Postgres && w.equals_ignore_case("begin")) ++depth_;
    if (!depth_) return;
    if (w.equals_ignore_case("case")) depth_ += !after_end;   // ("END CASE" closes one, it does not open another)
    if ((dialect_ != SqlDialect::MySql && dialect_ != SqlDialect::Db2) || after_end) return;
    if (dialect_ == SqlDialect::Db2 && statement_start_ && w.equals_ignore_case("for")) ++depth_;   // (not CURSOR FOR, FOR UPDATE, HANDLER FOR)
    if (w.equals_ignore_case("loop") || w.equals_ignore_case("while") || w.equals_ignore_case("repeat") || w.equals_ignore_case("if")) {
      // IF(a, b, c) and REPEAT('x', 3) are functions where a value is wanted; as a statement they come right after another statement or THEN, DO, ELSE, BEGIN.
      if (next != '(' || statement_start_) ++depth_;
    }
  }
  void note_position(bool statement_start) { statement_start_ = statement_start; }

 private:
  SqlDialect dialect_;
  uint32_t words_ = 0, depth_ = 0;
  bool create_ = false, routine_ = false, after_end_ = false, after_begin_ = false, statement_start_ = false;
};

char next_visible(StringView text, uint64_t at) {
  while (at < text.size() && is_blank(text[at])) ++at;
  return at < text.size() ? text[at] : '\0';
}

bool opens_statement(StringView word) {
  return word.equals_ignore_case("begin") || word.equals_ignore_case("then") || word.equals_ignore_case("else") || word.equals_ignore_case("do") || word.equals_ignore_case("loop") ||
         word.equals_ignore_case("repeat");
}

// Whether an Oracle statement is PL/SQL, whose semicolons do not end it, as far as its first words tell.
class PlSqlStart {
 public:
  // Takes the statement's words in order. True once it is known to be PL/SQL.
  bool word(StringView w) {
    const bool first = !seen_;
    seen_ = true;
    if (decided_) return plsql_;
    if (first) {
      if (w.equals_ignore_case("begin") || w.equals_ignore_case("declare")) return decide(true);
      create_ = w.equals_ignore_case("create");
      with_ = w.equals_ignore_case("with");
      return !create_ && !with_ ? decide(false) : false;
    }
    if (w.equals_ignore_case("function") || w.equals_ignore_case("procedure")) return decide(true);
    if (with_) return decide(false);   // (WITH FUNCTION ... SELECT has a body, WITH name AS (...) has none)
    constexpr const char* kSkipped[] = {"or", "replace", "editionable", "noneditionable", "and", "resolve", "compile", "noforce", "if", "not", "exists"};
    for (const char* skipped : kSkipped)
      if (w.equals_ignore_case(skipped)) return false;
    return decide(w.equals_ignore_case("package") || w.equals_ignore_case("trigger") || w.equals_ignore_case("type") || w.equals_ignore_case("java") || w.equals_ignore_case("library"));
  }

 private:
  bool decide(bool plsql) {
    decided_ = true;
    return plsql_ = plsql;
  }
  bool seen_ = false, create_ = false, with_ = false, decided_ = false, plsql_ = false;
};

// SQL ends at ';', PL/SQL at a line that holds only "/". Such a line after SQL has nothing to end (SQL*Plus would run the statement before it again).
bool split_oracle(StringView script, List<SqlSpan>* out) {
  Scanner scan(script, SqlDialect::Oracle);
  PlSqlStart start;
  bool plsql = false;
  uint64_t first = StringView::npos, last = 0;
  auto finish = [&]() {
    const bool ok = first == StringView::npos || add_span(out, first, last);
    first = StringView::npos;
    start = PlSqlStart();
    plsql = false;
    return ok;
  };
  for (;;) {
    uint64_t begin;
    const Piece piece = scan.next(&begin);
    if (piece == Piece::End) break;
    if (piece == Piece::Blank || piece == Piece::Comment) continue;
    const char c = script[begin];
    const bool slash = piece == Piece::Other && c == '/' && at_line_start(script, begin) && script.substr(begin + 1, line_end(script, begin) - begin - 1).trimmed().empty();
    if (slash || (piece == Piece::Other && c == ';' && !plsql)) {
      if (!finish()) [[unlikely]] return false;
      continue;
    }
    if (first == StringView::npos) first = begin;
    last = scan.position();
    if (piece == Piece::Word) plsql = start.word(script.substr(begin, last - begin));
  }
  return finish();
}

bool split_statements(StringView script, SqlDialect dialect, List<SqlSpan>* out) {
  Scanner scan(script, dialect);
  BodyTracker body(dialect);
  StringView delimiter = ";";
  uint64_t first = StringView::npos, last = 0;
  bool statement_start = true;   // nothing yet since the last ';', BEGIN, THEN, ...
  auto finish = [&]() {
    const bool ok = first == StringView::npos || add_span(out, first, last);
    first = StringView::npos;
    statement_start = true;
    body.reset();
    return ok;
  };
  for (;;) {
    // A delimiter of one's own (MySQL's client) may be made of any characters: it is looked for before anything else is.
    const uint64_t at = scan.position();
    const bool custom = !delimiter.equals(";");
    if (custom && at < script.size() && script.substr(at).starts_with(delimiter)) {
      scan.seek(at + delimiter.size());
      if (!finish()) [[unlikely]] return false;
      continue;
    }
    uint64_t begin;
    const Piece piece = scan.next(&begin);
    if (piece == Piece::End) break;
    if (piece == Piece::Comment && dialect == SqlDialect::Db2) {   // "--#SET TERMINATOR @"
      constexpr StringView kSet = "--#SET TERMINATOR";
      const StringView comment = script.substr(begin, scan.position() - begin);
      if (comment.first(kSet.size() < comment.size() ? kSet.size() : comment.size()).equals_ignore_case(kSet) && at_line_start(script, begin)) {
        const StringView wanted = comment.substr(kSet.size()).trimmed();
        if (!wanted.empty()) delimiter = wanted.first(1);
      }
    }
    if (piece == Piece::Blank || piece == Piece::Comment) continue;
    const StringView text = script.substr(begin, scan.position() - begin);
    if (dialect == SqlDialect::MySql && piece == Piece::Word && first == StringView::npos && text.equals_ignore_case("delimiter") && at_line_start(script, begin)) {
      const uint64_t end = line_end(script, begin);
      const StringView wanted = script.substr(scan.position(), end - scan.position()).trimmed();
      if (!wanted.empty()) delimiter = wanted;
      scan.seek(end);
      continue;
    }
    if (custom && piece == Piece::Word) {   // (a word the delimiter is glued to: "END$$", where $ can be part of a word)
      const uint64_t inside = text.find(delimiter);
      if (inside != StringView::npos && inside > 0) {
        scan.seek(begin + inside);
        if (first == StringView::npos) first = begin;
        last = scan.position();
        continue;
      }
    }
    if (piece == Piece::Other && text[0] == ';' && !custom && !body.inside()) {
      if (!finish()) [[unlikely]] return false;
      continue;
    }
    if (first == StringView::npos) first = begin;
    last = scan.position();
    if (piece == Piece::Word) {
      body.note_position(statement_start);
      body.word(text, next_visible(script, last));
      statement_start = opens_statement(text);
    } else {
      statement_start = text[0] == ';' || text[0] == ':';   // (a label: "again: LOOP")
    }
  }
  return finish();
}
}  // namespace

bool split_script(StringView script, SqlDialect dialect, List<SqlSpan>* out) {
  out->clear();
  switch (dialect) {
    case SqlDialect::Redis: return split_lines(script, out);
    case SqlDialect::SqlServer: return split_batches(script, out);
    case SqlDialect::Mongo: return split_calls(script, out);
    case SqlDialect::Oracle: return split_oracle(script, out);
    default: return split_statements(script, dialect, out);
  }
}

bool statement_at(const List<SqlSpan>& statements, uint64_t offset, SqlSpan* out) {
  const SqlSpan* found = nullptr;
  for (const SqlSpan& s : statements) {
    if (found && s.begin > offset) break;
    found = &s;
  }
  if (!found) return false;
  *out = *found;
  return true;
}

bool append_identifier(String* out, SqlDialect dialect, StringView name) {
  const bool brackets = dialect == SqlDialect::SqlServer;
  const char open = brackets ? '[' : dialect == SqlDialect::MySql ? '`' : '"';
  const char close = brackets ? ']' : open;
  if (!out->push_back(open)) [[unlikely]] return false;
  for (const char c : name)
    if (!out->push_back(c) || (c == close && !out->push_back(c))) [[unlikely]] return false;
  return out->push_back(close);
}

bool append_literal(String* out, SqlDialect dialect, StringView text) {
  if (dialect == SqlDialect::SqlServer && !out->push_back('N')) [[unlikely]] return false;   // (Unicode text)
  if (!out->push_back('\'')) [[unlikely]] return false;
  for (const char c : text) {
    if (!out->push_back(c)) [[unlikely]] return false;
    if ((c == '\'' || (c == '\\' && dialect == SqlDialect::MySql)) && !out->push_back(c)) [[unlikely]] return false;
  }
  return out->push_back('\'');
}

}  // namespace database
