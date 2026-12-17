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

#include "Maps/MapCatalog.hpp"
#include "Ai/Value.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace {

constexpr StringView kFiles = "https://github.com/Crosstalk-Solutions/project-nomad-maps/raw/refs/heads/master/pmtiles/";
constexpr StringView kVersion = "2025-12";
constexpr uint64_t kMaxOffers = 2000;

struct BuiltIn {
  StringView id, title;
  uint16_t megabytes;
};
struct BuiltInGroup {
  StringView name;
  ArrayView<const BuiltIn> maps;
};

constexpr BuiltIn kPacificRegion[] = {{"alaska", "Alaska", 684}, {"california", "California", 1100}, {"hawaii", "Hawaii", 28}, {"oregon", "Oregon", 379},
    {"washington", "Washington", 466}};
constexpr BuiltIn kMountainRegion[] = {{"arizona", "Arizona", 400}, {"colorado", "Colorado", 450}, {"idaho", "Idaho", 220}, {"montana", "Montana", 270},
    {"nevada", "Nevada", 200}, {"new_mexico", "New Mexico", 230}, {"utah", "Utah", 240}, {"wyoming", "Wyoming", 210}};
constexpr BuiltIn kWestSouthCentral[] = {{"arkansas", "Arkansas", 400}, {"oklahoma", "Oklahoma", 400}, {"louisiana", "Louisiana", 400},
    {"texas", "Texas", 400}};
constexpr BuiltIn kEastSouthCentral[] = {{"alabama", "Alabama", 400}, {"kentucky", "Kentucky", 400}, {"mississippi", "Mississippi", 400},
    {"tennessee", "Tennessee", 400}};
constexpr BuiltIn kSouthAtlantic[] = {{"delaware", "Delaware", 400}, {"florida", "Florida", 400}, {"georgia", "Georgia", 400},
    {"maryland", "Maryland", 400}, {"north_carolina", "North Carolina", 400}, {"south_carolina", "South Carolina", 400}, {"virginia", "Virginia", 400},
    {"west_virginia", "West Virginia", 400}};
constexpr BuiltIn kWestNorthCentral[] = {{"iowa", "Iowa", 400}, {"kansas", "Kansas", 400}, {"minnesota", "Minnesota", 400}, {"missouri", "Missouri", 400},
    {"nebraska", "Nebraska", 400}, {"north_dakota", "North Dakota", 400}, {"south_dakota", "South Dakota", 400}};
constexpr BuiltIn kEastNorthCentral[] = {{"illinois", "Illinois", 400}, {"indiana", "Indiana", 400}, {"michigan", "Michigan", 400}, {"ohio", "Ohio", 400},
    {"wisconsin", "Wisconsin", 400}};
constexpr BuiltIn kMidAtlantic[] = {{"new_jersey", "New Jersey", 400}, {"new_york", "New York", 400}, {"pennsylvania", "Pennsylvania", 400}};
constexpr BuiltIn kNewEngland[] = {{"connecticut", "Connecticut", 400}, {"maine", "Maine", 400}, {"massachusetts", "Massachusetts", 400},
    {"new_hampshire", "New Hampshire", 400}, {"rhode_island", "Rhode Island", 400}, {"vermont", "Vermont", 400}};
constexpr BuiltInGroup kGroups[] = {{"Pacific Region", kPacificRegion}, {"Mountain Region", kMountainRegion}, {"West South Central", kWestSouthCentral}, {"East South Central", kEastSouthCentral}, {"South Atlantic", kSouthAtlantic}, {"West North Central", kWestNorthCentral}, {"East North Central", kEastNorthCentral}, {"Mid-Atlantic", kMidAtlantic}, {"New England", kNewEngland}};

// A date or a number, as in "2025-12".
bool plain_version(StringView v) { return v.size() <= 40 && plain_name(v); }

// (the list says "New_York")
bool assign_title(StringView title, String* out) {
  out->clear();
  for (const char c : title.chars())
    if (!out->push_back(c == '_' ? ' ' : c)) [[unlikely]] return false;
  return true;
}

}  // namespace

bool plain_letter(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.'; }

bool plain_name(StringView name) {
  if (name.empty() || name.size() > 100 || name.starts_with('.')) return false;
  for (const char c : name.chars())
    if (!plain_letter(c)) return false;
  return true;
}

bool built_in_catalog(allocators::IAllocator& a, MapOffers* out) {
  out->clear();
  for (const BuiltInGroup& g : kGroups)
    for (const BuiltIn& m : g.maps) {
      UniquePointer<MapOffer> o = UniquePointer<MapOffer>::make(a, a);
      if (!o || !o->id.assign(m.id) || !o->title.assign(m.title) || !o->group.assign(g.name) || !o->version.assign(kVersion)) [[unlikely]] return false;
      if (!o->url.assign(kFiles) || !o->url.append(m.id) || !o->url.push_back('_') || !o->url.append(kVersion) || !o->url.append(".pmtiles")) [[unlikely]] return false;
      o->megabytes = m.megabytes;
      if (!out->push_back(util::move(o))) [[unlikely]] return false;
    }
  return true;
}

bool parse_catalog(allocators::IAllocator& a, StringView json, MapOffers* out) {
  const ai::Value list = ai::parse_json(a, json);
  const ai::Value& groups = list.get("collections");
  MapOffers found(a);
  for (uint64_t g = 0; g < groups.size() && groups.is_array(); ++g) {
    const ai::Value& group = groups.at(g);
    const ai::Value& maps = group.get("resources");
    for (uint64_t i = 0; i < maps.size() && maps.is_array() && found.count() < kMaxOffers; ++i) {
      const ai::Value& m = maps.at(i);
      const StringView id = m.get("id").as_text(), title = m.get("title").as_text(), version = m.get("version").as_text(), url = m.get("url").as_text();
      const int64_t megabytes = m.get("size_mb").as_int(static_cast<int64_t>(m.get("size_mb").as_number() < 1e7 ? m.get("size_mb").as_number() : 0));
      if (!plain_name(id) || title.empty() || title.size() > 200 || !plain_version(version) || !url.starts_with("https://") || url.size() > 2000) continue;
      UniquePointer<MapOffer> o = UniquePointer<MapOffer>::make(a, a);
      if (!o || !o->id.assign(id) || !assign_title(title, &o->title) || !o->group.assign(group.get("name").as_text()) || !o->version.assign(version) || !o->url.assign(url)) [[unlikely]] return false;
      o->megabytes = megabytes > 0 ? static_cast<uint64_t>(megabytes) : 0;
      if (!found.push_back(util::move(o))) [[unlikely]] return false;
    }
  }
  if (found.count() == 0) return false;
  out->clear();
  for (UniquePointer<MapOffer>& o : found.view())
    if (!out->push_back(util::move(o))) [[unlikely]] return false;
  return true;
}

bool newest_build(allocators::IAllocator& a, StringView json, String* url, String* version) {
  const ai::Value list = ai::parse_json(a, json);
  StringView newest;
  for (uint64_t i = 0; i < list.size() && list.is_array(); ++i) {
    const StringView key = list.at(i).get("key").as_text();
    if (plain_name(key) && key.ends_with(".pmtiles") && newest < key) newest = key;
  }
  return !newest.empty() && url->assign(kBuildFolderUrl) && url->append(newest) && version->assign(newest.without_suffix(StringView(".pmtiles").size()));
}

bool checksum_url(StringView url, String* out) {
  out->clear();
  constexpr StringView kSite = "https://github.com/", kRaw = "/raw/refs/heads/";
  if (!url.starts_with(kSite)) return false;
  const StringView rest = url.without_prefix(kSite.size());
  const uint64_t at = rest.find(kRaw);
  return at != StringView::npos && out->assign("https://raw.githubusercontent.com/") && out->append(rest.first(at)) && out->push_back('/') && out->append(rest.without_prefix(at + kRaw.size()));
}

}  // namespace maps
