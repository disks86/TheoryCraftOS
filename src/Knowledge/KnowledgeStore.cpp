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

#include "Knowledge/KnowledgeStore.hpp"
#include "Ai/Value.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "Desktop/FileByteSource.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Knowledge/KnowledgeCatalog.hpp"
#include "Maps/MapCatalog.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace shared = desktop::appman;      // (the installers' helpers for folders and small files)
namespace layout = filesystem::layout;
using filesystem::OpenMode;
using filesystem::Status;
using maps::plain_name;

namespace {

constexpr uint64_t kCopyPiece = 1u << 20, kMaxRecordBytes = 64u << 10, kSpareBytes = 16u << 20;
constexpr StringView kArchive = ".zim", kJson = ".json";
constexpr StringView kEndings[] = {kArchive, ".part", ".made", ".runs", ".index"};      // by State

// "aa", "ab", ... behind the ending of a split archive's files.
bool is_part_letters(StringView s) { return s.size() == 2 && static_cast<uint8_t>(s[0] - 'a') < 26 && static_cast<uint8_t>(s[1] - 'a') < 26; }

// "x.zim" and "x.zimab" are files of "x". False if the name is something else.
bool archive_file(StringView name, StringView* file, KnowledgeStore::State* state, bool* split) {
  for (uint32_t s = 0; s < sizeof(kEndings) / sizeof(kEndings[0]); ++s) {
    *split = name.size() > 2 && is_part_letters(name.last(2)) && name.without_suffix(2).ends_with(kEndings[s]);
    const StringView whole = *split ? name.without_suffix(2) : name;
    if (!whole.ends_with(kEndings[s])) continue;
    *state = static_cast<KnowledgeStore::State>(s);
    *file = whole.without_suffix(kEndings[s].size());
    return plain_name(*file);
  }
  return false;
}

}  // namespace

StringView result_text(Result r) {
  switch (r) {
    case Result::Ok: return "Done.";
    case Result::Cancelled: return "Stopped. The download can go on later from where it is.";
    case Result::NoConnection: return "The server cannot be reached. Check the network connection and try again: the download goes on from where it is.";
    case Result::NotThere: return "The server does not have this library any more. Update the list of libraries and try again.";
    case Result::ServerError: return "The server sent something unexpected. Try again later.";
    case Result::NotAnArchive: return "This is not a library in the ZIM format.";
    case Result::Unsupported: return "The library is stored in a way that this version of the Knowledge Base cannot read.";
    case Result::NotEnoughSpace: return "There is not enough free space on the disk for this library.";
    case Result::DiskFull: return "The disk is full. Make room and try again: the download goes on from where it is.";
    case Result::FileError: return "The disk reported an error.";
    case Result::Damaged: return "The library arrived damaged and was not kept. Try again.";
    case Result::AlreadyThere: return "This library is already here.";
    case Result::OutOfMemory: return "There is not enough memory.";
  }
  return "";
}

Result file_result(Status s) { return s == Status::Ok ? Result::Ok : s == Status::NoSpace ? Result::DiskFull : s == Status::OutOfMemory ? Result::OutOfMemory : Result::FileError; }

Result archive_result(ZimResult r) {
  switch (r) {
    case ZimResult::Ok: return Result::Ok;
    case ZimResult::NotAnArchive: return Result::NotAnArchive;
    case ZimResult::Unsupported: return Result::Unsupported;
    case ZimResult::OutOfMemory: return Result::OutOfMemory;
    case ZimResult::ReadError: return Result::FileError;
    default: return Result::Damaged;
  }
}

// ---- descriptions -------------------------------------------------------------------------------------------------------------------------------------

bool copy_record(const KnowledgeRecord& f, KnowledgeRecord* t) {
  t->bytes = f.bytes, t->part_bytes = f.part_bytes, t->finished = f.finished, t->broken = f.broken, t->have = f.have, t->part_count = f.part_count;
  t->part_ends.clear();
  if (!t->part_ends.append(f.part_ends.view())) [[unlikely]] return false;
  return t->file.assign(f.file) && t->title.assign(f.title) && t->description.assign(f.description) && t->group.assign(f.group) && t->offer.assign(f.offer) && t->version.assign(f.version) &&
         t->language.assign(f.language) && t->url.assign(f.url) && t->digest.assign(f.digest);
}

bool write_record(const KnowledgeRecord& r, String* out) {
  ai::Value v = ai::Value::object(out->allocator());
  ai::Value ends = ai::Value::array(out->allocator());
  for (const uint64_t end : r.part_ends)
    if (!ends.push(ai::Value::integer(static_cast<int64_t>(end)))) [[unlikely]] return false;
  if (r.part_count && !(v.set("part_count", ai::Value::integer(r.part_count)) && v.set("part_ends", ends))) [[unlikely]] return false;
  out->clear();
  return v.set_text("title", r.title) && v.set_text("description", r.description) && v.set_text("group", r.group) && v.set_text("offer", r.offer) && v.set_text("version", r.version) &&
         v.set_text("language", r.language) && v.set_text("url", r.url) && v.set_text("digest", r.digest) && v.set("bytes", ai::Value::integer(static_cast<int64_t>(r.bytes))) &&
         v.set("part_bytes", ai::Value::integer(static_cast<int64_t>(r.part_bytes))) && ai::write_json(v, ai::JsonStyle{2, false}, out);
}

bool parse_record(StringView text, StringView file, KnowledgeRecord* r) {
  const ai::Value v = ai::parse_json(r->file.allocator(), text);
  if (!v.is_object() || !plain_name(file)) return false;
  const int64_t bytes = v.get("bytes").as_int(), part = v.get("part_bytes").as_int();
  r->bytes = bytes > 0 ? static_cast<uint64_t>(bytes) : 0;
  r->part_bytes = part > 0 ? static_cast<uint64_t>(part) : 0;
  // (places that do not come one after the other are none)
  const int64_t count = v.get("part_count").as_int();
  const ai::Value& ends = v.get("part_ends");
  r->part_count = count > 0 && count < 10000 ? static_cast<uint32_t>(count) : 0;
  r->part_ends.clear();
  for (uint64_t i = 0, before = 0; i < ends.size() && i < r->part_count; ++i) {
    const int64_t end = ends.at(i).as_int();
    if (end <= 0 || static_cast<uint64_t>(end) <= before) break;
    before = static_cast<uint64_t>(end);
    if (!r->part_ends.push_back(before)) [[unlikely]] return false;
  }
  const StringView title = v.get("title").as_text(), url = v.get("url").as_text();
  return r->file.assign(file) && r->title.assign(title.empty() ? file : title) && r->description.assign(v.get("description").as_text()) && r->group.assign(v.get("group").as_text()) &&
         r->offer.assign(v.get("offer").as_text()) && r->version.assign(v.get("version").as_text()) && r->language.assign(v.get("language").as_text()) &&
         r->url.assign(url.starts_with("https://") ? url : StringView()) && r->digest.assign(v.get("digest").as_text());
}

// ---- the folder -----------------------------------------------------------------------------------------------------------------------------------------

bool KnowledgeStore::path_of(StringView file, State state, uint32_t part, String* out) const {
  if (!plain_name(file) || (part != kWhole && part >= kMaxParts)) [[unlikely]] return false;
  if (!out->assign(layout::kKnowledgeFolder) || !out->push_back('/') || !out->append(file) || !out->append(kEndings[static_cast<uint32_t>(state)])) [[unlikely]] return false;
  return part == kWhole || (out->push_back(static_cast<char>('a' + part / 26)) && out->push_back(static_cast<char>('a' + part % 26)));
}

bool KnowledgeStore::record_path(StringView file, String* out) const {
  return plain_name(file) && out->assign(layout::kKnowledgeFolder) && out->push_back('/') && out->append(file) && out->append(kJson);
}

uint64_t KnowledgeStore::file_size(StringView path) const {
  filesystem::DirectoryEntry entry;
  return files_.stat(path, &entry) == Status::Ok && entry.type == filesystem::NodeType::File ? entry.size : 0;
}

uint64_t KnowledgeStore::size_of(StringView file, State state) const {
  String path(allocator_);
  if (!path_of(file, state, kWhole, &path)) [[unlikely]] return 0;
  uint64_t size = file_size(path);
  for (uint32_t part = 0; size == 0 || part > 0; ++part) {
    const uint64_t more = path_of(file, state, part, &path) ? file_size(path) : 0;
    if (more == 0) break;
    size += more;
  }
  return size;
}

Status KnowledgeStore::open_source(StringView file, State state, UniquePointer<media::IByteSource>* out) const {
  String path(allocator_);
  if (!path_of(file, state, kWhole, &path)) [[unlikely]] return Status::NotFound;
  UniquePointer<filesystem::IFile> handle;
  Status s = files_.open_file(path, OpenMode::Read, &handle);
  if (s == Status::Ok) {
    *out = UniquePointer<media::IByteSource>::make_as<desktop::FileByteSource>(allocator_, util::move(handle));
    return *out ? Status::Ok : Status::OutOfMemory;
  }
  if (s != Status::NotFound) return s;
  UniquePointer<PartedByteSource> all = UniquePointer<PartedByteSource>::make(allocator_, allocator_);
  if (!all) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t part = 0; part < kMaxParts; ++part) {
    if (!path_of(file, state, part, &path)) [[unlikely]] return Status::OutOfMemory;
    s = files_.open_file(path, OpenMode::Read, &handle);
    if (s == Status::NotFound && part > 0) break;
    if (s != Status::Ok) return s;
    UniquePointer<media::IByteSource> one = UniquePointer<media::IByteSource>::make_as<desktop::FileByteSource>(allocator_, util::move(handle));
    if (!one || !all->add(util::move(one))) [[unlikely]] return Status::OutOfMemory;
  }
  *out = util::move(all);
  return Status::Ok;
}

ZimResult KnowledgeStore::open_book(StringView file, SharedPointer<Book>* out) const {
  UniquePointer<media::IByteSource> source;
  const Status s = open_source(file, State::Finished, &source);
  if (s != Status::Ok) return s == Status::NotFound ? ZimResult::Missing : s == Status::OutOfMemory ? ZimResult::OutOfMemory : ZimResult::ReadError;
  SharedPointer<Book> book = SharedPointer<Book>::make(allocator_, allocator_);
  if (!book) [[unlikely]] return ZimResult::OutOfMemory;
  const ZimResult r = book->open(file, util::move(source));
  if (r == ZimResult::Ok) *out = util::move(book);
  return r;
}

bool KnowledgeStore::list(KnowledgeRecords* out) const {
  out->clear();
  UniquePointer<filesystem::IDirectory> folder;
  if (files_.open_directory(layout::kKnowledgeFolder, &folder) != Status::Ok) return true;      // (nothing was downloaded yet)
  filesystem::DirectoryEntry entry;
  while (folder->next(&entry) == Status::Ok) {
    StringView file;
    State state = State::Finished;
    bool split = false;
    // (a split archive is found by its first file)
    if (entry.type != filesystem::NodeType::File || !archive_file(entry.name, &file, &state, &split) || (split && !StringView(entry.name).ends_with("aa"))) continue;
    if (state > State::Unfinished || (state == State::Unfinished && size_of(file, State::Finished))) continue;      // (only of use while a library is made, and afterwards not any more)
    UniquePointer<KnowledgeRecord> r = UniquePointer<KnowledgeRecord>::make(allocator_, allocator_);
    String path(allocator_), text(allocator_);
    if (!r || !record_path(file, &path)) [[unlikely]] return false;
    if (!shared::read_text_file(files_, allocator_, path, kMaxRecordBytes, &text) || !parse_record(text, file, r.get())) {
      if (state == State::Unfinished) continue;      // (nobody knows what it was to become)
      if (!r->file.assign(file) || !r->title.assign(file)) [[unlikely]] return false;
    }
    r->finished = state == State::Finished;
    r->have = split ? size_of(file, state) : entry.size;
    if (r->finished) r->bytes = r->have;
    if (!out->push_back(util::move(r))) [[unlikely]] return false;
  }
  proofing::sort_in_place(out->view(), [](const UniquePointer<KnowledgeRecord>& a, const UniquePointer<KnowledgeRecord>& b) {
    const int order = a->title.view().compare(b->title);
    return order != 0 ? order < 0 : a->file.view() < b->file.view();
  });
  return true;
}

bool KnowledgeStore::save(const KnowledgeRecord& record) {
  String path(allocator_), text(allocator_);
  return shared::make_folders(files_, layout::kKnowledgeFolder) && record_path(record.file, &path) && write_record(record, &text) && shared::write_text_file(files_, path, text);
}

Result KnowledgeStore::finish(const KnowledgeRecord& record, State state) {
  {
    UniquePointer<media::IByteSource> source;
    if (const Status s = open_source(record.file, state, &source); s != Status::Ok) [[unlikely]] return file_result(s);
    ZimArchive archive(allocator_);
    if (const Result r = archive_result(archive.open(util::move(source))); r != Result::Ok) return r;
  }
  if (!save(record)) [[unlikely]] return Result::FileError;
  String from(allocator_), to(allocator_);
  const auto rename = [&](uint32_t part) {
    return path_of(record.file, state, part, &from) && path_of(record.file, State::Finished, part, &to) ? files_.rename(from, to) : Status::OutOfMemory;
  };
  Status s = rename(kWhole);
  if (s != Status::NotFound) return file_result(s);
  uint32_t parts = 0;
  while (parts < kMaxParts && path_of(record.file, state, parts, &from) && file_size(from) > 0) ++parts;
  // (the first file last: a set is seen only when it is complete)
  for (uint32_t part = parts; part-- > 0;)
    if (s = rename(part); s != Status::Ok) [[unlikely]] return file_result(s);
  return Result::Ok;
}

bool KnowledgeStore::remove_file(StringView path) const {
  const Status s = files_.remove(path);
  return s == Status::Ok || s == Status::NotFound;
}

uint32_t KnowledgeStore::parts_end(StringView wanted, State wanted_state) const {
  uint32_t end = 0;
  UniquePointer<filesystem::IDirectory> folder;
  if (files_.open_directory(layout::kKnowledgeFolder, &folder) != Status::Ok) return 0;
  filesystem::DirectoryEntry entry;
  while (folder->next(&entry) == Status::Ok) {
    StringView file;
    State state = State::Finished;
    bool split = false;
    if (entry.type != filesystem::NodeType::File || !archive_file(entry.name, &file, &state, &split) || !split || state != wanted_state || file != wanted) continue;
    const StringView letters = StringView(entry.name).last(2);
    const uint32_t number = static_cast<uint32_t>(letters[0] - 'a') * 26 + static_cast<uint32_t>(letters[1] - 'a') + 1;
    end = number > end ? number : end;
  }
  return end;
}

bool KnowledgeStore::remove_files(StringView file, State state) const {
  String path(allocator_);
  if (!path_of(file, state, kWhole, &path) || !remove_file(path)) return false;
  // (from the end, so that what is left after a failure is still found by its first file)
  for (uint32_t part = parts_end(file, state); part-- > 0;)
    if (!path_of(file, state, part, &path) || !remove_file(path)) return false;
  return true;
}

bool KnowledgeStore::remove(StringView file) {
  String path(allocator_);
  for (uint32_t state = 0; state < sizeof(kEndings) / sizeof(kEndings[0]); ++state)
    if (!remove_files(file, static_cast<State>(state))) return false;
  return record_path(file, &path) && remove_file(path);      // the description last: without it the rest is nothing
}

Status KnowledgeStore::write_start(StringView file, State state, ConstByteView bytes) {
  String path(allocator_);
  UniquePointer<filesystem::IFile> handle;
  if (!path_of(file, state, kWhole, &path)) [[unlikely]] return Status::OutOfMemory;
  Status s = files_.open_file(path, OpenMode::ReadWrite, &handle);
  if (s == Status::NotFound && path_of(file, state, 0, &path)) s = files_.open_file(path, OpenMode::ReadWrite, &handle);
  if (s != Status::Ok) [[unlikely]] return s;
  uint64_t written = 0;
  if (handle->size() < bytes.size()) [[unlikely]] return Status::Corrupt;
  s = handle->write(0, bytes, &written);
  if (s == Status::Ok) s = written == bytes.size() ? handle->flush() : Status::IoError;
  return s;
}

Status KnowledgeStore::undo_finish(StringView file) {
  if (size_of(file, State::Finished)) return Status::Ok;      // (its first file has its name: it is complete)
  String from(allocator_), to(allocator_);
  const uint32_t end = parts_end(file, State::Finished);
  for (uint32_t part = 0; part < end; ++part) {
    if (!path_of(file, State::Finished, part, &from) || !path_of(file, State::Unfinished, part, &to)) [[unlikely]] return Status::OutOfMemory;
    Status s = files_.rename(from, to);
    if (s == Status::AlreadyExists) s = files_.remove(from);      // (of another try: the one that is being written counts)
    if (s != Status::Ok && s != Status::NotFound) [[unlikely]] return s;
  }
  return Status::Ok;
}

uint64_t KnowledgeStore::parts_for(uint64_t size) const {
  const filesystem::FileSystemInfo info = files_.info_at(layout::kKnowledgeFolder);
  const bool limited = StringView(info.type_name).starts_with("FAT");
  return limited && (size == 0 || size > UINT32_MAX) ? part_bytes_ : 0;
}

Result KnowledgeStore::room_for(uint64_t bytes) const {
  const filesystem::FileSystemInfo info = files_.info_at(layout::kKnowledgeFolder);
  return info.free_bytes && (info.free_bytes < kSpareBytes || info.free_bytes - kSpareBytes < bytes) ? Result::NotEnoughSpace : Result::Ok;
}

Result KnowledgeStore::import_file(StringView path, KnowledgeRecord* r, Progress* progress) {
  Reporter report(progress, clock_);
  const uint64_t slash = path.rfind('/');
  const StringView name = slash == StringView::npos ? path : path.without_prefix(slash + 1);
  const bool split = name.size() > 6 && name.ends_with(".zimaa");
  StringView stem = split ? name.without_suffix(6) : name;
  if (stem.ends_with(kArchive)) stem = stem.without_suffix(kArchive.size());
  r->file.clear();
  for (const char c : stem.first(stem.size() < 90 ? stem.size() : 90).chars())      // (into a name that is good here)
    if (!r->file.push_back((c == '.' && r->file.empty()) || !maps::plain_letter(c) ? '_' : c)) [[unlikely]] return Result::OutOfMemory;
  if (r->file.empty() && !r->file.assign("library")) [[unlikely]] return Result::OutOfMemory;
  if (size_of(r->file, State::Finished)) return Result::AlreadyThere;

  // All its files as one.
  PartedByteSource source(allocator_);
  String part_path(allocator_);
  for (uint32_t part = 0; part < (split ? kMaxParts : 1); ++part) {
    UniquePointer<filesystem::IFile> handle;
    const bool named = !split ? part_path.assign(path) : part_path.assign(path.without_suffix(2)) && part_path.push_back(static_cast<char>('a' + part / 26)) && part_path.push_back(static_cast<char>('a' + part % 26));
    if (!named) [[unlikely]] return Result::OutOfMemory;
    if (const Status s = files_.open_file(part_path, OpenMode::Read, &handle); s != Status::Ok) {
      if (s == Status::NotFound && part > 0) break;
      return Result::FileError;
    }
    UniquePointer<media::IByteSource> one = UniquePointer<media::IByteSource>::make_as<desktop::FileByteSource>(allocator_, util::move(handle));
    if (!one || !source.add(util::move(one))) [[unlikely]] return Result::OutOfMemory;
  }
  uint8_t start[kZimHeaderBytes];
  ZimHeader header;
  if (source.read(0, start) != sizeof(start) || !parse_zim_header(start, &header)) return Result::NotAnArchive;
  const uint64_t size = source.size();
  if (const Result room = room_for(size); room != Result::Ok) return room;
  r->bytes = size;
  r->part_bytes = parts_for(size);
  StringView id, version;
  if (split_name(r->file, &id, &version) && (!r->offer.assign(id) || !r->version.assign(version))) [[unlikely]] return Result::OutOfMemory;
  if (!r->title.assign(stem)) [[unlikely]] return Result::OutOfMemory;
  (void)remove(r->file);      // (a copy that was cut off)
  if (!save(*r)) return Result::FileError;
  Result result = Result::Ok;
  {
    ArchiveAppender out(*this);
    ByteBuffer buffer(allocator_);
    Status s = buffer.append_unwritten(kCopyPiece) ? out.open(*r, 0) : Status::OutOfMemory;
    report.phase(Phase::Copying, 0, size);
    while (s == Status::Ok && out.size() < size) {
      if (report.cancelled()) {
        result = Result::Cancelled;
        break;
      }
      const ByteView piece = buffer.writable_view().at_most(size - out.size());
      s = source.read(out.size(), piece) == piece.size() ? out.append(piece) : Status::IoError;
      report.advance(out.size());
    }
    if (s == Status::Ok && result == Result::Ok) s = out.flush();
    if (result == Result::Ok) result = file_result(s);
  }
  if (result == Result::Ok) result = finish(*r);
  if (result != Result::Ok) (void)remove(r->file);      // (a copy begins again)
  return result;
}

// ---- writing ------------------------------------------------------------------------------------------------------------------------------------------

Status ArchiveAppender::open(StringView file, KnowledgeStore::State state, uint64_t part_bytes, uint64_t keep) {
  if (!name_.assign(file)) [[unlikely]] return Status::OutOfMemory;
  state_ = state;
  part_bytes_ = part_bytes;
  part_ = part_bytes_ ? keep / part_bytes_ : 0;
  // (begun anew, it may be split where it was whole, or the other way round: the old files must not be taken for the new ones)
  if (keep == 0 && !store_.remove_files(name_, state_)) [[unlikely]] return Status::IoError;
  // Files behind the one to go on with are of no use.
  String path(store_.allocator());
  if (part_bytes_)
    for (uint64_t part = part_ + 1; part < KnowledgeStore::kMaxParts; ++part) {
      if (!store_.path_of(name_, state_, static_cast<uint32_t>(part), &path)) [[unlikely]] return Status::OutOfMemory;
      if (store_.files().remove(path) != Status::Ok) break;
    }
  return open_part(keep - part_ * part_bytes_);
}

Status ArchiveAppender::open_part(uint64_t keep) {
  String path(store_.allocator());
  if (part_bytes_ && part_ >= KnowledgeStore::kMaxParts) [[unlikely]] return Status::NoSpace;
  if (!store_.path_of(name_, state_, part_bytes_ ? static_cast<uint32_t>(part_) : KnowledgeStore::kWhole, &path)) [[unlikely]] return Status::OutOfMemory;
  return file_.open(store_.files(), path, keep);
}

Status ArchiveAppender::append(ConstByteView bytes) {
  if (!part_bytes_) return file_.append(bytes);
  while (!bytes.empty()) {
    if (file_.size() >= part_bytes_) {
      Status s = file_.flush();
      ++part_;
      if (s == Status::Ok) s = open_part(0);
      if (s != Status::Ok) [[unlikely]] return s;
    }
    const ConstByteView piece = bytes.at_most(part_bytes_ - file_.size());
    if (const Status s = file_.append(piece); s != Status::Ok) [[unlikely]] return s;
    bytes = bytes.dropped(piece.size());
  }
  return Status::Ok;
}

}  // namespace knowledge
