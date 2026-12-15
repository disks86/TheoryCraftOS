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

#include "Database/Redis/RedisText.hpp"
#include "Database/NumberText.hpp"
#include "Utility/Move.hpp"

namespace database::redis {

namespace {
bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

DbStatus fail(DbError* error, DbStatus status, StringView why, uint64_t line = 0) {
  error->set(status, why);
  if (line) {
    error->message.append(" (line ");
    error->message.append_uint(line);
    error->message.push_back(')');
  }
  return status;
}

// One word starting at line[*at]. `plain` is false when any of it was in quotes. False for bad quoting (or no memory: *memory is then false).
bool read_word(StringView line, uint64_t* at, String* word, bool* plain, bool* memory) {
  uint64_t i = *at;
  *plain = true;
  bool ok = true;
  auto take = [&](char c) { ok = word->push_back(c) && ok; };
  while (i < line.size() && !is_blank(line[i])) {
    const char quote = line[i];
    if (quote != '"' && quote != '\'') {
      take(quote);
      ++i;
      continue;
    }
    *plain = false;
    ++i;
    for (;;) {
      if (i >= line.size()) [[unlikely]] return false;   // (the quote is never closed)
      const char c = line[i];
      const char next = i + 1 < line.size() ? line[i + 1] : '\0';
      if (c == quote) {
        ++i;
        break;
      }
      if (c != '\\' || i + 1 >= line.size() || (quote == '\'' && next != '\'')) {
        take(c);
        ++i;
        continue;
      }
      if (quote == '"' && next == 'x' && line.size() - i >= 4 && hex_value(line[i + 2]) >= 0 && hex_value(line[i + 3]) >= 0) {
        take(static_cast<char>(hex_value(line[i + 2]) * 16 + hex_value(line[i + 3])));
        i += 4;
        continue;
      }
      char meant = next;
      if (quote == '"') meant = next == 'n' ? '\n' : next == 'r' ? '\r' : next == 't' ? '\t' : next == 'b' ? '\b' : next == 'a' ? '\a' : next;
      take(meant);
      i += 2;
    }
    if (i < line.size() && !is_blank(line[i])) [[unlikely]] return false;   // ("a"b)
    break;
  }
  *at = i;
  *memory = ok;
  return ok;
}

// A parameter as the bytes of an argument.
DbStatus parameter_text(const DbParam& p, String* out, DbError* error) {
  bool ok = false;
  switch (p.kind) {
    case DbParam::Kind::Null: return fail(error, DbStatus::InvalidArgument, "Redis has no NULL that could be given as a parameter");
    case DbParam::Kind::Boolean: ok = out->push_back(p.boolean ? '1' : '0'); break;
    case DbParam::Kind::Integer: ok = out->append_int(p.integer); break;
    case DbParam::Kind::Real: ok = append_double(out, p.real); break;
    case DbParam::Kind::Text: ok = out->append(p.text); break;
    case DbParam::Kind::Bytes: ok = out->append(StringView(p.bytes)); break;
  }
  return ok ? DbStatus::Ok : fail(error, DbStatus::OutOfMemory, "out of memory");
}

// The length of the UTF-8 character at text[at], or 0 if there is no well-formed one.
uint64_t utf8_length(StringView text, uint64_t at) {
  const uint8_t b = static_cast<uint8_t>(text[at]);
  if (b < 0x80) return 1;
  const uint32_t more = (b & 0xE0) == 0xC0 ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b & 0xF8) == 0xF0 ? 3 : 0;
  if (more == 0 || text.size() - at <= more) return 0;
  uint32_t code = b & (0x3Fu >> more);
  for (uint32_t i = 1; i <= more; ++i) {
    const uint8_t c = static_cast<uint8_t>(text[at + i]);
    if ((c & 0xC0) != 0x80) return 0;
    code = (code << 6) | (c & 0x3Fu);
  }
  const uint32_t least = more == 1 ? 0x80 : more == 2 ? 0x800 : 0x10000;
  if (code < least || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000) || (code >= 0x80 && code < 0xA0)) return 0;   // (0x80 to 0x9F are controls)
  return more + 1;
}
}  // namespace

DbStatus parse_commands(StringView text, ArrayView<const DbParam> params, CommandScript* out, DbError* error) {
  out->words.clear();
  out->counts.clear();
  uint64_t used = 0, number = 0;
  StringView line;
  while (text.next_token('\n', &line)) {
    ++number;
    uint64_t at = 0;
    uint32_t count = 0;
    for (;;) {
      while (at < line.size() && is_blank(line[at])) ++at;
      if (at >= line.size() || (count == 0 && line[at] == '#')) break;
      String word(error->message.allocator());
      bool plain = true, memory = true;
      if (!read_word(line, &at, &word, &plain, &memory)) [[unlikely]] {
        if (!memory) return fail(error, DbStatus::OutOfMemory, "out of memory");
        return fail(error, DbStatus::InvalidArgument, "the quotes are not closed, or text follows a closing quote", number);
      }
      if (plain && !params.empty()) {
        if (word.view() == StringView("?")) {
          if (used >= params.size()) [[unlikely]] return fail(error, DbStatus::InvalidArgument, "there are more parameter markers (?) than values", number);
          word.clear();
          const DbStatus s = parameter_text(params[used++], &word, error);
          if (s != DbStatus::Ok) [[unlikely]] return s;
        } else if (word.view() == StringView("??")) {
          word.truncate(1);
        }
      }
      if (!out->words.push_back(util::move(word))) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
      ++count;
    }
    if (count && !out->counts.push_back(count)) [[unlikely]] return fail(error, DbStatus::OutOfMemory, "out of memory");
  }
  if (used != params.size()) [[unlikely]] return fail(error, DbStatus::InvalidArgument, "there are more values than parameter markers (?)");
  return DbStatus::Ok;
}

bool is_readable_text(StringView text) {
  uint64_t i = 0;
  while (i < text.size()) {
    const uint8_t b = static_cast<uint8_t>(text[i]);
    if ((b < 0x20 && b != '\t' && b != '\n' && b != '\r') || b == 0x7F) return false;
    const uint64_t length = utf8_length(text, i);
    if (length == 0) return false;
    i += length;
  }
  return true;
}

bool append_quoted(String* out, StringView bytes, bool keep_utf8) {
  static const char kHex[] = "0123456789abcdef";
  bool ok = out->push_back('"');
  for (uint64_t i = 0; i < bytes.size() && ok; ++i) {
    const char c = bytes[i];
    const uint8_t b = static_cast<uint8_t>(c);
    const uint64_t character = keep_utf8 && b >= 0x80 ? utf8_length(bytes, i) : 0;
    if (character) {
      ok = out->append(bytes.substr(i, character));
      i += character - 1;
      continue;
    }
    const char escape = c == '\n' ? 'n' : c == '\r' ? 'r' : c == '\t' ? 't' : c == '\a' ? 'a' : c == '\b' ? 'b' : c == '"' || c == '\\' ? c : '\0';
    if (escape) {
      ok = out->push_back('\\') && out->push_back(escape);
    } else if (b >= 0x20 && b < 0x7F) {
      ok = out->push_back(c);
    } else {
      ok = out->append("\\x") && out->push_back(kHex[b >> 4]) && out->push_back(kHex[b & 15]);
    }
  }
  return ok && out->push_back('"');
}

bool append_display(String* out, StringView bytes) { return is_readable_text(bytes) ? out->append(bytes) : append_quoted(out, bytes); }

bool append_word(String* out, StringView bytes) {
  bool plain = !bytes.empty() && bytes[0] != '#' && bytes != StringView("?") && bytes != StringView("??");
  for (const char c : bytes) plain = plain & (static_cast<uint8_t>(c) > 0x20) & (static_cast<uint8_t>(c) < 0x7F) & (c != '"') & (c != '\'') & (c != '\\');
  return plain ? out->append(bytes) : append_quoted(out, bytes, true);
}

}  // namespace database::redis
