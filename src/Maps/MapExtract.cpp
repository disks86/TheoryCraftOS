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

#include "Maps/MapExtract.hpp"
#include "Proofing/Sort.hpp"

namespace maps {

namespace {

constexpr uint32_t kStartBytes = kArchiveHeaderBytes + kMaxRootBytes, kRetries = 4;
constexpr uint64_t kMaxMetadata = 4u << 20;
constexpr uint64_t kFirstLeafEntries = 4096;

struct Collector {
  ByteBuffer* out;
  uint64_t wanted, start = 0;
};

bool collect(void* context, ConstByteView bytes) {
  Collector& c = *static_cast<Collector*>(context);
  return bytes.size() <= c.wanted - c.out->size() && c.out->append(bytes);
}

}  // namespace

MapResult AreaPlan::fetch(IMapNetwork& network, StringView url, const FileRange& part, bool or_less, MapReporter& report, ByteBuffer* out, String* detail) {
  for (uint32_t attempt = 0;; ++attempt) {
    out->clear();
    Collector c{out, part.length};
    const bool arrived = network.download(url, part.offset, part.length, &c.start, &collect, &c, report.cancel_flag());
    if (report.cancelled()) return MapResult::Cancelled;
    if ((out->size() == part.length || (or_less && arrived)) && c.start == part.offset) return MapResult::Ok;
    (void)detail->assign(network.last_error());
    if (network.last_error().ends_with("404") || network.last_error().ends_with("403")) return MapResult::NotThere;
    if (out->size() && c.start != part.offset) return MapResult::ServerError;      // (it does not give parts)
    if (attempt >= kRetries) return arrived ? MapResult::ServerError : MapResult::NoConnection;
  }
}

// Takes the tiles of the area from a directory, and notes the leaves that may have more. `end`: the first tile behind the directory.
bool AreaPlan::pick(ArrayView<const DirectoryEntry> entries, uint64_t end, ArrayView<const NumberRange> wanted, List<Leaf>* leaves) {
  uint64_t w = 0;
  for (uint64_t i = 0; i < entries.size(); ++i) {
    const DirectoryEntry& e = entries[i];
    const uint64_t next = i + 1 < entries.size() ? entries[i + 1].tile : end, last = e.run ? e.tile + e.run : next;
    while (w < wanted.size() && wanted[w].end <= e.tile) ++w;
    if (w == wanted.size()) return true;
    if (e.run == 0) {
      if (wanted[w].first < last && !leaves->push_back(Leaf{e.tile, last, e.offset, e.length})) [[unlikely]] return false;
      continue;
    }
    for (uint64_t k = w; k < wanted.size() && wanted[k].first < last; ++k) {
      const uint64_t first = wanted[k].first > e.tile ? wanted[k].first : e.tile, stop = wanted[k].end < last ? wanted[k].end : last;
      if (!entries_.push_back(DirectoryEntry{first, e.offset, e.length, static_cast<uint32_t>(stop - first)})) [[unlikely]] return false;
    }
  }
  return true;
}

MapResult AreaPlan::make(IMapNetwork& network, StringView url, const GeoBounds& area, uint32_t max_zoom, MapReporter& report, String* detail) {
  entries_.clear(), contents_.clear(), head_.clear();
  tile_bytes_ = tiles_ = 0;
  for (uint64_t& b : zoom_bytes_) b = 0;
  ByteBuffer packed(allocator_), plain(allocator_), metadata(allocator_);
  report.phase(MapPhase::Asking, 0, 0);
  MapResult r = fetch(network, url, {0, kStartBytes}, true, report, &packed, detail);
  if (r != MapResult::Ok) return r;
  if (!parse_archive_header(packed.view(), &source_) || source_.root.end() > packed.size()) return MapResult::NotAMap;
  const auto readable = [](Compression c) { return c == Compression::None || c == Compression::Gzip || c == Compression::Zstd; };
  if (!readable(source_.directories) || !readable(source_.contents) || source_.type != TileType::Vector) return MapResult::Unsupported;
  if (max_zoom > source_.max_zoom) max_zoom = source_.max_zoom;

  List<NumberRange> wanted(allocator_);
  List<DirectoryEntry> directory(allocator_);
  if (!tiles_in(area, max_zoom, &wanted)) [[unlikely]] return MapResult::AreaTooLarge;
  if (!unpack(source_.directories, packed.view().subview(source_.root.offset, source_.root.length), MapArchive::kMaxDirectoryBytes, &plain) || !parse_directory(plain.view(), &directory)) return MapResult::Damaged;
  List<Leaf> leaves(allocator_), deeper(allocator_);
  const ArrayView<const NumberRange> ranges = static_cast<const List<NumberRange>&>(wanted).view();
  if (!pick(static_cast<const List<DirectoryEntry>&>(directory).view(), UINT64_MAX, ranges, &leaves)) [[unlikely]] return MapResult::OutOfMemory;

  for (uint32_t depth = 0; leaves.count(); ++depth) {
    if (depth == 3) [[unlikely]] return MapResult::Damaged;
    uint64_t all = 0, done = 0;
    for (const Leaf& l : leaves.view()) {
      if (l.offset > source_.leaves.length || l.length > source_.leaves.length - l.offset) [[unlikely]] return MapResult::Damaged;
      all += l.length;
      if (all > kMaxLeafBytes) return MapResult::AreaTooLarge;
    }
    report.phase(MapPhase::Asking, 0, all);
    deeper.clear();
    for (uint64_t i = 0; i < leaves.count();) {
      // Neighbours in the file come together.
      uint64_t n = i + 1;
      const uint64_t from = leaves[i].offset;
      uint64_t end = from + leaves[i].length;
      while (n < leaves.count() && leaves[n].offset >= end && leaves[n].offset - end <= kMaxGapBytes / 4 && leaves[n].offset + leaves[n].length - from <= (4u << 20)) end = leaves[n].offset + leaves[n].length, ++n;
      r = fetch(network, url, {source_.leaves.offset + from, end - from}, false, report, &packed, detail);
      if (r != MapResult::Ok) return r;
      for (; i < n; ++i) {
        const Leaf& l = leaves[i];
        if (!unpack(source_.directories, packed.view().subview(l.offset - from, l.length), MapArchive::kMaxDirectoryBytes, &plain) || !parse_directory(plain.view(), &directory)) return MapResult::Damaged;
        if (!pick(static_cast<const List<DirectoryEntry>&>(directory).view(), l.end, ranges, &deeper)) [[unlikely]] return MapResult::OutOfMemory;
        done += l.length;
        if (entries_.count() > kMaxEntries) return MapResult::AreaTooLarge;
      }
      report.advance(done);
    }
    leaves.clear();
    if (!leaves.append(static_cast<const List<Leaf>&>(deeper).view())) [[unlikely]] return MapResult::OutOfMemory;
  }
  if (entries_.count() == 0) return MapResult::NothingThere;
  if (source_.metadata.length && source_.metadata.length <= kMaxMetadata) {
    r = fetch(network, url, source_.metadata, false, report, &packed, detail);
    if (r != MapResult::Ok) return r;
    if (!unpack(source_.directories, packed.view(), MapArchive::kMaxMetadataBytes, &metadata)) return MapResult::Damaged;
  }
  header_ = source_;
  header_.max_zoom = static_cast<uint8_t>(max_zoom);
  return assemble(metadata.view(), area);
}

// Lays out the new file: where its tiles go, and everything before them.
MapResult AreaPlan::assemble(ConstByteView metadata, const GeoBounds& area) {
  const ArrayView<DirectoryEntry> entries = entries_.view();
  bool sorted = true;
  for (uint64_t i = 1; i < entries.size(); ++i) sorted = sorted && entries[i - 1].tile < entries[i].tile;
  if (!sorted) proofing::sort_in_place(entries, [](const DirectoryEntry& a, const DirectoryEntry& b) { return a.tile < b.tile; });
  // The same content may belong to many tiles (the sea): it is there once.
  for (const DirectoryEntry& e : entries) {
    if (e.offset > source_.tiles.length || e.length > source_.tiles.length - e.offset) [[unlikely]] return MapResult::Damaged;
    if (!contents_.push_back(Content{source_.tiles.offset + e.offset, 0, e.length})) [[unlikely]] return MapResult::OutOfMemory;
    tiles_ += e.run;
  }
  proofing::sort_in_place(contents_.view(), [](const Content& a, const Content& b) { return a.from < b.from; });
  uint64_t kept = 0;
  for (uint64_t i = 0; i < contents_.count(); ++i) {
    Content c = contents_[i];
    if (kept && contents_[kept - 1].from == c.from) {
      if (contents_[kept - 1].length != c.length) [[unlikely]] return MapResult::Damaged;
      continue;
    }
    if (kept && contents_[kept - 1].from + contents_[kept - 1].length > c.from) [[unlikely]] return MapResult::Damaged;
    c.to = tile_bytes_;
    tile_bytes_ += c.length;
    contents_[kept++] = c;
  }
  if (!contents_.resize(kept)) [[unlikely]] return MapResult::OutOfMemory;

  uint64_t seen = 0;      // the end of the new file's contents so far
  bool clustered = true;
  for (DirectoryEntry& e : entries) {
    const uint64_t from = source_.tiles.offset + e.offset;
    uint64_t low = 0, high = contents_.count();
    while (low < high) {
      const uint64_t middle = low + (high - low) / 2;
      if (contents_[middle].from <= from) low = middle + 1;
      else high = middle;
    }
    e.offset = contents_[low - 1].to;      // (it is there: the list was made from the entries)
    if (e.offset >= seen) {
      TileId id;
      clustered = clustered && e.offset == seen;
      seen = e.offset + e.length;
      if (tile_at(e.tile, &id)) zoom_bytes_[id.zoom] += e.length;
    }
  }

  // The directory: in one piece if it fits, else in leaves just large enough for the root to fit.
  ByteBuffer root(allocator_), leaves(allocator_), leaf(allocator_);
  const ArrayView<const DirectoryEntry> all = static_cast<const List<DirectoryEntry>&>(entries_).view();
  if (!write_directory(all.at_most(kMaxRootBytes / 4 + 1), &root)) [[unlikely]] return MapResult::OutOfMemory;
  if (all.size() > kMaxRootBytes / 4 || root.size() > kMaxRootBytes) {
    uint64_t each = kFirstLeafEntries;
    List<DirectoryEntry> parts(allocator_);
    do {
      root.clear(), leaves.clear(), parts.clear();
      for (uint64_t i = 0; i < all.size(); i += each) {
        leaf.clear();
        const ArrayView<const DirectoryEntry> part = all.dropped(i).at_most(each);
        if (!write_directory(part, &leaf) || !parts.push_back(DirectoryEntry{part[0].tile, leaves.size(), static_cast<uint32_t>(leaf.size()), 0}) || !leaves.append(leaf.view())) [[unlikely]] return MapResult::OutOfMemory;
      }
      if (!write_directory(static_cast<const List<DirectoryEntry>&>(parts).view(), &root)) [[unlikely]] return MapResult::OutOfMemory;
      each += each / 2;
    } while (root.size() > kMaxRootBytes);
  }

  header_.clustered = clustered;
  header_.directories = Compression::None;
  header_.addressed_tiles = tiles_, header_.tile_entries = entries_.count(), header_.tile_contents = contents_.count();
  header_.bounds = area;
  header_.center = {area.west <= area.east ? (area.west + area.east) / 2 : area.west + (360 - area.west + area.east) / 2, (area.south + area.north) / 2};
  if (header_.center.longitude > 180) header_.center.longitude -= 360;
  header_.center_zoom = header_.max_zoom < header_.center_zoom ? header_.max_zoom : header_.center_zoom;
  header_.root = {kArchiveHeaderBytes, root.size()};
  header_.metadata = {header_.root.end(), metadata.size()};
  header_.leaves = {header_.metadata.end(), leaves.size()};
  header_.tiles = {header_.leaves.end(), tile_bytes_};
  const bool ok = write_archive_header(header_, &head_) && head_.append(root.view()) && head_.append(metadata) && head_.append(leaves.view());
  entries_.clear();
  return ok ? MapResult::Ok : MapResult::OutOfMemory;
}

uint64_t AreaPlan::bytes_to(uint32_t zoom) const {
  uint64_t sum = head_.size();
  for (uint32_t z = 0; z <= zoom && z <= kMaxZoom; ++z) sum += zoom_bytes_[z];
  return sum;
}

uint64_t AreaPlan::content_at(uint64_t to) const {
  uint64_t low = 0, high = contents_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (contents_[middle].to <= to) low = middle + 1;
    else high = middle;
  }
  return low - 1;
}

FileRange AreaPlan::next(uint64_t position) const {
  if (position < head_.size() || position >= bytes()) [[unlikely]] return {};
  const uint64_t to = position - head_.size();
  uint64_t i = content_at(to);
  const uint64_t from = contents_[i].from + (to - contents_[i].to);
  uint64_t end = contents_[i].from + contents_[i].length;
  while (++i < contents_.count() && contents_[i].from - end <= kMaxGapBytes) end = contents_[i].from + contents_[i].length;
  return {from, end - from};
}

}  // namespace maps
