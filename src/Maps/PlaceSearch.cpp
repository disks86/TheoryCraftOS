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

#include "Maps/PlaceSearch.hpp"
#include "Font/Shaper.hpp"
#include "Maps/MapStyle.hpp"
#include "Maps/VectorTile.hpp"
#include "Math/FloatMath.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace {

constexpr uint32_t kIndexZoom = 12;         // (villages come with zoom 12)
constexpr uint32_t kNearZoom = 15;
constexpr int32_t kNearTiles = 16;          // each way
constexpr double kPi = 3.14159265358979323846;

bool stopped(const bool* stop) { return stop && __atomic_load_n(stop, __ATOMIC_RELAXED); }

// U+00C0 to U+017F without their accents; '*': two letters or none of these.
constexpr char kLatin[] =
    "aaaaaa*ceeeeiiii" "dnooooo ouuuuy**" "aaaaaa*ceeeeiiii" "dnooooo ouuuuy*y" "aaaaaaccccccccdd" "ddeeeeeeeeeegggg"
    "gggghhhhiiiiiiii" "ii**jjkkklllllll" "lllnnnnnnnnnoooo" "oo**rrrrrrssssss" "ssttttttuuuuuuuu" "uuuuwwyyyzzzzzzs";
static_assert(sizeof(kLatin) == 0x180 - 0xC0 + 1);

// How well a name fits: the same, its beginning, the beginning of one of its words. -1: not at all.
int32_t fit_of(StringView folded, StringView wanted) {
  if (folded == wanted) return 0;
  if (folded.starts_with(wanted)) return 1;
  for (uint64_t at = folded.find(' '); at != StringView::npos; at = folded.find(' ', at + 1))
    if (folded.substr(at + 1).starts_with(wanted)) return 2;
  return -1;
}

// Along the surface of the earth.
double metres_between(const WorldPoint& a, const WorldPoint& b) {
  constexpr double kRadian = 3.14159265358979323846 / 180, kEarthRadius = 6371008.8;
  const GeoPoint p = to_geo(a), q = to_geo(b);
  const double up = fmath::sin((p.latitude - q.latitude) * kRadian / 2), along = fmath::sin((p.longitude - q.longitude) * kRadian / 2);
  const double half = up * up + fmath::cos(p.latitude * kRadian) * fmath::cos(q.latitude * kRadian) * along * along;      // (the square of half the chord)
  return half >= 1 ? kEarthRadius * 180 * kRadian : 2 * kEarthRadius * fmath::atan(fmath::sqrt(half / (1 - half)));
}

// "fast_food" → "Fast food".
bool write_kind(StringView kind, String* out) {
  out->clear();
  for (const char c : kind.chars()) {
    const bool first = out->empty();
    if (!out->push_back(c == '_' ? ' ' : first && c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c)) [[unlikely]] return false;
  }
  return true;
}

bool add_found(allocators::IAllocator& a, StringView name, StringView kind, const WorldPoint& at, uint32_t zoom, int32_t order, const WorldPoint& near, FoundPlaces* out) {
  UniquePointer<FoundPlace> made = UniquePointer<FoundPlace>::make(a, a);
  if (!made || !made->name.assign(name) || !write_kind(kind, &made->kind)) [[unlikely]] return false;
  made->at = at, made->zoom = zoom;
  made->metres = metres_between(at, near);
  // (something a thousand kilometres away has to be as much more important as a town is than a village)
  const double far = made->metres / 100000.0;
  made->order = order + static_cast<int32_t>(far > 60 ? 60 : far);
  return out->push_back(util::move(made));
}

// Tenths of a thousandth of a degree: eleven metres.
bool append_degrees(double v, char positive, char negative, String* out) {
  const uint64_t n = static_cast<uint64_t>((v < 0 ? -v : v) * 10000 + 0.5);
  uint64_t part = n % 10000;
  if (!out->append_uint(n / 10000) || !out->push_back('.')) return false;
  for (uint64_t digit = 1000; digit; digit /= 10) {
    if (!out->push_back(static_cast<char>('0' + part / digit))) return false;
    part %= digit;
  }
  return out->push_back(' ') && out->push_back(v < 0 ? negative : positive);
}

}  // namespace

bool fold_name(StringView name, String* out) {
  out->clear();
  uint64_t at = 0;
  while (at < name.size()) {
    const uint64_t start = at;
    const uint32_t c = font::decode_utf8(name, &at);
    char letter = 0;
    if (c < 0x80) {
      const bool digit = c - '0' < 10, small = c - 'a' < 26, large = c - 'A' < 26;
      if (c == '\'') continue;
      letter = digit || small ? static_cast<char>(c) : large ? static_cast<char>(c + 32) : ' ';
    } else if (c - 0xC0 < 0xC0) {
      letter = kLatin[c - 0xC0];
      if (letter == '*') {
        const StringView two = c == 0xC6 || c == 0xE6 ? "ae" : c == 0xDE || c == 0xFE ? "th" : c == 0xDF ? "ss" : c == 0x132 || c == 0x133 ? "ij" : "oe";
        if (!out->append(two)) [[unlikely]] return false;
        continue;
      }
    } else if (c == 0x2BB || c == 0x2BC || c == 0x2BF || c == 0x2018 || c == 0x2019 || c - 0x300 < 0x70) {
      continue;      // apostrophes (the Hawaiian one too) and accents of their own
    } else if ((c >= 0x2000 && c < 0x2070) || c == 0x3000 || c < 0xC0) {
      letter = ' ';
    }
    if (letter == ' ') {
      if (!out->empty() && !out->view().ends_with(' ') && !out->push_back(' ')) [[unlikely]] return false;
    } else if (letter ? !out->push_back(letter) : !out->append(name.substr(start, at - start))) [[unlikely]] {
      return false;
    }
  }
  if (out->view().ends_with(' ')) out->truncate(out->size() - 1);
  return true;
}

bool parse_position(StringView text, GeoPoint* out) {
  double values[2] = {};
  uint32_t count = 0;
  uint64_t i = 0;
  const auto blanks = [&] {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
  };
  for (; count < 2; ++count) {
    blanks();
    if (count == 1 && i < text.size() && (text[i] == ',' || text[i] == ';')) ++i, blanks();
    const bool negative = i < text.size() && text[i] == '-';
    if (i < text.size() && (text[i] == '-' || text[i] == '+')) ++i;
    double value = 0, unit = 1;
    uint32_t digits = 0;
    bool point = false;
    for (; i < text.size(); ++i) {
      const uint32_t d = static_cast<uint32_t>(static_cast<uint8_t>(text[i])) - '0';
      if (d < 10) {
        value = value * 10 + d;
        unit = point ? unit * 10 : 1;
        if (++digits > 17) return false;
      } else if (text[i] == '.' && !point) {
        point = true;
      } else {
        break;
      }
    }
    if (digits == 0) return false;
    values[count] = (negative ? -value : value) / unit;
    if (text.without_prefix(i).starts_with("\xC2\xB0")) i += 2;
    blanks();
    if (i < text.size()) {
      const char side = static_cast<char>(text[i] | 0x20);
      if (side == (count ? 'e' : 'n') || side == (count ? 'w' : 's')) {
        if (negative) return false;
        if (side == 'w' || side == 's') values[count] = -values[count];
        ++i;
      }
    }
    // (two numbers in one word are not a position)
    if (count == 0 && i < text.size() && text[i] != ' ' && text[i] != ',' && text[i] != ';') return false;
  }
  blanks();
  if (i != text.size() || values[0] < -90 || values[0] > 90 || values[1] < -180 || values[1] > 180) return false;
  *out = {values[1], values[0]};
  return true;
}

bool write_position(const GeoPoint& p, String* out) {
  out->clear();
  return append_degrees(p.latitude, 'N', 'S', out) && out->append(", ") && append_degrees(p.longitude, 'E', 'W', out);
}

bool PlaceIndex::build(MapArchive& archive, const bool* stop) {
  text_.clear(), places_.clear();
  const ArchiveHeader& h = archive.header();
  if (h.type != TileType::Vector) return true;
  allocators::IAllocator& a = allocator_;
  const uint32_t zoom = h.max_zoom < kIndexZoom ? h.max_zoom : kIndexZoom;
  ByteBuffer bytes(a);
  TileGeometry geometry(a);
  String folded(a);
  uint64_t number = first_number(zoom);
  for (; archive.next_tile(number, &number) == ArchiveResult::Ok && number < first_number(zoom + 1); ++number) {
    if (stopped(stop)) return false;
    TileId id;
    VectorTile tile(a);
    if (!tile_at(number, &id) || archive.read_tile(id, &bytes) != ArchiveResult::Ok || !tile.parse(bytes.view())) continue;      // (a damaged tile hides its own places only)
    const TileLayer* layer = tile.layer("places");
    LayerLabels labels;
    if (!layer || !labels.begin(*layer)) continue;
    const int32_t detail_key = layer->key("kind_detail");
    const double side = static_cast<double>(uint64_t{1} << zoom);
    for (const TileFeature& f : layer->features.view()) {
      const StringView name = labels.name(f), kind = labels.kind(f), detail = layer->value(f, detail_key).text;
      geometry.points.clear(), geometry.ends.clear();
      if (f.type != ShapeType::Points || name.empty() || name.size() > 1000 || !geometry.unpack(f) || geometry.points.empty()) continue;
      const TilePoint p = geometry.points[0];
      if (p.x < 0 || p.y < 0 || p.x >= static_cast<int32_t>(layer->extent) || p.y >= static_cast<int32_t>(layer->extent)) continue;
      const StringView what = kind == "locality" && !detail.empty() ? detail : kind;
      if (!fold_name(name, &folded)) [[unlikely]] return false;
      if (folded.empty() || what.size() > 255 || folded.size() > 4000) continue;
      Place place;
      place.x = (id.x + static_cast<double>(p.x) / layer->extent) / side, place.y = (id.y + static_cast<double>(p.y) / layer->extent) / side;
      place.rank = static_cast<uint8_t>(labels.population_rank(f));
      place.zoom = kind == "country" ? 5 : kind == "region" ? 7 : what == "city" ? 11 : what == "town" ? 12 : what == "village" ? 13 : 14;
      if (kind == "country" || kind == "region") place.rank = kind == "country" ? 17 : 14;
      place.name = static_cast<uint32_t>(text_.size()), place.name_bytes = static_cast<uint16_t>(name.size());
      place.folded = place.name + place.name_bytes, place.folded_bytes = static_cast<uint16_t>(folded.size());
      place.kind_bytes = static_cast<uint8_t>(what.size());
      if (text_.size() > (1u << 30) || places_.count() >= kMaxPlaces) return true;
      if (!text_.append(name) || !text_.append(folded) || !text_.append(what) || !places_.push_back(place)) [[unlikely]] return false;
    }
  }
  return true;
}

bool PlaceIndex::find(StringView folded, const WorldPoint& near, FoundPlaces* out) const {
  if (folded.empty()) return true;
  for (const Place& p : places_.view()) {
    const int32_t fit = fit_of(text_.view().substr(p.folded, p.folded_bytes), folded);
    if (fit < 0) continue;
    const StringView kind = text_.view().substr(p.folded + p.folded_bytes, p.kind_bytes);
    if (!add_found(allocator_, text_.view().substr(p.name, p.name_bytes), kind, {p.x, p.y}, p.zoom, fit * 100 + (17 - p.rank) * 8, near, out)) [[unlikely]] return false;
  }
  return true;
}

bool find_nearby(allocators::IAllocator& a, ArrayView<const SharedPointer<MapArchive>> archives, StringView folded, const WorldPoint& near, uint32_t enough, const bool* stop, FoundPlaces* out) {
  if (folded.size() < 2) return true;
  ByteBuffer bytes(a);
  TileGeometry geometry(a);
  String name_folded(a);
  const uint64_t before = out->count();
  for (int32_t ring = 0; ring <= kNearTiles; ++ring)
    for (int32_t dy = -ring; dy <= ring; ++dy)
      for (int32_t dx = -ring; dx <= ring; dx += dy == -ring || dy == ring || ring == 0 ? 1 : 2 * ring) {
        if (stopped(stop)) return false;
        for (const SharedPointer<MapArchive>& archive : archives) {
          const ArchiveHeader& h = archive->header();
          if (h.type != TileType::Vector || h.max_zoom < 14) continue;      // (below, streets have no names)
          const uint32_t zoom = h.max_zoom < kNearZoom ? h.max_zoom : kNearZoom;
          const int64_t count = int64_t{1} << zoom;
          const int64_t x = (static_cast<int64_t>(near.x * static_cast<double>(count)) + dx + count) % count, y = static_cast<int64_t>(near.y * static_cast<double>(count)) + dy;
          if (y < 0 || y >= count || x < 0) continue;
          const TileId id = {zoom, static_cast<uint32_t>(x), static_cast<uint32_t>(y)};
          VectorTile tile(a);
          if (archive->read_tile(id, &bytes) != ArchiveResult::Ok || !tile.parse(bytes.view())) continue;
          for (const UniquePointer<TileLayer>& layer : tile.layers()) {
            const bool roads = layer->name == "roads";
            LayerLabels labels;
            if ((!roads && layer->name != "pois") || !labels.begin(*layer)) continue;
            for (const TileFeature& f : layer->features.view()) {
              const StringView name = labels.name(f);
              if (name.empty()) continue;
              if (!fold_name(name, &name_folded)) [[unlikely]] return false;
              const StringView kind = roads ? StringView("street") : labels.kind(f);
              int32_t fit = fit_of(name_folded, folded);
              if (fit < 0 && !roads) {      // ("pharmacy" finds those called something else)
                if (!fold_name(kind, &name_folded)) [[unlikely]] return false;
                fit = fit_of(name_folded, folded) == 0 ? 1 : -1;
              }
              geometry.points.clear(), geometry.ends.clear();
              if (fit < 0 || !geometry.unpack(f) || geometry.points.empty()) continue;
              const TilePoint p = geometry.points[geometry.points.count() / 2];
              const WorldPoint at = {(static_cast<double>(x) + static_cast<double>(p.x) / layer->extent) / static_cast<double>(count), (static_cast<double>(y) + static_cast<double>(p.y) / layer->extent) / static_cast<double>(count)};
              if (!add_found(a, name, kind, at, 16, fit * 100 + (kind == "bus_stop" ? 160 : roads ? 85 : 90) + ring, near, out)) [[unlikely]] return false;
            }
          }
          break;      // (the other maps have the same there)
        }
        if (out->count() - before > enough * 40) return true;      // (a street comes in many pieces)
      }
  return true;
}

void arrange(FoundPlaces* found, uint32_t most) {
  proofing::sort_in_place(found->view(), [](const UniquePointer<FoundPlace>& a, const UniquePointer<FoundPlace>& b) { return a->order != b->order ? a->order < b->order : a->metres < b->metres; });
  uint64_t kept = 0;
  for (uint64_t i = 0; i < found->count() && kept < most; ++i) {
    FoundPlace& f = *(*found)[i];
    bool twice = false;
    for (uint64_t k = 0; k < kept; ++k) {
      const FoundPlace& o = *(*found)[k];
      // (the maps place a town a little differently; a long street is one street)
      twice = twice || (o.name == f.name && o.kind == f.kind && metres_between(o.at, f.at) < (f.zoom <= 7 ? 2000000.0 : 10000.0));
    }
    if (twice) continue;
    if (kept != i) (*found)[kept] = util::move((*found)[i]);
    ++kept;
  }
  while (found->count() > kept) (void)found->remove_at(found->count() - 1);
}

}  // namespace maps
