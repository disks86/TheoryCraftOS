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
#include "Media/Brotli.hpp"
#include "Media/BrotliTables.hpp"
#include "ObjectContainer/List.hpp"

// The decoder follows RFC 7932 section by section. A stream is a row of meta-blocks; each has prefix codes for literals, for the lengths of inserts and copies and
// for distances, several of each, chosen by block type and by context.
namespace media {

namespace {

constexpr uint32_t kMaxCodeLength = 15;
constexpr uint32_t kFastBits = 8;
constexpr uint32_t kLiteralSymbols = 256, kCommandSymbols = 704, kBlockLengthSymbols = 26;
constexpr uint32_t kUnlimited = 1u << 24;   // the length of the only block, where there is one type

class BitReader {
 public:
  explicit BitReader(ConstByteView data) : data_(data) {}

  // The next bits without taking them, the first in the lowest place; zeros past the end.
  uint32_t peek(uint32_t count) {
    fill(count);
    return static_cast<uint32_t>(bits_ & ((uint64_t{1} << count) - 1));
  }
  void drop(uint32_t count) {
    if (count > have_) [[unlikely]] {
      failed_ = true;
      have_ = 0;
      bits_ = 0;
      return;
    }
    bits_ >>= count;
    have_ -= count;
  }
  uint32_t take(uint32_t count) {   // up to 24
    const uint32_t v = peek(count);
    drop(count);
    return v;
  }
  // To the next whole byte; the bits passed over must be zeros.
  void align() {
    if (take(have_ & 7) != 0) failed_ = true;
  }
  // Whole bytes, after align().
  ConstByteView bytes(uint64_t count) {
    at_ -= have_ / 8;
    have_ = 0;
    bits_ = 0;
    ConstByteView v;
    if (!data_.try_subview(at_, count, &v)) [[unlikely]] {
      failed_ = true;
      return v;
    }
    at_ += count;
    return v;
  }
  bool failed() const { return failed_; }
  uint64_t position() const { return at_ - have_ / 8; }   // the bytes touched

 private:
  void fill(uint32_t count) {
    if (have_ >= count) return;
    while (have_ <= 56 && at_ < data_.size()) {
      bits_ |= uint64_t{data_[at_++]} << have_;
      have_ += 8;
    }
  }
  ConstByteView data_;
  uint64_t at_ = 0;      // of the next byte that is not in bits_
  uint64_t bits_ = 0;    // (nothing above have_)
  uint32_t have_ = 0;
  bool failed_ = false;
};

// Prefix codes over one alphabet.
class Codes {
 public:
  explicit Codes(allocators::IAllocator& allocator) : heads_(allocator), symbols_(allocator) {}

  [[nodiscard]] bool reset(uint32_t count, uint32_t alphabet) {
    alphabet_ = alphabet;
    return heads_.resize(count) && symbols_.resize(uint64_t{count} * alphabet);
  }

  // Code number `which` from the lengths of its symbols (at most one of them with a length of 0 bits: `only`). The lengths must use up the code space.
  void build(uint32_t which, ArrayView<const uint8_t> lengths) {
    Head& head = heads_[which];
    const ArrayView<uint16_t> symbols = symbols_.view().subview(uint64_t{which} * alphabet_, alphabet_);
    for (uint16_t& c : head.counts) c = 0;
    for (const uint8_t length : lengths) ++head.counts[length];
    head.counts[0] = 0;
    uint16_t offsets[kMaxCodeLength + 2] = {};
    for (uint32_t i = 1; i <= kMaxCodeLength; ++i) offsets[i + 1] = static_cast<uint16_t>(offsets[i] + head.counts[i]);
    for (uint64_t s = 0; s < lengths.size(); ++s)
      if (lengths[s] != 0) symbols[offsets[lengths[s]]++] = static_cast<uint16_t>(s);
    for (uint32_t& f : head.fast) f = kSlow;
    uint32_t code = 0, next = 0;   // canonical codes, whose first bit is the highest
    for (uint32_t length = 1; length <= kFastBits; ++length, code <<= 1) {
      for (uint32_t i = 0; i < head.counts[length]; ++i, ++code) {
        uint32_t reversed = 0;
        for (uint32_t b = 0; b < length; ++b) reversed |= (code >> b & 1) << (length - 1 - b);
        for (uint32_t at = reversed; at < 1u << kFastBits; at += 1u << length) head.fast[at] = uint32_t{symbols[next]} << 8 | length;
        ++next;
      }
    }
  }
  void build_single(uint32_t which, uint32_t symbol) {
    for (uint32_t& f : heads_[which].fast) f = symbol << 8;
  }

  uint32_t read(uint32_t which, BitReader& in) const {
    const Head& head = heads_[which];
    uint32_t bits = in.peek(kMaxCodeLength);
    const uint32_t fast = head.fast[bits & ((1u << kFastBits) - 1)];
    if (fast != kSlow) {
      in.drop(fast & 0xFF);
      return fast >> 8;
    }
    uint32_t code = 0, first = 0, index = 0;
    for (uint32_t length = 1; length <= kMaxCodeLength; ++length, bits >>= 1) {
      code |= bits & 1;
      const uint32_t count = head.counts[length];
      if (code - first < count) {
        in.drop(length);
        return symbols_[uint64_t{which} * alphabet_ + index + (code - first)];
      }
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    return 0;   // (cannot be: the codes are complete)
  }
  uint32_t alphabet() const { return alphabet_; }

 private:
  static constexpr uint32_t kSlow = UINT32_MAX;
  struct Head {
    uint32_t fast[1u << kFastBits];         // symbol << 8 | length, by the next bits
    uint16_t counts[kMaxCodeLength + 1];    // codes of each length
  };
  List<Head> heads_;
  List<uint16_t> symbols_;   // of each code, in the order of their codes
  uint32_t alphabet_ = 0;
};

// Section 3.4 and 3.5: one prefix code.
[[nodiscard]] bool read_code(BitReader& in, Codes& codes, uint32_t which, List<uint8_t>& lengths) {
  const uint32_t alphabet = codes.alphabet();
  if (!lengths.resize(alphabet)) [[unlikely]] return false;
  for (uint8_t& l : lengths.view()) l = 0;
  const uint32_t skip = in.take(2);
  if (skip == 1) {
    const uint32_t count = in.take(2) + 1;
    const uint32_t width = 32 - static_cast<uint32_t>(__builtin_clz(alphabet - 1));   // (no alphabet has fewer than 3 symbols)
    uint32_t symbols[4] = {};
    for (uint32_t i = 0; i < count; ++i) {
      symbols[i] = in.take(width);
      if (symbols[i] >= alphabet) [[unlikely]] return false;
      for (uint32_t k = 0; k < i; ++k)
        if (symbols[k] == symbols[i]) [[unlikely]] return false;
    }
    if (in.failed()) [[unlikely]] return false;
    if (count == 1) {
      codes.build_single(which, symbols[0]);
      return true;
    }
    static constexpr uint8_t kShapes[4][4] = {{1, 1, 0, 0}, {1, 2, 2, 0}, {2, 2, 2, 2}, {1, 2, 3, 3}};
    const uint32_t shape = count == 4 ? 2 + in.take(1) : count - 2;
    for (uint32_t i = 0; i < count; ++i) lengths[symbols[i]] = kShapes[shape][i];
    codes.build(which, lengths.view());
    return !in.failed();
  }

  // The lengths are coded themselves, with a code whose lengths come first.
  static constexpr uint8_t kOrder[18] = {1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15};
  static constexpr uint8_t kWidth[16] = {2, 2, 2, 3, 2, 2, 2, 4, 2, 2, 2, 3, 2, 2, 2, 4}, kValue[16] = {0, 4, 3, 2, 0, 4, 3, 1, 0, 4, 3, 2, 0, 4, 3, 5};
  uint8_t small[18] = {};
  int32_t space = 32;
  uint32_t used = 0, last_used = 0;
  for (uint32_t i = skip; i < 18 && space > 0; ++i) {
    const uint32_t bits = in.peek(4);
    in.drop(kWidth[bits]);
    const uint8_t length = kValue[bits];
    small[kOrder[i]] = length;
    if (length == 0) continue;
    space -= 32 >> length;
    ++used;
    last_used = kOrder[i];
  }
  if (in.failed() || (used != 1 && space != 0)) [[unlikely]] return false;
  // (these codes have at most 5 bits: a table of 32 gives them)
  uint8_t table_symbol[32], table_length[32];
  if (used == 1) {
    for (uint32_t i = 0; i < 32; ++i) table_symbol[i] = static_cast<uint8_t>(last_used), table_length[i] = 0;
  } else {
    uint32_t code = 0;
    for (uint32_t length = 1; length <= 5; ++length, code <<= 1) {
      for (uint32_t s = 0; s < 18; ++s) {
        if (small[s] != length) continue;
        uint32_t reversed = 0;
        for (uint32_t b = 0; b < length; ++b) reversed |= (code >> b & 1) << (length - 1 - b);
        for (uint32_t at = reversed; at < 32; at += 1u << length) table_symbol[at] = static_cast<uint8_t>(s), table_length[at] = static_cast<uint8_t>(length);
        ++code;
      }
    }
  }
  uint32_t symbol = 0, repeat = 0, previous = 8, repeated = 0;
  space = 1 << kMaxCodeLength;
  while (symbol < alphabet && space > 0) {
    const uint32_t bits = in.peek(5), code = table_symbol[bits];
    in.drop(table_length[bits]);
    if (in.failed()) [[unlikely]] return false;
    if (code < 16) {
      repeat = 0;
      lengths[symbol] = static_cast<uint8_t>(code);
      if (code != 0) {
        previous = code;
        space -= (1 << kMaxCodeLength) >> code;
      }
      ++symbol;
      continue;
    }
    const uint32_t extra = code == 16 ? 2 : 3, length = code == 16 ? previous : 0;
    if (repeated != length) {
      repeat = 0;
      repeated = length;
    }
    const uint32_t before = repeat;   // (one repeat right after another continues its count)
    if (repeat > 0) repeat = (repeat - 2) << extra;
    repeat += in.take(extra) + 3;
    const uint32_t more = repeat - before;
    if (more > alphabet - symbol) [[unlikely]] return false;
    for (uint32_t i = 0; i < more; ++i) lengths[symbol++] = static_cast<uint8_t>(length);
    if (length != 0) {
      space -= static_cast<int32_t>(more << (kMaxCodeLength - length));
    }
  }
  if (in.failed() || space != 0) [[unlikely]] return false;
  codes.build(which, lengths.view());
  return true;
}

// 1 to 256 (section 9.2).
uint32_t read_count(BitReader& in) {
  if (in.take(1) == 0) return 1;
  const uint32_t width = in.take(3);
  return (1u << width) + 1 + in.take(width);
}

// Section 7.3: which prefix code each block type and context uses.
[[nodiscard]] bool read_context_map(BitReader& in, uint32_t trees, List<uint8_t>& map, allocators::IAllocator& allocator, List<uint8_t>& lengths) {
  for (uint8_t& m : map.view()) m = 0;
  if (trees < 2) return true;
  const uint32_t longest = in.take(1) != 0 ? in.take(4) + 1 : 0;
  Codes codes(allocator);
  if (!codes.reset(1, trees + longest) || !read_code(in, codes, 0, lengths)) [[unlikely]] return false;
  for (uint64_t at = 0; at < map.count();) {
    const uint32_t symbol = codes.read(0, in);
    if (in.failed()) [[unlikely]] return false;
    if (symbol == 0 || symbol > longest) {
      map[at++] = static_cast<uint8_t>(symbol == 0 ? 0 : symbol - longest);
      continue;
    }
    const uint32_t zeros = (1u << symbol) + in.take(symbol);
    if (zeros > map.count() - at) [[unlikely]] return false;
    at += zeros;
  }
  if (in.take(1) != 0) {   // move to front
    uint8_t front[256];
    for (uint32_t i = 0; i < 256; ++i) front[i] = static_cast<uint8_t>(i);
    for (uint8_t& m : map.view()) {
      const uint32_t index = m;
      const uint8_t value = front[index];
      m = value;
      for (uint32_t i = index; i > 0; --i) front[i] = front[i - 1];
      front[0] = value;
    }
  }
  return !in.failed();
}

struct Range {
  uint32_t base;
  uint8_t extra;
};
constexpr Range kBlockLengths[kBlockLengthSymbols] = {{1, 2}, {5, 2}, {9, 2}, {13, 2}, {17, 3}, {25, 3}, {33, 3}, {41, 3}, {49, 4}, {65, 4}, {81, 4}, {97, 4}, {113, 5},
                                                      {145, 5}, {177, 5}, {209, 5}, {241, 6}, {305, 6}, {369, 7}, {497, 8}, {753, 9}, {1265, 10}, {2289, 11}, {4337, 12},
                                                      {8433, 13}, {16625, 24}};
constexpr Range kInserts[24] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 1}, {8, 1}, {10, 2}, {14, 2}, {18, 3}, {26, 3}, {34, 4}, {50, 4}, {66, 5}, {98, 5},
                                {130, 6}, {194, 7}, {322, 8}, {578, 9}, {1090, 10}, {2114, 12}, {6210, 14}, {22594, 24}};
constexpr Range kCopies[24] = {{2, 0}, {3, 0}, {4, 0}, {5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0}, {10, 1}, {12, 1}, {14, 2}, {18, 2}, {22, 3}, {30, 3}, {38, 4}, {54, 4},
                               {70, 5}, {102, 5}, {134, 6}, {198, 7}, {326, 8}, {582, 9}, {1094, 10}, {2118, 24}};
// The first insert and copy code of each 64 command symbols.
constexpr uint8_t kInsertCells[11] = {0, 0, 0, 0, 8, 8, 0, 16, 8, 16, 16}, kCopyCells[11] = {0, 8, 0, 8, 0, 8, 16, 0, 16, 8, 16};

// The types of the blocks of one category (section 6), and how much of the block is left.
class Blocks {
 public:
  explicit Blocks(allocators::IAllocator& allocator) : types_(allocator), lengths_(allocator) {}

  [[nodiscard]] bool start(BitReader& in, List<uint8_t>& scratch) {
    count_ = read_count(in);
    type_ = 0;
    previous_ = 1;
    left_ = kUnlimited;
    if (count_ < 2) return !in.failed();
    if (!types_.reset(1, count_ + 2) || !read_code(in, types_, 0, scratch) || !lengths_.reset(1, kBlockLengthSymbols) || !read_code(in, lengths_, 0, scratch)) [[unlikely]] return false;
    read_length(in);
    return !in.failed();
  }
  uint32_t count() const { return count_; }
  uint32_t type() const { return type_; }
  // Before each symbol of the category. True if another block begins with it.
  bool next(BitReader& in) {
    if (left_ != 0) [[likely]] {
      --left_;
      return false;
    }
    if (count_ < 2) return false;   // (the one block, of 16 MiB, which is all a meta-block can hold)
    const uint32_t code = types_.read(0, in);
    const uint32_t type = code == 0 ? previous_ : code == 1 ? (type_ + 1 == count_ ? 0 : type_ + 1) : code - 2;
    previous_ = type_;
    type_ = type;
    read_length(in);
    --left_;
    return true;
  }

 private:
  void read_length(BitReader& in) {
    const Range& r = kBlockLengths[lengths_.read(0, in)];
    left_ = r.base + in.take(r.extra);
  }
  Codes types_, lengths_;
  uint32_t count_ = 1, type_ = 0, previous_ = 1, left_ = 0;
};

// Appendix A: log2 of how many words there are of each length.
constexpr uint8_t kWordIndexBits[25] = {0, 0, 0, 0, 10, 10, 11, 11, 10, 10, 10, 10, 10, 9, 9, 8, 7, 7, 8, 7, 7, 6, 6, 5, 5};
// The longest a word can become: 24 bytes between the longest prefix and the longest suffix, with room to spare.
constexpr uint32_t kMaxTransformed = 64;

// Section 8: what a word of the dictionary becomes, in `out` (kMaxTransformed bytes). Returns its length.
uint32_t transformed_word(uint32_t length, uint32_t index, uint32_t transform, ByteView out) {
  uint32_t offset = 0;
  for (uint32_t l = 4; l < length; ++l) offset += l << kWordIndexBits[l];
  ConstByteView word = brotli::words().subview(offset + uint64_t{index} * length, length);
  const ConstByteView rule = brotli::transforms().subview(uint64_t{transform} * 3, 3), affixes = brotli::affixes();
  const ConstByteView prefix = affixes.subview(uint64_t{rule[0]} + 1, affixes[rule[0]]), suffix = affixes.subview(uint64_t{rule[2]} + 1, affixes[rule[2]]);
  const uint32_t kind = rule[1];
  if (kind >= 1 && kind <= 9) word = word.first(length > kind ? length - kind : 0);            // without the last ones
  if (kind >= 12 && kind <= 20) word = word.dropped(length > kind - 11 ? kind - 11 : length);   // without the first ones
  const uint64_t total = prefix.size() + word.size() + suffix.size();
  if (total > out.size()) [[unlikely]] return 0;
  (void)out.first(prefix.size()).copy_from(prefix);
  const ByteView middle = out.subview(prefix.size(), word.size());
  (void)middle.copy_from(word);
  (void)out.subview(prefix.size() + word.size(), suffix.size()).copy_from(suffix);
  if (kind == 10 || kind == 11) {   // capitals: the first letter, or every one
    uint64_t at = 0;
    do {
      const uint8_t c = middle[at];
      const uint64_t letter = c < 0xC0 ? 0 : c < 0xE0 ? 1 : 2;   // (which byte of the UTF-8 sequence changes)
      if (at + letter < middle.size()) middle[at + letter] ^= letter == 0 ? ((c >= 'a' && c <= 'z') ? 0x20 : 0) : letter == 1 ? 0x20 : 0x05;
      at += letter + 1;
    } while (kind == 11 && at < middle.size());
  }
  return static_cast<uint32_t>(total);
}

class Decoder {
 public:
  Decoder(ConstByteView in, ByteBuffer& out, uint64_t max_output)
      : in_(in), out_(out), start_(out.size()), max_output_(max_output), allocator_(out.allocator()), literal_blocks_(allocator_), command_blocks_(allocator_), distance_blocks_(allocator_),
        literals_(allocator_), commands_(allocator_), distances_(allocator_), literal_map_(allocator_), distance_map_(allocator_), modes_(allocator_), lengths_(allocator_) {}

  [[nodiscard]] bool run() {
    if (!read_window()) [[unlikely]] return false;
    while (true) {
      const bool last = in_.take(1) != 0;
      if (last && in_.take(1) != 0) break;   // (empty)
      const uint32_t nibbles = in_.take(2) + 4;
      if (nibbles == 7) {
        if (!skip_metadata()) [[unlikely]] return false;
      } else {
        uint32_t size = 0;
        for (uint32_t i = 0; i < nibbles; ++i) {
          const uint32_t nibble = in_.take(4);
          if (i + 1 == nibbles && nibbles > 4 && nibble == 0) [[unlikely]] return false;
          size |= nibble << (4 * i);
        }
        ++size;
        const bool plain = !last && in_.take(1) != 0;
        if (in_.failed() || size > max_output_ - (out_.size() - start_)) [[unlikely]] return false;
        if (plain) {
          in_.align();
          const ConstByteView bytes = in_.failed() ? ConstByteView() : in_.bytes(size);
          if (in_.failed() || !out_.append(bytes)) [[unlikely]] return false;
        } else {
          // (what is asked for is bounded by max_output, and every byte is written before the block is done)
          const uint64_t from = out_.size() - start_;
          if (!out_.append_unwritten(size) || !meta_block(out_.writable_view().dropped(start_), from)) [[unlikely]] return false;
        }
      }
      if (in_.failed()) [[unlikely]] return false;
      if (last) break;
    }
    in_.align();
    return !in_.failed();
  }
  uint64_t consumed() const { return in_.position(); }

 private:
  [[nodiscard]] bool read_window() {
    uint32_t bits = 16;
    if (in_.take(1) != 0) {
      const uint32_t n = in_.take(3);
      if (n != 0) {
        bits = 17 + n;
      } else {
        const uint32_t m = in_.take(3);
        if (m == 1) [[unlikely]] return false;   // (the large window extension)
        bits = m == 0 ? 17 : 8 + m;
      }
    }
    window_ = (1u << bits) - 16;
    return !in_.failed();
  }

  [[nodiscard]] bool skip_metadata() {
    if (in_.take(1) != 0) [[unlikely]] return false;
    const uint32_t bytes = in_.take(2);
    uint32_t size = 0;
    for (uint32_t i = 0; i < bytes; ++i) {
      const uint32_t b = in_.take(8);
      if (i + 1 == bytes && bytes > 1 && b == 0) [[unlikely]] return false;
      size |= b << (8 * i);
    }
    in_.align();
    if (in_.failed()) [[unlikely]] return false;
    (void)in_.bytes(bytes ? uint64_t{size} + 1 : 0);
    return !in_.failed();
  }

  [[nodiscard]] bool read_codes(Codes& codes, uint32_t count, uint32_t alphabet) {
    if (!codes.reset(count, alphabet)) [[unlikely]] return false;
    for (uint32_t i = 0; i < count; ++i)
      if (!read_code(in_, codes, i, lengths_)) [[unlikely]] return false;
    return true;
  }

  // Section 9.2 and 10: `out` is all that was put out, this block's bytes included, which begin at `at`.
  [[nodiscard]] bool meta_block(ByteView out, uint64_t at) {
    if (!literal_blocks_.start(in_, lengths_) || !command_blocks_.start(in_, lengths_) || !distance_blocks_.start(in_, lengths_)) [[unlikely]] return false;
    const uint32_t postfix = in_.take(2), direct = in_.take(4) << postfix;
    if (!modes_.resize(literal_blocks_.count())) [[unlikely]] return false;
    for (uint8_t& m : modes_.view()) m = static_cast<uint8_t>(in_.take(2));
    const uint32_t literal_trees = read_count(in_);
    if (!literal_map_.resize(uint64_t{literal_blocks_.count()} * 64) || !read_context_map(in_, literal_trees, literal_map_, allocator_, lengths_)) [[unlikely]] return false;
    const uint32_t distance_trees = read_count(in_);
    if (!distance_map_.resize(uint64_t{distance_blocks_.count()} * 4) || !read_context_map(in_, distance_trees, distance_map_, allocator_, lengths_)) [[unlikely]] return false;
    if (!read_codes(literals_, literal_trees, kLiteralSymbols) || !read_codes(commands_, command_blocks_.count(), kCommandSymbols) ||
        !read_codes(distances_, distance_trees, 16 + direct + (48u << postfix)) || in_.failed()) [[unlikely]] return false;

    ConstByteView context_of, map;
    const auto literal_block = [&] {
      context_of = brotli::contexts().subview(uint64_t{modes_[literal_blocks_.type()]} * 512, 512);
      map = literal_map_.view().subview(uint64_t{literal_blocks_.type()} * 64, 64);
    };
    literal_block();
    uint32_t last = at > 0 ? out[at - 1] : 0, before = at > 1 ? out[at - 2] : 0;
    while (at < out.size()) {
      (void)command_blocks_.next(in_);
      const uint32_t command = commands_.read(command_blocks_.type(), in_), cell = command >> 6;
      const Range& insert = kInserts[kInsertCells[cell] + (command >> 3 & 7)];
      const Range& copy = kCopies[kCopyCells[cell] + (command & 7)];
      const uint64_t inserted = uint64_t{insert.base} + in_.take(insert.extra);
      const uint64_t copied = uint64_t{copy.base} + in_.take(copy.extra);
      if (in_.failed() || inserted > out.size() - at) [[unlikely]] return false;
      for (const uint64_t end = at + inserted; at < end; ++at) {
        if (literal_blocks_.next(in_)) literal_block();
        const uint32_t context = context_of[last] | context_of[256 + before];
        before = last;
        last = literals_.read(map[context], in_);
        out[at] = static_cast<uint8_t>(last);
      }
      if (in_.failed()) [[unlikely]] return false;
      if (at == out.size()) break;   // (the last command may have no copy)

      uint64_t distance = ring_[0];
      bool repeats = true;   // the last distance again, which does not go into the ring
      if (command >= 128) {
        (void)distance_blocks_.next(in_);
        const uint32_t context = static_cast<uint32_t>(copied > 4 ? 3 : copied - 2);
        const uint32_t code = distances_.read(distance_map_[uint64_t{distance_blocks_.type()} * 4 + context], in_);
        repeats = code == 0;
        if (!read_distance(code, direct, postfix, &distance)) [[unlikely]] return false;
      }
      const uint64_t reach = at < window_ ? at : window_;
      if (distance > reach) {   // a word of the dictionary
        if (copied < 4 || copied > 24) [[unlikely]] return false;
        const uint32_t length = static_cast<uint32_t>(copied), width = kWordIndexBits[length];
        const uint64_t word = distance - reach - 1, transform = word >> width;
        if (transform >= brotli::kTransformCount) [[unlikely]] return false;
        uint8_t text[kMaxTransformed];
        const uint32_t written = transformed_word(length, static_cast<uint32_t>(word & ((1u << width) - 1)), static_cast<uint32_t>(transform), ByteView(text, sizeof text));
        if (written > out.size() - at) [[unlikely]] return false;
        (void)out.subview(at, written).copy_from(ConstByteView(text, written));
        at += written;
      } else {
        if (!repeats) {
          ring_[3] = ring_[2];
          ring_[2] = ring_[1];
          ring_[1] = ring_[0];
          ring_[0] = static_cast<uint32_t>(distance);
        }
        if (copied > out.size() - at) [[unlikely]] return false;
        if (distance >= copied) {
          (void)out.subview(at, copied).copy_from(ConstByteView(out).subview(at - distance, copied));
        } else {
          for (uint64_t i = 0; i < copied; ++i) out[at + i] = out[at + i - distance];   // (it repeats itself)
        }
        at += copied;
      }
      last = at > 0 ? out[at - 1] : 0;
      before = at > 1 ? out[at - 2] : 0;
    }
    return true;
  }

  // Section 4.
  [[nodiscard]] bool read_distance(uint32_t code, uint32_t direct, uint32_t postfix, uint64_t* out) {
    if (code < 16) {
      static constexpr uint8_t kPlace[16] = {0, 1, 2, 3, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1};
      static constexpr int8_t kAdd[16] = {0, 0, 0, 0, -1, 1, -2, 2, -3, 3, -1, 1, -2, 2, -3, 3};
      const int64_t distance = int64_t{ring_[kPlace[code]]} + kAdd[code];
      *out = static_cast<uint64_t>(distance);
      return distance > 0;
    }
    if (code < 16 + direct) {
      *out = code - 15;
      return true;
    }
    const uint32_t rest = code - direct - 16, extra = 1 + (rest >> (postfix + 1)), half = rest >> postfix & 1;
    const uint64_t offset = (uint64_t{2 + half} << extra) - 4;
    *out = ((offset + in_.take(extra)) << postfix) + (rest & ((1u << postfix) - 1)) + direct + 1;
    return true;
  }

  BitReader in_;
  ByteBuffer& out_;
  uint64_t start_, max_output_;
  allocators::IAllocator& allocator_;
  uint32_t window_ = 0;
  uint32_t ring_[4] = {4, 11, 15, 16};   // the last distances, the latest first
  Blocks literal_blocks_, command_blocks_, distance_blocks_;
  Codes literals_, commands_, distances_;
  List<uint8_t> literal_map_, distance_map_, modes_, lengths_;
};

}  // namespace

bool brotli_decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output, uint64_t* consumed) {
  const uint64_t before = out->size();
  Decoder decoder(in, *out, max_output);
  if (!decoder.run()) [[unlikely]] {
    out->truncate(before);
    return false;
  }
  if (consumed) *consumed = decoder.consumed();
  return true;
}

}  // namespace media
