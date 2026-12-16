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

// Looks for words in the open libraries: in the titles of their pages, and in the whole texts through the search index an archive brings along. Nothing is
// indexed on this machine.
//
// Pages whose title is what was asked for come first, then titles that begin with it, then titles with all the words (the last word may be unfinished); behind
// them the pages with all the words in their text, the best first (BM25, with the numbers of all libraries taken together). When no page has all the words, the
// ones with some of them are shown.
//
// Words in quotation marks have to be on the page as they are written, one behind the other. The indexes do not say where in a text a word is, so the pages that have
// all the words are read, the best first and not more than kMaxPhrasePages of a library.
#pragma once
#include <stdint.h>
#include "Knowledge/Book.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace knowledge {

enum class HitKind : uint8_t { ExactTitle, TitleStart, TitleWords, Text };

struct Hit {
  explicit Hit(allocators::IAllocator& a) : title(a), path(a) {}
  uint32_t book = 0;         // its place in the list of libraries that was searched
  uint32_t page = 0;         // the number of the entry, redirections followed
  HitKind kind = HitKind::Text;
  double score = 0;
  String title, path;
};

// Asked now and then during a search: true ends it.
struct Stop {
  bool (*function)(void* context) = nullptr;
  void* context = nullptr;
  bool operator()() const { return function && function(context); }
};

struct SearchOutcome {
  bool ended = true;             // false: stopped, or memory ran out; what was found so far is in the list
  bool some_words = false;       // no page has all the words: the ones from the texts have some of them
  bool more_unread = false;      // there are more pages that may have the words in quotation marks
  uint64_t text_matches = 0;     // how many pages have the words in their text (more than are listed, perhaps)
};

constexpr uint32_t kMaxPhrasePages = 400;
constexpr uint32_t kMaxTitleHits = 60, kMaxQueryWords = 16;

// Replaces *hits with at most `limit` pages. `titles_only` is for completing what is being typed.
SearchOutcome search(ArrayView<const SharedPointer<Book>> books, allocators::IAllocator& allocator, StringView query, uint32_t limit, bool titles_only, Stop stop, List<Hit>* hits);

// The parts of a query in quotation marks, each as its words with a blank before and behind every one (" running water "; the last has none behind it when the quotation
// is still open), and the query without the marks. False if memory ran out.
[[nodiscard]] bool take_phrases(StringView query, allocators::IAllocator& allocator, List<String>* phrases, String* plain);

// A few lines of a page around the first place that has words of the query, as plain text on one line; its beginning if no place has. Empty for what is no page.
[[nodiscard]] bool make_excerpt(Book& book, uint32_t page, StringView query, uint32_t max_characters, String* out);
// The text of an HTML page: no tags, scripts or styles, entities replaced, blanks in a row taken together. Ends after `limit` bytes. False if memory ran out.
[[nodiscard]] bool page_text(StringView html, uint64_t limit, String* out);

}  // namespace knowledge
