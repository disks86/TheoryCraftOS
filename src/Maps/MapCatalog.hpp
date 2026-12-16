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

// What can be downloaded: the maps Project N.O.M.A.D. publishes (the states of the USA, each a PMTiles file), and the places they and the maps of the whole
// world come from. The list is built in, so that it is there without a network, and can be replaced by the one on the project's site.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace maps {

// The list as the project publishes it.
inline constexpr const char* kCatalogUrl = "https://raw.githubusercontent.com/Crosstalk-Solutions/project-nomad/main/collections/maps.json";
// The maps of the whole world Protomaps makes every day, newest last, and where they are. Parts of them are fetched for an area of the user's choice.
inline constexpr const char* kBuildsUrl = "https://build-metadata.protomaps.dev/builds.json";
inline constexpr const char* kBuildFolderUrl = "https://build.protomaps.com/";
// Whose work the maps are: to be shown with them.
inline constexpr const char* kAttribution = "© OpenStreetMap contributors, Protomaps";

struct MapOffer {
  explicit MapOffer(allocators::IAllocator& a) : id(a), title(a), group(a), version(a), url(a) {}
  String id;                    // "hawaii": also the name of its file
  String title, group;          // "Hawaii", "Pacific Region"
  String version;               // "2025-12"
  String url;
  uint64_t megabytes = 0;       // about
};
using MapOffers = List<UniquePointer<MapOffer>>;

// Replaces *out with the built-in list. False if memory ran out.
[[nodiscard]] bool built_in_catalog(allocators::IAllocator& allocator, MapOffers* out);
// Replaces *out with what a published list says. False (and *out unchanged) if it is not one or memory ran out. Entries that make no sense are left out.
[[nodiscard]] bool parse_catalog(allocators::IAllocator& allocator, StringView json, MapOffers* out);
// The address of the newest map of the world in the list at kBuildsUrl, and its day ("20261215"). False if it is not such a list.
[[nodiscard]] bool newest_build(allocators::IAllocator& allocator, StringView json, String* url, String* version);
// Where the few lines are that tell the size and the checksum of a large file kept in a GitHub repository. False (and *out empty): not such an address.
[[nodiscard]] bool checksum_url(StringView url, String* out);
// Letters, digits, '-', '_' and '.', not beginning with a dot: good for a file's name.
[[nodiscard]] bool plain_name(StringView name);
[[nodiscard]] bool plain_letter(char c);

}  // namespace maps
