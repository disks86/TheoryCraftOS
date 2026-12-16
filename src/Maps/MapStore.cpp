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

#include "Maps/MapStore.hpp"
#include "Ai/Value.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "Desktop/FileByteSource.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Maps/MapCatalog.hpp"
#include "Maps/MapStyle.hpp"
#include "Maps/VectorTile.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace shared = desktop::appman;      // (the installers' helpers for folders and small files)
namespace layout = filesystem::layout;
using filesystem::OpenMode;
using filesystem::Status;

namespace {

constexpr uint64_t kWriteBuffer = 1u << 20, kMaxRecordBytes = 64u << 10, kSpareBytes = 16u << 20;
constexpr StringView kMap = ".pmtiles", kPart = ".part", kJson = ".json";
constexpr StringView kOrigins[] = {"file", "region", "area", "world"};

}  // namespace

StringView result_text(MapResult r) {
  switch (r) {
    case MapResult::Ok: return "Done.";
    case MapResult::Cancelled: return "Stopped. The download can go on later from where it is.";
    case MapResult::NoConnection: return "The server cannot be reached. Check the network connection and try again: the download goes on from where it is.";
    case MapResult::NotThere: return "The server does not have this map any more. Refresh the list of maps and try again.";
    case MapResult::ServerError: return "The server sent something unexpected. Try again later.";
    case MapResult::NotAMap: return "This is not a map in the PMTiles format (version 3).";
    case MapResult::Unsupported: return "The map is stored in a way that this version of Maps cannot draw.";
    case MapResult::NothingThere: return "There is no map of this area.";
    case MapResult::AreaTooLarge: return "The area is too large for this much detail. Choose less detail or a smaller area.";
    case MapResult::FileTooLarge: return "The map is larger than 4 GB, which the disk's file system cannot hold in one file. Choose less detail or a smaller area.";
    case MapResult::NotEnoughSpace: return "There is not enough free space on the disk for this map.";
    case MapResult::DiskFull: return "The disk is full. Make room and try again: the download goes on from where it is.";
    case MapResult::FileError: return "The disk reported an error.";
    case MapResult::Damaged: return "The map arrived damaged and was not kept. Try again.";
    case MapResult::AlreadyThere: return "This map is already here.";
    case MapResult::OutOfMemory: return "There is not enough memory.";
  }
  return "";
}

MapResult file_result(Status s) { return s == Status::Ok ? MapResult::Ok : s == Status::NoSpace ? MapResult::DiskFull : s == Status::OutOfMemory ? MapResult::OutOfMemory : MapResult::FileError; }

// ---- descriptions -------------------------------------------------------------------------------------------------------------------------------------

bool copy_record(const MapRecord& f, MapRecord* t) {
  t->origin = f.origin, t->bytes = f.bytes, t->area = f.area, t->max_zoom = f.max_zoom, t->finished = f.finished, t->have = f.have;
  return t->file.assign(f.file) && t->title.assign(f.title) && t->offer.assign(f.offer) && t->version.assign(f.version) && t->url.assign(f.url) && t->digest.assign(f.digest);
}

bool write_record(const MapRecord& r, String* out) {
  allocators::IAllocator& a = out->allocator();
  ai::Value v = ai::Value::object(a);
  bool ok = v.set_text("title", r.title) && v.set_text("origin", kOrigins[static_cast<uint32_t>(r.origin)]) && v.set_text("offer", r.offer) && v.set_text("version", r.version) && v.set_text("url", r.url) &&
            v.set_text("digest", r.digest) && v.set("bytes", ai::Value::integer(static_cast<int64_t>(r.bytes)));
  if (r.origin == MapOrigin::Area || r.origin == MapOrigin::World)
    ok = ok && v.set("west", ai::Value::number(r.area.west)) && v.set("south", ai::Value::number(r.area.south)) && v.set("east", ai::Value::number(r.area.east)) && v.set("north", ai::Value::number(r.area.north)) &&
         v.set("max_zoom", ai::Value::integer(r.max_zoom));
  out->clear();
  return ok && ai::write_json(v, ai::JsonStyle{2, false}, out);
}

bool parse_record(StringView text, StringView file, MapRecord* r) {
  const ai::Value v = ai::parse_json(r->file.allocator(), text);
  if (!v.is_object() || !plain_name(file)) return false;
  r->origin = MapOrigin::File;
  for (uint32_t i = 0; i < 4; ++i)
    if (v.get("origin").as_text() == kOrigins[i]) r->origin = static_cast<MapOrigin>(i);
  const int64_t bytes = v.get("bytes").as_int(), zoom = v.get("max_zoom").as_int();
  r->bytes = bytes > 0 ? static_cast<uint64_t>(bytes) : 0;
  r->max_zoom = zoom > 0 && zoom <= kMaxZoom ? static_cast<uint32_t>(zoom) : 0;
  const auto within = [&](StringView key, double limit) {
    const double d = v.get(key).as_number();
    return d >= -limit && d <= limit ? d : 0.0;
  };
  r->area = {within("west", 180), within("south", 90), within("east", 180), within("north", 90)};
  const StringView title = v.get("title").as_text();
  const StringView url = v.get("url").as_text();
  return r->file.assign(file) && r->title.assign(title.empty() ? file : title) && r->offer.assign(v.get("offer").as_text()) && r->version.assign(v.get("version").as_text()) &&
         r->url.assign(url.starts_with("https://") ? url : StringView()) && r->digest.assign(v.get("digest").as_text());
}

// ---- writing --------------------------------------------------------------------------------------------------------------------------------------------

Status FileAppender::open(filesystem::IFileSystem& files, StringView path, uint64_t keep) {
  buffer_.clear();
  file_ = UniquePointer<filesystem::IFile>();
  Status s = files.open_file(path, OpenMode::CreateOrOpen, &file_);
  if (s == Status::Ok && file_->size() != keep) s = file_->resize(keep);
  written_ = keep;
  return s;
}

Status FileAppender::append(ConstByteView bytes) {
  while (!bytes.empty()) {
    const ConstByteView piece = bytes.at_most(kWriteBuffer - buffer_.size());
    if (!buffer_.append(piece)) [[unlikely]] return Status::OutOfMemory;
    bytes = bytes.dropped(piece.size());
    if (buffer_.size() < kWriteBuffer) break;
    const Status s = write_buffer();
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

Status FileAppender::write_buffer() {
  if (!file_) [[unlikely]] return Status::InvalidArgument;
  ConstByteView left = buffer_.view();
  Status s = Status::Ok;
  while (!left.empty() && s == Status::Ok) {
    uint64_t done = 0;
    s = file_->write(written_, left, &done);
    if (s == Status::Ok && done == 0) [[unlikely]] s = Status::IoError;
    written_ += done;
    left = left.dropped(done);
  }
  buffer_.clear();      // (after a failure what was not written is gone: size() says what is in the file)
  return s;
}

Status FileAppender::flush() {
  const Status s = write_buffer();
  return s == Status::Ok ? file_->flush() : s;
}

// ---- the folder -----------------------------------------------------------------------------------------------------------------------------------------

bool MapStore::path_of(StringView file, StringView ending, String* out) const {
  return plain_name(file) && out->assign(layout::kMapsFolder) && out->push_back('/') && out->append(file) && out->append(ending);
}

uint64_t MapStore::size_of(StringView file, StringView ending) const {
  String path(allocator_);
  filesystem::DirectoryEntry entry;
  return path_of(file, ending, &path) && files_.stat(path, &entry) == Status::Ok && entry.type == filesystem::NodeType::File ? entry.size : 0;
}

bool MapStore::list(MapRecords* out) const {
  out->clear();
  UniquePointer<filesystem::IDirectory> folder;
  if (files_.open_directory(layout::kMapsFolder, &folder) != Status::Ok) return true;      // (nothing was downloaded yet)
  filesystem::DirectoryEntry entry;
  while (folder->next(&entry) == Status::Ok) {
    const StringView name = entry.name;
    const bool map = name.ends_with(kMap), part = name.ends_with(kPart);
    if (entry.type != filesystem::NodeType::File || (!map && !part)) continue;
    const StringView file = name.without_suffix(map ? kMap.size() : kPart.size());
    if (!plain_name(file)) continue;
    UniquePointer<MapRecord> r = UniquePointer<MapRecord>::make(allocator_, allocator_);
    String path(allocator_), text(allocator_);
    if (!r || !path_of(file, kJson, &path)) [[unlikely]] return false;
    if (!shared::read_text_file(files_, allocator_, path, kMaxRecordBytes, &text) || !parse_record(text, file, r.get())) {
      if (part) continue;      // (nobody knows what it was to become)
      if (!r->file.assign(file) || !r->title.assign(file)) [[unlikely]] return false;
    }
    r->finished = map;
    r->have = entry.size;
    if (map) r->bytes = entry.size;
    if (!out->push_back(util::move(r))) [[unlikely]] return false;
  }
  proofing::sort_in_place(out->view(), [](const UniquePointer<MapRecord>& a, const UniquePointer<MapRecord>& b) {
    const int order = a->title.view().compare(b->title);
    return order != 0 ? order < 0 : a->file.view() < b->file.view();
  });
  return true;
}

ArchiveResult MapStore::open(StringView file, SharedPointer<MapArchive>* out) const {
  String path(allocator_);
  UniquePointer<filesystem::IFile> handle;
  if (!path_of(file, kMap, &path)) [[unlikely]] return ArchiveResult::Missing;
  if (files_.open_file(path, OpenMode::Read, &handle) != Status::Ok) return ArchiveResult::ReadError;
  SharedPointer<MapArchive> archive = SharedPointer<MapArchive>::make(allocator_, allocator_);
  UniquePointer<media::IByteSource> source = UniquePointer<media::IByteSource>::make_as<desktop::FileByteSource>(allocator_, util::move(handle));
  if (!archive || !source) [[unlikely]] return ArchiveResult::OutOfMemory;
  const ArchiveResult r = archive->open(util::move(source));
  if (r == ArchiveResult::Ok) *out = archive;
  return r;
}

bool MapStore::save(const MapRecord& record) {
  String path(allocator_), text(allocator_);
  return shared::make_folders(files_, layout::kMapsFolder) && path_of(record.file, kJson, &path) && write_record(record, &text) && shared::write_text_file(files_, path, text);
}

MapResult MapStore::finish(const MapRecord& record) {
  String from(allocator_), to(allocator_);
  if (!path_of(record.file, kPart, &from) || !path_of(record.file, kMap, &to)) [[unlikely]] return MapResult::OutOfMemory;
  MapResult result = MapResult::Ok;
  {
    UniquePointer<filesystem::IFile> handle;
    if (files_.open_file(from, OpenMode::Read, &handle) != Status::Ok) [[unlikely]] return MapResult::FileError;
    MapArchive archive(allocator_);
    UniquePointer<media::IByteSource> source = UniquePointer<media::IByteSource>::make_as<desktop::FileByteSource>(allocator_, util::move(handle));
    if (!source) [[unlikely]] return MapResult::OutOfMemory;
    const ArchiveResult r = archive.open(util::move(source));
    result = r == ArchiveResult::OutOfMemory  ? MapResult::OutOfMemory
             : r == ArchiveResult::ReadError  ? MapResult::FileError
             : r == ArchiveResult::Unsupported ? MapResult::Unsupported
             : r == ArchiveResult::Damaged    ? MapResult::Damaged
             : r != ArchiveResult::Ok         ? MapResult::NotAMap
             : !drawable(archive)             ? MapResult::Unsupported
                                              : MapResult::Ok;
  }
  if (result != MapResult::Ok) return result;
  if (!save(record)) [[unlikely]] return MapResult::FileError;
  return file_result(files_.rename(from, to));
}

bool MapStore::remove(StringView file) {
  String path(allocator_);
  static constexpr StringView kEndings[] = {kMap, kPart, kJson};      // (the description last: without it the rest is nothing)
  for (const StringView ending : kEndings) {
    if (!path_of(file, ending, &path)) [[unlikely]] return false;
    const Status s = files_.remove(path);
    if (s != Status::Ok && s != Status::NotFound) return false;
  }
  return true;
}

MapResult MapStore::room_for(uint64_t size, uint64_t bytes) const {
  const filesystem::FileSystemInfo info = files_.info_at(layout::kMapsFolder);
  if (size > UINT32_MAX && StringView(info.type_name).starts_with("FAT")) return MapResult::FileTooLarge;
  return info.free_bytes && (info.free_bytes < kSpareBytes || info.free_bytes - kSpareBytes < bytes) ? MapResult::NotEnoughSpace : MapResult::Ok;
}

MapResult MapStore::import_file(StringView path, MapRecord* r, MapProgress* progress) {
  MapReporter report(progress, clock_);
  const uint64_t slash = path.rfind('/');
  const StringView full = slash == StringView::npos ? path : path.without_prefix(slash + 1);
  const StringView stem = full.ends_with(kMap) ? full.without_suffix(kMap.size()) : full;
  r->origin = MapOrigin::File;
  r->file.clear();
  for (const char c : stem.first(stem.size() < 80 ? stem.size() : 80).chars()) {      // (into a name that is good here)
    if (!r->file.push_back((c == '.' && r->file.empty()) || !plain_letter(c) ? '_' : c)) [[unlikely]] return MapResult::OutOfMemory;
  }
  if (r->file.empty() && !r->file.assign("map")) [[unlikely]] return MapResult::OutOfMemory;
  if (size_of(r->file, kMap)) return MapResult::AlreadyThere;
  UniquePointer<filesystem::IFile> source;
  if (files_.open_file(path, OpenMode::Read, &source) != Status::Ok) return MapResult::FileError;
  const uint64_t size = source->size();
  uint8_t start[kArchiveHeaderBytes];
  uint64_t got = 0;
  ArchiveHeader header;
  if (source->read(0, ByteView(start), &got) != Status::Ok) return MapResult::FileError;
  if (got != sizeof(start) || !parse_archive_header(ConstByteView(start), &header)) return MapResult::NotAMap;
  if (const MapResult room = room_for(size, size); room != MapResult::Ok) return room;
  r->bytes = size;
  if (!r->title.assign(stem)) [[unlikely]] return MapResult::OutOfMemory;
  String part(allocator_);
  if (!save(*r) || !path_of(r->file, kPart, &part)) return MapResult::FileError;
  MapResult result = MapResult::Ok;
  {
    FileAppender out(allocator_);
    ByteBuffer buffer(allocator_);
    Status s = out.open(files_, part, 0);
    if (!buffer.put_zeros(kWriteBuffer)) [[unlikely]] s = Status::OutOfMemory;
    report.phase(MapPhase::Copying, 0, size);
    while (s == Status::Ok && out.size() < size) {
      if (report.cancelled()) {
        result = MapResult::Cancelled;
        break;
      }
      const ByteView piece = buffer.writable_view().at_most(size - out.size());
      s = source->read(out.size(), piece, &got);
      if (s == Status::Ok && got == 0) s = Status::IoError;
      if (s == Status::Ok) s = out.append(piece.first(got));
      report.advance(out.size());
    }
    if (s == Status::Ok && result == MapResult::Ok) s = out.flush();
    if (result == MapResult::Ok) result = file_result(s);
  }
  if (result == MapResult::Ok) result = finish(*r);
  if (result != MapResult::Ok) (void)remove(r->file);      // (a copy begins again)
  return result;
}

// ---- what is in a map ---------------------------------------------------------------------------------------------------------------------------------

bool drawable(MapArchive& archive) {
  if (archive.header().type != TileType::Vector) return true;
  ByteBuffer bytes(archive.allocator());
  uint64_t number = first_number(archive.header().min_zoom);
  // The first tiles say it: those of the whole world, or of the area.
  for (uint32_t tries = 0; tries < 64 && archive.next_tile(number, &number) == ArchiveResult::Ok; ++tries, ++number) {
    TileId id;
    VectorTile tile(archive.allocator());
    if (!tile_at(number, &id) || archive.read_tile(id, &bytes) != ArchiveResult::Ok || !tile.parse(bytes.view())) continue;
    for (const UniquePointer<TileLayer>& layer : tile.layers())
      if (known_layer(layer->name)) return true;
  }
  return false;
}

}  // namespace maps
