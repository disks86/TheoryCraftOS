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

// What can be downloaded: the collections Project N.O.M.A.D. puts together (https://github.com/Crosstalk-Solutions/project-nomad) - medicine, survival, repair,
// farming, schoolbooks, Wikipedia - and everything else in the library of the Kiwix project, which makes and serves the archives. The collections are built in,
// so that they are there without a network, and can be replaced by the ones on the project's site.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace knowledge {

inline constexpr const char* kCollectionsUrl = "https://raw.githubusercontent.com/Crosstalk-Solutions/project-nomad/main/collections/kiwix-categories.json";
inline constexpr const char* kWikipediaUrl = "https://raw.githubusercontent.com/Crosstalk-Solutions/project-nomad/main/collections/wikipedia.json";
// The Kiwix project's own list, as an OPDS feed (Atom): "name=" finds the archives of one kind, "q=" looks for words.
inline constexpr const char* kLibraryUrl = "https://opds.library.kiwix.org/catalog/v2/entries";

// How much of a collection one wants: each step has everything of the ones before it. None: not a part of a set.
enum class Tier : uint8_t { None, Essential, Standard, Comprehensive };
StringView tier_name(Tier tier);

inline constexpr StringView kWikipediaGroup = "Wikipedia", kFoundGroup = "Found in the Kiwix library";

struct BookOffer {
  explicit BookOffer(allocators::IAllocator& a) : id(a), title(a), description(a), group(a), version(a), language(a), url(a) {}
  String id;                    // "nhs.uk_en_medicines"
  String title, description;
  String group;                 // "Medicine"
  Tier tier = Tier::None;
  String version;               // "2025-12"
  String language;              // "eng"; may be empty
  String url;                   // of the .zim file
  uint64_t bytes = 0;           // about
};
using BookOffers = List<UniquePointer<BookOffer>>;

[[nodiscard]] bool copy_offer(const BookOffer& from, BookOffer* to);

// Replaces *out with the built-in collections. False if memory ran out.
[[nodiscard]] bool built_in_catalog(allocators::IAllocator& allocator, BookOffers* out);
// Append what the published collections and the published choice of Wikipedias say. False (and *out unchanged) if the text is not one or memory ran out. Entries
// that make no sense, and what is not an archive, are left out.
[[nodiscard]] bool parse_collections(allocators::IAllocator& allocator, StringView json, BookOffers* out);
[[nodiscard]] bool parse_wikipedias(allocators::IAllocator& allocator, StringView json, BookOffers* out);
// Replaces *out with the entries of an answer of the Kiwix library. False if it is not one or memory ran out.
[[nodiscard]] bool parse_library(allocators::IAllocator& allocator, StringView xml, BookOffers* out);
// The question for archives with words in their titles and descriptions, and the one for all versions of an archive.
[[nodiscard]] bool library_search_url(StringView words, String* out);
[[nodiscard]] bool library_versions_url(StringView id, String* out);

// "nhs.uk_en_medicines_2025-12" is "nhs.uk_en_medicines" of "2025-12". False if the name does not end in a version.
bool split_name(StringView file, StringView* id, StringView* version);

// The size and the SHA-256 ("sha256:...") of a file, from the description (RFC 5854, "<url>.meta4") its server has of it. False if they are not in there.
[[nodiscard]] bool parse_metalink(StringView xml, uint64_t* bytes, String* digest);

}  // namespace knowledge
