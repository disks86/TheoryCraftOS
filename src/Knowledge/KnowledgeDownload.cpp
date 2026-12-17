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

#include "Knowledge/KnowledgeDownload.hpp"
#include "Crypto/Crypto.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

using filesystem::Status;
using State = KnowledgeStore::State;

namespace {

constexpr uint64_t kRealProgress = 1u << 20;      // a connection that brought so much counts as a fresh start
constexpr uint64_t kHashPiece = 1u << 20, kMaxListBytes = 4u << 20;
constexpr uint64_t kMaxDescriptionBytes = 16u << 20;      // (it has a checksum for every 4 MiB or so of the archive)
constexpr uint64_t kMaxArchiveBytes = uint64_t{1} << 40;
constexpr uint32_t kPauseSliceMs = 100;

struct Receiver {
  ArchiveAppender& out;
  Reporter& report;
  crypto::Hasher& hasher;
  uint64_t total = 0;                        // 0: not known
  uint64_t size = 0;                         // what is here
  uint64_t start = 0, position = 0;          // where the answer starts, and what came of it
  Status status = Status::Ok;
  bool nonsense = false;
};

bool receive(void* context, ConstByteView bytes) {
  Receiver& r = *static_cast<Receiver*>(context);
  if (r.report.cancelled()) return false;
  const uint64_t at = r.start + r.position;
  r.position += bytes.size();
  // (a server that ignored the range sends everything: what is here is left out)
  if (at > r.size || (r.total && (at > r.total || bytes.size() > r.total - at)) || bytes.size() > kMaxArchiveBytes - at) [[unlikely]] {
    r.nonsense = true;
    return false;
  }
  const uint64_t known = r.size - at;
  if (known >= bytes.size()) return true;
  const ConstByteView piece = bytes.dropped(known);
  r.status = r.out.append(piece);
  if (r.status != Status::Ok) [[unlikely]] return false;
  r.hasher.update(piece);
  r.size += piece.size();
  r.report.advance(r.size);
  return true;
}

}  // namespace

bool KnowledgeDownload::pause(uint32_t attempt, Reporter& report) {
  const uint32_t ms = attempt < 5 ? 1000u << attempt : 30000u;
  for (uint32_t waited = 0; waited < ms && !report.cancelled(); waited += kPauseSliceMs) store_.clock().sleep(kPauseSliceMs);
  return !report.cancelled();
}

Result KnowledgeDownload::fetch(StringView url, uint64_t limit, Reporter& report, String* body) {
  for (uint32_t attempt = 0;; ++attempt) {
    if (report.cancelled()) return Result::Cancelled;
    uint32_t status = 0;
    const bool arrived = network_.fetch(url, limit, body, &status);
    if (arrived && status >= 200 && status < 300) return Result::Ok;
    (void)detail_.assign(network_.last_error());
    if (status && detail_.empty()) (void)(detail_.assign("the server answered ") && detail_.append_uint(status));
    if (status == 404 || status == 403 || status == 410) return Result::NotThere;
    if (attempt >= retries_) return status ? Result::ServerError : Result::NoConnection;
    if (!pause(attempt, report)) return Result::Cancelled;
  }
}

Result KnowledgeDownload::newest(StringView id, BookOffer* out, Reporter& report) {
  allocators::IAllocator& a = store_.allocator();
  String url(a), body(a);
  BookOffers offers(a);
  if (id.empty()) return Result::NotThere;
  if (!library_versions_url(id, &url)) [[unlikely]] return Result::OutOfMemory;
  const Result r = fetch(url, kMaxListBytes, report, &body);
  if (r != Result::Ok) return r;
  if (!parse_library(a, body, &offers)) return Result::ServerError;
  const BookOffer* best = nullptr;
  for (const UniquePointer<BookOffer>& o : offers.view())
    if (o->id == id && (!best || best->version.view() < o->version.view())) best = o.get();
  if (!best) return Result::NotThere;
  return copy_offer(*best, out) ? Result::Ok : Result::OutOfMemory;
}

Result KnowledgeDownload::run(KnowledgeRecord* record, Progress* progress) {
  Reporter report(progress, store_.clock());
  detail_.clear();
  if (store_.size_of(record->file, State::Finished)) return Result::AlreadyThere;
  if (record->url.empty()) return Result::NotThere;
  if (const Status s = store_.undo_finish(record->file); s != Status::Ok) [[unlikely]] return file_result(s);
  Result r = fetch_archive(record, report);
  if (r == Result::Ok) r = store_.finish(*record);
  // (what is here of it is worthless: the next time it begins anew)
  if (r == Result::Damaged || r == Result::NotAnArchive || r == Result::Unsupported) (void)store_.remove(record->file);
  if (r == Result::Ok) record->finished = true, record->have = record->bytes;
  return r;
}

// Asks for the size and the checksum, and finds out how much of what is here can be used.
Result KnowledgeDownload::describe(KnowledgeRecord* record, Reporter& report, uint64_t* have) {
  allocators::IAllocator& a = store_.allocator();
  report.phase(Phase::Asking, 0, 0);
  String url(a), text(a), digest(a);
  for (bool again = false;; again = true) {
    if (!url.assign(record->url) || !url.append(".meta4")) [[unlikely]] return Result::OutOfMemory;
    Result r = fetch(url, kMaxDescriptionBytes, report, &text);
    if (r == Result::Cancelled || r == Result::NoConnection) return r;
    *have = store_.size_of(record->file, State::Unfinished);
    uint64_t bytes = 0;
    if (r == Result::Ok && parse_metalink(text, &bytes, &digest) && bytes <= kMaxArchiveBytes) {
      if (!(record->digest == digest.view())) *have = 0;      // another file than the one that was begun
      record->bytes = bytes;
      return record->digest.assign(digest) ? Result::Ok : Result::OutOfMemory;
    }
    // A server in trouble says nothing about the file: what is here of it, and its checksum, are kept for the next time.
    if (r != Result::NotThere && (*have || !record->digest.empty())) return Result::ServerError;
    if (r != Result::NotThere || again) {      // (a server without such descriptions: it comes without a checksum, and what is here may be of another one)
      *have = 0;
      record->bytes = 0;
      record->digest.clear();
      return Result::Ok;
    }
    // Old versions go when a new one is made.
    BookOffer offer(a);
    StringView id, version;
    if (record->offer.empty() && split_name(record->file, &id, &version) && !record->offer.assign(id)) [[unlikely]] return Result::OutOfMemory;
    r = newest(record->offer, &offer, report);
    if (r == Result::NoConnection || r == Result::Cancelled || r == Result::OutOfMemory || (r == Result::ServerError && *have)) return r;
    if (r != Result::Ok || offer.url == record->url.view()) continue;
    (void)store_.remove(record->file);
    if (!record->file.assign(offer.id) || !record->file.push_back('_') || !record->file.append(offer.version) || !record->version.assign(offer.version) || !record->url.assign(offer.url)) [[unlikely]] return Result::OutOfMemory;
    if (renamed_) renamed_(renamed_context_, record->file);
    if (store_.size_of(record->file, State::Finished)) return Result::AlreadyThere;
  }
}

Result KnowledgeDownload::hash_what_is_here(const KnowledgeRecord& record, uint64_t have, crypto::Hasher* hasher, Reporter& report) {
  if (have == 0) return Result::Ok;
  UniquePointer<media::IByteSource> source;
  ByteBuffer buffer(store_.allocator());
  if (store_.open_source(record.file, State::Unfinished, &source) != Status::Ok) [[unlikely]] return Result::FileError;
  if (!buffer.append_unwritten(kHashPiece)) [[unlikely]] return Result::OutOfMemory;
  report.phase(Phase::Checking, 0, have);
  for (uint64_t at = 0; at < have;) {
    if (report.cancelled()) return Result::Cancelled;
    const ByteView piece = buffer.writable_view().at_most(have - at);
    if (!media::read_exact(*source, at, piece)) [[unlikely]] return Result::FileError;
    hasher->update(piece);
    at += piece.size();
    report.advance(at);
  }
  return Result::Ok;
}

Result KnowledgeDownload::fetch_archive(KnowledgeRecord* record, Reporter& report) {
  uint64_t have = 0;
  if (const Result r = describe(record, report, &have); r != Result::Ok) return r;
  if (record->bytes && have > record->bytes) have = 0;
  // (what is here stays in files of the size it was begun with)
  if (have == 0) record->part_bytes = store_.parts_for(record->bytes);
  if (record->bytes)
    if (const Result room = store_.room_for(record->bytes - have); room != Result::Ok) return room;
  if (!store_.save(*record)) return Result::FileError;

  crypto::Hasher hasher(crypto::HashKind::Sha256);
  if (const Result r = hash_what_is_here(*record, have, &hasher, report); r != Result::Ok) return r;
  ArchiveAppender out(store_);
  if (const Status s = out.open(*record, have); s != Status::Ok) [[unlikely]] return file_result(s);

  Receiver receiver{out, report, hasher, record->bytes, have};
  for (uint32_t attempt = 0; record->bytes == 0 || receiver.size < record->bytes; ++attempt) {
    const uint64_t before = receiver.size;
    receiver.start = receiver.position = 0;
    report.phase(Phase::Downloading, before, record->bytes);
    const bool arrived = network_.download(record->url, before, 0, &receiver.start, &receive, &receiver, report.cancel_flag());
    const Status flushed = receiver.status == Status::Ok ? out.flush() : receiver.status;
    if (flushed != Status::Ok) [[unlikely]] return file_result(flushed);
    if (report.cancelled()) return Result::Cancelled;
    if (arrived && record->bytes == 0 && receiver.size) record->bytes = receiver.size;
    if (record->bytes && receiver.size == record->bytes) break;
    (void)detail_.assign(receiver.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (receiver.nonsense) return Result::ServerError;
    if (detail_.view().ends_with("404") || detail_.view().ends_with("403")) return Result::NotThere;
    if (receiver.size - before >= kRealProgress) attempt = 0;
    if (attempt >= retries_) return Result::NoConnection;
    if (!pause(attempt, report)) return Result::Cancelled;
  }
  if (record->digest.empty()) return Result::Ok;
  String digest(store_.allocator());
  if (!ai::digest_text(hasher, &digest)) [[unlikely]] return Result::OutOfMemory;
  if (digest == record->digest.view()) return Result::Ok;
  (void)detail_.assign("the checksum is wrong");
  return Result::Damaged;
}

}  // namespace knowledge
