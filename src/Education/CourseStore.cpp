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
#include "Education/CourseStore.hpp"
#include "Crypto/Crypto.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace shared = desktop::appman;
namespace layout = filesystem::layout;
using filesystem::Status;

namespace {

constexpr uint64_t kMaxListBytes = 512u << 20, kMaxIndexBytes = uint64_t{4} << 30, kMaxFileBytes = uint64_t{64} << 30;
constexpr uint64_t kSmall = 1u << 20;                // a file so small is fetched in one go
constexpr uint64_t kPiece = 1u << 20, kRealProgress = 1u << 20, kSpare = 32u << 20;
constexpr uint32_t kPauseSliceMs = 100;

// Bytes as the number a file is called by.
Id id_of(crypto::Hasher& hasher) {
  uint8_t digest[16];
  hasher.finish(digest);
  Id id;
  for (uint32_t i = 0; i < 8; ++i) id.high = id.high << 8 | digest[i], id.low = id.low << 8 | digest[i + 8];
  return id;
}

// "<32 digits>.<ending>"
bool parse_name(StringView name, Id* md5, FileType* type) {
  const uint64_t dot = name.find('.');
  return dot == 32 && parse_id(name.first(dot), md5) && parse_ending(name.without_prefix(dot + 1), type);
}

bool part_path(const Id& md5, FileType type, String* out) {
  return out->assign(layout::kEducationDownloads) && out->push_back('/') && append_id(md5, out) && out->push_back('.') && out->append(file_ending(type)) && out->append(".part");
}

// The folder a path is in.
StringView folder_of(StringView path) { return path.first(path.rfind('/') == StringView::npos ? 0 : path.rfind('/')); }

struct Receiver {
  maps::FileAppender& out;
  Reporter& report;
  crypto::Hasher* hasher = nullptr;
  uint64_t total = 0;                        // 0: not known
  uint64_t size = 0;                         // what is here
  uint64_t start = 0, position = 0;          // where the answer starts, and what came of it
  uint64_t before = 0;
  Status status = Status::Ok;
  bool nonsense = false;
};

bool receive(void* context, ConstByteView bytes) {
  Receiver& r = *static_cast<Receiver*>(context);
  if (r.report.cancelled()) return false;
  const uint64_t limit = r.total ? r.total : kMaxIndexBytes, at = r.start + r.position;
  // (a server that ignored the range sends everything: what is here is left out)
  if (at > r.size || at > limit || bytes.size() > limit - at) [[unlikely]] {
    r.nonsense = true;
    return false;
  }
  r.position += bytes.size();
  const uint64_t known = r.size - at;
  if (known >= bytes.size()) return true;
  const ConstByteView piece = bytes.dropped(known);
  r.status = r.out.append(piece);
  if (r.status != Status::Ok) [[unlikely]] return false;
  if (r.hasher) r.hasher->update(piece);
  r.size += piece.size();
  r.report.advance(r.before + r.size);
  return true;
}

Result put_in_place(CourseStore& store, StringView from, const ContentFile& file) {
  String path(store.allocator());
  if (!CourseStore::file_path(file.md5, file.type, &path)) [[unlikely]] return Result::OutOfMemory;
  if (!shared::make_folders(store.files(), folder_of(path))) return Result::FileError;
  (void)store.files().remove(path);      // (left from before, and not in the list: nobody knows whether it is whole)
  if (const Status s = store.files().rename(from, path); s != Status::Ok) [[unlikely]] return knowledge::file_result(s);
  return store.add(file.md5, file.type) ? Result::Ok : Result::FileError;
}

}  // namespace

bool save_text(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, StringView text) {
  String fresh(allocator);
  if (!fresh.assign(path) || !fresh.append(".new")) [[unlikely]] return false;
  if (!shared::make_folders(files, folder_of(path)) || !shared::write_text_file(files, fresh, text)) return false;
  (void)files.remove(path);
  return files.rename(fresh, path) == Status::Ok;
}

bool load_text(filesystem::IFileSystem& files, allocators::IAllocator& allocator, StringView path, uint64_t limit, String* text) {
  String fresh(allocator);
  if (shared::read_text_file(files, allocator, path, limit, text)) return true;
  return fresh.assign(path) && fresh.append(".new") && shared::read_text_file(files, allocator, fresh, limit, text);
}

bool CourseStore::index_path(const Id& channel, String* out) {
  return out->assign(layout::kEducationDatabases) && out->push_back('/') && append_id(channel, out) && out->append(".sqlite3");
}

bool CourseStore::file_path(const Id& md5, FileType type, String* out) {
  String name(out->allocator());
  return append_id(md5, &name) && out->assign(layout::kEducationStorage) && out->push_back('/') && out->push_back(name[0]) && out->push_back('/') && out->push_back(name[1]) && out->push_back('/') &&
         out->append(name) && out->push_back('.') && out->append(file_ending(type));
}

bool CourseStore::start() {
  String text(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    here_.clear();
    if (load_text(files_, allocator_, layout::kEducationFiles, kMaxListBytes, &text)) {
      StringView rest = text.view(), line;
      while (rest.next_token('\n', &line)) {
        Id md5;
        FileType type;
        // (the last line may have been cut off by a power cut)
        if (parse_name(line, &md5, &type) && !here_.put(md5, type)) [[unlikely]] return false;
      }
      return true;
    }
  }
  return look_again();
}

bool CourseStore::look_again() {
  kernel::ScopedMutex guard(lock_);
  return look_through() && write_list();
}

bool CourseStore::look_through() {
  here_.clear();
  String folder(allocator_);
  for (uint32_t i = 0; i < 256; ++i) {
    constexpr StringView kDigits = "0123456789abcdef";
    if (!folder.assign(layout::kEducationStorage) || !folder.push_back('/') || !folder.push_back(kDigits[i >> 4]) || !folder.push_back('/') || !folder.push_back(kDigits[i & 15])) [[unlikely]] return false;
    UniquePointer<filesystem::IDirectory> directory;
    if (files_.open_directory(folder, &directory) != Status::Ok) continue;
    filesystem::DirectoryEntry entry;
    while (directory->next(&entry) == Status::Ok) {
      Id md5;
      FileType type;
      if (entry.type == filesystem::NodeType::File && entry.size && parse_name(entry.name.view(), &md5, &type) && !here_.put(md5, type)) [[unlikely]] return false;
    }
  }
  return true;
}

bool CourseStore::write_list() {
  String text(allocator_);
  if (!text.reserve(here_.count() * 42)) [[unlikely]] return false;
  for (const auto& e : here_)
    if (!append_id(e.key, &text) || !text.push_back('.') || !text.append(file_ending(e.value)) || !text.push_back('\n')) [[unlikely]] return false;
  return save_text(files_, allocator_, layout::kEducationFiles, text);
}

bool CourseStore::channels(List<Id>* out) const {
  out->clear();
  UniquePointer<filesystem::IDirectory> directory;
  if (files_.open_directory(layout::kEducationDatabases, &directory) != Status::Ok) return true;
  filesystem::DirectoryEntry entry;
  constexpr StringView kEnding = ".sqlite3";
  while (directory->next(&entry) == Status::Ok) {
    Id id;
    const StringView name = entry.name.view();
    if (entry.type == filesystem::NodeType::File && name.ends_with(kEnding) && parse_id(name.without_suffix(kEnding.size()), &id) && !out->push_back(id)) [[unlikely]] return false;
  }
  return true;
}

bool CourseStore::has(const Id& md5) const {
  kernel::ScopedMutex guard(lock_);
  return here_.contains(md5);
}

bool CourseStore::open(const Id& md5, FileType type, UniquePointer<filesystem::IFile>* out) {
  String path(allocator_);
  if (!has(md5) || !file_path(md5, type, &path)) return false;
  const Status s = files_.open_file(path, filesystem::OpenMode::Read, out);
  if (s == Status::NotFound) {
    kernel::ScopedMutex guard(lock_);
    (void)here_.remove(md5);
    (void)write_list();
  }
  return s == Status::Ok;
}

Result CourseStore::room_for(uint64_t bytes) const {
  const filesystem::FileSystemInfo info = files_.info_at(layout::kEducationFolder);
  return info.free_bytes && (info.free_bytes < kSpare || info.free_bytes - kSpare < bytes) ? Result::NotEnoughSpace : Result::Ok;
}

bool CourseStore::add(const Id& md5, FileType type) {
  kernel::ScopedMutex guard(lock_);
  if (here_.contains(md5)) return true;
  // One more line at the end: the list may have a hundred thousand. (It begins with the end of the line before, which a power cut may have left unfinished.)
  String line(allocator_);
  if (!line.push_back('\n') || !append_id(md5, &line) || !line.push_back('.') || !line.append(file_ending(type)) || !here_.put(md5, type)) [[unlikely]] return false;
  filesystem::DirectoryEntry there;
  if (files_.stat(layout::kEducationFiles, &there) != Status::Ok) return write_list();
  maps::FileAppender list(allocator_);
  return list.open(files_, layout::kEducationFiles, there.size) == Status::Ok && list.append(line.view().bytes()) == Status::Ok && list.flush() == Status::Ok;
}

bool CourseStore::remove(ArrayView<const Named> gone) {
  if (gone.empty()) return true;
  kernel::ScopedMutex guard(lock_);
  bool good = true;
  String path(allocator_);
  for (const Named& g : gone) {
    if (!here_.contains(g.md5)) continue;
    if (!file_path(g.md5, g.type, &path)) [[unlikely]] return false;
    const Status s = files_.remove(path);
    if (s != Status::Ok && s != Status::NotFound) good = false;      // (it is open somewhere)
    else (void)here_.remove(g.md5);
  }
  return write_list() && good;
}

bool CourseStore::remove_index(const Id& channel) {
  String path(allocator_);
  if (!index_path(channel, &path)) [[unlikely]] return false;
  const Status s = files_.remove(path);
  return s == Status::Ok || s == Status::NotFound;
}

// ---- downloads --------------------------------------------------------------------------------------------------------------------------------------------

bool CourseDownload::pause(uint32_t attempt, Reporter& report) {
  const uint32_t ms = attempt < 5 ? 1000u << attempt : 30000u;
  for (uint32_t waited = 0; waited < ms && !report.cancelled(); waited += kPauseSliceMs) store_.clock().sleep(kPauseSliceMs);
  return !report.cancelled();
}

Result CourseDownload::fetch(StringView url, uint64_t limit, Reporter& report, String* body) {
  for (uint32_t attempt = 0;; ++attempt) {
    if (report.cancelled()) return Result::Cancelled;
    uint32_t status = 0;
    body->clear();
    const bool arrived = network_.fetch(url, limit, body, &status);
    if (arrived && status >= 200 && status < 300) return Result::Ok;
    (void)detail_.assign(network_.last_error());
    if (status && detail_.empty()) (void)(detail_.assign("the server answered ") && detail_.append_uint(status));
    if (status == 404 || status == 403 || status == 410) return Result::NotThere;
    if (attempt >= retries_) return status ? Result::ServerError : Result::NoConnection;
    if (!pause(attempt, report)) return Result::Cancelled;
  }
}

Result CourseDownload::fetch_index(const Id& channel, database::sqlite::FileRegistry& registry, StringView path, Reporter& report) {
  allocators::IAllocator& a = store_.allocator();
  String url(a);
  detail_.clear();
  if (!url.assign(kStudio) || !url.append("/content/databases/") || !append_id(channel, &url) || !url.append(".sqlite3")) [[unlikely]] return Result::OutOfMemory;
  if (!shared::make_folders(store_.files(), folder_of(path))) return Result::FileError;
  // Neither its size nor a checksum is known, and there may be another version tomorrow: it always begins anew. (A connection that breaks is taken up again.)
  maps::FileAppender out(a);
  (void)store_.files().remove(path);
  if (const Status s = out.open(store_.files(), path, 0); s != Status::Ok) [[unlikely]] return knowledge::file_result(s);
  Receiver r{out, report};
  Result result = Result::Ok;
  for (uint32_t attempt = 0;; ++attempt) {
    const uint64_t before = r.size;
    r.start = r.position = 0;
    report.phase(Phase::Downloading, before, 0);
    const bool arrived = network_.download(url, before, 0, &r.start, &receive, &r, report.cancel_flag());
    const Status flushed = r.status == Status::Ok ? out.flush() : r.status;
    if (flushed != Status::Ok) [[unlikely]] { result = knowledge::file_result(flushed); break; }
    if (report.cancelled()) { result = Result::Cancelled; break; }
    if (arrived && r.size) break;
    (void)detail_.assign(r.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (detail_.view().ends_with("404") || detail_.view().ends_with("403")) { result = Result::NotThere; break; }
    if (r.nonsense) { result = Result::ServerError; break; }
    if (r.size - before >= kRealProgress) attempt = 0;
    if (attempt >= retries_) { result = Result::NoConnection; break; }
    if (!pause(attempt, report)) { result = Result::Cancelled; break; }
  }
  if (result == Result::Ok) {
    report.phase(Phase::Checking, 0, 0);
    SharedPointer<Channel> read;
    const Channel::Result c = Channel::open(a, registry, store_.files(), path, &read);
    result = c == Channel::Result::OutOfMemory ? Result::OutOfMemory : c != Channel::Result::Ok || !(read->id() == channel) ? Result::Damaged : Result::Ok;
  }
  if (result != Result::Ok) (void)store_.files().remove(path);
  return result;
}

Result CourseDownload::fetch_file(const ContentFile& file, uint64_t before, Reporter& report) {
  allocators::IAllocator& a = store_.allocator();
  if (store_.has(file.md5)) return Result::Ok;
  if (file.bytes > kMaxFileBytes) [[unlikely]] return Result::ServerError;
  detail_.clear();
  String url(a), name(a), part(a);
  if (!append_id(file.md5, &name) || !url.assign(kStudio) || !url.append("/content/storage/") || !url.push_back(name[0]) || !url.push_back('/') || !url.push_back(name[1]) || !url.push_back('/') ||
      !url.append(name) || !url.push_back('.') || !url.append(file_ending(file.type)) || !part_path(file.md5, file.type, &part)) [[unlikely]] return Result::OutOfMemory;
  if (!shared::make_folders(store_.files(), layout::kEducationDownloads)) return Result::FileError;
  filesystem::DirectoryEntry there;
  uint64_t have = store_.files().stat(part, &there) == Status::Ok ? there.size : 0;
  if (have > file.bytes) have = 0;

  crypto::Hasher hasher(crypto::HashKind::Md5);
  if (have) {      // (read again what is here, so that the whole can be checked)
    UniquePointer<filesystem::IFile> begun;
    ByteBuffer buffer(a);
    if (!buffer.append_unwritten(kPiece)) [[unlikely]] return Result::OutOfMemory;
    if (store_.files().open_file(part, filesystem::OpenMode::Read, &begun) != Status::Ok) have = 0;
    for (uint64_t at = 0; at < have;) {
      uint64_t got = 0;
      if (report.cancelled()) return Result::Cancelled;
      const ByteView piece = buffer.writable_view().at_most(have - at);
      if (begun->read(at, piece, &got) != Status::Ok || got != piece.size()) [[unlikely]] return Result::FileError;
      hasher.update(piece);
      at += got;
    }
  }
  // (gone before the file is moved: an open one cannot be)
  UniquePointer<maps::FileAppender> appender = UniquePointer<maps::FileAppender>::make(a, a);
  if (!appender) [[unlikely]] return Result::OutOfMemory;
  maps::FileAppender& out = *appender;
  if (const Status s = out.open(store_.files(), part, have); s != Status::Ok) [[unlikely]] return knowledge::file_result(s);
  Receiver r{out, report, &hasher, file.bytes, have};
  r.before = before;
  for (uint32_t attempt = 0; r.size < file.bytes; ++attempt) {
    const uint64_t had = r.size;
    r.start = r.position = 0;
    bool gone = false;
    if (file.bytes <= kSmall && had == 0) {      // (one answer: the connection stays open for the next file)
      String body(a);
      uint32_t status = 0;
      if (network_.fetch(url, kSmall, &body, &status) && status == 200) (void)receive(&r, body.view().bytes());
      gone = status == 404 || status == 403 || status == 410;
    } else {
      (void)network_.download(url, had, 0, &r.start, &receive, &r, report.cancel_flag());
    }
    if (r.status != Status::Ok) [[unlikely]] return knowledge::file_result(r.status);
    if (report.cancelled()) return (void)out.flush(), Result::Cancelled;
    if (r.size == file.bytes) break;
    (void)detail_.assign(r.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (gone || detail_.view().ends_with("404") || detail_.view().ends_with("403")) return Result::NotThere;
    if (r.nonsense) return (void)store_.files().remove(part), Result::ServerError;
    if (r.size - had >= kRealProgress) attempt = 0;
    if (attempt >= retries_) return (void)out.flush(), Result::NoConnection;
    if (!pause(attempt, report)) return (void)out.flush(), Result::Cancelled;
  }
  if (const Status s = out.flush(); s != Status::Ok) [[unlikely]] return knowledge::file_result(s);
  appender.reset();
  if (!(id_of(hasher) == file.md5)) {
    (void)store_.files().remove(part);
    (void)detail_.assign("the checksum is wrong");
    return Result::Damaged;
  }
  return put_in_place(store_, part, file);
}

Result copy_file(CourseStore& store, StringView from, const ContentFile& file, uint64_t before, Reporter& report) {
  allocators::IAllocator& a = store.allocator();
  if (store.has(file.md5)) return Result::Ok;
  UniquePointer<filesystem::IFile> source;
  if (store.files().open_file(from, filesystem::OpenMode::Read, &source) != Status::Ok) return Result::NotThere;
  String part(a);
  ByteBuffer buffer(a);
  if (!part_path(file.md5, file.type, &part) || !buffer.append_unwritten(kPiece)) [[unlikely]] return Result::OutOfMemory;
  if (!shared::make_folders(store.files(), layout::kEducationDownloads)) return Result::FileError;
  crypto::Hasher hasher(crypto::HashKind::Md5);
  Status s;
  {
    maps::FileAppender out(a);
    s = out.open(store.files(), part, 0);
    for (uint64_t at = 0; at < file.bytes && s == Status::Ok;) {
      uint64_t got = 0;
      const ByteView piece = buffer.writable_view().at_most(file.bytes - at);
      if (report.cancelled()) return (void)store.files().remove(part), Result::Cancelled;
      if (source->read(at, piece, &got) != Status::Ok || got != piece.size()) return (void)store.files().remove(part), Result::Damaged;
      hasher.update(piece);
      s = out.append(piece);
      at += got;
      report.advance(before + at);
    }
    if (s == Status::Ok) s = out.flush();
  }
  if (s != Status::Ok) [[unlikely]] return (void)store.files().remove(part), knowledge::file_result(s);
  if (!(id_of(hasher) == file.md5)) return (void)store.files().remove(part), Result::Damaged;
  return put_in_place(store, part, file);
}

}  // namespace education
