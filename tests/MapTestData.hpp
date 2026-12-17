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

// Small maps for the tests of src/Maps: PMTiles files made in memory with vector tiles that have the layers and properties of the Protomaps ones, and a server
// that has such files.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Maps/MapArchive.hpp"
#include "Maps/MapCatalog.hpp"
#include "Maps/MapNetwork.hpp"
#include "Maps/TileMath.hpp"
#include "Media/Zlib.hpp"

namespace map_test {

inline void varint(std::string* out, uint64_t v) {
  for (; v >= 0x80; v >>= 7) out->push_back(static_cast<char>(v | 0x80));
  out->push_back(static_cast<char>(v));
}
inline void field(std::string* out, uint32_t number, const std::string& bytes) { varint(out, number << 3 | 2), varint(out, bytes.size()), *out += bytes; }
inline void field(std::string* out, uint32_t number, uint64_t v) { varint(out, number << 3), varint(out, v); }

struct Point {
  int32_t x, y;
};
// One layer of a vector tile.
struct Layer {
  std::string name, features;
  std::vector<std::string> keys, values;
  std::string value_bytes;

  uint32_t key(const std::string& k) {
    for (size_t i = 0; i < keys.size(); ++i)
      if (keys[i] == k) return uint32_t(i);
    return keys.push_back(k), uint32_t(keys.size() - 1);
  }
  // type: 1 points, 2 a line, 3 a ring. Properties: text, or a number if it begins with '#'.
  void add(uint32_t type, const std::vector<Point>& points, const std::vector<std::pair<std::string, std::string>>& properties) {
    std::string tags, geometry, f;
    for (const auto& [k, v] : properties) {
      std::string value;
      if (v[0] == '#') field(&value, 5, std::stoull(v.substr(1)));
      else field(&value, 1, v);
      varint(&tags, key(k)), varint(&tags, values.size());
      values.push_back(value), field(&value_bytes, 4, value);
    }
    const auto zigzag = [](int32_t v) { return uint32_t(v) << 1 ^ uint32_t(v >> 31); };
    Point at{0, 0};
    for (size_t i = 0; i < points.size(); ++i) {
      if (i == 0) varint(&geometry, 1 << 3 | 1);
      if (i == 1) varint(&geometry, (points.size() - 1) << 3 | 2);
      varint(&geometry, zigzag(points[i].x - at.x)), varint(&geometry, zigzag(points[i].y - at.y));
      at = points[i];
    }
    if (type == 3) varint(&geometry, 1 << 3 | 7);
    field(&f, 2, tags), field(&f, 3, uint64_t{type}), field(&f, 4, geometry);
    field(&features, 2, f);
  }
  std::string bytes() const {
    std::string out;
    field(&out, 15, uint64_t{2}), field(&out, 1, name), out += features;
    for (const std::string& k : keys) field(&out, 3, k);
    return out += value_bytes, field(&out, 5, uint64_t{4096}), out;
  }
};

struct Place {
  std::string name, kind, layer;      // "Honolulu", "locality", "places"
  double longitude, latitude;
  uint32_t min_zoom;
};

inline std::string gzip(allocators::IAllocator& a, const std::string& plain) {
  ByteBuffer packed(a);
  const ConstByteView in(reinterpret_cast<const uint8_t*>(plain.data()), plain.size());
  if (!media::deflate(in, &packed, 6, a, true)) return {};
  std::string out("\x1f\x8b\x08\0\0\0\0\0\0\x03", 10);
  out.append(reinterpret_cast<const char*>(packed.view().data()), packed.size());
  uint32_t crc = ~0u;
  for (const char c : plain) {
    crc ^= uint8_t(c);
    for (int i = 0; i < 8; ++i) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
  }
  for (const uint32_t v : {~crc, uint32_t(plain.size())})
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(v >> (8 * i)));
  return out;
}

// Land everywhere with a lake in the lower right of every tile, a street across it, and the places.
inline std::string tile(const maps::TileId& id, const std::vector<Place>& places) {
  Layer earth{"earth", {}, {}, {}, {}}, water{"water", {}, {}, {}, {}}, roads{"roads", {}, {}, {}, {}}, names{"places", {}, {}, {}, {}}, pois{"pois", {}, {}, {}, {}};
  earth.add(3, {{0, 0}, {4096, 0}, {4096, 4096}, {0, 4096}}, {{"kind", "earth"}});
  // (a tile in five is like its neighbours)
  const int32_t size = 1000 + ((id.x + id.y) % 5 ? int32_t((id.x * 7 + id.y * 131) % 1000) : 0);
  water.add(3, {{2600, 2600}, {2600 + size, 2600}, {2600 + size, 2600 + size}, {2600, 2600 + size}}, {{"kind", "lake"}});
  roads.add(2, {{0, 1000}, {4096, 1000}}, {{"kind", id.zoom < 12 ? "highway" : "minor_road"}, {"name", "Long Street"}, {"min_zoom", "#1"}});
  for (const Place& p : places) {
    if (id.zoom < p.min_zoom) continue;
    const maps::WorldPoint w = maps::to_world({p.longitude, p.latitude});
    const double side = double(uint64_t{1} << id.zoom), x = w.x * side - id.x, y = w.y * side - id.y;
    if (x < 0 || y < 0 || x >= 1 || y >= 1) continue;
    (p.layer == "pois" ? pois : names).add(1, {{int32_t(x * 4096), int32_t(y * 4096)}}, {{"kind", p.kind}, {"kind_detail", p.kind == "locality" ? "city" : p.kind}, {"name", p.name}, {"min_zoom", "#" + std::to_string(p.min_zoom)}, {"population_rank", "#12"}});
  }
  std::string out;
  for (const Layer* l : {&earth, &water, &roads, &names, &pois})
    if (!l->features.empty()) field(&out, 3, l->bytes());
  return out;
}

struct ArchiveOptions {
  maps::GeoBounds area{-180, -85, 180, 85};
  uint32_t max_zoom = 4;
  std::vector<Place> places;
  bool packed = false;            // gzip
  uint32_t leaf_entries = 0;      // a leaf directory for so many entries each; 0: all in the root
};

inline std::string text(ConstByteView v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size()); }

inline std::string archive(allocators::IAllocator& a, const ArchiveOptions& o) {
  using namespace maps;
  List<NumberRange> ranges(a);
  if (!tiles_in(o.area, o.max_zoom, &ranges)) return {};
  const auto pack = [&](const std::string& s) { return o.packed ? gzip(a, s) : s; };
  std::string tiles;
  List<DirectoryEntry> entries(a), root(a);
  std::string last;
  for (const NumberRange& r : ranges.view())
    for (uint64_t n = r.first; n < r.end; ++n) {
      TileId id;
      if (!tile_at(n, &id)) return {};
      const std::string bytes = pack(tile(id, o.places));
      // (equal neighbours are one run)
      if (entries.count() && bytes == last && entries[entries.count() - 1].tile + entries[entries.count() - 1].run == n) {
        ++entries[entries.count() - 1].run;
        continue;
      }
      DirectoryEntry e;
      e.tile = n, e.offset = tiles.size(), e.length = uint32_t(bytes.size()), e.run = 1;
      tiles += bytes, last = bytes;
      if (!entries.push_back(e)) return {};
    }
  const auto directory = [&](ArrayView<const DirectoryEntry> part) {
    ByteBuffer b(a);
    return write_directory(part, &b) ? pack(text(b.view())) : std::string();
  };
  const ArrayView<const DirectoryEntry> all = static_cast<const List<DirectoryEntry>&>(entries).view();
  std::string leaves, root_bytes;
  if (o.leaf_entries) {
    for (uint64_t i = 0; i < all.size(); i += o.leaf_entries) {
      const std::string leaf = directory(all.subview(i, all.size() - i < o.leaf_entries ? all.size() - i : o.leaf_entries));
      DirectoryEntry e;
      e.tile = all[i].tile, e.offset = leaves.size(), e.length = uint32_t(leaf.size()), e.run = 0;
      leaves += leaf;
      if (!root.push_back(e)) return {};
    }
    root_bytes = directory(static_cast<const List<DirectoryEntry>&>(root).view());
  } else {
    root_bytes = directory(all);
  }
  const std::string metadata = pack("{\"vector_layers\":[{\"id\":\"earth\"},{\"id\":\"places\"},{\"id\":\"roads\"},{\"id\":\"water\"}]}");
  ArchiveHeader h;
  h.root = {127, root_bytes.size()};
  h.metadata = {h.root.offset + h.root.length, metadata.size()};
  h.leaves = {h.metadata.offset + h.metadata.length, leaves.size()};
  h.tiles = {h.leaves.offset + h.leaves.length, tiles.size()};
  h.addressed_tiles = 0, h.tile_entries = entries.count(), h.tile_contents = entries.count(), h.clustered = true;
  h.directories = h.contents = o.packed ? Compression::Gzip : Compression::None;
  h.type = TileType::Vector, h.min_zoom = 0, h.max_zoom = uint8_t(o.max_zoom), h.bounds = o.area;
  ByteBuffer head(a);
  if (!write_archive_header(h, &head)) return {};
  return text(head.view()) + root_bytes + metadata + leaves + tiles;
}

// A server: files by their address, and the ways one can fail.
struct Server final : maps::IMapNetwork {
  std::map<std::string, std::string> files;
  bool gone = false;                     // no connection at all
  bool ignores_ranges = false;
  std::string troubled;                  // an address that ends like this is answered with 503
  uint64_t breaks_after = 0;             // the connection is cut after so many bytes of an answer, `breaks` times
  uint32_t breaks = 0;
  uint32_t asked = 0;
  uint64_t sent = 0;
  std::function<void(uint64_t)> during;      // called with `sent` before each piece
  std::string error;

  bool fetch(StringView url, uint64_t max_bytes, String* body, uint32_t* status) override {
    ++asked, *status = 0, body->clear();
    if (gone) return error = "no route to the server", false;
    if (!troubled.empty() && url.ends_with(StringView(troubled.data(), troubled.size()))) return *status = 503, error.clear(), false;
    const auto f = files.find(std::string(url.data(), url.size()));
    *status = f == files.end() ? 404 : 200;
    return f == files.end() || (f->second.size() <= max_bytes && body->assign(StringView(f->second.data(), f->second.size())));
  }
  bool download(StringView url, uint64_t offset, uint64_t bytes, uint64_t* start, Sink sink, void* context, const bool* cancel) override {
    ++asked;
    if (gone) return error = "no route to the server", false;
    const auto f = files.find(std::string(url.data(), url.size()));
    if (f == files.end()) return error = "the server answered 404", false;
    const std::string& all = f->second;
    if (ignores_ranges) offset = bytes = 0;
    if (offset > all.size()) return error = "the server answered 416", false;
    *start = offset;
    const uint64_t end = bytes && bytes < all.size() - offset ? offset + bytes : all.size();
    for (uint64_t at = offset; at < end;) {
      if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) return error = "cancelled", false;
      if (breaks && at - offset >= breaks_after) return --breaks, error = "the connection was closed", false;
      if (during) during(sent);
      uint64_t n = end - at < 1000 ? end - at : 1000;
      if (breaks && n > breaks_after - (at - offset)) n = breaks_after - (at - offset);
      if (!sink(context, ConstByteView(reinterpret_cast<const uint8_t*>(all.data()) + at, n))) return error = "stopped", false;
      at += n, sent += n;
    }
    return true;
  }
  StringView last_error() const override { return StringView(error.data(), error.size()); }

  // A map of the catalog as the project's repository keeps it: the file, and beside it the lines with its checksum.
  void publish(allocators::IAllocator& a, const std::string& url, const std::string& bytes) {
    files[url] = bytes;
    crypto::Hasher hasher(crypto::HashKind::Sha256);
    hasher.update(ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
    uint8_t digest[32] = {};
    hasher.finish(digest);
    std::string lines = "version https://git-lfs.github.com/spec/v1\noid sha256:";
    for (const uint8_t b : digest) lines += "0123456789abcdef"[b >> 4], lines += "0123456789abcdef"[b & 15];
    String pointer(a);
    if (maps::checksum_url(StringView(url.data(), url.size()), &pointer)) files[std::string(pointer.c_str())] = lines + "\nsize " + std::to_string(bytes.size()) + "\n";
  }
  // The newest map of the world.
  void publish_world(const std::string& bytes, const std::string& key = "20261215.pmtiles") {
    files[maps::kBuildsUrl] = "[{\"key\":\"20261214.pmtiles\",\"size\":5},{\"key\":\"" + key + "\",\"size\":" + std::to_string(bytes.size()) + "}]";
    files[std::string(maps::kBuildFolderUrl) + key] = bytes;
  }
};

}  // namespace map_test
