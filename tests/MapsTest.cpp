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

// Host-side tests for the offline maps (src/Maps) with small maps made in memory (tests/MapTestData.hpp), on a RAM file system with a pretended server: the
// numbers of tiles, PMTiles files with and without leaves and compression, vector tiles, names and positions, the catalog, whole downloads and areas cut out of
// the map of the world with every way they can stop and go on, imports, the service's commands, the search and the painting. What comes from outside is also cut
// short and has bits flipped.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <string>
#include <vector>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "MapTestData.hpp"
#include "Maps/MapDownload.hpp"
#include "Maps/MapExtract.hpp"
#include "Maps/MapPainter.hpp"
#include "Maps/MapService.hpp"
#include "Maps/MapSet.hpp"
#include "Maps/MapStore.hpp"
#include "Maps/PlaceSearch.hpp"
#include "Maps/VectorTile.hpp"

using namespace maps;
using filesystem::RamFileSystem;
using filesystem::Status;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_a;

int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define CHECK_RESULT(got, wanted) do { ++g_checks; const MapResult g_ = (got); if (g_ != (wanted)) { ++g_failed; printf("FAILED %s:%d: result %d, not %s\n", __FILE__, __LINE__, int(g_), #wanted); } } while (0)

std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
StringView view(const std::string& s) { return StringView(s.data(), s.size()); }
ConstByteView bytes(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

uint32_t g_random = 12345;
uint32_t random_number() { return g_random = g_random * 1664525 + 1013904223, g_random >> 8; }

const std::vector<map_test::Place> kPlaces = {{"Honolulu", "locality", "places", -157.86, 21.31, 2}, {"Waiʻanae", "locality", "places", -158.18, 21.44, 2}, {"Zürich", "locality", "places", 8.54, 47.37, 2},
                                              {"Harbor Pharmacy", "pharmacy", "pois", -157.85, 21.305, 12}};
constexpr GeoBounds kOahu{-158.3, 21.2, -157.6, 21.75};

std::string world_map(uint32_t zoom = 5, uint32_t leaf = 100) {
  map_test::ArchiveOptions o;
  o.max_zoom = zoom, o.places = kPlaces, o.packed = true, o.leaf_entries = leaf;
  return map_test::archive(g_a, o);
}
std::string region_map(uint32_t zoom = 13) {
  map_test::ArchiveOptions o;
  o.area = kOahu, o.max_zoom = zoom, o.places = kPlaces;
  return map_test::archive(g_a, o);
}

SharedPointer<MapArchive> open(const std::string& file, ArchiveResult* result = nullptr) {
  SharedPointer<MapArchive> archive = SharedPointer<MapArchive>::make(g_a, g_a);
  // (a copy, so that the sanitizer sees a read past the end)
  struct Source final : media::IByteSource {
    std::vector<uint8_t> data;
    explicit Source(const std::string& s) : data(s.begin(), s.end()) {}
    uint64_t size() const override { return data.size(); }
    uint64_t read(uint64_t offset, ByteView out) override {
      if (offset >= data.size()) return 0;
      const uint64_t n = data.size() - offset < out.size() ? data.size() - offset : out.size();
      for (uint64_t i = 0; i < n; ++i) out[i] = data[offset + i];
      return n;
    }
  };
  const ArchiveResult r = archive->open(UniquePointer<Source>::make(g_a, file));
  if (result) *result = r;
  return r == ArchiveResult::Ok ? archive : SharedPointer<MapArchive>();
}

void tile_numbers() {
  CHECK(tile_number({0, 0, 0}) == 0 && tile_number({1, 0, 0}) == 1 && tile_number({1, 0, 1}) == 2 && tile_number({1, 1, 1}) == 3 && tile_number({1, 1, 0}) == 4);
  CHECK(tile_number({12, 3423, 1763}) == 19078479);      // (of the specification)
  for (uint64_t n = 0; n < first_number(8); ++n) {
    TileId t;
    if (!tile_at(n, &t) || !t.valid() || tile_number(t) != n) { CHECK(!"the tiles"); return; }
  }
  TileId t;
  CHECK(tile_at(first_number(kMaxZoom + 1) - 1, &t) && t.zoom == kMaxZoom && !tile_at(first_number(kMaxZoom + 1), &t) && !tile_at(~uint64_t{0}, &t));
  for (uint32_t i = 0; i < 2000; ++i) {
    const uint32_t zoom = random_number() % (kMaxZoom + 1);
    const TileId id{zoom, random_number() & ((1u << zoom) - 1), random_number() & ((1u << zoom) - 1)};
    TileId back;
    if (!tile_at(tile_number(id), &back) || !(back == id)) { CHECK(!"the tiles"); return; }
  }
  // Places, and the tiles of an area: exactly those that touch it.
  const GeoPoint p = to_geo(to_world({-157.86, 21.31}));
  CHECK(p.longitude > -157.8601 && p.longitude < -157.8599 && p.latitude > 21.3099 && p.latitude < 21.3101);
  CHECK(to_world({0, 90}).y >= 0 && to_world({0, -90}).y <= 1 && to_world({0, 0}).y == 0.5);
  for (const GeoBounds& area : {kOahu, GeoBounds{-180, -85, 180, 85}, GeoBounds{170, -20, -170, -10}}) {
    List<NumberRange> ranges(g_a);
    CHECK(tiles_in(area, 7, &ranges));
    uint64_t at = 0;
    const WorldPoint nw = to_world({area.west, area.north}), se = to_world({area.east, area.south});
    for (uint64_t n = 0, r = 0; n < first_number(8); ++n) {
      while (r < ranges.count() && n >= ranges[r].end) ++r;
      const bool in = r < ranges.count() && n >= ranges[r].first;
      TileId id;
      (void)tile_at(n, &id);
      const double side = double(1u << id.zoom), x0 = id.x / side, x1 = (id.x + 1) / side, y0 = id.y / side, y1 = (id.y + 1) / side;
      const bool across = nw.x > se.x, columns = across ? x1 >= nw.x || x0 <= se.x : x1 >= nw.x && x0 <= se.x, touches = columns && y1 >= nw.y && y0 <= se.y;
      const bool inside = (across ? x1 > nw.x || x0 < se.x : x1 > nw.x && x0 < se.x) && y1 > nw.y && y0 < se.y;
      at += in;
      if ((in && !touches) || (!in && inside)) { CHECK(!"the tiles"); return; }
    }
    CHECK(at > 0);
  }
  List<NumberRange> none(g_a);
  CHECK(!tiles_in({10, 10, 10, 10}, 5, &none) && !tiles_in({10, 20, 20, 10}, 5, &none));      // (south above north)
}

void archives() {
  for (const bool packed : {false, true})
    for (const uint32_t leaf : {0u, 50u}) {
      map_test::ArchiveOptions o;
      o.max_zoom = 5, o.places = kPlaces, o.packed = packed, o.leaf_entries = leaf;
      const std::string file = map_test::archive(g_a, o);
      const SharedPointer<MapArchive> a = open(file);
      CHECK(a);
      if (!a) return;
      CHECK(a->header().max_zoom == 5 && a->header().type == TileType::Vector && a->header().bounds.west == -180 && drawable(*a));
      ByteBuffer tile(g_a);
      uint64_t read = 0, next = 0;
      for (uint64_t n = 0; n < first_number(6); ++n) {
        TileId id;
        (void)tile_at(n, &id);
        read += a->read_tile(id, &tile) == ArchiveResult::Ok && map_test::text(tile.view()) == map_test::tile(id, kPlaces) && a->has_tile(id);
        uint64_t to = 0;
        next += a->next_tile(n, &to) == ArchiveResult::Ok && to == n;
      }
      CHECK(read == first_number(6) && next == first_number(6));
      uint64_t to = 0;
      CHECK(a->next_tile(first_number(6), &to) == ArchiveResult::Missing && a->read_tile({6, 0, 0}, &tile) == ArchiveResult::Missing && !a->has_tile({6, 1, 1}));
      CHECK(a->read_metadata(&tile) == ArchiveResult::Ok && map_test::text(tile.view()).find("vector_layers") != std::string::npos);
    }
  // A map with holes.
  const SharedPointer<MapArchive> oahu = open(region_map(9));
  CHECK(oahu && oahu->has_tile({0, 0, 0}) && !oahu->has_tile({5, 0, 0}));
  uint64_t found = 0;
  CHECK(oahu->next_tile(first_number(5), &found) == ArchiveResult::Ok && found > first_number(5) && found < first_number(6));

  // Directories of every kind come back as they were.
  List<DirectoryEntry> entries(g_a), back(g_a);
  uint64_t n = 0, at = 0;
  for (uint32_t i = 0; i < 3000; ++i) {
    DirectoryEntry e;
    n += 1 + random_number() % 5000;
    e.tile = n, e.length = 1 + random_number() % 100000, e.run = 1 + random_number() % 3;
    e.offset = random_number() % 3 ? at : random_number();
    at = e.offset + e.length, n += e.run;
    CHECK(entries.push_back(e));
  }
  ByteBuffer packed(g_a);
  CHECK(write_directory(static_cast<const List<DirectoryEntry>&>(entries).view(), &packed) && parse_directory(packed.view(), &back) && back.count() == entries.count());
  bool same = back.count() == entries.count();
  for (uint64_t i = 0; same && i < back.count(); ++i) same = back[i].tile == entries[i].tile && back[i].offset == entries[i].offset && back[i].length == entries[i].length && back[i].run == entries[i].run;
  CHECK(same);
  const ArrayView<const DirectoryEntry> all = static_cast<const List<DirectoryEntry>&>(back).view();
  CHECK(find_entry(all, 0) == nullptr && find_entry(all, all[7].tile) == &all[7] && find_entry(all, all[7].tile + all[7].run - 1) == &all[7]);
  for (uint64_t cut = 0; cut < packed.size(); cut += 37) (void)parse_directory(packed.view().first(cut), &back);
  std::string huge = "\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01";
  CHECK(!parse_directory(bytes(huge), &back));

  ArchiveResult r = ArchiveResult::Ok;
  CHECK(!open("", &r) && r == ArchiveResult::NotAnArchive && !open(std::string(500, 'x'), &r) && r == ArchiveResult::NotAnArchive);
}

// Everything a map can be asked for, so that a damaged one gets the chance to do harm.
void use(MapArchive& a) {
  ByteBuffer out(g_a);
  (void)a.read_metadata(&out);
  (void)drawable(a);
  uint64_t n = 0;
  for (uint32_t i = 0; i < 12 && a.next_tile(n, &n) == ArchiveResult::Ok; ++i, n += 1 + n / 2) {
    TileId id;
    if (!tile_at(n, &id) || a.read_tile(id, &out) != ArchiveResult::Ok) continue;
    VectorTile t(g_a);
    if (!t.parse(out.view())) continue;
    TileGeometry g(g_a);
    for (const UniquePointer<TileLayer>& l : t.layers())
      for (const TileFeature& f : l->features.view()) {
        (void)g.unpack(f);
        for (uint32_t k = 0; k < l->keys.count(); ++k) (void)l->value(f, int32_t(k));
      }
  }
}

void damaged_archives() {
  map_test::ArchiveOptions o;
  o.max_zoom = 3, o.places = kPlaces;
  for (const uint32_t leaf : {0u, 10u}) {
    o.leaf_entries = leaf;
    const std::string good = map_test::archive(g_a, o);
    for (uint64_t cut = 0; cut < good.size(); cut += cut < 400 ? 1 : 211)
      if (const SharedPointer<MapArchive> a = open(good.substr(0, cut))) use(*a);
    for (uint32_t i = 0; i < 6000; ++i) {
      std::string bad = good;
      // (mostly where the header and the directories are)
      const uint64_t reach = i % 3 ? (bad.size() < 900 ? bad.size() : 900) : bad.size();
      for (uint32_t k = 0; k <= i % 3; ++k) bad[random_number() % reach] ^= char(1u << (random_number() % 8));
      if (const SharedPointer<MapArchive> a = open(bad)) use(*a);
    }
  }
}

void vector_tiles() {
  const std::string good = map_test::tile({13, 503, 3599}, {{"Here", "locality", "places", -157.87, 21.3, 1}});
  VectorTile t(g_a);
  CHECK(t.parse(bytes(good)) && t.layer("earth") && t.layer("roads") && !t.layer("nothing"));
  if (const TileLayer* roads = t.layer("roads")) {
    TileGeometry g(g_a);
    const TileFeature& f = roads->features[0];
    CHECK(f.type == ShapeType::Lines && g.unpack(f) && g.points.count() == 2 && g.ends.count() == 1 && g.points[1].x == 4096 && g.points[1].y == 1000);
    CHECK(roads->value(f, roads->key("name")).text == "Long Street" && roads->value(f, roads->key("min_zoom")).number == 1 && roads->key("other") == -1 && roads->value(f, -1).kind == TileValue::Kind::None);
  }
  // Several points in one feature, and several lines.
  std::string geometry;
  for (const uint32_t v : {2u << 3 | 1, 2u, 2u, 4u, 4u}) map_test::varint(&geometry, v);
  TileFeature f;
  f.type = ShapeType::Points, f.geometry = bytes(geometry);
  TileGeometry g(g_a);
  CHECK(g.unpack(f) && g.points.count() == 2 && g.points[1].x == 3 && g.points[1].y == 3);
  geometry.clear();
  for (const uint32_t v : {0x1FFFFFFFu << 3 | 1u, 1u}) map_test::varint(&geometry, v);      // (half a billion commands)
  f.geometry = bytes(geometry);
  CHECK(!g.unpack(f));

  TileGeometry out(g_a);
  const auto look = [&](const std::string& s) {
    const std::vector<char> exact(s.begin(), s.end());
    VectorTile v(g_a);
    if (!v.parse(ConstByteView(reinterpret_cast<const uint8_t*>(exact.data()), exact.size()))) return;
    for (const UniquePointer<TileLayer>& l : v.layers())
      for (const TileFeature& feature : l->features.view()) {
        (void)out.unpack(feature);
        for (uint32_t k = 0; k < l->keys.count(); ++k) (void)l->value(feature, int32_t(k));
      }
  };
  for (uint64_t cut = 0; cut < good.size(); ++cut) look(good.substr(0, cut));
  for (uint32_t i = 0; i < 20000; ++i) {
    std::string bad = good;
    for (uint32_t k = 0; k <= i % 4; ++k) bad[random_number() % bad.size()] ^= char(1u << (random_number() % 8));
    look(bad);
  }
}

void names_and_positions() {
  String out(g_a);
  const auto fold = [&](const char* s) { return fold_name(s, &out) ? str(out) : "?"; };
  CHECK(fold("Waiʻanae") == "waianae" && fold("Zürich") == "zurich" && fold("  St. John's--Harbour ") == "st johns harbour" && fold("Łódź") == "lodz" && fold("Straße") == "strasse" && fold("東京") == "東京" && fold("") == "");
  CHECK(fold("bad \xff\xc3 bytes").size() > 8);
  GeoPoint p;
  const auto at = [&](const char* s, double latitude, double longitude) { return parse_position(s, &p) && p.latitude > latitude - 1e-6 && p.latitude < latitude + 1e-6 && p.longitude > longitude - 1e-6 && p.longitude < longitude + 1e-6; };
  CHECK(at("21.3, -157.86", 21.3, -157.86) && at("21.3 N 157.86 W", 21.3, -157.86) && at("21.3° N, 157.86° W", 21.3, -157.86) && at(" -33.9;18.4 ", -33.9, 18.4) && at("33.9s 18.4e", -33.9, 18.4));
  for (const char* s : {"", "21.3", "Main Street 5", "91, 0", "0, 181", "1.2.3, 4", "21 3 4", "-5 S, 3", "12345678901234567890, 1", "5 W, 3 N"}) CHECK(!parse_position(s, &p));
  CHECK(write_position({-157.8583, 21.3069}, &out) && out == "21.3069 N, 157.8583 W" && at(out.c_str(), 21.3069, -157.8583));
  CHECK(write_position({0.00004, -0.5}, &out) && out == "0.5000 S, 0.0000 E");
}

void catalog() {
  MapOffers offers(g_a);
  CHECK(built_in_catalog(g_a, &offers) && offers.count() == 50);
  uint32_t good = 0;
  for (const UniquePointer<MapOffer>& o : offers.view()) good += plain_name(o->id) && !o->title.empty() && !o->group.empty() && !o->version.empty() && o->megabytes > 0 && o->url.view().starts_with("https://") && o->url.view().ends_with(".pmtiles");
  CHECK(good == 50);
  const std::string json = R"({"spec_version":"2026-02-11","collections":[{"name":"Pacific","slug":"pacific","resources":[
      {"id":"hawaii","version":"2026-12","title":"Hawaii","url":"https://github.com/a/b/raw/refs/heads/master/pmtiles/hawaii_2026-12.pmtiles","size_mb":29},
      {"id":"../evil","version":"1","title":"Evil","url":"https://x/y.pmtiles","size_mb":1},{"id":"plain","version":"1","title":"Plain","url":"http://x/y.pmtiles","size_mb":1},
      {"id":"nothing"}]}]})";
  CHECK(parse_catalog(g_a, view(json), &offers) && offers.count() == 1 && offers[0]->title == "Hawaii" && offers[0]->version == "2026-12");
  CHECK(!parse_catalog(g_a, "not json", &offers) && !parse_catalog(g_a, "{}", &offers) && offers.count() == 1);
  for (uint64_t cut = 0; cut < json.size(); ++cut) (void)parse_catalog(g_a, view(json).first(cut), &offers);
  for (uint32_t i = 0; i < 3000; ++i) {
    std::string bad = json;
    bad[random_number() % bad.size()] ^= char(1u << (random_number() % 8));
    (void)parse_catalog(g_a, view(bad), &offers);
    for (const UniquePointer<MapOffer>& o : offers.view()) CHECK(plain_name(o->id) && plain_name(o->version));
  }
  String url(g_a), version(g_a);
  CHECK(newest_build(g_a, R"([{"key":"20261213.pmtiles"},{"key":"20261215.pmtiles"},{"key":"20261214.pmtiles"},{"key":"../x.pmtiles"}])", &url, &version) && url == "https://build.protomaps.com/20261215.pmtiles" && version == "20261215");
  CHECK(!newest_build(g_a, "[]", &url, &version) && !newest_build(g_a, "{\"key\":1}", &url, &version));
  CHECK(checksum_url("https://github.com/o/r/raw/refs/heads/master/d/f.pmtiles", &url) && url == "https://raw.githubusercontent.com/o/r/master/d/f.pmtiles" && !checksum_url("https://example.org/f", &url) && url.empty());
  CHECK(!plain_name("") && !plain_name(".hidden") && !plain_name("a/b") && !plain_name("a b") && plain_name("new-york_2.x"));
}

// ---- the disk and the server --------------------------------------------------------------------------------------------------------------------------

constexpr const char* kUrl = "https://github.com/o/r/raw/refs/heads/master/pmtiles/oahu_1.pmtiles";
uint64_t g_ms = 0;
MapClock clock() {
  return {[](void*) { return g_ms; }, [](void*, uint32_t ms) { g_ms += ms; }, nullptr};
}

struct Disk {
  RamFileSystem files{g_a};
  Disk() { CHECK(files.create_directory("/AppStore") == Status::Ok && files.create_directory("/Desktop") == Status::Ok); }
  std::string read(const std::string& path) {
    UniquePointer<filesystem::IFile> f;
    if (files.open_file(view(path), filesystem::OpenMode::Read, &f) != Status::Ok) return "(none)";
    std::string out(f->size(), 0);
    uint64_t got = 0;
    CHECK(f->read(0, ByteView(reinterpret_cast<uint8_t*>(out.data()), out.size()), &got) == Status::Ok && got == out.size());
    return out;
  }
  void write(const std::string& path, const std::string& text) {
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    CHECK(files.open_file(view(path), filesystem::OpenMode::CreateTruncate, &f) == Status::Ok && f->write(0, bytes(text), &done) == Status::Ok && done == text.size());
  }
};

bool region_record(MapRecord* r) { return r->file.assign("oahu_1") && r->title.assign("Oahu") && r->offer.assign("oahu") && r->version.assign("1") && r->url.assign(kUrl) && (r->origin = MapOrigin::Region, true); }

void whole_downloads() {
  const std::string good = region_map();
  {
    Disk disk;
    map_test::Server server;
    server.publish(g_a, kUrl, good);
    MapStore store(g_a, disk.files, clock());
    MapDownload d(store, server, 2);
    MapRecord r(g_a);
    MapProgress progress;
    CHECK(region_record(&r));
    CHECK_RESULT(d.run(&r, &progress), MapResult::Ok);
    CHECK(disk.read("/AppStore/Maps/oahu_1.pmtiles") == good && r.finished && r.bytes == good.size() && r.digest.view().starts_with("sha256:") && progress.bytes_done() == good.size());
    CHECK_RESULT(d.run(&r, nullptr), MapResult::AlreadyThere);
    MapRecords list(g_a);
    CHECK(store.list(&list) && list.count() == 1 && list[0]->title == "Oahu" && list[0]->finished && list[0]->offer == "oahu");
  }
  {      // The connection breaks again and again: every time it goes on where it was.
    Disk disk;
    map_test::Server server;
    server.publish(g_a, kUrl, good);
    server.breaks_after = good.size() / 4, server.breaks = 2;
    MapStore store(g_a, disk.files, clock());
    MapDownload d(store, server, 3);
    MapRecord r(g_a);
    CHECK(region_record(&r));
    CHECK_RESULT(d.run(&r, nullptr), MapResult::Ok);
    CHECK(server.sent == good.size() && disk.read("/AppStore/Maps/oahu_1.pmtiles") == good);
  }
  {      // Stopped by the user, taken up by another run; then by one whose server does not know ranges.
    Disk disk;
    map_test::Server server;
    server.publish(g_a, kUrl, good);
    MapStore store(g_a, disk.files, clock());
    MapProgress progress;
    server.during = [&](uint64_t sent) { if (sent >= good.size() / 3) progress.request_cancel(); };
    MapRecord r(g_a);
    CHECK(region_record(&r));
    CHECK_RESULT(MapDownload(store, server, 2).run(&r, &progress), MapResult::Cancelled);
    const uint64_t have = store.size_of("oahu_1", ".part");
    CHECK(have >= good.size() / 3 && have < good.size());
    MapRecords list(g_a);
    CHECK(store.list(&list) && list.count() == 1 && !list[0]->finished && list[0]->have == have && list[0]->bytes == good.size());
    server.during = nullptr, server.sent = 0, server.ignores_ranges = true;
    CHECK_RESULT(MapDownload(store, server, 2).run(list[0].get(), nullptr), MapResult::Ok);
    CHECK(disk.read("/AppStore/Maps/oahu_1.pmtiles") == good && store.size_of("oahu_1", ".part") == 0);
  }
  {      // Another file under the same address: what is here of the old one is not mixed with it.
    Disk disk;
    map_test::Server server;
    server.publish(g_a, kUrl, good);
    MapStore store(g_a, disk.files, clock());
    MapProgress progress;
    server.during = [&](uint64_t sent) { if (sent >= good.size() / 2) progress.request_cancel(); };
    MapRecord r(g_a);
    CHECK(region_record(&r));
    CHECK_RESULT(MapDownload(store, server, 2).run(&r, &progress), MapResult::Cancelled);
    server.during = nullptr;
    const std::string other = region_map(12);
    server.publish(g_a, kUrl, other);
    CHECK_RESULT(MapDownload(store, server, 2).run(&r, nullptr), MapResult::Ok);
    CHECK(disk.read("/AppStore/Maps/oahu_1.pmtiles") == other);
  }
  {      // What is wrong is said, and what is worthless is not kept.
    Disk disk;
    map_test::Server server;
    MapStore store(g_a, disk.files, clock());
    MapRecord r(g_a);
    CHECK(region_record(&r));
    CHECK_RESULT(MapDownload(store, server, 1).run(&r, nullptr), MapResult::NotThere);
    server.gone = true;
    MapDownload d(store, server, 1);
    CHECK_RESULT(d.run(&r, nullptr), MapResult::NoConnection);
    CHECK(d.detail() == "no route to the server");
    server.gone = false;
    server.publish(g_a, kUrl, good);
    std::string wrong = good;
    wrong[wrong.size() / 2] ^= 1;
    server.files[kUrl] = wrong;
    CHECK_RESULT(MapDownload(store, server, 1).run(&r, nullptr), MapResult::Damaged);
    CHECK(store.size_of("oahu_1", ".part") == 0 && store.size_of("oahu_1", ".pmtiles") == 0);
    server.publish(g_a, kUrl, "<html>Sign in to the hotel's network</html>");
    r.digest.clear(), r.bytes = 0;
    CHECK_RESULT(MapDownload(store, server, 1).run(&r, nullptr), MapResult::NotAMap);
    MapRecords list(g_a);
    CHECK(store.list(&list) && list.count() == 0);
  }
}

void areas() {
  const std::string world = world_map(7, 500);
  const GeoBounds area{-170, 5, -140, 35};
  Disk disk;
  map_test::Server server;
  server.publish_world(world);
  MapStore store(g_a, disk.files, clock());
  MapRecord r(g_a);
  CHECK(r.file.assign("area-1") && r.title.assign("Around Honolulu"));
  r.origin = MapOrigin::Area, r.area = area, r.max_zoom = 6;
  server.breaks_after = 3000, server.breaks = 3;
  CHECK_RESULT(MapDownload(store, server, 4).run(&r, nullptr), MapResult::Ok);
  const std::string made = disk.read("/AppStore/Maps/area-1.pmtiles");
  CHECK(made.size() == r.bytes && made.size() < world.size() / 20 && r.max_zoom == 6);
  const SharedPointer<MapArchive> big = open(world), small = open(made);
  CHECK(big && small && small->header().max_zoom == 6 && small->header().bounds.west == area.west);
  if (!big || !small) return;
  // Every tile of the area is there as it was, and no other.
  List<NumberRange> ranges(g_a);
  CHECK(tiles_in(area, 6, &ranges));
  uint64_t wanted = 0, good = 0, number = 0, has = 0;
  ByteBuffer x(g_a), y(g_a);
  for (const NumberRange& range : ranges.view())
    for (uint64_t n = range.first; n < range.end; ++n) {
      TileId id;
      (void)tile_at(n, &id);
      ++wanted;
      good += big->read_tile(id, &x) == ArchiveResult::Ok && small->read_tile(id, &y) == ArchiveResult::Ok && StringView(x.view()) == StringView(y.view());
    }
  for (; small->next_tile(number, &number) == ArchiveResult::Ok; ++number) ++has;
  CHECK(wanted > 20 && good == wanted && has == wanted);

  // The size of a plan is that of the file, to the byte, and with less detail about that of one with less detail.
  MapReporter report(nullptr, clock());
  String detail(g_a);
  AreaPlan plan(g_a), lesser(g_a);
  const std::string url = std::string(kBuildFolderUrl) + "20261215.pmtiles";
  CHECK_RESULT(plan.make(server, view(url), area, 15, report, &detail), MapResult::Ok);
  CHECK(plan.max_zoom() == 7 && plan.bytes_to(7) == plan.bytes());
  CHECK_RESULT(lesser.make(server, view(url), area, 6, report, &detail), MapResult::Ok);
  CHECK(lesser.bytes() == made.size() && plan.bytes_to(6) < plan.bytes() && plan.bytes_to(6) * 10 > lesser.bytes() * 8 && plan.bytes_to(6) * 8 < lesser.bytes() * 10);

  // Stopped, then taken up again; and taken up again when the server has only a newer map of the world: from the beginning.
  for (const bool newer : {false, true}) {
    MapProgress progress;
    MapRecord again(g_a);
    CHECK(again.file.assign(newer ? "area-3" : "area-2") && again.title.assign("Again"));
    again.origin = MapOrigin::Area, again.area = area, again.max_zoom = 6;
    server.sent = 0;
    uint64_t from = 0;
    server.during = [&](uint64_t) {
      from += store.size_of(again.file, ".json") != 0;
      if (from > 4) progress.request_cancel();
    };
    CHECK_RESULT(MapDownload(store, server, 1).run(&again, &progress), MapResult::Cancelled);
    server.during = nullptr;
    const uint64_t have = store.size_of(again.file, ".part");
    CHECK(have > 0 && have < made.size());
    MapRecords list(g_a);
    CHECK(store.list(&list));
    if (newer) server.files.erase(url), server.publish_world(world, "20261216.pmtiles");
    for (const UniquePointer<MapRecord>& known : list.view())
      if (known->file == again.file.view()) {
        CHECK(!known->finished && known->url == view(url) && known->area.west == area.west);
        CHECK_RESULT(MapDownload(store, server, 1).run(known.get(), nullptr), MapResult::Ok);
        CHECK(known->version == (newer ? "20261216" : "20261215"));
      }
    CHECK(disk.read("/AppStore/Maps/" + str(again.file) + ".pmtiles") == made);
  }
  // A server that does not know ranges cannot be used for this; a damaged map of the world does no harm.
  server.ignores_ranges = true;
  AreaPlan none(g_a);
  CHECK(none.make(server, view(std::string(kBuildFolderUrl) + "20261216.pmtiles"), area, 8, report, &detail) != MapResult::Ok);
  server.ignores_ranges = false;
  const std::string little = world_map(4, 20);
  for (uint32_t i = 0; i < 1500; ++i) {
    std::string bad = little;
    for (uint32_t k = 0; k <= i % 3; ++k) bad[random_number() % (i % 2 ? 300 : bad.size())] ^= char(1u << (random_number() % 8));
    server.publish_world(bad);
    Disk other;
    MapStore elsewhere(g_a, other.files, clock());
    MapRecord broken(g_a);
    CHECK(broken.file.assign("area-1") && broken.title.assign("Broken"));
    broken.origin = MapOrigin::Area, broken.area = area, broken.max_zoom = 4;
    if (MapDownload(elsewhere, server, 0).run(&broken, nullptr) == MapResult::Ok) CHECK(open(other.read("/AppStore/Maps/area-1.pmtiles")));
  }
}

void descriptions() {
  MapRecord r(g_a), back(g_a);
  String json(g_a);
  CHECK(region_record(&r) && r.digest.assign("sha256:" "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
  r.bytes = 12345, r.area = kOahu, r.max_zoom = 13;
  CHECK(write_record(r, &json) && parse_record(json, "oahu_1", &back) && back.origin == MapOrigin::Region && back.digest == r.digest.view());
  r.origin = MapOrigin::Area;
  CHECK(write_record(r, &json) && parse_record(json, "oahu_1", &back) && back.title == "Oahu" && back.url == kUrl && back.bytes == 12345 && back.area.north == kOahu.north && back.max_zoom == 13 && back.origin == MapOrigin::Area && back.file == "oahu_1" && back.digest == r.digest.view());
  const std::string good = str(json);
  for (uint64_t cut = 0; cut < good.size(); ++cut) (void)parse_record(view(good).first(cut), "x", &back);
  for (uint32_t i = 0; i < 5000; ++i) {
    std::string bad = good;
    bad[random_number() % bad.size()] ^= char(1u << (random_number() % 8));
    (void)parse_record(view(bad), "x", &back);
  }
  for (uint32_t i = 0; i <= uint32_t(MapResult::OutOfMemory); ++i) CHECK(i == 0 || result_text(MapResult(i)).ends_with('.'));
}

// ---- the service --------------------------------------------------------------------------------------------------------------------------------------

struct Service {
  Disk disk;
  map_test::Server server;
  UniquePointer<MapService> service;
  uint32_t told = 0;

  void begin(bool network = true) {
    MapHost host;
    host.files = &disk.files, host.network = network ? &server : nullptr, host.clock = clock();
    host.changed = [](void* self) { ++static_cast<Service*>(self)->told; }, host.context = this;
    service = UniquePointer<MapService>::make(g_a, g_a, host);
    service->start();
  }
  MapStatus status() {
    MapStatus s(g_a);
    CHECK(service->status(&s));
    return s;
  }
  std::string maps() {
    std::string out;
    service->with_maps([&](ArrayView<const UniquePointer<MapRecord>> all) {
      for (const UniquePointer<MapRecord>& r : all) out += str(r->file) + (r->finished ? " " : "~ ");
    });
    return out;
  }
  std::string found() {
    std::string out;
    service->with_found([&](ArrayView<const UniquePointer<FoundPlace>> all) {
      for (const UniquePointer<FoundPlace>& p : all) out += str(p->name) + "|";
    });
    return out;
  }
};

void service() {
  const WorldPoint near = to_world({-157.9, 21.3});
  Service s;
  const std::string catalog = std::string(R"({"collections":[{"name":"Pacific","resources":[{"id":"oahu","version":"1","title":"Oahu","size_mb":1,"url":")") + kUrl + "\"}]}]}";
  s.server.files[kCatalogUrl] = catalog;
  s.server.publish(g_a, kUrl, region_map(14));      // (streets have names from zoom 14 on)
  s.server.publish_world(world_map(7, 300));
  s.begin();
  CHECK(s.maps().empty() && !s.service->download_offer("oahu") && !s.service->resume("oahu_1") && !s.service->download_area("", kOahu, 5) && !s.service->download_area("x", kOahu, 99));
  const uint32_t offers = s.status().offers_serial;
  CHECK(s.service->refresh_offers() && s.status().offers_serial != offers && s.status().result.view().contains("up to date"));
  CHECK(s.service->download_world() && s.maps() == "world " && !s.status().failed && !s.service->download_world());
  CHECK(s.service->download_offer("oahu") && s.maps() == "oahu_1 world " && !s.service->download_offer("oahu") && s.told > 4);
  GeoBounds covered;
  CHECK(s.service->area_of("oahu_1", &covered) && covered.west == kOahu.west && !s.service->area_of("none", &covered));
  CHECK(s.service->measure(kOahu));
  const AreaSizes sizes = s.service->sizes();
  CHECK(sizes.result == MapResult::Ok && sizes.max_zoom == 7 && sizes.bytes[7] > sizes.bytes[3] && sizes.bytes[3] > 0 && !s.status().measuring);
  CHECK(s.service->download_area(" Oahu again ", kOahu, 6) && s.maps() == "oahu_1 area-1 world ");

  // The search: places wherever they are, streets and shops near by, accents and capitals as you like, positions.
  CHECK(s.service->search("honolulu", near) && s.found() == "Honolulu|" && s.service->search("WAIANAE", near) && s.found() == "Waiʻanae|" && s.service->search("zurich", near) && s.found() == "Zürich|");
  CHECK(s.service->search("long str", near) && s.found().find("Long Street") == 0 && s.service->search("pharmacy", near) && s.found() == "Harbor Pharmacy|");
  CHECK(s.service->search("21.3 N, 157.9 W", near) && s.found() == "21.3 N, 157.9 W|" && s.service->search("nowhere at all", near) && s.found().empty() && s.service->search("", near) && s.found().empty());

  CHECK(s.service->search("zurich", near));      // (12 259 km by the law of cosines, on a globe of the mean radius)
  s.service->with_found([](ArrayView<const UniquePointer<FoundPlace>> all) { CHECK(all.size() == 1 && all[0]->metres > 12.25e6 && all[0]->metres < 12.27e6); });

  // A map cannot be deleted from under the one who draws it: that is said, and it works once it is let go.
  {
    List<SharedPointer<MapArchive>> open(g_a);
    CHECK(s.service->open_maps(&open) && open.count() == 3);
    CHECK(s.service->remove("area-1") && s.status().failed && s.maps().find("area-1") != std::string::npos);
  }
  const uint32_t serial = s.status().maps_serial;
  CHECK(s.service->remove("area-1") && s.maps() == "oahu_1 world " && s.status().maps_serial != serial && s.disk.read("/AppStore/Maps/area-1.pmtiles") == "(none)" && s.disk.read("/AppStore/Maps/area-1.json") == "(none)");

  // A newer version takes the place of the older one.
  std::string newer = catalog;
  newer.replace(newer.find("\"version\":\"1\""), 13, "\"version\":\"2\"");
  s.server.files[kCatalogUrl] = newer;
  CHECK(s.service->refresh_offers() && s.service->download_offer("oahu") && s.maps() == "oahu_2 world ");

  // The user's own file, and one that is no map.
  s.disk.write("/Desktop/My map.pmtiles", region_map(8));
  s.disk.write("/Desktop/Letter.pmtiles", "Dear all,");
  CHECK(s.service->import_file("/Desktop/My map.pmtiles") && !s.status().failed && s.maps().find("map") != std::string::npos);
  CHECK(s.service->import_file("/Desktop/Letter.pmtiles") && s.status().failed && s.service->import_file("/Desktop/None.pmtiles") && s.status().failed);

  // Where the map was looked at. The next start finds everything.
  MapCamera camera, back;
  camera.center = near, camera.step = 41;
  CHECK(!s.service->load_view(&back) && s.service->save_view(camera) && s.service->load_view(&back) && back.step == 41 && back.center.x > near.x - 1e-9 && back.center.x < near.x + 1e-9);
  const std::string maps = s.maps();
  s.service.reset();
  s.begin(false);
  CHECK(s.maps() == maps && !s.service->download_world() && !s.service->measure(kOahu) && !s.service->refresh_offers());
  s.disk.write("/AppStore/Maps/settings.json", "{\"longitude\":1e99,\"latitude\":0,\"zoom_step\":3}");
  CHECK(!s.service->load_view(&back));
  // A file put into the folder by hand is a map too, and one that is damaged is none to be drawn.
  s.disk.write("/AppStore/Maps/mine.pmtiles", region_map(6));
  s.disk.write("/AppStore/Maps/broken.pmtiles", "nothing");
  s.service.reset();
  s.begin(false);
  List<SharedPointer<MapArchive>> open(g_a);
  CHECK(s.maps().find("mine ") != std::string::npos && s.service->open_maps(&open) && open.count() == 4);
}

// ---- painting -----------------------------------------------------------------------------------------------------------------------------------------

bool same_picture(const paint::Pixmap& a, const paint::Pixmap& b) {
  const graphics::Surface x = a.surface(), y = b.surface();
  if (x.width != y.width || x.height != y.height) return false;
  for (uint32_t row = 0; row < x.height; ++row)
    for (uint32_t i = 0; i < x.width; ++i)
      if (x.pixels[uint64_t{row} * x.pitch + i] != y.pixels[uint64_t{row} * y.pitch + i]) return false;
  return true;
}

void painting() {
  MapCamera c;
  c.step = 99999, c.center = {3.25, -5};
  c.settle(500);
  CHECK(c.step == MapCamera::kMaxStep && c.center.x >= 0 && c.center.x < 1 && c.center.y > 0);
  c.show(kOahu, 800, 600);
  CHECK(c.tile_zoom() >= 8 && c.tile_zoom() <= 11);
  const WorldPoint p = c.at(100, 50, 800, 600);
  const Vec2 q = c.pixel_of(p, 800, 600);
  CHECK(q.x > 99.5f && q.x < 100.5f && q.y > 49.5f && q.y < 50.5f);

  MapPainter painter(g_a);
  paint::Pixmap picture(g_a), again(g_a);
  String names(g_a);
  CHECK(painter.maps().add(open(world_map())) && painter.maps().add(open(region_map())));
  painter.maps_changed();
  CHECK(painter.paint(c, 800, 600, nullptr, &picture, &names) && picture.width() == 800 && picture.height() == 600 && names.view().contains("Honolulu"));
  CHECK(painter.paint(c, 800, 600, nullptr, &again) && same_picture(picture, again));
  const bool stop = true;
  CHECK(!painter.paint(c, 800, 600, &stop, &again));
  // Every zoom, also far beyond what the maps have, the whole world several times side by side, and other scales.
  for (int32_t step = 0; step <= MapCamera::kMaxStep; step += 3) {
    c.step = step, c.scale_percent = step % 2 ? 150 : 100;
    c.center = to_world({step % 5 ? -157.86 : 179.99, 21.31});
    c.settle(300);
    CHECK(painter.paint(c, 900, 300, nullptr, &again, &names));
  }
  for (const uint32_t side : {1u, 7u}) CHECK(painter.paint(c, side, side, nullptr, &again));
  // Damaged tiles leave holes, not trouble.
  map_test::ArchiveOptions o;
  o.max_zoom = 3, o.places = kPlaces;
  const std::string good = map_test::archive(g_a, o);
  c = MapCamera();
  for (uint32_t i = 0; i < 250; ++i) {
    std::string bad = good;
    for (uint32_t k = 0; k < 8; ++k) bad[300 + random_number() % (bad.size() - 300)] ^= char(1u << (random_number() % 8));
    painter.maps().clear();
    if (const SharedPointer<MapArchive> a = open(bad)) CHECK(painter.maps().add(a));
    painter.maps_changed();
    c.step = int32_t(i % 16);
    CHECK(painter.paint(c, 300, 200, nullptr, &again, &names));
  }
}

}  // namespace

int main() {
  tile_numbers();
  archives();
  damaged_archives();
  vector_tiles();
  names_and_positions();
  catalog();
  descriptions();
  whole_downloads();
  areas();
  service();
  painting();
  CHECK(g_a.live == 0);
  printf("MapsTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
