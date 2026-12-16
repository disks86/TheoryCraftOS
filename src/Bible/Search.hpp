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

// Searching a Bible: for all the words, any of them, or a phrase, as whole words or as parts of words; a Strong's number among the words
// ("love G25") finds the verses that carry it. Case does not matter, nor do accents, breathings and points: "logos" typed in Greek
// without accents finds it with them, and Hebrew without points finds pointed text.
#pragma once
#include "Bible/Module.hpp"

namespace bible {

enum class SearchMode : uint8_t { AllWords, AnyWord, Phrase };

// Makes text comparable: lower case, without accents and points, with one blank before, between and after its words.
[[nodiscard]] bool fold_text(StringView text, String* out);

class SearchQuery {
 public:
  explicit SearchQuery(allocators::IAllocator& allocator) : allocator_(allocator), words_(allocator), strongs_(allocator), phrase_(allocator) {}

  // False if memory ran out. A query without a word (empty()) finds nothing.
  [[nodiscard]] bool set(StringView text, SearchMode mode, bool whole_words);
  bool empty() const { return words_.count() == 0 && strongs_.count() == 0; }
  // `text` as fold_text() makes it; `strongs` the verse's numbers, with a blank before and after each.
  bool matches(StringView text, StringView strongs) const;
  bool wants_strongs() const { return strongs_.count() != 0; }

 private:
  allocators::IAllocator& allocator_;
  SearchMode mode_ = SearchMode::AllWords;
  bool whole_words_ = true;
  List<String> words_;       // folded; with blanks about them when whole words are wanted
  List<String> strongs_;     // " G25 "
  String phrase_;
};

struct SearchHit {
  explicit SearchHit(allocators::IAllocator& allocator) : text(allocator) {}
  Reference reference;
  String text;               // the verse's words
};

enum class SearchStatus : uint8_t { Ok, Stopped, TooMany, Failed };

// Told how far a search is; returns false to stop it.
class ISearchObserver {
 public:
  virtual bool on_book(uint32_t book, uint64_t found) = 0;

 protected:
  constexpr ISearchObserver() = default;
  ~ISearchObserver() = default;
};

// Looks through the books [first_book, last_book] of a Bible. TooMany: it stopped at `limit` hits.
[[nodiscard]] SearchStatus search_bible(allocators::IAllocator& allocator, Module& module, const SearchQuery& query, uint32_t first_book, uint32_t last_book, uint64_t limit,
                                        ISearchObserver* observer, List<SearchHit>* out);

}  // namespace bible
