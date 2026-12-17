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

// The books of the Bible as e-Sword numbers them (1 Genesis to 66 Revelation, then the Apocrypha), and references to their verses: how
// people write them ("John 3:16-18", "1 Cor 13", "Ps 23.1"), and how e-Sword writes them inside its modules ("Joh_3:16-18"). See docs/Bible.md.
#pragma once
#include <stdint.h>

#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace bible {

struct BookInfo {
  const char* name;
  const char* abbreviation;   // the three letters e-Sword uses in its links
  uint8_t chapters;           // in the usual English division
};

inline constexpr uint8_t kBookCount = 78;
inline constexpr uint8_t kCanonicalBooks = 66;
inline constexpr uint8_t kFirstNewTestamentBook = 40;
// More than any division of the text has, and few enough for a loop over what a damaged file says.
inline constexpr uint16_t kMaxChapter = 200, kMaxVerse = 250;

// nullptr for a number that is no book.
const BookInfo* book_info(uint32_t book);
// The book a name means: the whole name, e-Sword's abbreviation, a customary one, or the beginning of a name (the first book it fits).
// Case, spaces and full stops do not matter; "I", "II", "III", "1st", "First" read as numbers. 0 if it is none.
uint8_t find_book(StringView name);

// A verse, some verses, or a whole chapter (verse 0).
struct Reference {
  uint8_t book = 0;
  uint16_t chapter = 0, verse = 0;
  uint16_t end_chapter = 0, end_verse = 0;   // the last verse; the same as the first for a single one

  static constexpr Reference to(uint8_t book, uint16_t chapter, uint16_t verse = 0) { return Reference{book, chapter, verse, chapter, verse}; }
  constexpr bool valid() const { return book != 0; }
  constexpr bool operator==(const Reference&) const = default;
};

// Reads all of `text` as a reference. A book alone is its first chapter; a number after a book of one chapter is a verse. What follows a
// comma or a semicolon is passed over ("John 3:16,18" is John 3:16). False if it is none.
[[nodiscard]] bool parse_reference(StringView text, Reference* out);
// "John 3:16-18", "John 3", "Genesis 1:31-2:3". False if memory ran out.
[[nodiscard]] bool format_reference(const Reference& reference, String* out);

// Finds the next link as e-Sword writes it ("Gen_1:1", "1Co_13:4-7") in text[from, ...): its first byte and length. False if there is none.
bool find_link(StringView text, uint64_t from, uint64_t* at, uint64_t* length, Reference* reference);

}  // namespace bible
