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

#include "Maps/MapArchive.hpp"
#include "Maps/Varint.hpp"
#include "Media/Zlib.hpp"
#include "Media/Zstd.hpp"
#include "Utility/Crc32.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace {

constexpr uint8_t kMagic[] = {'P', 'M', 'T', 'i', 'l', 'e', 's', 3};
constexpr double kPositionUnits = 10000000;

GeoPoint read_position(ByteReader& in) {
  const int32_t longitude = static_cast<int32_t>(in.le32()), latitude = static_cast<int32_t>(in.le32());
  return {longitude / kPositionUnits, latitude / kPositionUnits};
}
bool on_earth(const GeoPoint& p) { return p.longitude >= -180 && p.longitude <= 180 && p.latitude >= -90 && p.latitude <= 90; }
bool write_position(const GeoPoint& p, ByteBuffer* out) {
  return out->put32(static_cast<uint32_t>(static_cast<int32_t>(p.longitude * kPositionUnits))) && out->put32(static_cast<uint32_t>(static_cast<int32_t>(p.latitude * kPositionUnits)));
}
bool put64(uint64_t v, ByteBuffer* out) { return out->put32(static_cast<uint32_t>(v)) && out->put32(static_cast<uint32_t>(v >> 32)); }

FileRange read_range(ByteReader& in) {
  const uint64_t offset = in.le64();
  return {offset, in.le64()};
}

// RFC 1952: a header, deflate data, the CRC-32 and the length. (One member: map tools write no more.)
bool gunzip(ConstByteView bytes, uint64_t max_output, ByteBuffer* out) {
  ByteReader in(bytes);
  if (in.be16() != 0x1F8B || in.u8() != 8) return false;
  const uint8_t flags = in.u8();
  (void)in.skip(6);
  if (flags & 4) (void)in.skip(in.le16());
  static constexpr uint8_t kTexts[] = {8, 16};
  for (const uint8_t text : kTexts)      // a file name, a comment
    if (flags & text)
      while (in.ok() && in.u8() != 0) {}
  if (flags & 2) (void)in.skip(2);
  if (!in.ok() || in.remaining() < 8) [[unlikely]] return false;
  const ConstByteView rest = in.rest();
  if (!media::inflate(rest.first(rest.size() - 8), out, max_output, /*raw=*/true)) [[unlikely]] return false;
  ByteReader check(rest.last(8));
  const uint32_t crc = check.le32(), length = check.le32();
  return length == static_cast<uint32_t>(out->size()) && crc == crc32(out->view());
}

}  // namespace

bool parse_archive_header(ConstByteView bytes, ArchiveHeader* out) {
  ArchiveHeader h;
  ByteReader in(bytes);
  if (!in.take(sizeof(kMagic)).equals(ConstByteView(kMagic))) return false;
  h.root = read_range(in), h.metadata = read_range(in), h.leaves = read_range(in), h.tiles = read_range(in);
  h.addressed_tiles = in.le64(), h.tile_entries = in.le64(), h.tile_contents = in.le64();
  h.clustered = in.u8() == 1;
  const uint8_t directories = in.u8(), contents = in.u8(), type = in.u8();
  h.directories = directories <= 4 ? static_cast<Compression>(directories) : Compression::Unknown;
  h.contents = contents <= 4 ? static_cast<Compression>(contents) : Compression::Unknown;
  h.type = type <= 6 ? static_cast<TileType>(type) : TileType::Unknown;
  h.min_zoom = in.u8(), h.max_zoom = in.u8();
  const GeoPoint low = read_position(in), high = read_position(in);
  h.center_zoom = in.u8();
  h.center = read_position(in);
  if (!in.ok() || h.min_zoom > h.max_zoom || h.max_zoom > kMaxZoom) [[unlikely]] return false;
  const FileRange* const ranges[] = {&h.root, &h.metadata, &h.leaves, &h.tiles};
  for (const FileRange* r : ranges)
    if (r->length > UINT64_MAX - r->offset) [[unlikely]] return false;
  if (h.root.length == 0 || h.root.offset < kArchiveHeaderBytes) [[unlikely]] return false;
  h.bounds = {low.longitude, low.latitude, high.longitude, high.latitude};
  // (some tools leave the area out)
  if (!on_earth(low) || !on_earth(high) || !(h.bounds.south < h.bounds.north) || h.bounds.west == h.bounds.east) h.bounds = {-180, -kMaxLatitude, 180, kMaxLatitude};
  if (!on_earth(h.center)) h.center = {(h.bounds.west + h.bounds.east) / 2, (h.bounds.south + h.bounds.north) / 2};
  *out = h;
  return true;
}

bool write_archive_header(const ArchiveHeader& h, ByteBuffer* out) {
  bool ok = out->append(ConstByteView(kMagic));
  const FileRange* const ranges[] = {&h.root, &h.metadata, &h.leaves, &h.tiles};
  for (const FileRange* r : ranges) ok = ok && put64(r->offset, out) && put64(r->length, out);
  ok = ok && put64(h.addressed_tiles, out) && put64(h.tile_entries, out) && put64(h.tile_contents, out);
  const uint8_t settings[] = {static_cast<uint8_t>(h.clustered), static_cast<uint8_t>(h.directories), static_cast<uint8_t>(h.contents), static_cast<uint8_t>(h.type), h.min_zoom, h.max_zoom};
  for (const uint8_t b : settings) ok = ok && out->put8(b);
  return ok && write_position({h.bounds.west, h.bounds.south}, out) && write_position({h.bounds.east, h.bounds.north}, out) && out->put8(h.center_zoom) && write_position(h.center, out);
}

bool parse_directory(ConstByteView bytes, List<DirectoryEntry>* out) {
  out->clear();
  ByteReader in(bytes);
  uint64_t count = 0, tile = 0, value = 0;
  // (an entry takes at least four bytes: the count cannot make the list larger than the file allows)
  if (!read_varint(in, &count) || count == 0 || count > in.remaining() / 4 || !out->resize(count)) [[unlikely]] return false;
  const ArrayView<DirectoryEntry> entries = out->view();
  for (DirectoryEntry& e : entries) {
    if (!read_varint(in, &value) || value > UINT64_MAX - tile || (value == 0 && &e != entries.begin())) [[unlikely]] return false;
    tile += value;
    e.tile = tile;
  }
  for (DirectoryEntry& e : entries) {
    if (!read_varint(in, &value) || value > UINT32_MAX || value > UINT64_MAX - e.tile) [[unlikely]] return false;
    e.run = static_cast<uint32_t>(value);
  }
  for (DirectoryEntry& e : entries) {
    if (!read_varint(in, &value) || value == 0 || value > UINT32_MAX) [[unlikely]] return false;
    e.length = static_cast<uint32_t>(value);
  }
  uint64_t next = 0;
  for (DirectoryEntry& e : entries) {
    if (!read_varint(in, &value) || (value == 0 && &e == entries.begin())) [[unlikely]] return false;
    e.offset = value ? value - 1 : next;
    if (e.length > UINT64_MAX - e.offset) [[unlikely]] return false;
    next = e.offset + e.length;
  }
  return true;
}

bool write_directory(ArrayView<const DirectoryEntry> entries, ByteBuffer* out) {
  bool ok = write_varint(entries.size(), out);
  uint64_t before = 0;
  for (const DirectoryEntry& e : entries) {
    ok = ok && write_varint(e.tile - before, out);
    before = e.tile;
  }
  for (const DirectoryEntry& e : entries) ok = ok && write_varint(e.run, out);
  for (const DirectoryEntry& e : entries) ok = ok && write_varint(e.length, out);
  uint64_t next = ~uint64_t{0};      // (the first is always written out)
  for (const DirectoryEntry& e : entries) {
    ok = ok && write_varint(e.offset == next ? 0 : e.offset + 1, out);
    next = e.offset + e.length;
  }
  return ok;
}

const DirectoryEntry* find_entry(ArrayView<const DirectoryEntry> entries, uint64_t tile) {
  uint64_t low = 0, high = entries.size();      // the last entry that does not start behind the tile is before `high`
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (entries[middle].tile <= tile) low = middle + 1;
    else high = middle;
  }
  if (low == 0) return nullptr;
  const DirectoryEntry& e = entries[low - 1];
  return e.run == 0 || tile - e.tile < e.run ? &e : nullptr;
}

bool unpack(Compression compression, ConstByteView bytes, uint64_t max_output, ByteBuffer* out) {
  out->clear();
  switch (compression) {
    case Compression::None: return bytes.size() <= max_output && out->append(bytes);
    case Compression::Gzip: return gunzip(bytes, max_output, out);
    case Compression::Zstd: return media::zstd_decompress(bytes, out, max_output);
    default: return false;
  }
}

// ---- the archive ----------------------------------------------------------------------------------------------------------------------------------------

ArchiveResult MapArchive::read(const FileRange& part, Compression compression, uint64_t max_output, ByteBuffer* out) {
  if (part.length > max_output || part.offset > source_->size() || part.length > source_->size() - part.offset) [[unlikely]] return ArchiveResult::Damaged;
  ByteBuffer packed(allocator_);
  bool failed = false;
  if (!packed.append_filled(part.length, [&](ByteView to) { return !(failed = !media::read_exact(*source_, part.offset, to)); })) [[unlikely]] return failed ? ArchiveResult::ReadError : ArchiveResult::OutOfMemory;
  return unpack(compression, packed.view(), max_output, out) ? ArchiveResult::Ok : ArchiveResult::Damaged;
}

ArchiveResult MapArchive::open(UniquePointer<media::IByteSource> source) {
  kernel::ScopedMutex lock(mutex_);
  source_ = util::move(source);
  uint8_t start[kArchiveHeaderBytes];
  if (!source_ || !media::read_exact(*source_, 0, ByteView(start)) || !parse_archive_header(ConstByteView(start), &header_)) return ArchiveResult::NotAnArchive;
  const auto readable = [](Compression c) { return c == Compression::None || c == Compression::Gzip || c == Compression::Zstd; };
  const bool drawable = header_.type == TileType::Vector || header_.type == TileType::Png || header_.type == TileType::Jpeg || header_.type == TileType::Webp;
  if (!readable(header_.directories) || !readable(header_.contents) || !drawable) return ArchiveResult::Unsupported;
  ByteBuffer plain(allocator_);
  const ArchiveResult r = read(header_.root, header_.directories, kMaxDirectoryBytes, &plain);
  if (r != ArchiveResult::Ok) return r;
  return parse_directory(plain.view(), &root_) ? ArchiveResult::Ok : ArchiveResult::Damaged;
}

ArchiveResult MapArchive::leaf_of(const DirectoryEntry& entry, const Leaf** out) {
  if (entry.offset > header_.leaves.length || entry.length > header_.leaves.length - entry.offset) [[unlikely]] return ArchiveResult::Damaged;
  UniquePointer<Leaf>* oldest = nullptr;
  for (UniquePointer<Leaf>& l : leaves_.view()) {
    if (l->offset == entry.offset) {
      l->used = ++uses_;
      *out = l.get();
      return ArchiveResult::Ok;
    }
    if (!oldest || l->used < (*oldest)->used) oldest = &l;
  }
  ByteBuffer plain(allocator_);
  UniquePointer<Leaf> fresh = UniquePointer<Leaf>::make(allocator_, allocator_);
  const ArchiveResult r = read({header_.leaves.offset + entry.offset, entry.length}, header_.directories, kMaxDirectoryBytes, &plain);
  if (r != ArchiveResult::Ok) return r;
  if (!fresh) [[unlikely]] return ArchiveResult::OutOfMemory;
  fresh->offset = entry.offset;
  fresh->used = ++uses_;
  if (!parse_directory(plain.view(), &fresh->entries)) [[unlikely]] return ArchiveResult::Damaged;
  *out = fresh.get();
  if (leaves_.count() >= kKeptLeaves) *oldest = util::move(fresh);
  else if (!leaves_.push_back(util::move(fresh))) [[unlikely]] return ArchiveResult::OutOfMemory;
  return ArchiveResult::Ok;
}

ArchiveResult MapArchive::find(uint64_t number, DirectoryEntry* out) {
  const DirectoryEntry* e = find_entry(root_.view(), number);
  for (uint32_t depth = 0; e && e->run == 0; ++depth) {
    const Leaf* leaf = nullptr;
    const ArchiveResult r = depth == kMaxDepth ? ArchiveResult::Damaged : leaf_of(*e, &leaf);
    if (r != ArchiveResult::Ok) return r;
    e = find_entry(leaf->entries.view(), number);
  }
  if (!e) return ArchiveResult::Missing;
  *out = *e;
  return ArchiveResult::Ok;
}

// (a leaf that is looked through stays: fewer than kKeptLeaves others are read meanwhile, of those beneath it)
ArchiveResult MapArchive::find_next(ArrayView<const DirectoryEntry> entries, uint64_t number, uint32_t depth, uint64_t* out) {
  uint64_t low = 0, high = entries.size();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (entries[middle].tile <= number) low = middle + 1;
    else high = middle;
  }
  for (const DirectoryEntry& e : entries.dropped(low ? low - 1 : 0)) {
    if (e.run) {
      if (e.tile + e.run <= number) continue;
      *out = e.tile > number ? e.tile : number;
      return ArchiveResult::Ok;
    }
    const Leaf* leaf = nullptr;
    ArchiveResult r = depth == kMaxDepth ? ArchiveResult::Damaged : leaf_of(e, &leaf);
    if (r == ArchiveResult::Ok) r = find_next(leaf->entries.view(), number, depth + 1, out);
    if (r != ArchiveResult::Missing) return r;
  }
  return ArchiveResult::Missing;
}

ArchiveResult MapArchive::next_tile(uint64_t from, uint64_t* number) {
  kernel::ScopedMutex lock(mutex_);
  if (!source_) [[unlikely]] return ArchiveResult::Missing;
  return find_next(root_.view(), from, 0, number);
}

ArchiveResult MapArchive::read_tile(const TileId& tile, ByteBuffer* out) {
  out->clear();
  if (!tile.valid() || tile.zoom < header_.min_zoom || tile.zoom > header_.max_zoom) return ArchiveResult::Missing;
  ByteBuffer packed(allocator_);
  {
    kernel::ScopedMutex lock(mutex_);
    DirectoryEntry e;
    if (!source_) [[unlikely]] return ArchiveResult::Missing;
    ArchiveResult r = find(tile_number(tile), &e);
    if (r != ArchiveResult::Ok) return r;
    if (e.offset > header_.tiles.length || e.length > header_.tiles.length - e.offset || e.length > kMaxTileBytes) [[unlikely]] return ArchiveResult::Damaged;
    r = read({header_.tiles.offset + e.offset, e.length}, Compression::None, kMaxTileBytes, &packed);
    if (r != ArchiveResult::Ok) return r;
  }
  return unpack(header_.contents, packed.view(), kMaxTileBytes, out) ? ArchiveResult::Ok : ArchiveResult::Damaged;      // (others may read meanwhile)
}

bool MapArchive::has_tile(const TileId& tile) {
  if (!tile.valid() || tile.zoom < header_.min_zoom || tile.zoom > header_.max_zoom) return false;
  kernel::ScopedMutex lock(mutex_);
  DirectoryEntry e;
  return source_ && find(tile_number(tile), &e) == ArchiveResult::Ok;
}

ArchiveResult MapArchive::read_metadata(ByteBuffer* out) {
  kernel::ScopedMutex lock(mutex_);
  out->clear();
  if (!source_) [[unlikely]] return ArchiveResult::Missing;
  return header_.metadata.length ? read(header_.metadata, header_.directories, kMaxMetadataBytes, out) : ArchiveResult::Missing;
}

}  // namespace maps
