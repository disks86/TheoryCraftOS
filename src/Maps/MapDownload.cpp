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

#include "Maps/MapDownload.hpp"
#include "Ai/ModelDownload.hpp"
#include "Crypto/Crypto.hpp"
#include "Maps/MapCatalog.hpp"

namespace maps {

using filesystem::Status;

namespace {

constexpr uint64_t kRealProgress = 1u << 20;      // a connection that brought so much counts as a fresh start
constexpr uint64_t kHashPiece = 1u << 20, kMaxListBytes = 4u << 20, kMaxPointerBytes = 1024;
constexpr uint64_t kMaxMapBytes = uint64_t{1} << 40;
constexpr uint32_t kPauseSliceMs = 100;

struct Receiver {
  FileAppender& out;
  MapReporter& report;
  uint64_t total = 0;                        // of a whole map; 0: not known
  crypto::Hasher* hasher = nullptr;
  const AreaPlan* plan = nullptr;            // or the parts of an area
  uint64_t start = 0, position = 0;          // where the answer starts, and what came of it
  uint64_t size = 0;                         // of the new file
  Status status = Status::Ok;
  bool nonsense = false;
};

bool receive(void* context, ConstByteView bytes) {
  Receiver& r = *static_cast<Receiver*>(context);
  if (r.report.cancelled()) return false;
  const uint64_t at = r.start + r.position;
  r.position += bytes.size();
  const auto append = [&](ConstByteView piece) {
    r.status = r.out.append(piece);
    if (r.status == Status::Ok && r.hasher) r.hasher->update(piece);
    return r.status == Status::Ok;
  };
  if (r.plan) {
    const bool good = r.plan->sift(at, bytes, &r.size, append);
    r.nonsense = !good && r.status == Status::Ok;
    r.report.advance(r.size);
    return good;
  }
  // (a server that ignored the range sends everything: what is here is left out)
  if (at > r.size || (r.total && bytes.size() > r.total - at)) [[unlikely]] {
    r.nonsense = true;
    return false;
  }
  const uint64_t known = r.size - at;
  if (known < bytes.size()) {
    if (!append(bytes.dropped(known))) return false;
    r.size += bytes.size() - known;
    r.report.advance(r.size);
  }
  return true;
}

}  // namespace

bool MapDownload::pause(uint32_t attempt, MapReporter& report) {
  const uint32_t ms = attempt < 5 ? 1000u << attempt : 30000u;
  for (uint32_t waited = 0; waited < ms && !report.cancelled(); waited += kPauseSliceMs) store_.clock().sleep(kPauseSliceMs);
  return !report.cancelled();
}

MapResult MapDownload::fetch(StringView url, uint64_t limit, MapReporter& report, String* body) {
  for (uint32_t attempt = 0;; ++attempt) {
    if (report.cancelled()) return MapResult::Cancelled;
    uint32_t status = 0;
    const bool arrived = network_.fetch(url, limit, body, &status);
    if (arrived && status >= 200 && status < 300) return MapResult::Ok;
    (void)detail_.assign(network_.last_error());
    if (status && detail_.empty()) (void)(detail_.assign("the server answered ") && detail_.append_uint(status));
    if (status == 404 || status == 403 || status == 410) return MapResult::NotThere;
    if (attempt >= retries_) return status ? MapResult::ServerError : MapResult::NoConnection;
    if (!pause(attempt, report)) return MapResult::Cancelled;
  }
}

MapResult MapDownload::newest(String* url, String* version, MapReporter& report) {
  String list(store_.allocator());
  report.phase(MapPhase::Asking, 0, 0);
  const MapResult r = fetch(kBuildsUrl, kMaxListBytes, report, &list);
  return r != MapResult::Ok ? r : newest_build(store_.allocator(), list, url, version) ? MapResult::Ok : MapResult::ServerError;
}

MapResult MapDownload::run(MapRecord* record, MapProgress* progress) {
  MapReporter report(progress, store_.clock());
  detail_.clear();
  if (store_.size_of(record->file, ".pmtiles")) return MapResult::AlreadyThere;
  const bool region = record->origin == MapOrigin::Region || record->origin == MapOrigin::File;
  if (region && record->url.empty()) return MapResult::NotThere;
  MapResult r = region ? run_region(record, report) : run_area(record, report);
  // (what is here of it is worthless: the next time it begins anew)
  if (r == MapResult::Damaged && region) (void)store_.remove(record->file);
  if (r != MapResult::Ok) return r;
  r = store_.finish(*record);
  if (r == MapResult::Damaged || r == MapResult::NotAMap || r == MapResult::Unsupported) (void)store_.remove(record->file);
  if (r == MapResult::Ok) record->finished = true, record->have = record->bytes;
  return r;
}

MapResult MapDownload::run_region(MapRecord* record, MapReporter& report) {
  allocators::IAllocator& a = store_.allocator();
  String pointer_url(a), part(a);
  if (!store_.path_of(record->file, ".part", &part)) [[unlikely]] return MapResult::FileError;
  report.phase(MapPhase::Asking, 0, 0);
  uint64_t have = store_.size_of(record->file, ".part");
  if (checksum_url(record->url, &pointer_url)) {
    String text(a);
    ai::ModelManifest::Blob blob(a);
    const MapResult r = fetch(pointer_url, kMaxPointerBytes, report, &text);
    if (r == MapResult::Cancelled || r == MapResult::NoConnection) return r;
    // (a server that has no such lines keeps the file in another way: it comes without a checksum)
    if (r == MapResult::Ok && ai::parse_lfs_pointer(text, &blob) && blob.bytes && blob.bytes <= kMaxMapBytes) {
      if (!(record->digest == blob.digest.view())) have = 0;      // another file than the one that was begun
      record->bytes = blob.bytes;
      if (!record->digest.assign(blob.digest)) [[unlikely]] return MapResult::OutOfMemory;
    }
  }
  if (record->bytes && have > record->bytes) have = 0;
  if (record->digest.empty()) have = 0;      // (what is here may be of another one)
  if (record->bytes)
    if (const MapResult room = store_.room_for(record->bytes, record->bytes - have); room != MapResult::Ok) return room;
  if (!store_.save(*record)) return MapResult::FileError;

  crypto::Hasher hasher(crypto::HashKind::Sha256);
  FileAppender out(a);
  if (have) {
    UniquePointer<filesystem::IFile> file;
    ByteBuffer buffer(a);
    if (store_.files().open_file(part, filesystem::OpenMode::Read, &file) != Status::Ok) return MapResult::FileError;
    if (!buffer.put_zeros(kHashPiece)) [[unlikely]] return MapResult::OutOfMemory;
    report.phase(MapPhase::Checking, 0, have);
    for (uint64_t at = 0; at < have;) {
      uint64_t got = 0;
      if (report.cancelled()) return MapResult::Cancelled;
      const ByteView piece = buffer.writable_view().at_most(have - at);
      if (file->read(at, piece, &got) != Status::Ok || got == 0) [[unlikely]] return MapResult::FileError;
      hasher.update(piece.first(got));
      at += got;
      report.advance(at);
    }
  }
  if (const Status s = out.open(store_.files(), part, have); s != Status::Ok) [[unlikely]] return file_result(s);

  Receiver receiver{out, report, record->bytes, &hasher};
  receiver.size = have;
  for (uint32_t attempt = 0; record->bytes == 0 || receiver.size < record->bytes; ++attempt) {
    const uint64_t before = receiver.size;
    receiver.start = receiver.position = 0;
    report.phase(MapPhase::Downloading, before, record->bytes);
    const bool arrived = network_.download(record->url, before, 0, &receiver.start, &receive, &receiver, report.cancel_flag());
    const Status flushed = receiver.status == Status::Ok ? out.flush() : receiver.status;
    if (flushed != Status::Ok) [[unlikely]] return file_result(flushed);
    if (report.cancelled()) return MapResult::Cancelled;
    if (arrived && record->bytes == 0 && receiver.size) record->bytes = receiver.size;
    if (record->bytes && receiver.size == record->bytes) break;
    (void)detail_.assign(receiver.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (receiver.nonsense) return MapResult::ServerError;
    if (detail_.view().ends_with("404") || detail_.view().ends_with("403")) return MapResult::NotThere;
    if (receiver.size - before >= kRealProgress) attempt = 0;
    if (attempt >= retries_) return MapResult::NoConnection;
    if (!pause(attempt, report)) return MapResult::Cancelled;
  }
  if (record->digest.empty()) return MapResult::Ok;
  String digest(a);
  if (!ai::digest_text(hasher, &digest)) [[unlikely]] return MapResult::OutOfMemory;
  if (digest == record->digest.view()) return MapResult::Ok;
  (void)detail_.assign("the checksum is wrong");
  return MapResult::Damaged;
}

MapResult MapDownload::run_area(MapRecord* record, MapReporter& report) {
  allocators::IAllocator& a = store_.allocator();
  String part(a);
  if (!store_.path_of(record->file, ".part", &part)) [[unlikely]] return MapResult::FileError;
  AreaPlan plan(a);
  uint64_t have = store_.size_of(record->file, ".part");
  MapResult r = MapResult::NotThere;
  if (!record->url.empty()) r = plan.make(network_, record->url, record->area, record->max_zoom, report, &detail_);
  if (r == MapResult::NotThere) {      // (the maps of the world are kept for some days only: the newest is taken, from the beginning)
    have = 0;
    r = newest(&record->url, &record->version, report);
    if (r == MapResult::Ok) r = plan.make(network_, record->url, record->area, record->max_zoom, report, &detail_);
  }
  if (r != MapResult::Ok) return r;

  // What is here goes on only if it began in the same way.
  if (have > plan.bytes() || have < plan.head().size()) have = 0;
  if (have) {
    UniquePointer<filesystem::IFile> file;
    ByteBuffer begun(a);
    uint64_t got = 0;
    if (!begun.put_zeros(plan.head().size())) [[unlikely]] return MapResult::OutOfMemory;
    if (store_.files().open_file(part, filesystem::OpenMode::Read, &file) != Status::Ok || file->read(0, begun.writable_view(), &got) != Status::Ok || got != begun.size() || StringView(begun.view()) != StringView(plan.head())) have = 0;
  }
  record->bytes = plan.bytes();
  record->max_zoom = plan.max_zoom();
  if (const MapResult room = store_.room_for(plan.bytes(), plan.bytes() - have); room != MapResult::Ok) return room;
  if (!store_.save(*record)) return MapResult::FileError;
  FileAppender out(a);
  Status s = out.open(store_.files(), part, have);
  if (s == Status::Ok && have == 0) s = out.append(plan.head());
  if (s != Status::Ok) [[unlikely]] return file_result(s);

  Receiver receiver{out, report};
  receiver.plan = &plan;
  receiver.size = out.size();
  report.phase(MapPhase::Downloading, receiver.size, plan.bytes());
  for (uint32_t attempt = 0; receiver.size < plan.bytes();) {
    const uint64_t before = receiver.size;
    const FileRange next = plan.next(before);
    receiver.start = receiver.position = 0;
    const bool arrived = network_.download(record->url, next.offset, next.length, &receiver.start, &receive, &receiver, report.cancel_flag());
    if (receiver.status != Status::Ok) [[unlikely]] return file_result(receiver.status);
    if (report.cancelled()) break;
    if (arrived && receiver.size > before) {
      attempt = 0;
      continue;
    }
    if (s = out.flush(); s != Status::Ok) [[unlikely]] return file_result(s);
    (void)detail_.assign(receiver.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (receiver.nonsense) return MapResult::ServerError;
    if (detail_.view().ends_with("404") || detail_.view().ends_with("403")) return MapResult::NotThere;
    if (receiver.size - before >= kRealProgress) attempt = 0;
    if (attempt >= retries_) return MapResult::NoConnection;
    if (!pause(attempt++, report)) break;
  }
  if (s = out.flush(); s != Status::Ok) [[unlikely]] return file_result(s);
  return report.cancelled() ? MapResult::Cancelled : MapResult::Ok;
}

}  // namespace maps
