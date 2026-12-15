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

#include "Database/Db2/DrdaText.hpp"
#include "Dom/LegacyEncodings.hpp"

namespace database::db2 {

namespace {
// Code page 037 (USA, Canada, ...): the byte's character, all of them in Latin-1.
constexpr uint8_t kEbcdic037[256] = {
  0x00, 0x01, 0x02, 0x03, 0x9C, 0x09, 0x86, 0x7F, 0x97, 0x8D, 0x8E, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
  0x10, 0x11, 0x12, 0x13, 0x9D, 0x85, 0x08, 0x87, 0x18, 0x19, 0x92, 0x8F, 0x1C, 0x1D, 0x1E, 0x1F,
  0x80, 0x81, 0x82, 0x83, 0x84, 0x0A, 0x17, 0x1B, 0x88, 0x89, 0x8A, 0x8B, 0x8C, 0x05, 0x06, 0x07,
  0x90, 0x91, 0x16, 0x93, 0x94, 0x95, 0x96, 0x04, 0x98, 0x99, 0x9A, 0x9B, 0x14, 0x15, 0x9E, 0x1A,
  0x20, 0xA0, 0xE2, 0xE4, 0xE0, 0xE1, 0xE3, 0xE5, 0xE7, 0xF1, 0xA2, 0x2E, 0x3C, 0x28, 0x2B, 0x7C,
  0x26, 0xE9, 0xEA, 0xEB, 0xE8, 0xED, 0xEE, 0xEF, 0xEC, 0xDF, 0x21, 0x24, 0x2A, 0x29, 0x3B, 0xAC,
  0x2D, 0x2F, 0xC2, 0xC4, 0xC0, 0xC1, 0xC3, 0xC5, 0xC7, 0xD1, 0xA6, 0x2C, 0x25, 0x5F, 0x3E, 0x3F,
  0xF8, 0xC9, 0xCA, 0xCB, 0xC8, 0xCD, 0xCE, 0xCF, 0xCC, 0x60, 0x3A, 0x23, 0x40, 0x27, 0x3D, 0x22,
  0xD8, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0xAB, 0xBB, 0xF0, 0xFD, 0xFE, 0xB1,
  0xB0, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0xAA, 0xBA, 0xE6, 0xB8, 0xC6, 0xA4,
  0xB5, 0x7E, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0xA1, 0xBF, 0xD0, 0xDD, 0xDE, 0xAE,
  0x5E, 0xA3, 0xA5, 0xB7, 0xA9, 0xA7, 0xB6, 0xBC, 0xBD, 0xBE, 0x5B, 0x5D, 0xAF, 0xA8, 0xB4, 0xD7,
  0x7B, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0xAD, 0xF4, 0xF6, 0xF2, 0xF3, 0xF5,
  0x7D, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0xB9, 0xFB, 0xFC, 0xF9, 0xFA, 0xFF,
  0x5C, 0xF7, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0xB2, 0xD4, 0xD6, 0xD2, 0xD3, 0xD5,
  0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0xB3, 0xDB, 0xDC, 0xD9, 0xDA, 0x9F,
};
// The other Latin code pages have the same characters and move a few of them.
struct Moved {
  uint8_t byte, character;
};
constexpr Moved kInternational[] = {{0x4A, 0x5B}, {0x4F, 0x21}, {0x5A, 0x5D}, {0x5F, 0x5E}, {0xB0, 0xA2}, {0xBA, 0xAC}, {0xBB, 0x7C}};   // 500
constexpr Moved kOpenSystems[] = {{0x5F, 0x5E}, {0xAD, 0x5B}, {0xB0, 0xAC}, {0xBA, 0xDD}, {0xBB, 0xA8}, {0xBD, 0x5D}};                   // 1047
constexpr Moved kGerman[] = {{0x43, 0x7B}, {0x4A, 0xC4}, {0x4F, 0x21}, {0x59, 0x7E}, {0x5A, 0xDC}, {0x5F, 0x5E}, {0x63, 0x5B}, {0x6A, 0xF6}, {0x7C, 0xA7}, {0xA1, 0xDF}, {0xB0, 0xA2}, {0xB5, 0x40}, {0xBA, 0xAC}, {0xBB, 0x7C}, {0xC0, 0xE4}, {0xCC, 0xA6}, {0xD0, 0xFC}, {0xDC, 0x7D}, {0xE0, 0xD6}, {0xEC, 0x5C}, {0xFC, 0x5D}};   // 273

char32_t from_ebcdic(uint32_t ccsid, uint8_t b) {
  const bool euro = ccsid >= 1140 && ccsid <= 1149;   // (1140 to 1149 are the older ones with a euro sign)
  if (euro && b == 0x9F) return 0x20AC;
  ArrayView<const Moved> moved;
  if (ccsid == 500 || ccsid == 1148) moved = ArrayView<const Moved>(kInternational);
  else if (ccsid == 1047) moved = ArrayView<const Moved>(kOpenSystems);
  else if (ccsid == 273 || ccsid == 1141) moved = ArrayView<const Moved>(kGerman);
  for (const Moved& m : moved)
    if (m.byte == b) return m.character;
  return kEbcdic037[b];
}

// How the characters of a CCSID are coded.
enum class Coding : uint8_t {
  Other,         // this driver does not know: ASCII is there, and nothing else is
  Ebcdic,
  EbcdicOther,   // an EBCDIC this driver has no table for: digits, letters and most signs are where they always are
  EbcdicMixed,   // one or two bytes for a character, with bytes between that switch
  Utf8, Utf16,
  Legacy,        // one of the encodings the browser knows
};
struct CharacterSet {
  uint16_t ccsid;
  Coding coding;
  dom::Encoding encoding = dom::Encoding::Utf8;
};
constexpr CharacterSet kCharacterSets[] = {
    {37, Coding::Ebcdic}, {500, Coding::Ebcdic}, {1047, Coding::Ebcdic}, {1140, Coding::Ebcdic}, {1148, Coding::Ebcdic}, {273, Coding::Ebcdic}, {1141, Coding::Ebcdic},
    {277, Coding::EbcdicOther}, {278, Coding::EbcdicOther}, {280, Coding::EbcdicOther}, {284, Coding::EbcdicOther}, {285, Coding::EbcdicOther}, {290, Coding::EbcdicOther}, {297, Coding::EbcdicOther},
    {420, Coding::EbcdicOther}, {423, Coding::EbcdicOther}, {424, Coding::EbcdicOther}, {833, Coding::EbcdicOther}, {836, Coding::EbcdicOther}, {838, Coding::EbcdicOther}, {870, Coding::EbcdicOther},
    {871, Coding::EbcdicOther}, {875, Coding::EbcdicOther}, {880, Coding::EbcdicOther}, {905, Coding::EbcdicOther}, {924, Coding::EbcdicOther}, {1025, Coding::EbcdicOther}, {1026, Coding::EbcdicOther},
    {1027, Coding::EbcdicOther}, {1112, Coding::EbcdicOther}, {1122, Coding::EbcdicOther}, {1123, Coding::EbcdicOther}, {1130, Coding::EbcdicOther}, {1142, Coding::EbcdicOther}, {1143, Coding::EbcdicOther},
    {1144, Coding::EbcdicOther}, {1145, Coding::EbcdicOther}, {1146, Coding::EbcdicOther}, {1147, Coding::EbcdicOther}, {1149, Coding::EbcdicOther}, {1153, Coding::EbcdicOther}, {1154, Coding::EbcdicOther},
    {1155, Coding::EbcdicOther}, {1156, Coding::EbcdicOther}, {1157, Coding::EbcdicOther}, {1158, Coding::EbcdicOther}, {1159, Coding::EbcdicOther}, {1160, Coding::EbcdicOther}, {1164, Coding::EbcdicOther},
    {5123, Coding::EbcdicOther}, {8482, Coding::EbcdicOther}, {13121, Coding::EbcdicOther}, {28709, Coding::EbcdicOther},
    {930, Coding::EbcdicMixed}, {933, Coding::EbcdicMixed}, {935, Coding::EbcdicMixed}, {937, Coding::EbcdicMixed}, {939, Coding::EbcdicMixed}, {1364, Coding::EbcdicMixed}, {1371, Coding::EbcdicMixed},
    {1388, Coding::EbcdicMixed}, {1390, Coding::EbcdicMixed}, {1399, Coding::EbcdicMixed}, {5026, Coding::EbcdicMixed}, {5035, Coding::EbcdicMixed},
    {0, Coding::Utf8}, {367, Coding::Utf8}, {1208, Coding::Utf8}, {1200, Coding::Utf16}, {1201, Coding::Utf16}, {13488, Coding::Utf16}, {17584, Coding::Utf16}, {61952, Coding::Utf16},
    {819, Coding::Legacy, dom::Encoding::Windows1252}, {1252, Coding::Legacy, dom::Encoding::Windows1252}, {5348, Coding::Legacy, dom::Encoding::Windows1252},
    {923, Coding::Legacy, dom::Encoding::Iso8859_15}, {912, Coding::Legacy, dom::Encoding::Iso8859_2}, {915, Coding::Legacy, dom::Encoding::Iso8859_5}, {1089, Coding::Legacy, dom::Encoding::Iso8859_6},
    {813, Coding::Legacy, dom::Encoding::Iso8859_7}, {916, Coding::Legacy, dom::Encoding::Iso8859_8}, {920, Coding::Legacy, dom::Encoding::Windows1254}, {921, Coding::Legacy, dom::Encoding::Iso8859_13},
    {866, Coding::Legacy, dom::Encoding::Ibm866}, {878, Coding::Legacy, dom::Encoding::Koi8R}, {1168, Coding::Legacy, dom::Encoding::Koi8U}, {874, Coding::Legacy, dom::Encoding::Windows874},
    {1250, Coding::Legacy, dom::Encoding::Windows1250}, {5346, Coding::Legacy, dom::Encoding::Windows1250}, {1251, Coding::Legacy, dom::Encoding::Windows1251}, {5347, Coding::Legacy, dom::Encoding::Windows1251},
    {1253, Coding::Legacy, dom::Encoding::Windows1253}, {5349, Coding::Legacy, dom::Encoding::Windows1253}, {1254, Coding::Legacy, dom::Encoding::Windows1254}, {5350, Coding::Legacy, dom::Encoding::Windows1254},
    {1255, Coding::Legacy, dom::Encoding::Windows1255}, {5351, Coding::Legacy, dom::Encoding::Windows1255}, {1256, Coding::Legacy, dom::Encoding::Windows1256}, {5352, Coding::Legacy, dom::Encoding::Windows1256},
    {1257, Coding::Legacy, dom::Encoding::Windows1257}, {5353, Coding::Legacy, dom::Encoding::Windows1257}, {1258, Coding::Legacy, dom::Encoding::Windows1258}, {5354, Coding::Legacy, dom::Encoding::Windows1258},
    {932, Coding::Legacy, dom::Encoding::ShiftJis}, {942, Coding::Legacy, dom::Encoding::ShiftJis}, {943, Coding::Legacy, dom::Encoding::ShiftJis}, {941, Coding::Legacy, dom::Encoding::ShiftJis},
    {954, Coding::Legacy, dom::Encoding::EucJp}, {5050, Coding::Legacy, dom::Encoding::EucJp}, {1381, Coding::Legacy, dom::Encoding::Gbk}, {1383, Coding::Legacy, dom::Encoding::Gbk},
    {1386, Coding::Legacy, dom::Encoding::Gbk}, {1385, Coding::Legacy, dom::Encoding::Gbk}, {1380, Coding::Legacy, dom::Encoding::Gbk}, {5488, Coding::Legacy, dom::Encoding::Gb18030},
    {1392, Coding::Legacy, dom::Encoding::Gb18030}, {950, Coding::Legacy, dom::Encoding::Big5}, {947, Coding::Legacy, dom::Encoding::Big5}, {1370, Coding::Legacy, dom::Encoding::Big5},
    {949, Coding::Legacy, dom::Encoding::EucKr}, {951, Coding::Legacy, dom::Encoding::EucKr}, {970, Coding::Legacy, dom::Encoding::EucKr}, {971, Coding::Legacy, dom::Encoding::EucKr},
    {1363, Coding::Legacy, dom::Encoding::EucKr}, {1362, Coding::Legacy, dom::Encoding::EucKr},
};

CharacterSet find_set(uint32_t ccsid) {
  for (const CharacterSet& s : kCharacterSets)
    if (s.ccsid == ccsid) return s;
  return CharacterSet{0, Coding::Other};
}

constexpr char32_t kReplacement = 0xFFFD;

bool put_character(String* out, char32_t c) {
  const auto tail = [c](uint32_t shift) { return static_cast<char>(0x80 | ((c >> shift) & 0x3F)); };
  if (c < 0x80) return out->push_back(static_cast<char>(c));
  if (c < 0x800) {
    const char text[2] = {static_cast<char>(0xC0 | (c >> 6)), tail(0)};
    return out->append(StringView(text, 2));
  }
  if (c < 0x10000) {
    const char text[3] = {static_cast<char>(0xE0 | (c >> 12)), tail(6), tail(0)};
    return out->append(StringView(text, 3));
  }
  const char text[4] = {static_cast<char>(0xF0 | (c >> 18)), tail(12), tail(6), tail(0)};
  return out->append(StringView(text, 4));
}

bool append_utf16be(String* out, ConstByteView text) {
  const uint64_t count = text.size() / 2;
  const auto unit = [&](uint64_t i) { return (uint32_t{text[2 * i]} << 8) | text[2 * i + 1]; };
  for (uint64_t i = 0; i < count; ++i) {
    char32_t c = unit(i);
    if (c >= 0xD800 && c < 0xE000) {
      const uint32_t low = c < 0xDC00 && i + 1 < count ? unit(i + 1) : 0;
      const bool pair = low >= 0xDC00 && low < 0xE000;
      c = pair ? 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00) : kReplacement;
      i += pair;
    }
    if (!put_character(out, c)) [[unlikely]] return false;
  }
  return true;
}

// EBCDIC with characters of two bytes between 0x0E and 0x0F. Their tables are not here: each is shown as U+FFFD.
bool append_mixed_ebcdic(String* out, ConstByteView text) {
  bool wide = false;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const uint8_t b = text[i];
    if (b == 0x0E || b == 0x0F) {
      wide = b == 0x0E;
      continue;
    }
    const bool blank = wide && b == 0x40 && i + 1 < text.size() && text[i + 1] == 0x40;
    i += wide;
    if (!put_character(out, blank ? 0x3000 : wide ? kReplacement : from_ebcdic(37, b))) [[unlikely]] return false;
  }
  return true;
}

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }
bool is_letter(char c) { return upper(c) >= 'A' && upper(c) <= 'Z'; }
bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
// What a name in Db2's SQL may hold.
bool is_word(char c) { return is_letter(c) || (c >= '0' && c <= '9') || c == '_' || c == '@' || c == '#' || c == '$' || static_cast<unsigned char>(c) >= 0x80; }

// The place behind what starts at `at` when that is a string, a quoted name or a comment; `at` itself for anything else.
uint64_t skip_quoted(StringView sql, uint64_t at) {
  const uint64_t n = sql.size();
  const char c = sql[at];
  const char next = at + 1 < n ? sql[at + 1] : '\0';
  if (c == '\'' || c == '"') {
    uint64_t i = at + 1;
    while (i < n) {
      if (sql[i] != c) ++i;
      else if (i + 1 < n && sql[i + 1] == c) i += 2;   // (doubled: part of the text)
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

bool append_ebcdic(ByteBuffer* out, StringView text, bool luw) {
  const uint64_t n = text.size();
  for (uint64_t i = 0; i < n;) {
    const uint8_t lead = static_cast<uint8_t>(text[i]);
    uint32_t c = lead;
    uint64_t length = 1;
    if (lead >= 0x80) {   // (only characters of two bytes can be in Latin-1)
      const bool pair = (lead & 0xE0) == 0xC0 && i + 1 < n;
      c = pair ? ((lead & 0x1Fu) << 6) | (static_cast<uint8_t>(text[i + 1]) & 0x3Fu) : ~uint32_t{0};
      while (i + length < n && (static_cast<uint8_t>(text[i + length]) & 0xC0) == 0x80) ++length;
    }
    i += length;
    uint8_t found = 0x3F;
    for (uint32_t b = 0; b < 256 && c < 256; ++b)
      if (from_ebcdic(500, static_cast<uint8_t>(b)) == c) {
        found = static_cast<uint8_t>(b);
        break;
      }
    if (luw && c == '|') found = 0x6A;
    if (luw && c == 0xA6) found = 0xBB;
    if (!out->put8(found)) [[unlikely]] return false;
  }
  return true;
}

bool append_protocol_text(String* out, ConstByteView text) {
  uint8_t high = 0;
  for (const uint8_t b : text) high |= b;
  String all(out->allocator());
  if (!append_text(&all, high >= 0x80 ? 500 : kCcsidUtf8, text)) [[unlikely]] return false;
  StringView plain = all.view();
  while (!plain.empty() && (static_cast<uint8_t>(plain.back()) <= ' ')) plain = plain.without_suffix(1);
  return out->append(plain.trimmed());
}

bool knows_ccsid(uint32_t ccsid) {
  const Coding coding = find_set(ccsid).coding;
  return coding != Coding::Other && coding != Coding::EbcdicOther && coding != Coding::EbcdicMixed;
}

bool append_text(String* out, uint32_t ccsid, ConstByteView text, bool wide) {
  const CharacterSet set = find_set(ccsid);
  switch (set.coding) {
    case Coding::Utf16: return append_utf16be(out, text);
    case Coding::Ebcdic:
    case Coding::EbcdicOther:
      if (wide) break;
      for (const uint8_t b : text)
        if (!put_character(out, from_ebcdic(ccsid, b))) [[unlikely]] return false;
      return true;
    case Coding::EbcdicMixed:
      if (wide) break;
      return append_mixed_ebcdic(out, text);
    case Coding::Utf8:
      if (wide) return append_utf16be(out, text);   // (a graphic type that does not say: it is Unicode then)
      if (valid_utf8(StringView(text))) return out->append(StringView(text));
      break;
    case Coding::Other: break;
    case Coding::Legacy: break;
  }
  if (wide && set.coding != Coding::Legacy) {   // characters of two bytes from a table this driver does not have
    for (uint64_t i = 0; i + 1 < text.size(); i += 2)
      if (!put_character(out, kReplacement)) [[unlikely]] return false;
    return true;
  }
  if (set.coding == Coding::Other) {
    for (const uint8_t b : text)
      if (!put_character(out, b < 0x80 ? b : kReplacement)) [[unlikely]] return false;
    return true;
  }
  // No byte becomes more than three.
  if (text.size() > (~uint64_t{0} - out->size()) / 4 || !out->reserve(out->size() + text.size() * 3)) [[unlikely]] return false;
  dom::DecoderState state;
  (void)dom::decode_legacy(set.encoding, &state, text, true, false, out);   // (there is room for all of it, and bad bytes are replaced: it cannot fail)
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

bool translate_markers(StringView sql, String* out, uint32_t* count) {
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
    ++i;
    if (i < n && sql[i] == '?') {
      if (!out->append(sql.substr(copied, i - copied))) [[unlikely]] return false;
      copied = ++i;
      continue;
    }
    ++*count;
  }
  return out->append(sql.substr(copied));
}

bool append_statement_name(String* out, StringView sql) {
  static constexpr const char* kGoesOn[] = {"CREATE", "ALTER", "DROP", "TRUNCATE", "COMMENT", "SET", "OR", "REPLACE", "UNIQUE", "GLOBAL", "REFRESH", "RENAME", "LOCK", "DECLARE"};
  constexpr uint32_t kMostWords = 5;
  uint32_t words = 0;
  for (uint64_t i = 0; i < sql.size();) {
    if (is_letter(sql[i])) {
      uint64_t end = i;
      while (end < sql.size() && is_word(sql[end])) ++end;
      if (words && !out->push_back(' ')) [[unlikely]] return false;
      const uint64_t start = out->size();
      for (const char c : sql.substr(i, end - i))
        if (!out->push_back(upper(c))) [[unlikely]] return false;
      const StringView word = out->view().substr(start);
      bool more = false;
      for (const char* w : kGoesOn) more |= word.equals(w);
      if (!more || ++words == kMostWords) return true;
      i = end;
      continue;
    }
    const uint64_t behind = sql[i] == '-' || sql[i] == '/' ? skip_quoted(sql, i) : i;
    if (behind != i) i = behind;
    else if (is_blank(sql[i]) || (!words && (sql[i] == ';' || sql[i] == '('))) ++i;
    else return true;
  }
  return true;
}

}  // namespace database::db2
