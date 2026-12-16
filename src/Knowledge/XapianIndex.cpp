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

#include "Knowledge/XapianIndex.hpp"
#include "Media/Zlib.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace {

constexpr uint8_t kMagic[] = {0x0F, 0x0D, 'X', 'a', 'p', 'i', 'a', 'n', ' ', 'G', 'l', 'a', 's', 's'};
constexpr uint32_t kFreeBlockLevel = 254;
constexpr uint64_t kDirectory = 11;      // where a block's list of items starts

// Numbers of seven bits per byte, the lowest first. (A whole one is at most 64 bits; what does not fit is an error.)
[[nodiscard]] bool number(ByteReader& in, uint64_t* out) {
  uint64_t value = 0;
  for (uint32_t shift = 0; shift < 64; shift += 7) {
    const uint8_t byte = in.u8();
    if (!in.ok() || (shift == 63 && byte > 1)) [[unlikely]] return false;
    value |= uint64_t{byte & 0x7Fu} << shift;
    if (byte < 0x80) {
      *out = value;
      return true;
    }
  }
  return false;
}
[[nodiscard]] bool number(ByteReader& in, uint32_t* out) {
  uint64_t wide = 0;
  if (!number(in, &wide) || wide > UINT32_MAX) [[unlikely]] return false;
  *out = static_cast<uint32_t>(wide);
  return true;
}
[[nodiscard]] bool text(ByteReader& in, ConstByteView* out) {
  uint64_t length = 0;
  if (!number(in, &length)) [[unlikely]] return false;
  *out = in.take(length);
  return in.ok();
}
[[nodiscard]] bool flag(ByteReader& in, bool* out) {
  const uint8_t c = in.u8();
  *out = c == '1';
  return in.ok() && (c == '0' || c == '1');
}

// Document numbers in keys are written so that they sort as bytes: two bytes below 0x8000, otherwise as many leading ones as there are bytes more than that.
[[nodiscard]] bool put_sorted(uint32_t value, ByteBuffer* out) {
  if (value < 0x8000) return out->put8(static_cast<uint8_t>(value >> 8)) && out->put8(static_cast<uint8_t>(value));
  const uint32_t length = (69 - static_cast<uint32_t>(__builtin_clzll(value))) / 7;      // (all bytes: 3 to 5)
  const uint8_t mark = static_cast<uint8_t>(0xFFu << (10 - length));
  for (uint32_t i = length; i-- > 0;) {
    const uint8_t byte = static_cast<uint8_t>(uint64_t{value} >> (8 * i));
    if (!out->put8(i + 1 == length ? static_cast<uint8_t>(byte | mark) : byte)) [[unlikely]] return false;
  }
  return true;
}
[[nodiscard]] bool take_sorted(ByteReader& in, uint32_t* out) {
  const uint8_t first = in.u8();
  if (!in.ok() || first == 0xFF) [[unlikely]] return false;
  if (first < 0x80) {
    *out = uint32_t{first} << 8 | in.u8();
    return in.ok();
  }
  const uint32_t ones = static_cast<uint32_t>(__builtin_clz(~(uint32_t{first} << 24)));
  uint64_t value = first & (0x7Fu >> ones);
  for (uint32_t i = 0; i <= ones; ++i) value = value << 8 | in.u8();
  *out = static_cast<uint32_t>(value);
  return in.ok() && value <= UINT32_MAX;
}

// A term as the beginning of keys: zero bytes in it are marked, so that they are not taken for its end.
[[nodiscard]] bool put_term(StringView term, ByteBuffer* out) {
  for (const uint8_t c : term.bytes())
    if (!out->put8(c) || (c == 0 && !out->put8(0xFF))) [[unlikely]] return false;
  return true;
}

int compare_bytes(ConstByteView a, ConstByteView b) { return StringView(a).compare(StringView(b)); }

constexpr uint8_t kLengthsKey[] = {0x00, 0xE0}, kNotesKey[] = {0x00, 0xC0};

}  // namespace

// ---- blocks and tables ------------------------------------------------------------------------------------------------------------------------------

bool XapianIndex::open(UniquePointer<media::IByteSource> source) {
  source_ = util::move(source);
  if (!source_) [[unlikely]] return false;
  uint8_t start[2048];
  const ConstByteView head = ByteView(start).first(source_->read(0, start));
  ByteReader in(head);
  if (!in.take(sizeof(kMagic)).equals(ConstByteView(kMagic))) return false;
  constexpr uint16_t kVersion = 0x046E;      // 14 March 2016: the one of every Xapian 1.4
  if (in.be16() != kVersion || !in.skip(16)) return false;
  uint64_t revision = 0;
  if (!number(in, &revision)) [[unlikely]] return false;
  // postings, records, terms of documents, positions, spellings, synonyms
  Table tables[6];
  for (Table& t : tables) {
    uint32_t value = 0, block = 0, smallest = 0;
    uint64_t entries = 0;
    ConstByteView free_list;
    if (!number(in, &t.root) || !number(in, &value) || !number(in, &entries) || !number(in, &block) || !number(in, &smallest) || !text(in, &free_list)) [[unlikely]] return false;
    t.level = value >> 2;
    t.empty = (value & 1) != 0 || entries == 0;      // (a root that was never written)
    if (t.empty) continue;
    if (block == 0 || block > 32 || (block & (block - 1)) != 0 || t.level >= kMaxLevels) [[unlikely]] return false;
    t.block_bytes = block << 11;
  }
  postings_ = tables[0], records_ = tables[1];
  uint32_t behind = 0, ignored = 0;
  uint64_t change = 0;
  // the number of documents, the last one's number less that, the shortest length, the highest count of a term, the longest length less that, the oldest change
  if (!number(in, &documents_) || !number(in, &behind) || !number(in, &ignored) || !number(in, &ignored) || !number(in, &ignored) || !number(in, &change) || !number(in, &total_length_)) [[unlikely]] return false;
  if (behind > UINT32_MAX - documents_) [[unlikely]] return false;
  last_document_ = documents_ + behind;
  return true;
}

bool XapianIndex::block(const Table& table, uint32_t number, uint32_t level, SharedPointer<Block>* out) {
  const uint64_t offset = uint64_t{number} * table.block_bytes;
  {
    kernel::ScopedMutex lock(mutex_);
    for (Kept& kept : blocks_)
      if (kept.block->offset == offset) {
        kept.used = ++uses_;
        *out = kept.block;
        return (*out)->level == level && (*out)->bytes.size() == table.block_bytes;
      }
  }
  SharedPointer<Block> read = SharedPointer<Block>::make(allocator_, allocator_);
  if (!read || !read->bytes.append_unwritten(table.block_bytes) || !media::read_exact(*source_, offset, read->bytes.writable_view())) [[unlikely]] return false;
  ByteReader in(read->bytes.view());
  (void)in.skip(4);      // the revision
  read->offset = offset;
  read->level = in.u8();
  (void)in.skip(4);      // free room
  const uint32_t end = in.be16();
  if (read->level != level || read->level == kFreeBlockLevel || end < kDirectory + 2 || end > table.block_bytes || (end - kDirectory) % 2 != 0) [[unlikely]] return false;
  read->items = static_cast<uint32_t>((end - kDirectory) / 2);
  *out = read;
  kernel::ScopedMutex lock(mutex_);
  if (blocks_.count() >= kKeptBlocks) {
    Kept* oldest = blocks_.get(0);
    for (Kept& kept : blocks_) oldest = kept.used < oldest->used ? &kept : oldest;
    *oldest = Kept{util::move(read), ++uses_};
  } else {
    (void)blocks_.push_back(Kept{util::move(read), ++uses_});      // (not kept without memory for it)
  }
  return true;
}

bool XapianIndex::leaf_item(const Block& block, uint32_t item, Leaf* out) {
  ByteReader in(block.bytes.view());
  if (item >= block.items || !in.seek(kDirectory + uint64_t{item} * 2) || !in.seek(in.be16())) [[unlikely]] return false;
  const uint32_t info = in.be16();
  ByteReader rest(in.take((info & 0x1FFF) + 1));      // (the size counts the two bytes of `info` too, and is written less 3)
  out->compressed = (info & 0x8000) != 0;
  out->last = (info & 0x4000) != 0;
  out->key = rest.take(rest.u8());
  out->component = (info & 0x2000) ? 1 : rest.be16();
  out->tag = rest.rest();
  return in.ok() && rest.ok();
}

bool XapianIndex::branch_item(const Block& block, uint32_t item, ConstByteView* key, uint32_t* component, uint32_t* child) {
  ByteReader in(block.bytes.view());
  if (item >= block.items || !in.seek(kDirectory + uint64_t{item} * 2) || !in.seek(in.be16())) [[unlikely]] return false;
  *child = in.be32();
  *key = in.take(in.u8());
  *component = in.be16();
  return in.ok();
}

bool XapianIndex::seek(const Table& table, ConstByteView key, Place* place) {
  Leaf leaf;
  if (!descend(table, key, place) || !leaf_item(*place->steps[0].block, place->steps[0].item, &leaf)) return false;
  if (leaf.component == 1) return true;
  // A key before the one asked for, at the last piece of its tag: back to the first.
  ByteBuffer found(allocator_);
  return found.append(leaf.key) && descend(table, found.view(), place);
}

bool XapianIndex::descend(const Table& table, ConstByteView wanted, Place* place) {
  if (table.empty) return false;
  place->table = &table;
  uint32_t number = table.root;
  for (uint32_t level = table.level + 1; level-- > 0;) {
    Place::Step& step = place->steps[level];
    if (!block(table, number, level, &step.block)) [[unlikely]] return false;
    uint32_t low = 0, high = step.block->items;      // the last item that is not behind is before `high`
    while (low < high) {
      const uint32_t middle = low + (high - low) / 2;
      ConstByteView key;
      uint32_t component = 1;
      Leaf leaf;
      if (level == 0) {
        if (!leaf_item(*step.block, middle, &leaf)) [[unlikely]] return false;
        key = leaf.key, component = leaf.component;
      } else if (!branch_item(*step.block, middle, &key, &component, &number)) [[unlikely]] {
        return false;
      }
      const int order = compare_bytes(key, wanted);
      if (order < 0 || (order == 0 && component <= 1) || (level > 0 && middle == 0)) low = middle + 1;      // (a branch's first item stands for all that is before the second)
      else high = middle;
    }
    if (level > 0) {
      ConstByteView key;
      uint32_t component = 0;
      step.item = low - 1;
      if (low == 0 || !branch_item(*step.block, step.item, &key, &component, &number)) [[unlikely]] return false;
    } else if (low == 0) {      // before everything in this leaf: the last item of the one before, if there is one
      step.item = 0;
      uint32_t up = 1;
      while (up <= table.level && place->steps[up].item == 0) ++up;
      if (up > table.level) return false;
      --place->steps[up].item;
      for (; up > 0; --up) {
        ConstByteView key;
        uint32_t component = 0;
        if (!branch_item(*place->steps[up].block, place->steps[up].item, &key, &component, &number) || !block(table, number, up - 1, &place->steps[up - 1].block)) [[unlikely]] return false;
        place->steps[up - 1].item = place->steps[up - 1].block->items - 1;
      }
    } else {
      step.item = low - 1;
    }
  }
  return true;
}

bool XapianIndex::next(Place* place) {
  if (!place->table) [[unlikely]] return false;
  uint32_t up = 0;
  while (up <= place->table->level && place->steps[up].item + 1 >= place->steps[up].block->items) ++up;
  if (up > place->table->level) return false;
  ++place->steps[up].item;
  for (; up > 0; --up) {
    ConstByteView key;
    uint32_t component = 0, number = 0;
    if (!branch_item(*place->steps[up].block, place->steps[up].item, &key, &component, &number) || !block(*place->table, number, up - 1, &place->steps[up - 1].block)) [[unlikely]] return false;
    place->steps[up - 1].item = 0;
  }
  return true;
}

bool XapianIndex::key_at(const Place& place, ConstByteView* key) {
  Leaf leaf;
  if (!leaf_item(*place.steps[0].block, place.steps[0].item, &leaf)) [[unlikely]] return false;
  *key = leaf.key;
  return true;
}

bool XapianIndex::tag_at(Place* place, ByteBuffer* tag) {
  tag->clear();
  ByteBuffer packed(allocator_);
  Leaf leaf;
  bool compressed = false;
  for (uint32_t component = 1;; ++component) {
    if (!leaf_item(*place->steps[0].block, place->steps[0].item, &leaf) || leaf.component != component) [[unlikely]] return false;
    if (component == 1) compressed = leaf.compressed;
    ByteBuffer* const to = compressed ? &packed : tag;
    if (leaf.tag.size() > kMaxTagBytes - to->size() || !to->append(leaf.tag)) [[unlikely]] return false;
    if (leaf.last) break;
    if (!next(place)) [[unlikely]] return false;
  }
  return !compressed || media::inflate(packed.view(), tag, kMaxTagBytes, /*raw=*/true);
}

bool XapianIndex::get(const Table& table, ConstByteView key, ByteBuffer* tag) {
  Place place;
  ConstByteView found;
  return seek(table, key, &place) && key_at(place, &found) && found.equals(key) && tag_at(&place, tag);
}

bool XapianIndex::note(StringView name, String* out) {
  ByteBuffer key(allocator_), tag(allocator_);
  return key.append(ConstByteView(kNotesKey)) && key.append(name.bytes()) && get(postings_, key.view(), &tag) && out->assign(StringView(tag.view()));
}

bool XapianIndex::document(uint32_t number, String* out) {
  ByteBuffer key(allocator_), tag(allocator_);
  return put_sorted(number, &key) && get(records_, key.view(), &tag) && out->assign(StringView(tag.view()));
}

uint32_t XapianIndex::frequency(StringView term) {
  ByteBuffer key(allocator_), tag(allocator_);
  if (term.empty() || !put_term(term, &key) || !get(postings_, key.view(), &tag)) return 0;
  ByteReader in(tag.view());
  uint32_t count = 0;
  return number(in, &count) ? count : 0;
}

// ---- lists of documents -----------------------------------------------------------------------------------------------------------------------------

bool XapianIndex::Postings::open(XapianIndex& index, StringView term) {
  index_ = &index;
  term_.clear();
  return !term.empty() && put_term(term, &term_) && start(term_.view());
}

bool XapianIndex::Postings::open_lengths(XapianIndex& index) {
  index_ = &index;
  term_.clear();
  return term_.append(ConstByteView(kLengthsKey)) && start(term_.view());
}

bool XapianIndex::Postings::start(ConstByteView key) {
  at_end_ = true;
  frequency_ = document_ = count_ = 0;
  ConstByteView found;
  if (!index_->seek(index_->postings_, key, &place_) || !key_at(place_, &found) || !found.equals(key) || !index_->tag_at(&place_, &chunk_)) return false;
  // How many documents, how often in all, the first document's number less one.
  ByteReader in(chunk_.view());
  uint64_t all = 0;
  uint32_t first = 0;
  if (!number(in, &frequency_) || !number(in, &all) || !number(in, &first) || first == UINT32_MAX) [[unlikely]] return false;
  at_end_ = !load(first + 1, in.position());
  return !at_end_;
}

bool XapianIndex::Postings::load(uint32_t first, uint64_t skip) {
  in_ = ByteReader(chunk_.view());
  uint32_t length = 0;
  if (!in_.skip(skip) || !flag(in_, &last_chunk_) || !number(in_, &length) || length > UINT32_MAX - first || !number(in_, &count_)) [[unlikely]] return false;
  document_ = first;
  chunk_end_ = first + length;
  return true;
}

// Whether a key is the one of a further piece of the list, and which document that starts with.
bool XapianIndex::Postings::is_mine(ConstByteView key, uint32_t* first) const {
  if (key.size() <= term_.size() || !key.first(term_.size()).equals(term_.view())) return false;
  ByteReader in(key.dropped(term_.size()));
  const bool lengths = term_.view().equals(ConstByteView(kLengthsKey));      // (which has no zero behind its name)
  return (lengths || in.u8() == 0) && take_sorted(in, first) && in.at_end();
}

void XapianIndex::Postings::next_chunk() {
  at_end_ = true;
  ConstByteView key;
  uint32_t first = 0;
  if (last_chunk_ || !index_->next(&place_) || !key_at(place_, &key) || !is_mine(key, &first) || first <= document_) return;
  at_end_ = !index_->tag_at(&place_, &chunk_) || !load(first, 0);
}

void XapianIndex::Postings::advance() {
  if (at_end_) return;
  if (in_.at_end()) {
    next_chunk();
    return;
  }
  uint32_t gap = 0;
  if (!number(in_, &gap) || !number(in_, &count_) || gap >= chunk_end_ - document_) [[unlikely]] {
    at_end_ = true;
    return;
  }
  document_ += gap + 1;
}

void XapianIndex::Postings::skip_to(uint32_t wanted) {
  if (at_end_ || wanted <= document_) return;
  if (wanted > chunk_end_) {
    if (last_chunk_) {
      at_end_ = true;
      return;
    }
    ByteBuffer key(index_->allocator_);
    ConstByteView found;
    uint32_t first = 0;
    const bool lengths = term_.view().equals(ConstByteView(kLengthsKey));
    at_end_ = !key.append(term_.view()) || (!lengths && !key.put8(0)) || !put_sorted(wanted, &key) || !index_->seek(index_->postings_, key.view(), &place_) || !key_at(place_, &found);
    if (at_end_) [[unlikely]] return;
    // (Between two pieces the place is at the one before, whose last documents are all too early; that may be the piece this is in already.)
    if (is_mine(found, &first) && first > document_) at_end_ = !index_->tag_at(&place_, &chunk_) || !load(first, 0);
    else if (!index_->tag_at(&place_, &chunk_)) at_end_ = true;
    if (!at_end_ && wanted > chunk_end_) next_chunk();
  }
  while (!at_end_ && document_ < wanted) advance();
}

// ---- terms ------------------------------------------------------------------------------------------------------------------------------------------

bool XapianIndex::TermWalk::start(XapianIndex& index, StringView from) {
  ByteBuffer key(index.allocator_);
  // (0x01: behind the notes, values and lengths, whose keys start with a zero and a byte that is not 0xFF)
  if (!(from.empty() ? key.put8(1) : put_term(from, &key))) [[unlikely]] return damaged = true, false;
  ConstByteView found;
  if (!index.seek(index.postings_, key.view(), &place) || !XapianIndex::key_at(place, &found)) return false;
  if (compare_bytes(found, key.view()) < 0 && !index.next(&place)) return false;
  return settle(index);
}

bool XapianIndex::TermWalk::settle(XapianIndex& index) {
  for (;; ) {
    Leaf leaf;
    if (!leaf_item(*place.steps[0].block, place.steps[0].item, &leaf)) [[unlikely]] return damaged = true, false;
    const int order = last_component ? compare_bytes(leaf.key, last_key.view()) : 1;
    if (order < 0 || (order == 0 && leaf.component <= last_component)) [[unlikely]] return damaged = true, false;
    if (order != 0) {
      last_key.clear();
      if (!last_key.append(leaf.key)) [[unlikely]] return damaged = true, false;
    }
    last_component = leaf.component;
    if (leaf.component == 1 && !leaf.key.empty() && leaf.key[0] != 0) {
      // A zero in the key that is no part of the term begins a document's number: a further piece of a term's list.
      term.clear();
      bool further = false;
      const ConstByteView key = leaf.key;
      for (uint64_t i = 0; i < key.size() && !further; ++i) {
        uint8_t behind = 0;
        further = key[i] == 0 && !(key.try_get(i + 1, &behind) && behind == 0xFF);
        if (!further && !term.push_back(static_cast<char>(key[i]))) [[unlikely]] return damaged = true, false;
        i += key[i] == 0;
      }
      if (!further) {
        ByteBuffer tag(index.allocator_);
        if (!index.tag_at(&place, &tag)) [[unlikely]] return damaged = true, false;
        ByteReader in(tag.view());
        if (!number(in, &frequency)) [[unlikely]] return damaged = true, false;
        return true;
      }
    }
    if (!index.next(&place)) return false;
  }
}

bool XapianIndex::TermWalk::next(XapianIndex& index) {
  return index.next(&place) && settle(index);
}

}  // namespace knowledge
