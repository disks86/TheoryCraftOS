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

// A map in one file: a PMTiles archive, version 3 (https://github.com/protomaps/PMTiles, spec/v3). It has a header of 127 bytes, a root directory, a JSON
// description, more directories ("leaves") and the tiles. A directory lists runs of tile numbers (TileMath.hpp) with where their bytes are; an entry with a run
// of 0 is for a leaf. The whole file is never in memory: a tile is found with one or two small reads.
//
// Everything in the file is checked as it is read: a damaged one gives Damaged or Missing for the tiles concerned, nothing worse.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Kernel/Sync.hpp"
#include "Maps/TileMath.hpp"
#include "Media/ByteSource.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace maps {

constexpr uint32_t kArchiveHeaderBytes = 127;
constexpr uint32_t kMaxRootBytes = 16384 - kArchiveHeaderBytes;      // of the root directory: header and root are read in one go

enum class Compression : uint8_t { Unknown = 0, None = 1, Gzip = 2, Brotli = 3, Zstd = 4 };
enum class TileType : uint8_t { Unknown = 0, Vector = 1, Png = 2, Jpeg = 3, Webp = 4, Avif = 5, MapLibre = 6 };

struct FileRange {
  uint64_t offset = 0, length = 0;
  uint64_t end() const { return offset + length; }
};

struct ArchiveHeader {
  FileRange root, metadata, leaves, tiles;
  uint64_t addressed_tiles = 0, tile_entries = 0, tile_contents = 0;      // 0: not known
  bool clustered = false;                                                 // the tiles lie in the order of their numbers
  Compression directories = Compression::None, contents = Compression::None;
  TileType type = TileType::Unknown;
  uint8_t min_zoom = 0, max_zoom = 0, center_zoom = 0;
  GeoBounds bounds;
  GeoPoint center;
};
// False if it is not the start of a version 3 archive, or its ranges and zooms make no sense.
[[nodiscard]] bool parse_archive_header(ConstByteView bytes, ArchiveHeader* out);
[[nodiscard]] bool write_archive_header(const ArchiveHeader& header, ByteBuffer* out);

struct DirectoryEntry {
  uint64_t tile = 0;         // the first tile's number
  uint64_t offset = 0;       // from the start of the tiles, or (run 0) of the leaves
  uint32_t length = 0, run = 0;
};
static_assert(sizeof(DirectoryEntry) == 24, "directories hold millions of these");

// An uncompressed directory. False if it is damaged or memory ran out.
[[nodiscard]] bool parse_directory(ConstByteView bytes, List<DirectoryEntry>* out);
[[nodiscard]] bool write_directory(ArrayView<const DirectoryEntry> entries, ByteBuffer* out);      // appends
// The entry that covers the tile, or the leaf it would be in; null if there is neither.
[[nodiscard]] const DirectoryEntry* find_entry(ArrayView<const DirectoryEntry> entries, uint64_t tile);

// Undoes a compression of the file, replacing *out. False for damaged data, more than `max_output` bytes, and Brotli, for which the system has no decoder.
[[nodiscard]] bool unpack(Compression compression, ConstByteView bytes, uint64_t max_output, ByteBuffer* out);

enum class ArchiveResult : uint8_t {
  Ok,
  Missing,        // the map has no such tile
  Damaged,
  ReadError,      // the disk failed
  OutOfMemory,
  NotAnArchive,   // open(): not a PMTiles file of version 3
  Unsupported,    // open(): compressed or drawn in a way this system cannot read
};

class MapArchive {
 public:
  static constexpr uint64_t kMaxDirectoryBytes = 16u << 20, kMaxTileBytes = 32u << 20, kMaxMetadataBytes = 16u << 20;

  explicit MapArchive(allocators::IAllocator& allocator) : allocator_(allocator), root_(allocator), leaves_(allocator) {}

  [[nodiscard]] ArchiveResult open(UniquePointer<media::IByteSource> source);
  const ArchiveHeader& header() const { return header_; }
  allocators::IAllocator& allocator() const { return allocator_; }
  // The tile as the map's maker wrote it, uncompressed. May be called from several threads at once.
  [[nodiscard]] ArchiveResult read_tile(const TileId& tile, ByteBuffer* out);
  // Whether there is such a tile.
  [[nodiscard]] bool has_tile(const TileId& tile);
  // The first tile there is with this number (TileMath.hpp) or a higher one. Missing: there is none.
  [[nodiscard]] ArchiveResult next_tile(uint64_t from, uint64_t* number);
  // The JSON description.
  [[nodiscard]] ArchiveResult read_metadata(ByteBuffer* out);

 private:
  struct Leaf {
    explicit Leaf(allocators::IAllocator& a) : entries(a) {}
    uint64_t offset = 0, used = 0;
    List<DirectoryEntry> entries;
  };
  static constexpr uint32_t kKeptLeaves = 32, kMaxDepth = 3;

  ArchiveResult read(const FileRange& part, Compression compression, uint64_t max_output, ByteBuffer* out);
  // (with the lock held)
  ArchiveResult leaf_of(const DirectoryEntry& entry, const Leaf** out);
  ArchiveResult find(uint64_t number, DirectoryEntry* out);
  ArchiveResult find_next(ArrayView<const DirectoryEntry> entries, uint64_t number, uint32_t depth, uint64_t* out);

  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;      // the source and the leaves
  UniquePointer<media::IByteSource> source_;
  ArchiveHeader header_;
  List<DirectoryEntry> root_;
  List<UniquePointer<Leaf>> leaves_;      // the ones used last
  uint64_t uses_ = 0;
};

}  // namespace maps
