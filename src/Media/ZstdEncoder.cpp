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

// Zstandard compression (RFC 8878): matches are looked for with hash chains, literals are coded with a Huffman code and the sequences with FSE codes of
// each block's own (or the predefined ones, where those are shorter). The tables and the order of the bits are the mirror image of what Zstd.cpp reads.

#include "Media/Zstd.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/ByteStream.hpp"
#include "ObjectContainer/List.hpp"

namespace media {

namespace {

constexpr uint32_t kBlockBytes = 128 * 1024;
constexpr uint32_t kMinMatch = 4;
constexpr uint32_t kHashBits = 16, kNone = 0xFFFFFFFFu;
constexpr uint32_t kMaxHuffmanBits = 11, kMaxLog = 9, kMaxSymbols = 64;

uint32_t highest_bit(uint32_t v) { return 31 - static_cast<uint32_t>(__builtin_clz(v)); }      // v != 0

// Bits are put in from the lowest one up; the reader takes them from the other end.
class Bits {
 public:
  explicit Bits(ByteBuffer* out) : out_(out) {}
  void put(uint64_t value, uint32_t count) {      // at most 32 at a time
    held_ |= (value & ((uint64_t{1} << count) - 1)) << filled_;
    filled_ += count;
    if (filled_ < 32) return;
    ok_ = ok_ && out_->put32(static_cast<uint32_t>(held_));
    held_ >>= 32;
    filled_ -= 32;
  }
  [[nodiscard]] bool flush() {
    for (; filled_ > 0; filled_ = filled_ > 8 ? filled_ - 8 : 0, held_ >>= 8) ok_ = ok_ && out_->put8(static_cast<uint8_t>(held_));
    return ok_;
  }
  // The bit that marks the end.
  [[nodiscard]] bool close() {
    put(1, 1);
    return flush();
  }

 private:
  ByteBuffer* out_;
  uint64_t held_ = 0;
  uint32_t filled_ = 0;
  bool ok_ = true;
};

// ---- FSE ------------------------------------------------------------------------------------------------------------------------------------------------

// The code of one kind of symbol: how likely each is, in parts of 1 << log (-1: less than one part).
struct FseCode {
  int16_t counts[kMaxSymbols] = {};
  uint32_t symbols = 0, log = 0;
  uint16_t states[1u << kMaxLog] = {};
  int32_t find_state[kMaxSymbols] = {};
  uint32_t bits[kMaxSymbols] = {};      // (in the upper half how many, less what the lower half makes of the state)

  void build() {
    const uint32_t size = 1u << log, mask = size - 1, step = (size >> 1) + (size >> 3) + 3;
    uint8_t spread[1u << kMaxLog] = {};
    uint32_t high = size - 1, starts[kMaxSymbols + 1] = {};
    for (uint32_t s = 0; s < symbols; ++s) {
      const uint32_t part = counts[s] < 0 ? 1 : static_cast<uint32_t>(counts[s]);
      starts[s + 1] = starts[s] + part;
      if (counts[s] < 0) spread[high--] = static_cast<uint8_t>(s);
    }
    uint32_t position = 0;
    for (uint32_t s = 0; s < symbols; ++s)
      for (int32_t i = 0; i < counts[s]; ++i) {
        spread[position] = static_cast<uint8_t>(s);
        do position = (position + step) & mask;
        while (position > high);
      }
    uint32_t next[kMaxSymbols] = {};
    for (uint32_t s = 0; s < symbols; ++s) next[s] = starts[s];
    for (uint32_t u = 0; u < size; ++u) states[next[spread[u]]++] = static_cast<uint16_t>(size + u);
    for (uint32_t s = 0; s < symbols; ++s) {
      const int32_t count = counts[s], start = static_cast<int32_t>(starts[s]);
      if (count == 0) continue;
      if (count == 1 || count == -1) {
        bits[s] = (log << 16) - size;
        find_state[s] = start - 1;
      } else {
        const uint32_t most = log - highest_bit(static_cast<uint32_t>(count) - 1);
        bits[s] = (most << 16) - (static_cast<uint32_t>(count) << most);
        find_state[s] = start - count;
      }
    }
  }
  uint32_t first_state(uint32_t symbol) const {
    const uint32_t count = (bits[symbol] + (1u << 15)) >> 16, value = (count << 16) - bits[symbol];
    return states[static_cast<uint32_t>(static_cast<int32_t>(value >> count) + find_state[symbol])];
  }
  void encode(uint32_t symbol, uint32_t* state, Bits* out) const {
    const uint32_t count = (*state + bits[symbol]) >> 16;
    out->put(*state, count);
    *state = states[static_cast<uint32_t>(static_cast<int32_t>(*state >> count) + find_state[symbol])];
  }
};

// Shares 1 << log among the symbols as they were counted; each that is there gets one part at least. `total` != 0, and 1 << log is more than there are symbols.
void normalize(ArrayView<const uint32_t> counts, uint32_t total, uint32_t log, FseCode* code) {
  code->log = log;
  code->symbols = 0;
  int32_t left = 1 << log;
  for (uint32_t s = 0; s < counts.size(); ++s) {
    if (!counts[s]) {
      code->counts[s] = 0;
      continue;
    }
    const uint32_t part = static_cast<uint32_t>((uint64_t{counts[s]} << log) / total);
    code->counts[s] = static_cast<int16_t>(part ? part : 1);
    left -= code->counts[s];
    code->symbols = s + 1;
  }
  // What is over goes to the most frequent one, what was given out too much is taken from the ones that have most.
  while (left != 0) {
    uint32_t most = 0;
    for (uint32_t s = 1; s < code->symbols; ++s) most = code->counts[s] > code->counts[most] ? s : most;
    const int32_t change = left > 0 ? left : -1;
    code->counts[most] = static_cast<int16_t>(code->counts[most] + change);
    left -= change;
  }
}

[[nodiscard]] bool write_counts(const FseCode& code, ByteBuffer* out) {
  Bits bits(out);
  bits.put(code.log - 5, 4);
  int32_t remaining = (1 << code.log) + 1, threshold = 1 << code.log;
  uint32_t width = code.log + 1, symbol = 0;
  bool before_zero = false;
  while (symbol < code.symbols && remaining > 1) {
    if (before_zero) {
      uint32_t zeros = 0;
      while (code.counts[symbol + zeros] == 0) ++zeros;      // (the last symbol is never zero)
      symbol += zeros;
      for (; zeros >= 3; zeros -= 3) bits.put(3, 2);
      bits.put(zeros, 2);
    }
    int32_t count = code.counts[symbol++];
    const int32_t max = 2 * threshold - 1 - remaining;
    remaining -= count < 0 ? -count : count;
    ++count;
    before_zero = count == 1;
    const bool narrow = count < max;
    if (count >= threshold) count += max;
    bits.put(static_cast<uint32_t>(count), width - narrow);
    while (remaining < threshold) {
      --width;
      threshold >>= 1;
    }
  }
  return bits.flush();
}

// About how long `counts` come out with a code, in bits; kNone if it lacks one of the symbols.
uint32_t cost_of(ArrayView<const uint32_t> counts, const FseCode& code) {
  uint64_t bits = 0;
  for (uint32_t s = 0; s < counts.size(); ++s) {
    if (!counts[s]) continue;
    if (s >= code.symbols || code.counts[s] == 0) return kNone;
    const uint32_t part = code.counts[s] < 0 ? 1 : static_cast<uint32_t>(code.counts[s]);
    // (the logarithm with three more places, from the table of eighths)
    const uint32_t whole = highest_bit(part), eighth = ((part << 3) >> whole) & 7;
    static constexpr uint32_t kEighths[] = {0, 44, 82, 118, 150, 179, 207, 232};
    bits += uint64_t{counts[s]} * ((code.log - whole) * 256 - kEighths[eighth]);
  }
  return static_cast<uint32_t>(bits / 256);
}

// ---- sequences ------------------------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kLiteralBase[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
constexpr uint8_t kLiteralExtra[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
constexpr uint32_t kMatchBase[] = {3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23,  24,  25,  26,   27,   28,   29,
                                   30, 31, 32, 33, 34, 35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539};
constexpr uint8_t kMatchExtra[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
constexpr uint32_t kLiteralCodes = 36, kMatchCodes = 53, kOffsetCodes = 32;

constexpr int16_t kLiteralDefault[] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
constexpr int16_t kMatchDefault[] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
constexpr int16_t kOffsetDefault[] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};

// The last code whose base is not above the value.
uint32_t code_of(ArrayView<const uint32_t> bases, uint32_t value) {
  uint32_t low = 0, high = static_cast<uint32_t>(bases.size());
  while (high - low > 1) {
    const uint32_t middle = (low + high) / 2;
    const bool below = bases[middle] <= value;
    low = below ? middle : low;
    high = below ? high : middle;
  }
  return low;
}

struct Sequence {
  uint32_t literals = 0, match = 0, offset = 0;      // `offset` as it is written: 1 to 3 for a distance used lately, otherwise the distance and three
  uint8_t literal_code = 0, match_code = 0, offset_code = 0;
};

enum class Mode : uint8_t { Predefined = 0, Single = 1, Own = 2 };

struct Codes {
  FseCode fixed, own;
  Mode mode = Mode::Predefined;
  uint8_t single = 0;
  const FseCode& used() const { return mode == Mode::Own ? own : fixed; }

  void set_fixed(ArrayView<const int16_t> counts, uint32_t log) {
    for (uint32_t s = 0; s < counts.size(); ++s) fixed.counts[s] = counts[s];
    fixed.symbols = static_cast<uint32_t>(counts.size()), fixed.log = log;
    fixed.build();
  }
  // Chooses the shortest way, and appends the code's description where it has one.
  [[nodiscard]] bool choose(ArrayView<const uint32_t> counts, uint32_t total, uint32_t max_log, ByteBuffer* out) {
    uint32_t different = 0, last = 0;
    for (uint32_t s = 0; s < counts.size(); ++s)
      if (counts[s]) ++different, last = s;
    if (different == 1) {
      mode = Mode::Single, single = static_cast<uint8_t>(last);
      return out->put8(single);
    }
    const uint32_t room = highest_bit(total) + 1, needed = highest_bit(different) + 2;      // (no finer than the number of sequences is worth)
    uint32_t log = room < max_log ? room : max_log;
    log = log < needed ? needed : log;
    log = log < 5 ? 5 : log > max_log ? max_log : log;
    normalize(counts, total, log, &own);
    const uint64_t before = out->size();
    if (!write_counts(own, out)) [[unlikely]] return false;
    const uint32_t with_fixed = cost_of(counts, fixed), with_own = cost_of(counts, own) + static_cast<uint32_t>(out->size() - before) * 8;
    mode = with_fixed <= with_own ? Mode::Predefined : Mode::Own;
    if (mode == Mode::Predefined) out->truncate(before);
    else own.build();
    return true;
  }
};

// ---- literals -------------------------------------------------------------------------------------------------------------------------------------------

struct HuffmanCode {
  uint16_t code[256] = {};
  uint8_t length[256] = {};
  uint32_t longest = 0, last = 0;      // the highest symbol there is

  // False if there are fewer than two different bytes.
  bool build(ArrayView<const uint32_t> counts) {
    struct Node {
      uint32_t count = 0;
      uint16_t parent = 0;
      uint8_t symbol = 0;
    };
    Node nodes[512];
    uint32_t leaves = 0;
    for (uint32_t s = 0; s < 256; ++s) {
      length[s] = 0;
      if (!counts[s]) continue;
      nodes[leaves++] = {counts[s], 0, static_cast<uint8_t>(s)};
      last = s;
    }
    if (leaves < 2) return false;
    proofing::sort_in_place(ArrayView<Node>(nodes).first(leaves), [](const Node& a, const Node& b) { return a.count != b.count ? a.count < b.count : a.symbol < b.symbol; });
    // The two smallest are joined until one is left; the joined ones come out in order by themselves.
    uint32_t leaf = 0, joined = leaves;
    const uint32_t end = leaves * 2 - 1;
    for (uint32_t made = leaves; made < end; ++made) {
      const auto smallest = [&] {
        const bool take_leaf = leaf < leaves && (joined >= made || nodes[leaf].count <= nodes[joined].count);
        return take_leaf ? leaf++ : joined++;
      };
      const uint32_t a = smallest(), b = smallest();
      nodes[made].count = nodes[a].count + nodes[b].count;
      nodes[a].parent = nodes[b].parent = static_cast<uint16_t>(made);
    }
    uint8_t depth[512] = {};
    uint32_t per_length[kMaxHuffmanBits + 1] = {};
    for (uint32_t n = end - 1; n-- > 0;) {
      depth[n] = static_cast<uint8_t>(depth[nodes[n].parent] + 1);
      if (n < leaves) ++per_length[depth[n] < kMaxHuffmanBits ? depth[n] : kMaxHuffmanBits];
    }
    // Codes cut to the greatest length take more room than there is: others are made longer until it fits.
    uint32_t used = 0;
    for (uint32_t l = 1; l <= kMaxHuffmanBits; ++l) used += per_length[l] << (kMaxHuffmanBits - l);
    while (used > 1u << kMaxHuffmanBits) {
      uint32_t l = kMaxHuffmanBits - 1;
      while (per_length[l] == 0) --l;
      --per_length[l], ++per_length[l + 1];
      used -= 1u << (kMaxHuffmanBits - l - 1);
    }
    // (and what that left over goes to the longest ones)
    for (uint32_t l = kMaxHuffmanBits; used < 1u << kMaxHuffmanBits && l > 1; --l)
      while (per_length[l] && used + (1u << (kMaxHuffmanBits - l)) <= 1u << kMaxHuffmanBits) {
        --per_length[l], ++per_length[l - 1];
        used += 1u << (kMaxHuffmanBits - l);
      }
    longest = kMaxHuffmanBits;
    while (per_length[longest] == 0) --longest;
    uint32_t n = 0;
    for (uint32_t l = longest; l > 0; --l)
      for (uint32_t i = 0; i < per_length[l]; ++i) length[nodes[n++].symbol] = static_cast<uint8_t>(l);
    uint32_t position = 0;
    for (uint32_t l = longest; l > 0; --l)
      for (uint32_t s = 0; s <= last; ++s)
        if (length[s] == l) {
          code[s] = static_cast<uint16_t>(position >> (longest - l));
          position += 1u << (longest - l);
        }
    return true;
  }

  // The lengths, as the decoder wants them.
  [[nodiscard]] bool write(ByteBuffer* out) const {
    uint8_t weights[256];
    uint32_t counts[kMaxHuffmanBits + 2] = {}, different = 0;
    for (uint32_t s = 0; s < last; ++s) {
      weights[s] = static_cast<uint8_t>(length[s] ? longest + 1 - length[s] : 0);
      different += counts[weights[s]]++ == 0;
    }
    const uint64_t before = out->size(), direct = (last + 1) / 2 + 1;
    if (different > 1 && last > 2) {
      // (an FSE code of their own, with two states taking turns)
      constexpr uint32_t kLog = 6;
      FseCode fse;
      const uint32_t wanted = highest_bit(last) + 1;
      normalize(counts, last, wanted < 5 ? 5 : wanted < kLog ? wanted : kLog, &fse);
      fse.build();
      if (!out->put8(0) || !write_counts(fse, out)) [[unlikely]] return false;
      Bits bits(out);
      uint32_t n = last, odd = 0, even = 0;      // the states of the weights at odd and even places
      if (n & 1) {
        even = fse.first_state(weights[--n]);
        odd = fse.first_state(weights[--n]);
        fse.encode(weights[--n], &even, &bits);
      } else {
        odd = fse.first_state(weights[--n]);
        even = fse.first_state(weights[--n]);
      }
      while (n > 0) {
        fse.encode(weights[--n], &odd, &bits);
        fse.encode(weights[--n], &even, &bits);
      }
      bits.put(odd, fse.log);
      bits.put(even, fse.log);
      if (!bits.close()) [[unlikely]] return false;
      const uint64_t size = out->size() - before - 1;
      if (size < 128 && (size + 1 < direct || last > 128)) return out->patch8(before, static_cast<uint8_t>(size));
      out->truncate(before);
    }
    if (last > 128) return true;      // (no way to write it down: nothing was appended)
    if (!out->put8(static_cast<uint8_t>(127 + last))) [[unlikely]] return false;
    for (uint32_t s = 0; s < last; s += 2)
      if (!out->put8(static_cast<uint8_t>(weights[s] << 4 | (s + 1 < last ? weights[s + 1] : 0)))) [[unlikely]] return false;
    return true;
  }

  [[nodiscard]] bool encode(ConstByteView literals, ByteBuffer* out) const {
    Bits bits(out);
    for (uint64_t i = literals.size(); i-- > 0;) bits.put(code[literals[i]], length[literals[i]]);
    return bits.close();
  }
};

// The literals section: as they are, as one byte repeated, or compressed.
[[nodiscard]] bool write_literals(ConstByteView literals, ByteBuffer* scratch, ByteBuffer* out) {
  const uint32_t size = static_cast<uint32_t>(literals.size());
  const auto plain_header = [&](uint32_t type) {
    if (size < 32) return out->put8(static_cast<uint8_t>(type | size << 3));
    if (size < 4096) return out->put16(type | 1u << 2 | size << 4);
    return out->put16(type | 3u << 2 | (size << 4 & 0xFFFF)) && out->put8(static_cast<uint8_t>(size >> 12));
  };
  uint32_t counts[256] = {};
  for (const uint8_t byte : literals) ++counts[byte];
  HuffmanCode code;
  if (size > 1 && counts[literals[0]] == size) return plain_header(1) && out->put8(literals[0]);
  scratch->clear();
  if (size >= 64 && code.build(counts)) {
    if (!code.write(scratch)) [[unlikely]] return false;
    const bool four = size >= 1024;
    bool written = scratch->size() > 0;
    if (written && four) {
      const uint64_t jump = scratch->size(), part = (size + 3) / 4;
      if (!scratch->put_zeros(6)) [[unlikely]] return false;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint64_t start = scratch->size();
        if (!code.encode(i < 3 ? literals.subview(part * i, part) : literals.subview(part * 3), scratch)) [[unlikely]] return false;
        const uint64_t length = scratch->size() - start;
        if (i < 3 && (!scratch->patch8(jump + i * 2, static_cast<uint8_t>(length)) || !scratch->patch8(jump + i * 2 + 1, static_cast<uint8_t>(length >> 8)))) [[unlikely]] return false;
        written = written && length <= 0xFFFF;
      }
    } else if (written && !code.encode(literals, scratch)) [[unlikely]] {
      return false;
    }
    const uint64_t packed = scratch->size();
    if (written && packed + 5 < size) {
      const uint32_t format = !four ? 0 : size < 16384 ? 2 : 3, width = !four ? 10 : size < 16384 ? 14 : 18, bytes = (4 + 2 * width) / 8;
      const uint64_t header = 2 | format << 2 | uint64_t{size} << 4 | packed << (4 + width);
      for (uint32_t i = 0; i < bytes; ++i)
        if (!out->put8(static_cast<uint8_t>(header >> (8 * i)))) [[unlikely]] return false;
      return out->append(scratch->view());
    }
  }
  return plain_header(0) && out->append(literals);
}

}  // namespace

// ---- blocks ---------------------------------------------------------------------------------------------------------------------------------------------

struct ZstdCompressor::State {
  explicit State(allocators::IAllocator& a) : sequences(a), chain(a), literals(a), scratch(a) {
    literal_codes.set_fixed(kLiteralDefault, 6);
    match_codes.set_fixed(kMatchDefault, 6);
    offset_codes.set_fixed(kOffsetDefault, 5);
  }
  uint32_t head[1u << kHashBits];
  List<Sequence> sequences;
  List<uint32_t> chain;      // by position: the one before it with the same hash
  ByteBuffer literals, scratch;
  Codes literal_codes, match_codes, offset_codes;
  uint64_t repeat[3] = {1, 4, 8};

  [[nodiscard]] bool find_matches(ConstByteView in, uint32_t start, uint32_t end, uint32_t tries);
  [[nodiscard]] bool write_sequences(ByteBuffer* out);
};

namespace {

uint32_t load32(ConstByteView in, uint32_t at) { return ByteReader(in.subview(at, 4)).le32(); }
uint32_t hash_of(uint32_t four) { return (four * 2654435761u) >> (32 - kHashBits); }

uint32_t match_length(ConstByteView in, uint32_t a, uint32_t b, uint32_t end) {      // a < b
  uint32_t length = 0;
  while (end - b - length >= 8) {
    const uint64_t differ = ByteReader(in.subview(a + length, 8)).le64() ^ ByteReader(in.subview(b + length, 8)).le64();
    if (differ) return length + static_cast<uint32_t>(__builtin_ctzll(differ)) / 8;
    length += 8;
  }
  while (b + length < end && in[a + length] == in[b + length]) ++length;
  return length;
}

}  // namespace

// Cuts a block into literals and matches.
bool ZstdCompressor::State::find_matches(ConstByteView in, uint32_t start, uint32_t end, uint32_t tries) {
  sequences.clear();
  literals.clear();
  uint32_t from = start;      // of the literals not written yet
  const auto enter = [&](uint32_t at) {
    uint32_t& newest = head[hash_of(load32(in, at))];
    chain[at] = newest;
    newest = at;
  };
  struct Best {
    uint32_t length = 0, distance = 0;
    int32_t worth = 0;      // the bits it saves, roughly
  };
  const auto look = [&](uint32_t at) {
    Best best;
    const uint32_t four = load32(in, at);
    for (const uint64_t distance : repeat) {
      if (distance > at || distance == 0 || load32(in, at - static_cast<uint32_t>(distance)) != four) continue;
      const uint32_t length = match_length(in, at - static_cast<uint32_t>(distance), at, end);
      const int32_t worth = static_cast<int32_t>(length * 5) - 3;
      if (worth > best.worth) best = {length, static_cast<uint32_t>(distance), worth};
    }
    uint32_t candidate = head[hash_of(four)];
    for (uint32_t i = 0; i < tries && candidate != kNone; ++i, candidate = chain[candidate]) {
      if (load32(in, candidate) != four || (best.length && at + best.length < end && in[candidate + best.length] != in[at + best.length])) continue;
      const uint32_t length = match_length(in, candidate, at, end), distance = at - candidate;
      const int32_t worth = static_cast<int32_t>(length * 5) - static_cast<int32_t>(highest_bit(distance + 3)) - 8;
      if (worth > best.worth) best = {length, distance, worth};
    }
    return best;
  };
  const uint32_t last = end - start >= 8 ? end - 8 : start;      // (nothing is begun in the last bytes: four can be read everywhere before)
  uint32_t at = start;
  while (at < last) {
    Best best = look(at);
    enter(at);
    if (best.worth <= 0) {
      at += 1 + ((at - from) >> 8);      // (what cannot be compressed is gone over faster)
      continue;
    }
    // A better one may begin one place further on.
    while (at + 1 < last) {
      const Best next = look(at + 1);
      if (next.worth <= best.worth + 5) break;
      best = next;
      enter(++at);
    }
    Sequence s;
    s.literals = at - from, s.match = best.length;
    if (!literals.append(in.subview(from, s.literals))) [[unlikely]] return false;
    // Which of the distances used lately it is; without literals before it the first of them makes no sense, and the numbers mean the next ones.
    const uint64_t d = best.distance;
    uint32_t which = d == repeat[0] ? 0 : d == repeat[1] ? 1 : d == repeat[2] ? 2 : 3;
    if (s.literals == 0) {
      which = which == 0 ? 3 : which;
      s.offset = which == 1 ? 1 : which == 2 ? 2 : d + 1 == repeat[0] ? 3 : static_cast<uint32_t>(d) + 3;
    } else {
      s.offset = which < 3 ? which + 1 : static_cast<uint32_t>(d) + 3;
    }
    if (which != 0) {
      if (which != 1) repeat[2] = repeat[1];
      repeat[1] = repeat[0];
      repeat[0] = d;
    }
    s.literal_code = static_cast<uint8_t>(code_of(kLiteralBase, s.literals));
    s.match_code = static_cast<uint8_t>(code_of(kMatchBase, s.match));
    s.offset_code = static_cast<uint8_t>(highest_bit(s.offset));
    if (!sequences.push_back(s)) [[unlikely]] return false;
    const uint32_t behind = at + best.length;
    for (uint32_t i = at + 1; i < behind && i < last; ++i) enter(i);
    at = from = behind;
  }
  return literals.append(in.subview(from, end - from));
}

bool ZstdCompressor::State::write_sequences(ByteBuffer* out) {
  const uint32_t count = static_cast<uint32_t>(sequences.count());
  const bool counted = count < 128 ? out->put8(static_cast<uint8_t>(count))
                       : count < 0x7F00 ? out->put8(static_cast<uint8_t>(128 + (count >> 8))) && out->put8(static_cast<uint8_t>(count))
                                        : out->put8(255) && out->put16(count - 0x7F00);
  if (!counted) [[unlikely]] return false;
  if (count == 0) return true;
  uint32_t literal_counts[kLiteralCodes] = {}, match_counts[kMatchCodes] = {}, offset_counts[kOffsetCodes] = {};
  for (const Sequence& s : sequences) ++literal_counts[s.literal_code], ++match_counts[s.match_code], ++offset_counts[s.offset_code];
  const uint64_t modes = out->size();
  if (!out->put8(0) || !literal_codes.choose(literal_counts, count, 9, out) || !offset_codes.choose(offset_counts, count, 8, out) || !match_codes.choose(match_counts, count, 9, out)) [[unlikely]] return false;
  if (!out->patch8(modes, static_cast<uint8_t>(static_cast<uint32_t>(literal_codes.mode) << 6 | static_cast<uint32_t>(offset_codes.mode) << 4 | static_cast<uint32_t>(match_codes.mode) << 2))) [[unlikely]] return false;

  Bits bits(out);
  const FseCode &l = literal_codes.used(), &o = offset_codes.used(), &m = match_codes.used();
  const bool has_l = literal_codes.mode != Mode::Single, has_o = offset_codes.mode != Mode::Single, has_m = match_codes.mode != Mode::Single;
  uint32_t state_l = 0, state_o = 0, state_m = 0;
  for (uint32_t i = count; i-- > 0;) {
    const Sequence& s = sequences[i];
    if (i + 1 == count) {
      if (has_l) state_l = l.first_state(s.literal_code);
      if (has_o) state_o = o.first_state(s.offset_code);
      if (has_m) state_m = m.first_state(s.match_code);
    } else {
      if (has_o) o.encode(s.offset_code, &state_o, &bits);
      if (has_m) m.encode(s.match_code, &state_m, &bits);
      if (has_l) l.encode(s.literal_code, &state_l, &bits);
    }
    bits.put(s.literals - kLiteralBase[s.literal_code], kLiteralExtra[s.literal_code]);
    bits.put(s.match - kMatchBase[s.match_code], kMatchExtra[s.match_code]);
    bits.put(s.offset - (1u << s.offset_code), s.offset_code);
  }
  if (has_m) bits.put(state_m, m.log);
  if (has_o) bits.put(state_o, o.log);
  if (has_l) bits.put(state_l, l.log);
  return bits.close();
}

ZstdCompressor::ZstdCompressor(allocators::IAllocator& allocator) : state_(UniquePointer<State>::make(allocator, allocator)) {}
ZstdCompressor::~ZstdCompressor() = default;

bool ZstdCompressor::compress(ConstByteView in, ByteBuffer* out, uint32_t effort) {
  constexpr uint32_t kMagic = 0xFD2FB528u;
  if (!state_ || in.size() > kMaxInput || !state_->chain.resize(in.size())) [[unlikely]] return false;
  State& s = *state_;
  ArrayView<uint32_t>(s.head).fill(kNone);
  s.repeat[0] = 1, s.repeat[1] = 4, s.repeat[2] = 8;
  const uint32_t size = static_cast<uint32_t>(in.size());
  // One segment (the window is all of it), four bytes of size, a checksum.
  if (!out->put32(kMagic) || !out->put8(0x80 | 0x20 | 0x04) || !out->put32(size)) [[unlikely]] return false;
  uint32_t at = 0;
  do {
    const uint32_t end = size - at > kBlockBytes ? at + kBlockBytes : size, length = end - at;
    const bool last = end == size;
    const uint64_t header = out->size(), kept[3] = {s.repeat[0], s.repeat[1], s.repeat[2]};
    if (!out->put_zeros(3)) [[unlikely]] return false;
    if (!s.find_matches(in, at, end, effort) || !write_literals(s.literals.view(), &s.scratch, out) || !s.write_sequences(out)) [[unlikely]] return false;
    uint64_t packed = out->size() - header - 3;
    uint32_t type = 2;
    if (packed >= length) {      // (no shorter: as it is)
      out->truncate(header + 3);
      if (!out->append(in.subview(at, length))) [[unlikely]] return false;
      packed = length, type = 0;
      for (uint32_t i = 0; i < 3; ++i) s.repeat[i] = kept[i];      // (the decoder sees no sequences)
    }
    const uint32_t mark = static_cast<uint32_t>(last) | type << 1 | static_cast<uint32_t>(packed) << 3;
    for (uint32_t i = 0; i < 3; ++i)
      if (!out->patch8(header + i, static_cast<uint8_t>(mark >> (8 * i)))) [[unlikely]] return false;
    at = end;
  } while (at < size);
  return out->put32(static_cast<uint32_t>(xxh64(in)));
}

}  // namespace media
