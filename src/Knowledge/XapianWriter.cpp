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

#include "Knowledge/XapianWriter.hpp"
#include "Media/Zstd.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"
#include "Utility/UniquePointer.hpp"

namespace knowledge {

using filesystem::Status;

namespace {

constexpr uint8_t kMagic[] = {0x0F, 0x0D, 'X', 'a', 'p', 'i', 'a', 'n', ' ', 'G', 'l', 'a', 's', 's'};
constexpr uint32_t kRevision = 1, kDirectory = 11;
constexpr uint32_t kMaxItem = (XapianWriter::kBlockBytes - kDirectory - 4 * 2) / 4;      // (four fit into a block at least)
constexpr uint32_t kChunkBytes = 2000;      // of a list of documents, about
constexpr uint64_t kRunBuffer = 128u << 10;

// Numbers of seven bits per byte, the lowest first.
[[nodiscard]] bool put_number(uint64_t v, ByteBuffer* out) {
  uint8_t bytes[10];
  uint32_t n = 0;
  for (; v >= 0x80; v >>= 7) bytes[n++] = static_cast<uint8_t>(v | 0x80);
  bytes[n++] = static_cast<uint8_t>(v);
  return out->append(ConstByteView(bytes).first(n));
}
// Document numbers in keys, so that they sort as bytes (XapianIndex.cpp).
[[nodiscard]] bool put_sorted(uint32_t value, ByteBuffer* out) {
  if (value < 0x8000) return out->put8(static_cast<uint8_t>(value >> 8)) && out->put8(static_cast<uint8_t>(value));
  const uint32_t length = (69 - static_cast<uint32_t>(__builtin_clzll(value))) / 7;
  const uint8_t mark = static_cast<uint8_t>(0xFFu << (10 - length));
  for (uint32_t i = length; i-- > 0;) {
    const uint8_t byte = static_cast<uint8_t>(uint64_t{value} >> (8 * i));
    if (!out->put8(i + 1 == length ? static_cast<uint8_t>(byte | mark) : byte)) [[unlikely]] return false;
  }
  return true;
}
[[nodiscard]] bool put_term(StringView term, ByteBuffer* out) {
  for (const uint8_t c : term.bytes())
    if (!out->put8(c) || (c == 0 && !out->put8(0xFF))) [[unlikely]] return false;
  return true;
}
[[nodiscard]] bool put16_high_first(uint32_t v, ByteBuffer* out) { return out->put8(static_cast<uint8_t>(v >> 8)) && out->put8(static_cast<uint8_t>(v)); }
[[nodiscard]] bool put32_high_first(uint32_t v, ByteBuffer* out) { return put16_high_first(v >> 16, out) && put16_high_first(v & 0xFFFF, out); }

}  // namespace

// ---- a table ----------------------------------------------------------------------------------------------------------------------------------------------

// A B-tree made from items that come in the order of their keys: blocks are filled one after the other and written when they are full.
class XapianWriter::Table {
 public:
  Table(allocators::IAllocator& allocator, IByteOutput& out, uint32_t* next_block) : allocator_(allocator), out_(out), next_block_(next_block), levels_(allocator), item_(allocator) {}

  // `key` is at most 252 bytes long, and behind the one before.
  [[nodiscard]] Status add(ConstByteView key, ConstByteView tag) {
    ++entries_;
    for (uint32_t component = 1;; ++component) {
      const uint32_t head = 3 + static_cast<uint32_t>(key.size()) + (component > 1 ? 2 : 0);
      const ConstByteView piece = tag.at_most(kMaxItem - head);
      tag = tag.dropped(piece.size());
      const bool last = tag.empty();
      const uint32_t size = head + static_cast<uint32_t>(piece.size());
      item_.clear();
      if (!put16_high_first((size - 3) | (last ? 0x4000u : 0) | (component == 1 ? 0x2000u : 0), &item_) || !item_.put8(static_cast<uint8_t>(key.size())) || !item_.append(key) ||
          (component > 1 && !put16_high_first(component, &item_)) || !item_.append(piece)) [[unlikely]] return Status::OutOfMemory;
      if (component > 0xFFFF) [[unlikely]] return Status::InvalidArgument;
      if (const Status s = put(0, key, component); s != Status::Ok) [[unlikely]] return s;
      if (last) return Status::Ok;
    }
  }
  [[nodiscard]] Status finish() {
    for (uint32_t level = 0; level < levels_.count(); ++level) {
      if (level + 1 == levels_.count()) root_ = *next_block_, level_ = level;      // (nothing beside it: the top)
      const Status s = level + 1 == levels_.count() ? write(level) : close(level);
      if (s != Status::Ok) [[unlikely]] return s;
    }
    return Status::Ok;
  }
  // The table's part of the first block.
  [[nodiscard]] bool describe(uint32_t compress_from, ByteBuffer* out) const {
    const bool empty = entries_ == 0;
    ByteBuffer unused(allocator_);      // the list of free blocks: where they would begin, and that there are none
    if (!empty && (!put_number(kRevision, &unused) || !put_number(*next_block_, &unused) || !unused.put_zeros(4))) [[unlikely]] return false;
    return put_number(root_, out) && put_number(level_ << 2 | (empty ? 3u : 0u), out) && put_number(entries_, out) && put_number(kBlockBytes >> 11, out) && put_number(compress_from, out) &&
           put_number(unused.size(), out) && out->append(unused.view());
  }

 private:
  struct Level {
    explicit Level(allocators::IAllocator& a) : bytes(a), first_key(a) {}
    ByteBuffer bytes;                  // the block
    uint32_t items = 0, free_end = kBlockBytes;
    ByteBuffer first_key;
    uint32_t first_component = 1;
  };
  bool fits(const Level& l, uint64_t size) const { return kDirectory + (l.items + 1) * 2 + size <= l.free_end; }

  // Puts item_ into the block of a level that is being filled; `key` is the item's.
  Status put(uint32_t level, ConstByteView key, uint32_t component) {
    if (level == levels_.count()) {
      UniquePointer<Level> l = UniquePointer<Level>::make(allocator_, allocator_);
      if (!l || !l->bytes.put_zeros(kBlockBytes) || !levels_.push_back(util::move(l))) [[unlikely]] return Status::OutOfMemory;
    }
    Level& l = *levels_[level];
    if (!fits(l, item_.size())) {
      ByteBuffer kept(allocator_);      // (closing goes up, through item_ as well)
      if (!kept.append(item_.view())) [[unlikely]] return Status::OutOfMemory;
      if (const Status s = close(level); s != Status::Ok) [[unlikely]] return s;
      item_.clear();
      if (!item_.append(kept.view())) [[unlikely]] return Status::OutOfMemory;
    }
    if (l.items == 0) {
      l.first_key.clear();
      if (!l.first_key.append(key)) [[unlikely]] return Status::OutOfMemory;
      l.first_component = component;
    }
    const uint32_t at = l.free_end - static_cast<uint32_t>(item_.size());
    l.bytes.writable_view().subview(at, item_.size()).copy_from(item_.view());
    l.bytes.writable_view()[kDirectory + l.items * 2] = static_cast<uint8_t>(at >> 8);
    l.bytes.writable_view()[kDirectory + l.items * 2 + 1] = static_cast<uint8_t>(at);
    l.free_end = at;
    ++l.items;
    return Status::Ok;
  }
  // Writes a level's block and tells the level above.
  Status close(uint32_t level) {
    const uint32_t number = *next_block_;
    if (const Status s = write(level); s != Status::Ok) [[unlikely]] return s;
    Level& l = *levels_[level];
    item_.clear();
    if (!put32_high_first(number, &item_) || !item_.put8(static_cast<uint8_t>(l.first_key.size())) || !item_.append(l.first_key.view()) || !put16_high_first(l.first_component, &item_)) [[unlikely]] return Status::OutOfMemory;
    return put(level + 1, l.first_key.view(), l.first_component);
  }
  Status write(uint32_t level) {
    Level& l = *levels_[level];
    const uint32_t end = kDirectory + l.items * 2, free = l.free_end - end;
    const ByteView b = l.bytes.writable_view();
    b[0] = b[1] = b[2] = 0, b[3] = kRevision, b[4] = static_cast<uint8_t>(level);
    b[5] = b[7] = static_cast<uint8_t>(free >> 8), b[6] = b[8] = static_cast<uint8_t>(free);
    b[9] = static_cast<uint8_t>(end >> 8), b[10] = static_cast<uint8_t>(end);
    const Status s = out_.append(b);
    b.fill(0);
    l.items = 0, l.free_end = kBlockBytes;
    ++*next_block_;
    return s;
  }

  allocators::IAllocator& allocator_;
  IByteOutput& out_;
  uint32_t* next_block_;
  List<UniquePointer<Level>> levels_;
  ByteBuffer item_;
  uint32_t root_ = 0, level_ = 0;
  uint64_t entries_ = 0;
};

// ---- gathering --------------------------------------------------------------------------------------------------------------------------------------------

XapianWriter::XapianWriter(allocators::IAllocator& a, IByteOutput& scratch, uint64_t scratch_at, uint32_t run_postings)
    : allocator_(a), scratch_(scratch), scratch_at_(scratch_at), run_postings_(run_postings), runs_(a), lengths_(a), data_(a), data_ends_(a), notes_(a), header_(a) {}

bool XapianWriter::Run::grow() {
  const uint64_t count = buckets.count() ? buckets.count() * 2 : 1024;
  buckets.clear();
  if (!buckets.resize(count)) [[unlikely]] return false;
  for (uint32_t i = 0; i < terms.count(); ++i) {
    uint64_t place = terms[i].hash & (count - 1);
    while (buckets[place]) place = (place + 1) & (count - 1);
    buckets[place] = i + 1;
  }
  return true;
}

bool XapianWriter::add_term(StringView term, uint32_t count) {
  if (term.empty() || term.size() > kMaxTermBytes || count == 0) return true;
  if (!run_ && !(run_ = UniquePointer<Run>::make(allocator_, allocator_))) [[unlikely]] return false;
  if (run_->terms.count() * 2 >= run_->buckets.count() && !run_->grow()) [[unlikely]] return false;
  const uint64_t hash = media::xxh64(term.bytes()), mask = run_->buckets.count() - 1;
  uint64_t place = hash & mask;
  for (; run_->buckets[place]; place = (place + 1) & mask) {
    const Term& known = run_->terms[run_->buckets[place] - 1];
    if (known.hash == hash && run_->text_of(known) == term) break;
  }
  if (!run_->buckets[place]) {
    Term t;
    t.hash = hash, t.text = static_cast<uint32_t>(run_->texts.size()), t.length = static_cast<uint32_t>(term.size());
    if (!run_->texts.append(term.bytes()) || !run_->terms.push_back(t)) [[unlikely]] return false;
    run_->buckets[place] = static_cast<uint32_t>(run_->terms.count());
  }
  Term& t = run_->terms[run_->buckets[place] - 1];
  const uint32_t document = documents() + 1;
  if (t.postings == 0 || run_->postings[t.last].document != document) {
    t.last = static_cast<uint32_t>(run_->postings.count());
    ++t.postings;
    if (!run_->postings.push_back({run_->buckets[place] - 1, document, 0})) [[unlikely]] return false;
  }
  Posting& p = run_->postings[t.last];
  p.count += count;
  most_ = p.count > most_ ? p.count : most_;
  length_ += count;
  return true;
}

Status XapianWriter::end_document(StringView data) {
  if (documents() >= 0xFFFFFFF0u) [[unlikely]] return Status::InvalidArgument;
  if (!data_.append(data.bytes()) || !data_ends_.push_back(data_.size()) || !lengths_.push_back(length_)) [[unlikely]] return Status::OutOfMemory;
  length_ = 0;
  return run_ && (run_->postings.count() >= run_postings_ || run_->texts.size() >= (64u << 20)) ? flush_run() : Status::Ok;
}

bool XapianWriter::add_note(StringView name, StringView value) {
  Note n(allocator_);
  return n.name.assign(name) && n.value.assign(value) && notes_.push_back(util::move(n));
}

// A run in the scratch file: the terms in order, each with its length, text, number of documents, how often it is there in all, how many bytes follow, and then the
// documents (the first number, then the steps) with their counts.
Status XapianWriter::flush_run() {
  if (!run_) return Status::Ok;
  List<uint32_t> sorted(allocator_), starts(allocator_), places(allocator_);
  if (!sorted.resize(run_->terms.count()) || !starts.resize(run_->terms.count() + 1) || !places.resize(run_->postings.count())) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t i = 0; i < run_->terms.count(); ++i) sorted[i] = i, starts[i + 1] = starts[i] + run_->terms[i].postings;
  // (they are in the order of the documents already)
  for (uint32_t i = 0; i < run_->postings.count(); ++i) places[starts[run_->postings[i].term]++] = i;
  proofing::sort_in_place(sorted.view(), [this](uint32_t a, uint32_t b) { return run_->text_of(run_->terms[a]) < run_->text_of(run_->terms[b]); });
  Extent run;
  run.start = scratch_at_;
  ByteBuffer out(allocator_), list(allocator_);
  Status s = Status::Ok;
  for (const uint32_t which : sorted) {
    const Term& t = run_->terms[which];
    const uint32_t end = starts[which];
    uint64_t all = 0;
    uint32_t before = 0;
    list.clear();
    for (uint32_t i = end - t.postings; i < end; ++i) {
      const Posting& p = run_->postings[places[i]];
      if (!put_number(p.document - before, &list) || !put_number(p.count, &list)) [[unlikely]] return Status::OutOfMemory;
      before = p.document;
      all += p.count;
    }
    if (!put_number(t.length, &out) || !out.append(run_->text_of(t).bytes()) || !put_number(t.postings, &out) || !put_number(all, &out) || !put_number(list.size(), &out) || !out.append(list.view())) [[unlikely]] return Status::OutOfMemory;
    if (out.size() < (1u << 20)) continue;
    scratch_at_ += out.size();
    if (s = scratch_.append(out.view()); s != Status::Ok) [[unlikely]] return s;
    out.clear();
  }
  scratch_at_ += out.size();
  if (s = scratch_.append(out.view()); s != Status::Ok) [[unlikely]] return s;
  run.end = scratch_at_;
  run_.reset();
  return runs_.push_back(run) ? Status::Ok : Status::OutOfMemory;
}

// ---- merging ----------------------------------------------------------------------------------------------------------------------------------------------

// Reads a run: the head of a term, then its documents.
class XapianWriter::RunReader {
 public:
  RunReader(allocators::IAllocator& allocator, media::IByteSource& source, const Extent& run) : term(allocator), source_(source), buffer_(allocator), at_(run.start), end_(run.end) {}
  String term;
  uint64_t documents = 0, all = 0;
  bool at_end = false, failed = false;

  void next_term() {
    uint64_t length = 0, bytes = 0;
    if (position_ == filled_ && at_ == end_) return void(at_end = true);
    term.clear();
    length = number();
    if (length > kMaxTermBytes) failed = true;
    for (uint64_t i = 0; i < length && !failed; ++i) failed = !term.push_back(static_cast<char>(byte())) || failed;
    documents = number(), all = number(), bytes = number();
    (void)bytes;
    document = 0, left_ = documents;
  }
  uint32_t document = 0, count = 0;
  bool next_document() {
    if (left_ == 0 || failed) return false;
    --left_;
    document += static_cast<uint32_t>(number());
    count = static_cast<uint32_t>(number());
    return !failed;
  }
  uint64_t done() const { return at_; }

 private:
  uint8_t byte() {
    if (position_ == filled_) {
      const uint64_t wanted = end_ - at_ < kRunBuffer ? end_ - at_ : kRunBuffer;
      if (failed || wanted == 0 || (buffer_.size() == 0 && !buffer_.append_unwritten(kRunBuffer)) || !media::read_exact(source_, at_, buffer_.writable_view().first(wanted))) [[unlikely]] {
        failed = true;
        return 0;
      }
      at_ += wanted, position_ = 0, filled_ = wanted;
    }
    return buffer_.view()[position_++];
  }
  uint64_t number() {
    uint64_t v = 0;
    for (uint32_t shift = 0; shift < 64; shift += 7) {
      const uint8_t b = byte();
      v |= uint64_t{b & 0x7Fu} << shift;
      if (b < 0x80) return v;
    }
    failed = true;
    return 0;
  }
  media::IByteSource& source_;
  ByteBuffer buffer_;
  uint64_t at_, end_, position_ = 0, filled_ = 0, left_ = 0;
};

// Writes one list of documents, in pieces.
class XapianWriter::ListWriter {
 public:
  ListWriter(allocators::IAllocator& allocator, Table& table) : table_(table), key_(allocator), tag_(allocator), chunk_(allocator) {}

  // `key` is the term's (or the one of the lengths, which has no zero between it and a document's number).
  [[nodiscard]] bool begin(ConstByteView key, bool is_term, uint64_t documents, uint64_t all) {
    key_.clear();
    is_term_ = is_term, first_piece_ = true, documents_ = documents, all_ = all;
    name_ = key.size();
    chunk_.clear();
    return key_.append(key);
  }
  [[nodiscard]] Status add(uint32_t document, uint32_t count) {
    if (chunk_.size() >= kChunkBytes)
      if (const Status s = write(/*last=*/false); s != Status::Ok) [[unlikely]] return s;
    const bool starts = chunk_.size() == 0;
    const bool good = (starts || put_number(document - last_ - 1, &chunk_)) && put_number(count, &chunk_);
    first_ = starts ? document : first_;
    last_ = document;
    return good ? Status::Ok : Status::OutOfMemory;
  }
  [[nodiscard]] Status end() { return write(/*last=*/true); }

 private:
  Status write(bool last) {
    tag_.clear();
    key_.truncate(name_);
    const bool good = first_piece_ ? put_number(documents_, &tag_) && put_number(all_, &tag_) && put_number(first_ - 1, &tag_) : (!is_term_ || key_.put8(0)) && put_sorted(first_, &key_);
    if (!good || !tag_.put8(last ? '1' : '0') || !put_number(last_ - first_, &tag_) || !tag_.append(chunk_.view())) [[unlikely]] return Status::OutOfMemory;
    first_piece_ = false;
    chunk_.clear();
    return table_.add(key_.view(), tag_.view());
  }
  Table& table_;
  ByteBuffer key_, tag_, chunk_;
  uint64_t name_ = 0, documents_ = 0, all_ = 0;
  uint32_t first_ = 0, last_ = 0;
  bool is_term_ = false, first_piece_ = false;
};

Status XapianWriter::write_documents(Table* table) {
  ByteBuffer key(allocator_);
  uint64_t start = 0;
  for (uint32_t i = 0; i < documents(); ++i) {
    key.clear();
    if (!put_sorted(i + 1, &key)) [[unlikely]] return Status::OutOfMemory;
    if (const Status s = table->add(key.view(), data_.view().subview(start, data_ends_[i] - start)); s != Status::Ok) [[unlikely]] return s;
    start = data_ends_[i];
  }
  return table->finish();
}

Status XapianWriter::finish(media::IByteSource& scratch, IByteOutput& out, ConstByteView uuid, Stop stop, Progress progress) {
  if (const Status s = flush_run(); s != Status::Ok) [[unlikely]] return s;
  uint32_t next_block = 1;
  ByteBuffer first(allocator_), key(allocator_);
  if (!first.put_zeros(kBlockBytes)) [[unlikely]] return Status::OutOfMemory;
  Status s = out.append(first.view());
  Table postings(allocator_, out, &next_block), records(allocator_, out, &next_block);

  for (const Note& n : notes_) {
    key.clear();
    if (!key.put8(0x00) || !key.put8(0xC0) || !key.append(n.name.view().bytes())) [[unlikely]] return Status::OutOfMemory;
    if (s == Status::Ok) s = postings.add(key.view(), n.value.view().bytes());
  }
  ListWriter list(allocator_, postings);
  uint64_t total = 0;
  uint32_t shortest = 0xFFFFFFFFu, longest = 0;
  if (documents() > 0) {
    constexpr uint8_t kLengths[] = {0x00, 0xE0};
    if (!list.begin(ConstByteView(kLengths), /*is_term=*/false, 0, 0)) [[unlikely]] return Status::OutOfMemory;
    for (uint32_t i = 0; i < documents() && s == Status::Ok; ++i) {
      const uint32_t length = lengths_[i];
      s = list.add(i + 1, length);
      total += length;
      shortest = length < shortest ? length : shortest;
      longest = length > longest ? length : longest;
    }
    if (s == Status::Ok) s = list.end();
  }

  List<UniquePointer<RunReader>> runs(allocator_);
  for (const Extent& run : runs_) {
    UniquePointer<RunReader> r = UniquePointer<RunReader>::make(allocator_, allocator_, scratch, run);
    if (!r) [[unlikely]] return Status::OutOfMemory;
    r->next_term();
    if (!runs.push_back(util::move(r))) [[unlikely]] return Status::OutOfMemory;
  }
  String term(allocator_);
  for (uint32_t round = 0; s == Status::Ok; ++round) {
    // The first term of all, and who has it. (The documents of a later run are behind those of the ones before it.)
    const RunReader* least = nullptr;
    uint64_t documents = 0, all = 0;
    for (const UniquePointer<RunReader>& r : runs) {
      if (r->failed) [[unlikely]] return Status::IoError;
      if (!r->at_end && (!least || r->term.view() < least->term.view())) least = r.get();
    }
    if (!least) break;
    if (!term.assign(least->term)) [[unlikely]] return Status::OutOfMemory;
    for (const UniquePointer<RunReader>& r : runs)
      if (!r->at_end && r->term == term.view()) documents += r->documents, all += r->all;
    key.clear();
    if (!put_term(term, &key) || !list.begin(key.view(), /*is_term=*/true, documents, all)) [[unlikely]] return Status::OutOfMemory;
    for (const UniquePointer<RunReader>& r : runs) {
      if (r->at_end || r->term != term.view()) continue;
      while (s == Status::Ok && r->next_document()) s = list.add(r->document, r->count);
      if (r->failed) [[unlikely]] return Status::IoError;
      r->next_term();
    }
    if (s == Status::Ok) s = list.end();
    if (round % 1024 == 0) {
      if (stop()) return Status::IoError;      // (who asked for it knows)
      uint64_t done = 0;
      for (uint64_t i = 0; i < runs.count(); ++i) done += runs[i]->done() - runs_[i].start;
      if (progress.function) progress.function(progress.context, done);
    }
  }
  if (s == Status::Ok) s = postings.finish();
  if (s == Status::Ok) s = write_documents(&records);
  if (s != Status::Ok) [[unlikely]] return s;

  // postings, records, then what is not there: terms of documents, positions, spellings, synonyms
  header_.clear();
  ByteBuffer& h = header_;
  const Table none(allocator_, out, &next_block);
  bool good = uuid.size() == 16 && h.append(ConstByteView(kMagic)) && h.put8(0x04) && h.put8(0x6E) && h.append(uuid) && put_number(kRevision, &h);
  good = good && postings.describe(0, &h) && records.describe(0, &h) && none.describe(18, &h) && none.describe(0, &h) && none.describe(18, &h) && none.describe(0, &h);
  good = good && put_number(documents(), &h) && put_number(0, &h) && put_number(documents() ? shortest : 0, &h) && put_number(most_, &h) && put_number(longest - (documents() ? shortest : 0), &h) &&
         put_number(0, &h) && put_number(total, &h) && put_number(0, &h);
  return good && h.size() < kBlockBytes && h.put_zeros(kBlockBytes - h.size()) ? Status::Ok : Status::OutOfMemory;
}

}  // namespace knowledge
