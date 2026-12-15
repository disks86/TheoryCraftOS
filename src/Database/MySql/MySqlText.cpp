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

#include "Database/MySql/MySqlText.hpp"

namespace database::mysql {

namespace {

bool is_blank(char c) { return c == ' ' || static_cast<uint32_t>(c - '\t') < 5; }
bool is_word(char c) {
  return static_cast<uint32_t>((c | 0x20) - 'a') < 26 || static_cast<uint32_t>(c - '0') < 10 || c == '_' || c == '$' || static_cast<unsigned char>(c) >= 0x80;
}

// Where the comment that starts at `at` ends; `at` itself if none starts there.
uint64_t skip_comment(StringView sql, uint64_t at) {
  const uint64_t n = sql.size();
  const char c = sql[at];
  const bool dashes = c == '-' && at + 1 < n && sql[at + 1] == '-' && (at + 2 >= n || static_cast<unsigned char>(sql[at + 2]) <= ' ');
  if (c == '#' || dashes) {
    const uint64_t end = sql.find('\n', at);
    return end == StringView::npos ? n : end;
  }
  if (c == '/' && at + 1 < n && sql[at + 1] == '*') {
    const uint64_t end = sql.find(StringView("*/"), at + 2);
    return end == StringView::npos ? n : end + 2;
  }
  return at;
}

// Where the quoted text that starts at `at` (with the quote) ends. A doubled quote is found as two texts side by side, which comes to the same.
uint64_t skip_quoted(StringView sql, uint64_t at, bool backslash_escapes) {
  const char quote = sql[at];
  const bool escapes = backslash_escapes && quote != '`';
  uint64_t i = at + 1;
  while (i < sql.size() && sql[i] != quote) i += 1 + (escapes && sql[i] == '\\');
  return i < sql.size() ? i + 1 : sql.size();
}

// Where the $tag$ ... $tag$ that starts at `at` ends; `at` if it is none.
uint64_t skip_dollar_quoted(StringView sql, uint64_t at) {
  if (at > 0 && is_word(sql[at - 1])) return at;
  uint64_t i = at + 1;
  while (i < sql.size() && sql[i] != '$' && is_word(sql[i])) ++i;
  if (i >= sql.size() || sql[i] != '$') return at;
  const StringView tag = sql.substr(at, i + 1 - at);
  const uint64_t end = sql.find(tag, i + 1);
  return end == StringView::npos ? at : end + tag.size();   // (without an end it is a name with dollar signs in it)
}

}  // namespace

bool translate_markers(StringView sql, bool backslash_escapes, String* out, uint32_t* count) {
  out->clear();
  *count = 0;
  if (!out->reserve(sql.size())) [[unlikely]] return false;
  uint64_t i = 0, copied = 0;   // everything before `copied` is in `out`
  while (i < sql.size()) {
    const char c = sql[i];
    uint64_t end = i;
    if (c == '\'' || c == '"' || c == '`') end = skip_quoted(sql, i, backslash_escapes);
    else if (c == '-' || c == '#' || c == '/') end = skip_comment(sql, i);
    else if (c == '$') end = skip_dollar_quoted(sql, i);
    else if (c == '?') {
      if (i + 1 < sql.size() && sql[i + 1] == '?') {   // ?? is one question mark
        if (!out->append(sql.substr(copied, i + 1 - copied))) [[unlikely]] return false;
        copied = i + 2;
        end = i + 2;
      } else {
        ++*count;
      }
    }
    i = end > i ? end : i + 1;
  }
  return out->append(sql.substr(copied));
}

bool first_word(StringView statement, String* out) {
  out->clear();
  uint64_t i = 0;
  while (i < statement.size()) {
    const uint64_t end = skip_comment(statement, i);
    if (end == i && !is_blank(statement[i]) && statement[i] != '(') break;
    i = end > i ? end : i + 1;
  }
  for (; i < statement.size() && is_word(statement[i]); ++i) {
    const char c = statement[i];
    if (!out->push_back(static_cast<uint32_t>(c - 'a') < 26 ? static_cast<char>(c - 32) : c)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace database::mysql
