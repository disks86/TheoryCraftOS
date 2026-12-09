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

// Cuts UTF-8 text into the pieces the spelling and grammar checkers work on: words, numbers, blanks, line breaks and punctuation
// marks. It is the same for every language written with spaces between words; what a word means is the checkers' business.
//
// The text is never trusted: bytes that are not UTF-8 become one-byte Symbol tokens, and nothing here reads outside the view.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"
#include "Proofing/ProofingTypes.hpp"
#include "Utility/StringView.hpp"

namespace proofing {

// --- characters

// One code point read from UTF-8. An ill-formed sequence (overlong, a surrogate, past U+10FFFF, cut short) reads as one byte with
// valid == false, so a scan always moves on.
struct CodePoint {
  uint32_t value = 0;
  uint8_t length = 1;
  bool valid = false;
};
// Past the end of the text the result is not valid, like a byte that is not UTF-8.
CodePoint decode_utf8(StringView text, uint64_t at);

inline constexpr uint32_t kRightSingleQuote = 0x2019;   // the typographic apostrophe

constexpr bool is_ascii_lower(char c) { return static_cast<uint8_t>(c - 'a') < 26; }
constexpr bool is_ascii_upper(char c) { return static_cast<uint8_t>(c - 'A') < 26; }
constexpr bool is_ascii_letter(char c) { return static_cast<uint8_t>((c | 0x20) - 'a') < 26; }
constexpr bool is_ascii_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr char to_ascii_lower(char c) { return is_ascii_upper(c) ? static_cast<char>(c + 32) : c; }
constexpr char to_ascii_upper(char c) { return is_ascii_lower(c) ? static_cast<char>(c - 32) : c; }
constexpr bool is_ascii_vowel(char c) {
  const char l = to_ascii_lower(c);
  return (l == 'a') | (l == 'e') | (l == 'i') | (l == 'o') | (l == 'u');
}

// A letter of some alphabet (ASCII letters, and everything past ASCII that is not a blank, a punctuation mark or a symbol).
bool is_letter(uint32_t code_point);
// A blank inside a line: space, tab, no-break space and the other Unicode spaces.
bool is_blank(uint32_t code_point);

// --- words

// A word of at most kMaxWordBytes bytes, held in place: what the dictionaries take.
inline constexpr uint32_t kMaxWordBytes = 47;
struct Word {
  char text[kMaxWordBytes + 1] = {};
  uint8_t size = 0;

  StringView view() const { return StringView(text, size); }
  char operator[](uint32_t index) const { return view()[index]; }
  [[nodiscard]] bool push_back(char c) {
    if (size >= kMaxWordBytes) [[unlikely]] return false;
    text[size++] = c;
    return true;
  }
  [[nodiscard]] bool append(StringView more) {
    if (more.size() > kMaxWordBytes - size) [[unlikely]] return false;
    for (char c : more) text[size++] = c;
    return true;
  }
  [[nodiscard]] bool assign(StringView word) {
    size = 0;
    return append(word);
  }
  void clear() { size = 0; }
};

// How a word is capitalized (of its ASCII letters).
enum class Casing : uint8_t {
  Lower,        // word, or no letters at all
  Capitalized,  // Word
  Upper,        // WORD (two letters or more; a single capital is Capitalized)
  Mixed,        // iPhone, McDonald
};
Casing casing_of(StringView word);
void make_lower(Word* word);
void make_upper(Word* word);
// The first letter a capital, the rest as they are.
void capitalize(Word* word);

// Writes a word as the dictionaries hold it: the typographic apostrophe becomes ', and the accented Latin letters of U+00C0..U+017F
// lose their accents ("café" is looked up as "cafe").
enum class Fold : uint8_t {
  Ok,
  NotLatin,  // it has letters of another script (or bytes that are not UTF-8): not a word of a Latin-script language
  TooLong,   // more than kMaxWordBytes
};
[[nodiscard]] Fold fold_word(StringView word, Word* out);

// --- tokens

enum class TokenKind : uint8_t {
  Word,         // letters, with apostrophes and digits inside ("don't", "x86", "3rd"): see kTokenHasDigit
  Number,       // digits, with . and , between them ("3,000", "3.14")
  Space,        // blanks inside a line
  LineBreak,    // one or more line ends: see kTokenParagraphBreak
  Punctuation,  // one mark: . , ; : ! ? - ( ) [ ] { } " ' and the typographic quotes, dashes and ellipsis
  Symbol,       // anything else, one character
};

inline constexpr uint8_t kTokenHasDigit = 1 << 0;        // Word: it has a digit
inline constexpr uint8_t kTokenParagraphBreak = 1 << 1;  // LineBreak: two line ends or more
inline constexpr uint8_t kTokenNonAscii = 1 << 2;        // Word: it has bytes past ASCII
// (the next three are not set by tokenize(): a grammar checker marks the sentences it finds, since what ends one depends on the language)
inline constexpr uint8_t kTokenSentenceStart = 1 << 3;   // Word, Number: the first of its sentence
inline constexpr uint8_t kTokenAfterStop = 1 << 4;       // with kTokenSentenceStart: a sentence of the same paragraph ended just before it
inline constexpr uint8_t kTokenListItem = 1 << 5;        // with kTokenSentenceStart: it follows a bullet or a list number, or carries on an unfinished paragraph

struct Token {
  uint32_t start = 0;
  uint32_t length = 0;
  TokenKind kind = TokenKind::Symbol;
  uint8_t flags = 0;
  uint16_t code = 0;   // Punctuation, Symbol: the code point if it fits 16 bits (0 otherwise)

  constexpr TextRange range() const { return TextRange{start, length}; }
  constexpr uint32_t end() const { return start + length; }
};
static_assert(sizeof(Token) == 12);

// Cuts `text` into tokens that cover it without gaps, in order. TooLong for a text past kMaxTextBytes.
[[nodiscard]] Status tokenize(StringView text, List<Token>* tokens);

inline StringView token_text(StringView text, const Token& token) {
  StringView out;
  return text.try_substr(token.start, token.length, &out) ? out : StringView();
}

}  // namespace proofing
