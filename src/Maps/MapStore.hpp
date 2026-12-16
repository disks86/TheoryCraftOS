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

// Where the maps are kept: /AppStore/Maps (docs/FileSystemLayout.md). A map is <file>.pmtiles with <file>.json beside it that says what it is (MapRecord).
// While it is being downloaded it is <file>.part: the .json is there from the beginning, so that a download that stopped can go on later. A .pmtiles file the
// user put there without a description is a map as well.
//
// What the files say is checked like anything from outside. The functions may be called from several threads, but only one at a time may download or import.
#pragma once
#include <stdint.h>
#include "Ai/ModelStore.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Maps/MapArchive.hpp"
#include "Maps/TileMath.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace maps {

// How far a download is, shared with the thread that shows it, and the clock: the assistant's.
using MapProgress = ai::ModelProgress;
using MapPhase = ai::ModelPhase;
using MapReporter = ai::ProgressReporter;
using MapClock = ai::ModelClock;

// What stopped a download or an import, or Ok. result_text() says it to the user.
enum class MapResult : uint8_t {
  Ok,
  Cancelled,
  NoConnection,
  NotThere,          // the server does not have it (any more)
  ServerError,       // its answer makes no sense, or it says it has trouble
  NotAMap,
  Unsupported,       // a map this system cannot draw
  NothingThere,      // no tiles in the area
  AreaTooLarge,
  FileTooLarge,      // for the file system
  NotEnoughSpace,    // found out before it began
  DiskFull,
  FileError,
  Damaged,           // the checksum is wrong, or the file makes no sense
  AlreadyThere,
  OutOfMemory,
};
// Plain words: what happened and what to do about it.
StringView result_text(MapResult result);
MapResult file_result(filesystem::Status status);

enum class MapOrigin : uint8_t { File, Region, Area, World };      // a file of the user's, a map of the catalog, a part of the map of the world, an overview of it

struct MapRecord {
  explicit MapRecord(allocators::IAllocator& a) : file(a), title(a), offer(a), version(a), url(a), digest(a) {}
  String file;                 // its name without the ending: "hawaii_2025-12" (plain_name)
  String title;                // "Hawaii"
  MapOrigin origin = MapOrigin::File;
  String offer;                // Region: MapOffer::id
  String version;
  String url, digest;          // where it is from; "sha256:..." if the server says
  uint64_t bytes = 0;          // of the whole file; 0: not known
  GeoBounds area;              // Area, World: what was asked for
  uint32_t max_zoom = 0;
  // Found out, not written down.
  bool finished = false;
  uint64_t have = 0;           // bytes that are here
};
using MapRecords = List<UniquePointer<MapRecord>>;
[[nodiscard]] bool copy_record(const MapRecord& from, MapRecord* to);
[[nodiscard]] bool write_record(const MapRecord& record, String* out);
// False if the text is not a description or memory ran out; `file` is the name it was found under.
[[nodiscard]] bool parse_record(StringView text, StringView file, MapRecord* out);

// Appends to a file through a buffer.
class FileAppender {
 public:
  explicit FileAppender(allocators::IAllocator& allocator) : buffer_(allocator) {}
  [[nodiscard]] filesystem::Status open(filesystem::IFileSystem& files, StringView path, uint64_t keep);      // the first `keep` bytes stay
  [[nodiscard]] filesystem::Status append(ConstByteView bytes);
  // Writes what is in the buffer and pushes it to the medium.
  [[nodiscard]] filesystem::Status flush();
  uint64_t size() const { return written_ + buffer_.size(); }

 private:
  filesystem::Status write_buffer();
  ByteBuffer buffer_;
  UniquePointer<filesystem::IFile> file_;
  uint64_t written_ = 0;
};

class MapStore {
 public:
  MapStore(allocators::IAllocator& allocator, filesystem::IFileSystem& files, const MapClock& clock = {}) : allocator_(allocator), files_(files), clock_(clock) {}
  allocators::IAllocator& allocator() const { return allocator_; }
  filesystem::IFileSystem& files() const { return files_; }
  const MapClock& clock() const { return clock_; }

  // Everything that is here, finished or not, in the order of their titles.
  [[nodiscard]] bool list(MapRecords* out) const;
  [[nodiscard]] bool path_of(StringView file, StringView ending, String* out) const;      // ".pmtiles", ".part", ".json"
  [[nodiscard]] ArchiveResult open(StringView file, SharedPointer<MapArchive>* out) const;
  uint64_t size_of(StringView file, StringView ending) const;      // 0: there is none
  [[nodiscard]] bool save(const MapRecord& record);
  // Turns the .part file into the map, once it was seen to be one.
  [[nodiscard]] MapResult finish(const MapRecord& record);
  // False while the map is open somewhere, or if the disk refused.
  bool remove(StringView file);
  // Whether there is room for `bytes` more in one file of `size` bytes. Ok, NotEnoughSpace or FileTooLarge.
  [[nodiscard]] MapResult room_for(uint64_t size, uint64_t bytes) const;
  // Copies a .pmtiles file of the user's. `record` is filled in.
  [[nodiscard]] MapResult import_file(StringView path, MapRecord* record, MapProgress* progress);

 private:
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem& files_;
  MapClock clock_;
};

// Whether there is anything in the map this system can draw: a picture, or vectors with layers it knows.
[[nodiscard]] bool drawable(MapArchive& archive);

}  // namespace maps
