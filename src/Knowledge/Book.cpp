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

#include "Knowledge/Book.hpp"
#include "Knowledge/SearchText.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace {

constexpr uint64_t kMaxIndexInMemory = 64u << 20;

// An index where it lies in the archive.
class IndexInArchive final : public media::IByteSource {
 public:
  IndexInArchive(ZimArchive& archive, const ZimRange& range) : archive_(archive), range_(range) {}
  uint64_t size() const override { return range_.length; }
  uint64_t read(uint64_t offset, ByteView out) override {
    if (offset >= range_.length) return 0;
    const ByteView wanted = out.at_most(range_.length - offset);
    return archive_.read_file(range_.offset + offset, wanted) ? wanted.size() : 0;
  }

 private:
  ZimArchive& archive_;
  const ZimRange range_;
};

// One that the archive has compressed.
class IndexInMemory final : public media::IByteSource {
 public:
  explicit IndexInMemory(allocators::IAllocator& allocator) : bytes(allocator) {}
  uint64_t size() const override { return bytes.size(); }
  uint64_t read(uint64_t offset, ByteView out) override { return media::MemoryByteSource(bytes.view()).read(offset, out); }
  ByteBuffer bytes;
};

}  // namespace

void Book::read_text(StringView name, String* out) {
  if (archive_.metadata(name, out) != ZimResult::Ok) out->clear();
}

UniquePointer<XapianIndex> Book::open_index(StringView path) {
  allocators::IAllocator& allocator = archive_.allocator();
  ZimEntry entry(allocator);
  ZimRange range;
  UniquePointer<media::IByteSource> source;
  if (archive_.find('X', path, &entry) != ZimResult::Ok) {
    // (archives from before 2017 have the index of the texts under this name)
    if (path != "fulltext/xapian" || archive_.find('Z', "/fulltextIndex/xapian", &entry) != ZimResult::Ok) return {};
  }
  const ZimResult where = archive_.place_of(entry, &range);
  if (where == ZimResult::Ok) {
    source = UniquePointer<media::IByteSource>::make_as<IndexInArchive>(allocator, archive_, range);
  } else if (where == ZimResult::Unsupported) {
    UniquePointer<IndexInMemory> memory = UniquePointer<IndexInMemory>::make(allocator, allocator);
    if (!memory || archive_.read(entry, kMaxIndexInMemory, &memory->bytes) != ZimResult::Ok) return {};
    source = util::move(memory);
  }
  UniquePointer<XapianIndex> index = UniquePointer<XapianIndex>::make(allocator, allocator);
  if (!source || !index || !index->open(util::move(source)) || index->documents() == 0) return {};
  return index;
}

ZimResult Book::open(StringView name, UniquePointer<media::IByteSource> source) {
  const ZimResult result = archive_.open(util::move(source));
  if (result != ZimResult::Ok) return result;
  if (!name_.assign(name)) [[unlikely]] return ZimResult::OutOfMemory;
  for (const uint8_t b : archive_.header().uuid) {
    constexpr StringView kDigits = "0123456789abcdef";
    if (!host_.push_back(kDigits[b >> 4]) || !host_.push_back(kDigits[b & 15])) [[unlikely]] return ZimResult::OutOfMemory;
  }
  read_text("Title", &title_);
  read_text("Description", &description_);
  read_text("Language", &language_);
  read_text("Date", &date_);
  read_text("Creator", &creator_);
  if (title_.view().trimmed().empty() && !title_.assign(name)) [[unlikely]] return ZimResult::OutOfMemory;
  titles_ = open_index("title/xapian");
  text_ = open_index("fulltext/xapian");
  if (text_) {
    allocators::IAllocator& allocator = archive_.allocator();
    String note(allocator), folded(allocator);
    // (what the index was written for counts, not what the archive says)
    stemming_ = stemming_of(text_->note("language", &note) && !note.empty() ? note.view() : language_.view());
    if (text_->note("stopwords", &note)) {
      StringView rest = note, word;
      while (rest.next_token('\n', &word)) {
        String kept(allocator);
        if (word.trimmed().empty()) continue;
        if (!kept.assign(word.trimmed()) || !stop_words_.push_back(util::move(kept))) [[unlikely]] return ZimResult::OutOfMemory;
      }
      proofing::sort_in_place(stop_words_.view(), [](const String& a, const String& b) { return a.view() < b.view(); });
    }
  }
  return ZimResult::Ok;
}

bool Book::is_stop_word(StringView folded) const {
  uint64_t low = 0, high = stop_words_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (stop_words_[middle].view() < folded) low = middle + 1;
    else high = middle;
  }
  return low < stop_words_.count() && stop_words_[low] == folded;
}

}  // namespace knowledge
