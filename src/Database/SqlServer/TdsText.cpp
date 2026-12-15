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

#include "Database/SqlServer/TdsText.hpp"
#include "Dom/LegacyEncodings.hpp"

namespace database::sqlserver {

namespace {

// The two code pages of old PCs that some sort orders use, 0x80 to 0xFF (all others are among the encodings the browser knows).
constexpr uint16_t kCodePage437[128] = {
  0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
  0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
  0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
  0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
  0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
  0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
  0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
  0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};
constexpr uint16_t kCodePage850[128] = {
  0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
  0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00F8, 0x00A3, 0x00D8, 0x00D7, 0x0192,
  0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x00AE, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
  0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x00C0, 0x00A9, 0x2563, 0x2551, 0x2557, 0x255D, 0x00A2, 0x00A5, 0x2510,
  0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x00E3, 0x00C3, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
  0x00F0, 0x00D0, 0x00CA, 0x00CB, 0x00C8, 0x0131, 0x00CD, 0x00CE, 0x00CF, 0x2518, 0x250C, 0x2588, 0x2584, 0x00A6, 0x00CC, 0x2580,
  0x00D3, 0x00DF, 0x00D4, 0x00D2, 0x00F5, 0x00D5, 0x00B5, 0x00FE, 0x00DE, 0x00DA, 0x00DB, 0x00D9, 0x00FD, 0x00DD, 0x00AF, 0x00B4,
  0x00AD, 0x00B1, 0x2017, 0x00BE, 0x00B6, 0x00A7, 0x00F7, 0x00B8, 0x00B0, 0x00A8, 0x00B7, 0x00B9, 0x00B3, 0x00B2, 0x25A0, 0x00A0,
};

// The code page of a sort order number ("SQL_" collations), 0 for a number that is not one.
uint32_t code_page_of_sort_order(uint8_t order) {
  struct Range {
    uint8_t first, last;
    uint16_t code_page;
  };
  static constexpr Range kRanges[] = {
      {30, 34, 437}, {40, 44, 850}, {49, 49, 850}, {50, 54, 1252}, {55, 61, 850}, {71, 75, 1252}, {80, 98, 1250}, {104, 108, 1251}, {112, 124, 1253}, {128, 130, 1254},
      {136, 138, 1255}, {144, 146, 1256}, {152, 160, 1257}, {183, 186, 1252}, {192, 193, 932}, {194, 195, 949}, {196, 197, 950}, {198, 199, 936}, {200, 200, 932}, {201, 201, 949},
      {202, 202, 950}, {203, 203, 936}, {204, 206, 874}, {210, 217, 1252},
  };
  for (const Range& r : kRanges)
    if (order >= r.first && order <= r.last) return r.code_page;
  return 0;
}

// The code page of a Windows language number.
uint32_t code_page_of_language(uint32_t language) {
  const uint32_t region = (language >> 10) & 0x3F;
  switch (language & 0x3FF) {
    case 0x01: case 0x20: case 0x29: case 0x59: case 0x80: case 0x8C: return 1256;                                       // Arabic, Urdu, Persian, Sindhi, Uighur, Dari
    case 0x02: case 0x19: case 0x22: case 0x23: case 0x2F: case 0x3F: case 0x40: case 0x44: case 0x50: case 0x6D: case 0x85: return 1251;   // the Cyrillic ones
    case 0x04: return region == 2 || region == 4 ? 936 : 950;                                                            // Chinese: China and Singapore, else Taiwan, Hong Kong, Macau
    case 0x05: case 0x0E: case 0x15: case 0x18: case 0x1B: case 0x1C: case 0x24: case 0x42: return 1250;                 // Central Europe, Turkmen
    case 0x1A: return region == 3 || region == 7 || region == 8 || region == 10 || region == 12 ? 1251 : 1250;          // Serbian and Bosnian in Cyrillic; Croatian and the Latin ones
    case 0x08: return 1253;
    case 0x0D: return 1255;
    case 0x11: return 932;
    case 0x12: return 949;
    case 0x1E: return 874;
    case 0x1F: return 1254;
    case 0x25: case 0x26: case 0x27: return 1257;
    case 0x2A: return 1258;
    case 0x2C: case 0x43: return region == 2 ? 1251 : 1254;                                                              // Azeri and Uzbek: Cyrillic or Latin
    default: return 1252;
  }
}

dom::Encoding encoding_of(uint32_t code_page) {
  switch (code_page) {
    case 874: return dom::Encoding::Windows874;
    case 932: return dom::Encoding::ShiftJis;
    case 936: return dom::Encoding::Gbk;
    case 949: return dom::Encoding::EucKr;
    case 950: return dom::Encoding::Big5;
    case 1250: return dom::Encoding::Windows1250;
    case 1251: return dom::Encoding::Windows1251;
    case 1253: return dom::Encoding::Windows1253;
    case 1254: return dom::Encoding::Windows1254;
    case 1255: return dom::Encoding::Windows1255;
    case 1256: return dom::Encoding::Windows1256;
    case 1257: return dom::Encoding::Windows1257;
    case 1258: return dom::Encoding::Windows1258;
    case 65001: return dom::Encoding::Utf8;
    default: return dom::Encoding::Windows1252;
  }
}

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
bool is_letter(char c) { return upper(c) >= 'A' && upper(c) <= 'Z'; }
// What a name in T-SQL may hold.
bool is_word(char c) { return is_letter(c) || (c >= '0' && c <= '9') || c == '_' || c == '@' || c == '#' || c == '$' || static_cast<unsigned char>(c) >= 0x80; }

// The place behind what starts at `at` when that is a string, a quoted name or a comment; `at` itself for anything else.
uint64_t skip_quoted(StringView sql, uint64_t at) {
  const uint64_t n = sql.size();
  const char c = sql[at];
  const char next = at + 1 < n ? sql[at + 1] : '\0';
  if (c == '\'' || c == '"' || c == '[') {
    const char close = c == '[' ? ']' : c;
    uint64_t i = at + 1;
    while (i < n) {
      if (sql[i] != close) ++i;
      else if (i + 1 < n && sql[i + 1] == close) i += 2;   // (doubled: part of the text)
      else return i + 1;
    }
    return n;
  }
  if (c == '-' && next == '-') {
    const uint64_t end = sql.find('\n', at);
    return end == StringView::npos ? n : end;
  }
  if (c == '/' && next == '*') {
    uint64_t i = at + 2;
    uint32_t depth = 1;
    while (i < n && depth) {
      const char a = sql[i], b = i + 1 < n ? sql[i + 1] : '\0';
      const bool opens = a == '/' && b == '*', closes = a == '*' && b == '/';
      depth = depth + opens - closes;
      i += opens || closes ? 2 : 1;
    }
    return i < n ? i : n;
  }
  return at;
}

}  // namespace

uint32_t code_page_of(const Collation& collation) {
  if (collation.utf8()) return 65001;
  if (const uint32_t page = code_page_of_sort_order(collation.sort_order())) return page;
  return code_page_of_language(collation.language());
}

bool append_code_page_text(String* out, uint32_t code_page, ConstByteView text) {
  uint8_t high = 0;
  for (const uint8_t b : text) high |= b;
  if (high < 0x80) return out->append(StringView(text));   // (every one of these code pages has ASCII where ASCII is)
  if (text.size() > (~uint64_t{0} - out->size()) / 4 || !out->reserve(out->size() + text.size() * 3)) [[unlikely]] return false;   // no byte becomes more than three
  if (code_page == 437 || code_page == 850) {
    const ArrayView<const uint16_t> table(code_page == 437 ? kCodePage437 : kCodePage850);
    for (const uint8_t b : text) {
      const uint32_t c = b < 0x80 ? b : table[b - 0x80];
      const char encoded[3] = {static_cast<char>(c < 0x80 ? c : c < 0x800 ? 0xC0 | (c >> 6) : 0xE0 | (c >> 12)), static_cast<char>(0x80 | (c < 0x800 ? c & 0x3F : (c >> 6) & 0x3F)),
                               static_cast<char>(0x80 | (c & 0x3F))};
      if (!out->append(StringView(encoded, c < 0x80 ? 1 : c < 0x800 ? 2 : 3))) [[unlikely]] return false;
    }
    return true;
  }
  dom::DecoderState state;
  (void)dom::decode_legacy(encoding_of(code_page), &state, text, true, false, out);   // (there is room for all of it, and bad bytes are replaced: it cannot fail)
  return true;
}

bool valid_utf8(StringView text) {
  for (uint64_t i = 0; i < text.size();) {
    const uint8_t b = static_cast<uint8_t>(text[i]);
    const uint32_t extra = b < 0x80 ? 0 : b >= 0xC2 && b < 0xE0 ? 1 : b >= 0xE0 && b < 0xF0 ? 2 : b >= 0xF0 && b < 0xF5 ? 3 : 4;
    if (extra == 4 || extra > text.size() - i - 1) return false;
    for (uint32_t k = 1; k <= extra; ++k)
      if ((static_cast<uint8_t>(text[i + k]) & 0xC0) != 0x80) return false;
    if (extra >= 2) {   // not longer than needed, no surrogates, nothing past U+10FFFF
      const uint8_t c = static_cast<uint8_t>(text[i + 1]);
      if ((b == 0xE0 && c < 0xA0) || (b == 0xED && c >= 0xA0) || (b == 0xF0 && c < 0x90) || (b == 0xF4 && c >= 0x90)) return false;
    }
    i += extra + 1;
  }
  return true;
}

bool translate_markers(StringView sql, ArrayView<const DbParam> params, String* out, uint32_t* count) {
  out->clear();
  *count = 0;
  const uint64_t n = sql.size();
  uint64_t copied = 0;   // what is in `out` already
  for (uint64_t i = 0; i < n;) {
    const uint64_t behind = skip_quoted(sql, i);
    if (behind != i) {
      i = behind;
      continue;
    }
    if (sql[i] != '?') {
      ++i;
      continue;
    }
    if (!out->append(sql.substr(copied, i - copied))) [[unlikely]] return false;
    if (i + 1 < n && sql[i + 1] == '?') {
      if (!out->push_back('?')) [[unlikely]] return false;
      i += 2;
      copied = i;
      continue;
    }
    // (a name runs on into what is next to it, as a question mark does not: "AND?OR" needs blanks)
    if (i > 0 && is_word(sql[i - 1]) && !out->push_back(' ')) [[unlikely]] return false;
    const bool null = *count < params.size() && params[*count].kind == DbParam::Kind::Null;
    ++*count;
    if (null ? !out->append("NULL") : !out->append("@P") || !out->append_uint(*count)) [[unlikely]] return false;
    ++i;
    if (i < n && is_word(sql[i]) && !out->push_back(' ')) [[unlikely]] return false;
    copied = i;
  }
  return out->append(sql.substr(copied));
}

bool append_statement_name(String* out, StringView sql) {
  uint32_t words = 0;
  for (uint64_t i = 0; i < sql.size();) {
    if (is_letter(sql[i])) {
      uint64_t end = i;
      while (end < sql.size() && is_word(sql[end])) ++end;
      const uint64_t start = out->size();
      if (words && !out->push_back(' ')) [[unlikely]] return false;
      for (uint64_t k = i; k < end; ++k)
        if (!out->push_back(upper(sql[k]))) [[unlikely]] return false;
      const StringView word = out->view().substr(start);
      const bool more = word.equals("CREATE") || word.equals("ALTER") || word.equals("DROP") || word.equals("TRUNCATE") || word.equals("BEGIN") || word.equals("COMMIT") || word.equals("ROLLBACK") ||
                        word.equals(" OR") || word.equals(" ALTER") || word.equals(" UNIQUE") || word.equals(" CLUSTERED") || word.equals(" NONCLUSTERED");
      if (!more || ++words == 5) return true;
      i = end;
      continue;
    }
    const uint64_t behind = sql[i] == '-' || sql[i] == '/' ? skip_quoted(sql, i) : i;
    if (behind != i) {
      i = behind;
      continue;
    }
    if (words || !(sql[i] == ' ' || sql[i] == '\t' || sql[i] == '\r' || sql[i] == '\n' || sql[i] == ';' || sql[i] == '(')) {
      if (words && (sql[i] == ' ' || sql[i] == '\t' || sql[i] == '\r' || sql[i] == '\n')) {
        ++i;
        continue;
      }
      return true;
    }
    ++i;
  }
  return true;
}

}  // namespace database::sqlserver
