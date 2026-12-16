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

#include "Knowledge/LabelDownload.hpp"
#include "Ai/Value.hpp"
#include "Crypto/Crypto.hpp"
#include "Knowledge/LabelLibrary.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

using filesystem::Status;
using State = KnowledgeStore::State;

namespace {

constexpr uint64_t kRealProgress = 1u << 20, kPiece = 1u << 20;
constexpr uint64_t kMaxPartBytes = uint64_t{4} << 30, kMebibyte = 1u << 20;
constexpr uint32_t kMaxParts = 200, kTriesPerPart = 2;
constexpr StringView kServer = "https://download.open.fda.gov/";
constexpr StringView kKnownDate = "2026-12-16";      // (what there was when this was written)
constexpr uint64_t kKnownBytes = 1796 * kMebibyte;

bool is_date(StringView d) {
  if (d.size() != 10) return false;
  for (uint64_t i = 0; i < d.size(); ++i)
    if (i == 4 || i == 7 ? d[i] != '-' : static_cast<uint8_t>(d[i] - '0') >= 10) return false;
  return true;
}
// "130.44" as bytes; 0 if it is no number.
uint64_t mebibytes(const ai::Value& v) {
  if (v.is_number()) return v.as_number() > 0 && v.as_number() < 1e6 ? static_cast<uint64_t>(v.as_number() * kMebibyte) : 0;
  uint64_t whole = 0;
  for (const char c : v.as_text()) {
    if (c == '.') break;
    if (static_cast<uint8_t>(c - '0') >= 10 || whole > 1000000) return 0;
    whole = whole * 10 + static_cast<uint64_t>(c - '0');
  }
  return whole * kMebibyte + kMebibyte / 2;
}

// One of the files in the .part file.
class PartSource final : public media::IZipSource {
 public:
  PartSource(media::IByteSource& source, uint64_t start, uint64_t end) : source_(source), start_(start), size_(end - start) {}
  uint64_t size() const override { return size_; }
  bool read(uint64_t offset, ByteView out) override { return offset <= size_ && out.size() <= size_ - offset && media::read_exact(source_, start_ + offset, out); }

 private:
  media::IByteSource& source_;
  uint64_t start_, size_;
};

class AppenderOutput final : public IByteOutput {
 public:
  explicit AppenderOutput(ArchiveAppender& out) : out_(out) {}
  Status append(ConstByteView bytes) override { return out_.append(bytes); }

 private:
  ArchiveAppender& out_;
};

// Reads a file through to see that all of it is there, and of the right day.
class PartCheck final : public media::ZipReader::ISink, public LabelFileReader::ISink {
 public:
  PartCheck(allocators::IAllocator& allocator, StringView date, bool is_first, Reporter& report, uint64_t total) : date_(date), is_first_(is_first), report_(report), total_(total), reader_(allocator, *this, /*only_count=*/true) {}
  bool take(ConstByteView bytes) override {
    done_ += bytes.size();
    report_.advance(done_ < total_ ? done_ : total_);
    return !report_.cancelled() && reader_.feed(bytes) == LabelFileReader::Result::Ok;
  }
  LabelFileReader::Result on_info(const LabelFileInfo& info) override {
    const uint64_t left = info.first < info.total ? info.total - info.first : 0;
    expected_ = info.limit < left ? info.limit : left;
    other_set = !(info.date == date_);
    return other_set || (info.first == 0) != is_first_ ? LabelFileReader::Result::Stopped : LabelFileReader::Result::Ok;
  }
  LabelFileReader::Result on_record(const ai::Value&) override { return LabelFileReader::Result::Ok; }
  bool is_whole() const { return reader_.finish() == LabelFileReader::Result::Ok && reader_.records() == expected_; }
  bool out_of_memory() const { return reader_.finish() == LabelFileReader::Result::OutOfMemory; }
  bool other_set = false;

 private:
  StringView date_;
  bool is_first_;
  Reporter& report_;
  uint64_t done_ = 0, total_, expected_ = 0;
  LabelFileReader reader_;
};

struct Receiver {
  ArchiveAppender& out;
  Reporter& report;
  uint64_t part = 0;                         // where in the file this part begins
  uint64_t size = 0;                         // how much of the part is here
  uint64_t start = 0, position = 0;          // where the answer starts, and what came of it
  Status status = Status::Ok;
  bool nonsense = false;
};

bool receive(void* context, ConstByteView bytes) {
  Receiver& r = *static_cast<Receiver*>(context);
  if (r.report.cancelled()) return false;
  const uint64_t at = r.start + r.position;
  r.position += bytes.size();
  if (at > r.size || at > kMaxPartBytes || bytes.size() > kMaxPartBytes - at) [[unlikely]] {
    r.nonsense = true;
    return false;
  }
  const uint64_t known = r.size - at;      // (a server that ignored the range sends everything)
  if (known >= bytes.size()) return true;
  const ConstByteView piece = bytes.dropped(known);
  r.status = r.out.append(piece);
  if (r.status != Status::Ok) [[unlikely]] return false;
  r.size += piece.size();
  r.report.advance(r.part + r.size);
  return true;
}

}  // namespace

// ---- what there is --------------------------------------------------------------------------------------------------------------------------------------------

bool parse_label_list(StringView json, LabelList* out) {
  const ai::Value all = ai::parse_json(out->date.allocator(), json);
  const ai::Value& labels = all.get("results").get("drug").get("label");
  const ai::Value& files = labels.get("partitions");
  const StringView date = labels.get("export_date").as_text();
  out->urls.clear();
  out->bytes = 0;
  if (!is_date(date) || files.size() == 0 || files.size() > kMaxParts || !files.is_array()) return false;
  for (uint64_t i = 0; i < files.size(); ++i) {
    const StringView url = files.at(i).get("file").as_text();
    String kept(out->date.allocator());
    if (!url.starts_with(kServer) || !url.ends_with(".zip") || url.size() > 500) return false;
    if (!kept.assign(url) || !out->urls.push_back(util::move(kept))) [[unlikely]] return false;
    out->bytes += mebibytes(files.at(i).get("size_mb"));
  }
  return out->date.assign(date);
}

bool write_label_list(const LabelList& list, String* out) {
  allocators::IAllocator& a = out->allocator();
  ai::Value files = ai::Value::array(a), labels = ai::Value::object(a), drug = ai::Value::object(a), results = ai::Value::object(a), all = ai::Value::object(a);
  for (uint64_t i = 0; i < list.urls.count(); ++i) {
    ai::Value file = ai::Value::object(a);
    const uint64_t share = list.bytes / list.urls.count();
    if (!file.set_text("file", list.urls[i]) || !file.set("size_mb", ai::Value::number(static_cast<double>(share) / kMebibyte)) || !files.push(file)) [[unlikely]] return false;
  }
  out->clear();
  return labels.set_text("export_date", list.date) && labels.set("partitions", files) && drug.set("label", labels) && results.set("drug", drug) && all.set("results", results) && ai::write_json(all, ai::JsonStyle{2, false}, out);
}

bool add_label_offer(allocators::IAllocator& a, const LabelList* list, BookOffers* out) {
  UniquePointer<BookOffer> o = UniquePointer<BookOffer>::make(a, a);
  if (!o || !o->id.assign(kLabelOffer) || !o->title.assign("Drug Labels (openFDA)") ||
      !o->description.assign("The labels of 266,000 medicines sold in the United States: uses, doses, warnings, interactions and side effects, as filed with the FDA. This computer makes the library itself after the download, which takes some minutes "
                             "and about 5 GB of free space for that time") ||
      !o->group.assign("Medicine") || !o->version.assign(list ? list->date.view() : kKnownDate) || !o->language.assign("eng") || !o->url.assign(kLabelListUrl)) [[unlikely]] return false;
  o->bytes = list && list->bytes ? list->bytes : kKnownBytes;
  for (UniquePointer<BookOffer>& known : out->view())
    if (known->id == kLabelOffer) {
      known = util::move(o);
      return true;
    }
  // With the others of its group.
  uint64_t place = out->count();
  for (uint64_t i = 0; i < out->count(); ++i)
    if ((*out)[i]->group == "Medicine") place = i + 1;
  return out->insert(place, util::move(o));
}

// ---- the download --------------------------------------------------------------------------------------------------------------------------------------------

Result LabelDownload::run(KnowledgeRecord* record, Progress* progress) {
  Reporter report(progress, store_.clock());
  detail_.clear();
  if (store_.size_of(record->file, State::Finished)) return Result::AlreadyThere;
  // (what is left of a library that was not put in its place completely: it is made again)
  if (!store_.discard(record->file, State::Finished)) [[unlikely]] return Result::FileError;
  Result r = Result::Ok;
  bool changed = false;
  for (uint32_t round = 0; round < 2; ++round) {
    changed = false;
    r = collect(record, report, &changed);
    if (!changed) break;
  }
  if (changed) {
    (void)detail_.assign("the files are being replaced by newer ones");
    return Result::ServerError;
  }
  return r == Result::Ok ? make(record, report) : r;
}

// Gets the files that are missing. *changed: they are of another day than the list said.
Result LabelDownload::collect(KnowledgeRecord* record, Reporter& report, bool* changed) {
  allocators::IAllocator& a = store_.allocator();
  uint64_t have = store_.size_of(record->file, State::Unfinished);
  const auto last_end = [&] { return record->part_ends.count() ? record->part_ends[record->part_ends.count() - 1] : 0; };
  if (last_end() > have) record->part_ends.clear();
  if (record->part_count && record->part_ends.count() == record->part_count) return Result::Ok;      // (nothing to ask for)

  report.phase(Phase::Asking, 0, 0);
  String text(a);
  LabelList list(a);
  if (const Result r = web_.fetch(kLabelListUrl, kMaxLabelListBytes, report, &text); r != Result::Ok) return r == Result::NotThere ? Result::ServerError : r;
  if (!parse_label_list(text, &list)) {
    (void)detail_.assign("the list of files cannot be read");
    return Result::ServerError;
  }
  if (record->version != list.date.view() || (record->part_count && record->part_count != list.urls.count())) {
    // Another set than the one that was begun.
    (void)store_.remove(record->file);
    if (!record->file.assign(kLabelOffer) || !record->file.push_back('_') || !record->file.append(list.date) || !record->version.assign(list.date)) [[unlikely]] return Result::OutOfMemory;
    record->part_ends.clear();
    if (renamed_) renamed_(renamed_context_, record->file);
    if (store_.size_of(record->file, State::Finished)) return Result::AlreadyThere;
    have = store_.size_of(record->file, State::Unfinished);
  }
  record->part_count = static_cast<uint32_t>(list.urls.count());
  record->bytes = list.bytes;
  if (have == 0) record->part_bytes = store_.parts_for(record->bytes);
  // What is made of them takes one and a half times the room of the files, while they are still there.
  if (const Result room = store_.room_for((record->bytes > have ? record->bytes - have : 0) + record->bytes / 2 * 3); room != Result::Ok) return room;
  if (!store_.save(*record)) return Result::FileError;

  while (record->part_ends.count() < record->part_count) {
    const uint64_t start = last_end();
    const uint32_t part = static_cast<uint32_t>(record->part_ends.count());
    Check check = Check::Damaged;
    for (uint32_t attempt = 0; attempt < kTriesPerPart && check == Check::Damaged; ++attempt) {
      have = store_.size_of(record->file, State::Unfinished);
      // (it may have arrived just before everything stopped)
      Result r = attempt == 0 && have > start ? check_part(*record, start, have, report, &check) : Result::Ok;
      if (r == Result::Ok && check == Check::Damaged) {
        if (attempt > 0) r = cut_to(*record, start);
        if (r == Result::Ok) r = fetch_part(record, list.urls[part], start, report);
        have = store_.size_of(record->file, State::Unfinished);
        if (r == Result::Ok) r = check_part(*record, start, have, report, &check);
      }
      if (r != Result::Ok) return r;
    }
    if (check != Check::Good) {
      if (const Result r = cut_to(*record, start); r != Result::Ok) return r;
      if (check == Check::OtherSet) return *changed = true, Result::ServerError;
      (void)detail_.assign("a file is not what it should be");
      return Result::Damaged;
    }
    if (!record->part_ends.push_back(have)) [[unlikely]] return Result::OutOfMemory;
    record->bytes = record->bytes > have ? record->bytes : have;
    if (!store_.save(*record)) return Result::FileError;
  }
  return Result::Ok;
}

Result LabelDownload::cut_to(const KnowledgeRecord& record, uint64_t size) {
  ArchiveAppender out(store_);
  const Status s = out.open(record, size);
  return file_result(s == Status::Ok ? out.flush() : s);
}

Result LabelDownload::fetch_part(KnowledgeRecord* record, StringView url, uint64_t start, Reporter& report) {
  const uint64_t have = store_.size_of(record->file, State::Unfinished);
  ArchiveAppender out(store_);
  if (const Status s = out.open(*record, have > start ? have : start); s != Status::Ok) [[unlikely]] return file_result(s);
  Receiver receiver{out, report, start, have > start ? have - start : 0};
  for (uint32_t attempt = 0;; ++attempt) {
    const uint64_t before = receiver.size;
    receiver.start = receiver.position = 0;
    report.phase(Phase::Downloading, start + before, record->bytes);
    const bool arrived = network_.download(url, before, 0, &receiver.start, &receive, &receiver, report.cancel_flag());
    const Status flushed = receiver.status == Status::Ok ? out.flush() : receiver.status;
    if (flushed != Status::Ok) [[unlikely]] return file_result(flushed);
    if (report.cancelled()) return Result::Cancelled;
    if (arrived && receiver.size) return Result::Ok;
    (void)detail_.assign(receiver.nonsense ? StringView("the server sent something else than was asked for") : network_.last_error());
    if (receiver.nonsense) return Result::ServerError;
    if (detail_.view().ends_with("404") || detail_.view().ends_with("403")) return Result::NotThere;
    if (detail_.view().ends_with("416")) return Result::Ok;      // (there is nothing behind what is here: the check says whether it is good)
    if (receiver.size - before >= kRealProgress) attempt = 0;
    if (attempt >= retries_) return Result::NoConnection;
    if (!web_.pause(attempt, report)) return Result::Cancelled;
  }
}

// (if the end is missing, that is seen at once)
Result LabelDownload::check_part(const KnowledgeRecord& record, uint64_t start, uint64_t end, Reporter& report, Check* check) {
  *check = Check::Damaged;
  UniquePointer<media::IByteSource> source;
  if (const Status s = store_.open_source(record.file, State::Unfinished, &source); s != Status::Ok) [[unlikely]] return file_result(s);
  if (end <= start) return Result::Ok;
  PartSource part(*source, start, end);
  media::ZipReader zip(store_.allocator(), part);
  if (!zip.open() || zip.entries().size() != 1) return Result::Ok;
  const media::ZipEntry& member = zip.entries()[0];
  report.phase(Phase::Checking, 0, member.size);
  PartCheck all(store_.allocator(), record.version, start == 0, report, member.size);
  const bool whole = zip.extract_to(member, all);
  if (report.cancelled()) return Result::Cancelled;
  if (all.out_of_memory()) [[unlikely]] return Result::OutOfMemory;
  if (whole && all.is_whole()) *check = Check::Good;
  else if (all.other_set) *check = Check::OtherSet;
  return Result::Ok;
}

// ---- the library ----------------------------------------------------------------------------------------------------------------------------------------------

Result LabelDownload::make(KnowledgeRecord* record, Reporter& report) {
  const uint64_t size = record->part_ends[record->part_ends.count() - 1];
  // (how long each step takes, in bytes of the files)
  const uint64_t index_work = size / 16, seal_work = size / 8, total = size + index_work + seal_work;
  report.phase(Phase::Preparing, 0, total);
  const uint64_t split = store_.parts_for(0);
  struct Step {
    Reporter& report;
    uint64_t start, size;
    static void told(void* context, uint64_t done, uint64_t all) {
      Step& s = *static_cast<Step*>(context);
      s.report.advance(s.start + (all ? static_cast<uint64_t>(static_cast<double>(s.size) * (static_cast<double>(done < all ? done : all) / static_cast<double>(all))) : 0));
    }
  };
  Result result = Result::Ok;
  bool worthless = false;      // the files themselves are no good
  {
    ArchiveAppender made(store_), runs(store_), index(store_);
    Status s = made.open(record->file, State::Made, split, 0);
    if (s == Status::Ok) s = runs.open(record->file, State::Runs, split, 0);
    if (s == Status::Ok) s = index.open(record->file, State::Index, split, 0);
    AppenderOutput to_made(made), to_runs(runs), to_index(index);
    LabelLibrary library(store_.allocator(), to_made, to_runs, to_index, Stop{[](void* context) { return static_cast<Reporter*>(context)->cancelled(); }, &report});
    const auto understood = [&](LabelLibraryResult r) {
      switch (r) {
        case LabelLibraryResult::Ok: return true;
        case LabelLibraryResult::Stopped: result = Result::Cancelled; break;
        case LabelLibraryResult::OutOfMemory: result = Result::OutOfMemory; break;
        case LabelLibraryResult::File: result = report.cancelled() ? Result::Cancelled : file_result(library.status()); break;
        case LabelLibraryResult::Damaged:
        case LabelLibraryResult::OtherSet: result = Result::Damaged, worthless = true; break;
      }
      return false;
    };
    UniquePointer<media::IByteSource> source;
    if (s == Status::Ok) s = store_.open_source(record->file, State::Unfinished, &source);
    result = file_result(s);
    bool good = result == Result::Ok && understood(library.begin());
    for (uint64_t i = 0, start = 0; good && i < record->part_ends.count(); start = record->part_ends[i++]) {
      const uint64_t end = record->part_ends[i];
      PartSource part(*source, start, end);
      Step step{report, start, end - start};
      good = understood(library.add_file(part, {&Step::told, &step}));
    }
    if (good && !library.is_complete()) good = understood(LabelLibraryResult::Damaged);
    good = good && understood(library.end_files());
    const auto reopen = [&](ArchiveAppender& out, State state) {
      result = file_result(out.flush());
      if (result == Result::Ok) result = file_result(store_.open_source(record->file, state, &source));
      return result == Result::Ok;
    };
    if (good && (good = reopen(runs, State::Runs))) {
      Step step{report, size, index_work};
      good = understood(library.make_index(*source, {&Step::told, &step}));
    }
    good = good && reopen(index, State::Index) && understood(library.finish(*source));
    if (good) result = file_result(made.flush());
    source.reset();
    if (result == Result::Ok) result = file_result(store_.write_start(record->file, State::Made, library.archive_header()));
  }
  (void)store_.discard(record->file, State::Runs);
  (void)store_.discard(record->file, State::Index);
  if (result == Result::Ok) {
    record->part_bytes = split;
    result = seal(record, size + index_work, total, report);
  }
  if (result != Result::Ok) {
    (void)store_.discard(record->file, State::Made);
    if (worthless) (void)store_.remove(record->file);
    return result;
  }
  // The library takes the place of the files it was made of.
  KnowledgeRecord done(store_.allocator());
  if (!copy_record(*record, &done)) [[unlikely]] return Result::OutOfMemory;
  done.part_count = 0;
  done.part_ends.clear();
  done.bytes = store_.size_of(record->file, State::Made);
  if (result = store_.finish(done, State::Made); result != Result::Ok) {
    (void)store_.save(*record);      // (the files are still there: next time it is made again)
    return result;
  }
  (void)store_.discard(record->file, State::Unfinished);
  done.finished = true, done.have = done.bytes;
  return copy_record(done, record) ? Result::Ok : Result::OutOfMemory;
}

// Puts the checksum at the end, and sees on the way that everything can be read.
Result LabelDownload::seal(KnowledgeRecord* record, uint64_t done, uint64_t total, Reporter& report) {
  UniquePointer<media::IByteSource> source;
  if (const Status s = store_.open_source(record->file, State::Made, &source); s != Status::Ok) [[unlikely]] return file_result(s);
  ByteBuffer buffer(store_.allocator());
  if (!buffer.append_unwritten(kPiece)) [[unlikely]] return Result::OutOfMemory;
  crypto::Hasher hasher(crypto::HashKind::Md5);
  const uint64_t size = source->size();
  for (uint64_t at = 0; at < size;) {
    if (report.cancelled()) return Result::Cancelled;
    const ByteView piece = buffer.writable_view().at_most(size - at);
    if (!media::read_exact(*source, at, piece)) [[unlikely]] return Result::FileError;
    hasher.update(piece);
    at += piece.size();
    report.advance(done + static_cast<uint64_t>(static_cast<double>(total - done) * (static_cast<double>(at) / static_cast<double>(size))));
  }
  source.reset();
  uint8_t digest[crypto::kMaxHashSize];
  hasher.finish(digest);
  ArchiveAppender out(store_);
  Status s = out.open(record->file, State::Made, record->part_bytes, size);
  if (s == Status::Ok) s = out.append(ConstByteView(digest).first(crypto::hash_size(crypto::HashKind::Md5)));
  return file_result(s == Status::Ok ? out.flush() : s);
}

}  // namespace knowledge
