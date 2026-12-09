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

#include "Proofing/TextScanner.hpp"

namespace proofing {

namespace {

struct Range {
  uint32_t first, last;
};

// Code points past ASCII that are not letters: punctuation, symbols, blanks, controls and what has no meaning in a word.
constexpr Range kNotLetters[] = {
    {0x80, 0xA9},     {0xAB, 0xB4},     {0xB6, 0xB9},     {0xBB, 0xBF},     {0xD7, 0xD7},       {0xF7, 0xF7},
    {0x1680, 0x1680}, {0x2000, 0x2BFF}, {0x2E00, 0x2E7F}, {0x3000, 0x303F}, {0xD800, 0xF8FF},   {0xFE00, 0xFE6F},
    {0xFEFF, 0xFEFF}, {0xFF01, 0xFF0F}, {0xFF1A, 0xFF20}, {0xFF3B, 0xFF40}, {0xFF5B, 0xFF65},   {0xFFF0, 0xFFFF},
    {0x1F000, 0x1FAFF},
};

constexpr bool in_ranges(uint32_t cp, ArrayView<const Range> ranges) {
  for (const Range& r : ranges)
    if (cp - r.first <= r.last - r.first) return true;
  return false;
}

// U+00C0..U+017F without their accents (generated: scripts/gen_spelling_dictionary.py).
struct FoldEntry {
  char ascii[3];
};
constexpr FoldEntry kLatinFold[] = {
#include "Proofing/LatinFoldTable.inc"
};
constexpr uint32_t kFoldFirst = 0xC0;
static_assert(sizeof(kLatinFold) / sizeof(kLatinFold[0]) == 0x180 - kFoldFirst);

constexpr bool is_line_end(uint32_t cp) { return (cp == '\n') | (cp == '\r') | (cp == 0x2028) | (cp == 0x2029); }
constexpr bool is_apostrophe(uint32_t cp) { return (cp == '\'') | (cp == kRightSingleQuote); }

constexpr bool is_punctuation(uint32_t cp) {
  switch (cp) {
    case '.': case ',': case ';': case ':': case '!': case '?': case '-': case '(': case ')': case '[': case ']': case '{': case '}':
    case '"': case '\'':
    case 0xA1: case 0xAB: case 0xBB: case 0xBF:   // inverted marks, guillemets
    case 0x2026:                                  // ellipsis
      return true;
    default:
      return (cp - 0x2010 <= 0x2015 - 0x2010) | (cp - 0x2018 <= 0x201F - 0x2018);   // dashes, typographic quotes
  }
}

// The reader the tokenizer moves through the text with: the code point at the cursor, or nothing at the end.
struct Cursor {
  StringView text;
  uint64_t at = 0;

  bool done() const { return at >= text.size(); }
  CodePoint peek() const { return decode_utf8(text, at); }
  // The code point after the one at the cursor (invalid at the end).
  CodePoint peek_after(const CodePoint& current) const {
    return at + current.length < text.size() ? decode_utf8(text, at + current.length) : CodePoint{};
  }
};

}  // namespace

CodePoint decode_utf8(StringView text, uint64_t at) {
  const ConstByteView bytes = text.bytes();
  CodePoint out;
  if (at >= bytes.size()) [[unlikely]] return out;   // (past the end: not valid, like a byte that is not UTF-8)
  const uint8_t lead = bytes[at];
  out.value = lead;
  if (lead < 0x80) {
    out.valid = true;
    return out;
  }
  // The length a lead byte announces, and the smallest code point that needs that length.
  uint32_t length, minimum;
  if ((lead & 0xE0) == 0xC0) {
    length = 2, minimum = 0x80;
  } else if ((lead & 0xF0) == 0xE0) {
    length = 3, minimum = 0x800;
  } else if ((lead & 0xF8) == 0xF0) {
    length = 4, minimum = 0x10000;
  } else {
    return out;   // a continuation byte or 0xF8..0xFF
  }
  if (length > bytes.size() - at) return out;
  uint32_t value = lead & (0xFFu >> (length + 1));
  for (uint32_t i = 1; i < length; ++i) {
    const uint8_t next = bytes[at + i];
    if ((next & 0xC0) != 0x80) return out;
    value = (value << 6) | (next & 0x3F);
  }
  if (value < minimum || value > 0x10FFFF || (value - 0xD800 <= 0xDFFF - 0xD800)) return out;
  out.value = value;
  out.length = static_cast<uint8_t>(length);
  out.valid = true;
  return out;
}

bool is_blank(uint32_t cp) {
  return (cp == ' ') | (cp == '\t') | (cp == '\v') | (cp == '\f') | (cp == 0xA0) | (cp == 0x1680) | (cp - 0x2000 <= 0x200A - 0x2000) | (cp == 0x202F) |
         (cp == 0x205F) | (cp == 0x3000);
}

bool is_letter(uint32_t cp) {
  if (cp < 0x80) return is_ascii_letter(static_cast<char>(cp));
  return !in_ranges(cp, ArrayView<const Range>(kNotLetters));
}

Casing casing_of(StringView word) {
  uint32_t letters = 0, upper = 0;
  bool first_upper = false;
  for (char c : word) {
    if (!is_ascii_letter(c)) continue;
    const bool is_upper = is_ascii_upper(c);
    first_upper |= (letters == 0) & is_upper;
    ++letters;
    upper += is_upper;
  }
  if (upper == 0) return Casing::Lower;
  if (upper == letters) return letters >= 2 ? Casing::Upper : Casing::Capitalized;
  return first_upper && upper == 1 ? Casing::Capitalized : Casing::Mixed;
}

void make_lower(Word* word) {
  for (uint32_t i = 0; i < word->size; ++i) word->text[i] = to_ascii_lower(word->text[i]);
}
void make_upper(Word* word) {
  for (uint32_t i = 0; i < word->size; ++i) word->text[i] = to_ascii_upper(word->text[i]);
}
void capitalize(Word* word) {
  for (uint32_t i = 0; i < word->size; ++i) {
    if (!is_ascii_letter(word->text[i])) continue;
    word->text[i] = to_ascii_upper(word->text[i]);
    return;
  }
}

Fold fold_word(StringView word, Word* out) {
  out->clear();
  for (uint64_t at = 0; at < word.size();) {
    const CodePoint cp = decode_utf8(word, at);
    at += cp.length;
    if (!cp.valid) [[unlikely]] return Fold::NotLatin;
    if (cp.value < 0x80) {
      if (!out->push_back(static_cast<char>(cp.value))) [[unlikely]] return Fold::TooLong;
    } else if ((cp.value == kRightSingleQuote) | (cp.value == 0x2018) | (cp.value == 0x02BC)) {
      if (!out->push_back('\'')) [[unlikely]] return Fold::TooLong;
    } else if (cp.value - kFoldFirst < 0x180 - kFoldFirst) {
      const StringView ascii(kLatinFold[cp.value - kFoldFirst].ascii);
      if (ascii.empty()) return Fold::NotLatin;   // (the multiplication and division signs)
      if (!out->append(ascii)) [[unlikely]] return Fold::TooLong;
    } else if (cp.value - 0x300 <= 0x36F - 0x300) {
      // a combining accent: the letter before it is already there without it
    } else {
      return Fold::NotLatin;
    }
  }
  return Fold::Ok;
}

Status tokenize(StringView text, List<Token>* tokens) {
  tokens->clear();
  if (text.size() > kMaxTextBytes) [[unlikely]] return Status::TooLong;
  // (most English text has a token every three bytes or so; this saves the first growth steps)
  if (!tokens->reserve(text.size() / 3 + 8)) [[unlikely]] return Status::OutOfMemory;

  Cursor cursor{text};
  while (!cursor.done()) {
    const uint64_t start = cursor.at;
    CodePoint cp = cursor.peek();
    Token token;
    token.start = static_cast<uint32_t>(start);

    if (cp.valid && is_line_end(cp.value)) {
      // Line ends, with the blanks of lines that hold nothing else; the indent of the next line is a Space token of its own.
      uint32_t lines = 0;
      for (;;) {
        const CodePoint here = cursor.peek();
        lines += here.value == 0x2029 ? 2 : 1;
        cursor.at += here.length;
        if (here.value == '\r' && !cursor.done() && cursor.peek().value == '\n') cursor.at += 1;
        uint64_t ahead = cursor.at;
        while (ahead < text.size()) {
          const CodePoint blank = decode_utf8(text, ahead);
          if (!blank.valid || !is_blank(blank.value)) break;
          ahead += blank.length;
        }
        if (ahead >= text.size()) break;
        const CodePoint next = decode_utf8(text, ahead);
        if (!next.valid || !is_line_end(next.value)) break;
        cursor.at = ahead;
      }
      token.kind = TokenKind::LineBreak;
      token.flags = lines >= 2 ? kTokenParagraphBreak : 0;
    } else if (cp.valid && is_blank(cp.value)) {
      while (!cursor.done()) {
        const CodePoint here = cursor.peek();
        if (!here.valid || !is_blank(here.value)) break;
        cursor.at += here.length;
      }
      token.kind = TokenKind::Space;
    } else if (cp.valid && (is_letter(cp.value) || (cp.value < 0x80 && is_ascii_digit(static_cast<char>(cp.value))))) {
      bool has_letter = false, has_digit = false, non_ascii = false;
      while (!cursor.done()) {
        const CodePoint here = cursor.peek();
        if (!here.valid) break;
        const bool digit = here.value < 0x80 && is_ascii_digit(static_cast<char>(here.value));
        if (digit) {
          has_digit = true;
        } else if (is_letter(here.value)) {
          has_letter = true;
          non_ascii |= here.value >= 0x80;
        } else {
          // An apostrophe stays in a word when a letter follows it ("don't"), a point or a comma in a number when a digit does ("3.14").
          const CodePoint next = cursor.peek_after(here);
          const bool next_digit = next.valid && next.value < 0x80 && is_ascii_digit(static_cast<char>(next.value));
          const bool joins = is_apostrophe(here.value) ? (next.valid && is_letter(next.value))
                                                       : (((here.value == '.') | (here.value == ',')) && !has_letter && next_digit);
          if (!joins) break;
          non_ascii |= here.value >= 0x80;
        }
        cursor.at += here.length;
      }
      token.kind = has_letter ? TokenKind::Word : TokenKind::Number;
      token.flags = static_cast<uint8_t>((has_letter && has_digit ? kTokenHasDigit : 0) | (non_ascii ? kTokenNonAscii : 0));
    } else {
      cursor.at += cp.length;
      token.kind = cp.valid && is_punctuation(cp.value) ? TokenKind::Punctuation : TokenKind::Symbol;
      token.code = cp.valid && cp.value <= 0xFFFF ? static_cast<uint16_t>(cp.value) : 0;
    }
    token.length = static_cast<uint32_t>(cursor.at - start);
    if (!tokens->push_back(token)) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

}  // namespace proofing
