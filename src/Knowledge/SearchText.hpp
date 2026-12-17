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

// Words as a full-text index of a ZIM archive has them: the rules here are the ones of the programs that write the indexes (libzim and Xapian), because a search
// finds only what was cut and shortened in exactly the same way.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace knowledge {

constexpr uint64_t kMaxWordBytes = 64;      // longer ones are not in an index

// Small letters, without accents ("Époque" is "epoque"). Replaces *out. False if memory ran out.
[[nodiscard]] bool fold_text(StringView text, String* out);
// The words of a folded text, in order: letters and digits, also "o'clock", "at&t", "3.14" and "c++". Chinese, Japanese and Korean, which do not put blanks
// between words, give the pairs of neighbouring characters. Appends to *out. False if memory ran out.
[[nodiscard]] bool split_words(StringView folded, allocators::IAllocator& allocator, List<String>* out);

// The stem of an English word ("medicines" and "medicine" are "medicin"): the Porter2 algorithm of the Snowball project
// (https://snowballstem.org/algorithms/english/stemmer.html). `word` is in small letters. Replaces *out. False if memory ran out.
[[nodiscard]] bool stem_english(StringView word, String* out);

// The languages whose words can be brought to their stems (Stemmers.cpp).
enum class Stemming : uint8_t { None, English, French, German, Spanish, Portuguese, Italian, Dutch, Swedish, Norwegian, Danish, Russian };
// The one for the language of an archive ("fr", "fra", "en_US"; of "eng,fra" the first).
Stemming stemming_of(StringView language);
// The stem of a folded word; None: the word itself. Replaces *out. False if memory ran out.
[[nodiscard]] bool stem_word(Stemming language, StringView word, String* out);

}  // namespace knowledge
