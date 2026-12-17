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

#include "Media/Zlib.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"

namespace media {

uint32_t adler32(ConstByteView data, uint32_t adler) {
  uint32_t a = adler & 0xFFFF, b = adler >> 16;
  uint64_t i = 0;
  while (i < data.size()) {
    const uint64_t chunk = data.size() - i < 5552 ? data.size() - i : 5552;  // the most that cannot overflow 32 bits
    for (uint64_t k = 0; k < chunk; ++k) {
      a += data[i + k];
      b += a;
    }
    a %= 65521;
    b %= 65521;
    i += chunk;
  }
  return (b << 16) | a;
}

namespace {
constexpr uint16_t kLengthBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistanceBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr uint8_t kCodeLengthOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

// A canonical Huffman code for decoding, in the compact form of zlib's "puff": how many codes there are of each length and
// the symbols in code order. Codes of up to kFastBits bits are looked up whole instead.
constexpr int kFastBits = 9;
constexpr uint64_t kWindowBytes = 32768;      // how far back a match reaches at most
struct HuffmanCode {
  uint16_t count[16];
  uint16_t symbol[288];
  uint16_t fast[1u << kFastBits];   // by the next bits of the stream: (symbol << 4) | length, or 0 for a longer code
};

// Builds the code from the length of each symbol's code. Returns <0 if over-subscribed, 0 if complete, >0 if incomplete.
int build(HuffmanCode* h, const uint8_t* lengths, uint32_t n) {
  for (int len = 0; len < 16; ++len) h->count[len] = 0;
  ArrayView<uint16_t>(h->fast).fill(0);
  for (uint32_t i = 0; i < n; ++i) ++h->count[lengths[i]];
  if (h->count[0] == n) return 0;  // no codes: complete (an empty distance code is allowed)
  int left = 1;
  for (int len = 1; len < 16; ++len) {
    left <<= 1;
    left -= h->count[len];
    if (left < 0) return left;
  }
  uint16_t offsets[16];
  offsets[1] = 0;
  for (int len = 1; len < 15; ++len) offsets[len + 1] = static_cast<uint16_t>(offsets[len] + h->count[len]);
  for (uint32_t i = 0; i < n; ++i)
    if (lengths[i]) h->symbol[offsets[lengths[i]]++] = static_cast<uint16_t>(i);
  uint32_t code = 0, index = 0;
  for (int len = 1; len <= kFastBits; ++len) {
    for (uint32_t k = 0; k < h->count[len]; ++k, ++code, ++index) {
      uint32_t reversed = 0;   // (a code's first bit is its most significant one, and the first bit of the stream the least significant one)
      for (int b = 0; b < len; ++b) reversed |= ((code >> b) & 1) << (len - 1 - b);
      for (uint32_t at = reversed; at < (1u << kFastBits); at += 1u << len) h->fast[at] = static_cast<uint16_t>((h->symbol[index] << 4) | len);
    }
    code <<= 1;
  }
  return left;
}

struct Inflater {
  ConstByteView in;
  uint64_t position = 0;
  uint64_t bit_buffer = 0;   // (zero past its bit_count bits)
  int bit_count = 0;
  ByteBuffer* out;
  uint64_t out_start;
  uint64_t max_output;
  bool failed = false;
  uint64_t history = 0;      // bytes of `out` before out_start that matches may reach back into (MSZIP: the blocks before this one)
  // inflate_stream(): `in` is the part of the input that is in memory, `max_output` how much of the output is gathered before it goes on.
  InflateStream* stream = nullptr;
  ByteBuffer* window = nullptr;
  bool ended = false;        // the input has nothing more

  // At least `count` unread bytes in `in`, if the input has them: what was read is dropped but for what give_back() may want again.
  bool more(uint64_t count) {
    constexpr uint64_t kKeep = 8, kPiece = 256u << 10;
    if (!stream) return false;
    while (in.size() - position < count && !ended) {
      const uint64_t keep_from = position > kKeep ? position - kKeep : 0, left = in.size() - keep_from;
      const ByteView all = window->writable_view();
      for (uint64_t i = 0; i < left; ++i) all[i] = all[keep_from + i];      // (a few bytes, or a stored block's beginning)
      window->truncate(left);
      position -= keep_from;
      uint64_t got = 0;
      const bool room = window->append_unwritten(kPiece);
      if (room) got = stream->read(window->writable_view().subview(left, kPiece));
      window->truncate(left + (got <= kPiece ? got : 0));
      in = window->view();
      ended = got == 0;
    }
    return in.size() - position >= count;
  }
  // Hands on what there is, and keeps as much as a match can reach back.
  bool drain(uint64_t keep) {
    if (!stream) return false;
    const ByteView all = out->writable_view();
    if (!stream->write(ConstByteView(all).subview(written))) return false;
    if (all.size() <= keep) {
      written = all.size();
      return true;
    }
    const ConstByteView tail = ConstByteView(all).subview(all.size() - keep);
    for (uint64_t i = 0; i < keep; ++i) all[i] = tail[i];
    out->truncate(keep);
    written = keep;
    return true;
  }
  uint64_t written = 0;      // of what is in `out`, how much was handed on

  uint32_t bits(int need) {
    uint64_t value = bit_buffer;
    while (bit_count < need) {
      if (position >= in.size() && !more(1)) {
        failed = true;
        return 0;
      }
      value |= uint64_t{in[position++]} << bit_count;
      bit_count += 8;
    }
    bit_buffer = value >> need;
    bit_count -= need;
    return static_cast<uint32_t>(value) & ((1u << need) - 1);
  }
  // Reads ahead: enough bits for a code and its extra bits, where the input has them.
  void fill() {
    if (bit_count >= 32) return;
    ConstByteView ahead;
    if (in.try_subview(position, 4, &ahead)) {
      bit_buffer |= uint64_t{ByteReader(ahead).le32()} << bit_count;
      position += 4;
      bit_count += 32;
      return;
    }
    if (stream && !ended && more(4)) return fill();
    for (; position < in.size() && bit_count <= 56; bit_count += 8) bit_buffer |= uint64_t{in[position++]} << bit_count;
  }
  // Gives back the whole bytes fill() read ahead, so that `position` is where the data read so far ends.
  void give_back() {
    position -= static_cast<uint64_t>(bit_count >> 3);
    bit_count &= 7;
    bit_buffer &= (uint64_t{1} << bit_count) - 1;
  }

  int decode(const HuffmanCode& h) {
    fill();
    const uint32_t entry = h.fast[bit_buffer & ((1u << kFastBits) - 1)];
    const int length = static_cast<int>(entry & 15);
    if (length != 0 && length <= bit_count) {
      bit_buffer >>= length;
      bit_count -= length;
      return static_cast<int>(entry >> 4);
    }
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; ++len) {
      code |= static_cast<int>(bits(1));
      if (failed) return -1;
      const int count = h.count[len];
      if (code - count < first) return h.symbol[index + (code - first)];
      index += count;
      first += count;
      first <<= 1;
      code <<= 1;
    }
    failed = true;  // ran out of codes: not a valid code
    return -1;
  }

  bool put(uint8_t byte) {
    if (out->size() - out_start >= max_output && !drain(kWindowBytes)) return false;
    return out->put8(byte);
  }

  // Copies `length` bytes from `distance` back in what this stream has written.
  bool copy(uint32_t length, uint32_t distance) {
    if (distance > out->size() - out_start + history) [[unlikely]] return false;
    if (length <= max_output - (out->size() - out_start)) {
      const uint64_t at = out->size();
      if (!out->put_zeros(length)) [[unlikely]] return false;
      const ByteView data = out->writable_view().subview(at - distance);
      for (uint64_t i = 0; i < length; ++i) data[distance + i] = data[i];
      return true;
    }
    for (uint32_t i = 0; i < length; ++i) {
      const uint8_t byte = out->view()[out->size() - distance];
      if (!put(byte)) [[unlikely]] return false;
    }
    return true;
  }

  bool codes(const HuffmanCode& lengths, const HuffmanCode& distances) {
    for (;;) {
      int symbol = decode(lengths);
      if (symbol < 0) return false;
      if (symbol < 256) {
        if (!put(static_cast<uint8_t>(symbol))) [[unlikely]] return false;
      } else if (symbol == 256) {
        give_back();
        return true;
      } else {
        symbol -= 257;
        if (symbol >= 29) return false;
        const uint32_t length = kLengthBase[symbol] + bits(kLengthExtra[symbol]);
        const int d = decode(distances);
        if (failed || d < 0 || d >= 30) return false;
        const uint32_t distance = kDistanceBase[d] + bits(kDistanceExtra[d]);
        if (failed || !copy(length, distance)) return false;
      }
    }
  }

  bool stored() {
    bit_buffer = 0;
    bit_count = 0;
    if (position + 4 > in.size() && !more(4)) [[unlikely]] return false;
    const uint32_t len = in[position] | (in[position + 1] << 8), inverse = in[position + 2] | (in[position + 3] << 8);
    position += 4;
    if (len != (~inverse & 0xFFFF) || (position + len > in.size() && !more(len))) return false;
    for (uint32_t i = 0; i < len; ++i)
      if (!put(in[position + i])) [[unlikely]] return false;
    position += len;
    return true;
  }

  bool fixed() {
    uint8_t lengths[288];
    for (int i = 0; i < 144; ++i) lengths[i] = 8;
    for (int i = 144; i < 256; ++i) lengths[i] = 9;
    for (int i = 256; i < 280; ++i) lengths[i] = 7;
    for (int i = 280; i < 288; ++i) lengths[i] = 8;
    HuffmanCode lit, dist;
    build(&lit, lengths, 288);
    uint8_t d[30];
    for (int i = 0; i < 30; ++i) d[i] = 5;
    build(&dist, d, 30);
    return codes(lit, dist);
  }

  bool dynamic() {
    const uint32_t nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
    if (failed || nlen > 286 || ndist > 30) return false;
    uint8_t lengths[320];
    for (int i = 0; i < 19; ++i) lengths[kCodeLengthOrder[i]] = i < static_cast<int>(ncode) ? static_cast<uint8_t>(bits(3)) : 0;
    if (failed) return false;
    HuffmanCode length_code;
    if (build(&length_code, lengths, 19) != 0) return false;
    uint32_t index = 0;
    while (index < nlen + ndist) {
      int symbol = decode(length_code);
      if (symbol < 0) return false;
      if (symbol < 16) {
        lengths[index++] = static_cast<uint8_t>(symbol);
      } else {
        uint8_t previous = 0;
        uint32_t repeat;
        if (symbol == 16) {
          if (index == 0) return false;
          previous = lengths[index - 1];
          repeat = 3 + bits(2);
        } else if (symbol == 17) {
          repeat = 3 + bits(3);
        } else {
          repeat = 11 + bits(7);
        }
        if (failed || index + repeat > nlen + ndist) return false;
        while (repeat--) lengths[index++] = previous;
      }
    }
    if (lengths[256] == 0) return false;  // there must be an end-of-block code
    HuffmanCode lit, dist;
    int err = build(&lit, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lit.count[0] != 1)) return false;
    err = build(&dist, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - dist.count[0] != 1)) return false;
    return codes(lit, dist);
  }
};
}  // namespace

bool inflate(ConstByteView in, ByteBuffer* out, uint64_t max_output, bool raw, uint64_t* consumed) {
  Inflater z{in, 0, 0, 0, out, out->size(), max_output};
  if (!raw) {
    if (in.size() < 2 || (in[0] & 0x0F) != 8 || ((in[0] << 8) | in[1]) % 31 != 0 || (in[1] & 0x20)) return false;  // deflate, no preset dictionary
    z.position = 2;
  }
  bool last;
  do {
    last = z.bits(1);
    const uint32_t type = z.bits(2);
    if (z.failed) return false;
    bool ok;
    switch (type) {
      case 0: ok = z.stored(); break;
      case 1: ok = z.fixed(); break;
      case 2: ok = z.dynamic(); break;
      default: ok = false; break;
    }
    if (!ok || z.failed) return false;
  } while (!last);
  if (!raw) {
    // The checksum follows, on a byte boundary.
    if (z.position + 4 > in.size()) [[unlikely]] return false;
    const uint32_t want = (uint32_t{in[z.position]} << 24) | (uint32_t{in[z.position + 1]} << 16) | (uint32_t{in[z.position + 2]} << 8) | in[z.position + 3];
    z.position += 4;
    if (adler32(out->view().subview(z.out_start)) != want) return false;
  }
  if (consumed) *consumed = z.position;
  return true;
}

bool inflate_stream(InflateStream& stream, allocators::IAllocator& allocator) {
  constexpr uint64_t kGathered = 1u << 20;
  ByteBuffer window(allocator), out(allocator);
  Inflater z{ConstByteView(), 0, 0, 0, &out, 0, kGathered};
  z.stream = &stream, z.window = &window;
  bool last = false;
  while (!last) {
    last = z.bits(1) != 0;
    const uint32_t type = z.bits(2);
    if (z.failed) return false;
    // (before a stored block, whose bytes are taken from `in` directly)
    if (type == 0) z.give_back();
    const bool ok = type == 0 ? z.stored() : type == 1 ? z.fixed() : type == 2 && z.dynamic();
    if (!ok || z.failed) return false;
  }
  return z.drain(0);
}

bool inflate_with_history(ConstByteView in, ByteBuffer* out, uint64_t max_output, uint64_t history) {
  Inflater z{in, 0, 0, 0, out, out->size(), max_output};
  z.history = history < out->size() ? history : out->size();
  bool last;
  do {
    last = z.bits(1);
    const uint32_t type = z.bits(2);
    if (z.failed) return false;
    bool ok;
    switch (type) {
      case 0: ok = z.stored(); break;
      case 1: ok = z.fixed(); break;
      case 2: ok = z.dynamic(); break;
      default: ok = false; break;
    }
    if (!ok || z.failed) return false;
  } while (!last);
  return true;
}

bool inflate_message(ConstByteView in, ByteBuffer* out, uint64_t max_output, uint64_t history) {
  Inflater z{in, 0, 0, 0, out, out->size(), max_output};
  z.history = history < out->size() ? history : out->size();
  while (z.position < in.size()) {   // (the data ends at a block boundary: only padding bits can be left)
    const bool last = z.bits(1) != 0;
    const uint32_t type = z.bits(2);
    if (z.failed) return false;
    bool ok;
    switch (type) {
      case 0: ok = z.stored(); break;
      case 1: ok = z.fixed(); break;
      case 2: ok = z.dynamic(); break;
      default: ok = false; break;
    }
    if (!ok || z.failed) return false;
    if (last) return true;
  }
  return true;
}

// ---- Deflate ---------------------------------------------------------------------------

namespace {
struct BitWriter {
  ByteBuffer* out;
  uint32_t buffer = 0;
  int count = 0;
  bool ok = true;
  void bits(uint32_t value, int n) {  // least significant first
    buffer |= value << count;
    count += n;
    while (count >= 8) {
      ok = ok && out->put8(static_cast<uint8_t>(buffer));
      buffer >>= 8;
      count -= 8;
    }
  }
  void code(uint32_t code, int n) {  // Huffman codes go most significant bit first
    uint32_t reversed = 0;
    for (int i = 0; i < n; ++i) reversed |= ((code >> i) & 1) << (n - 1 - i);
    bits(reversed, n);
  }
  void flush() {
    if (count > 0) bits(0, 8 - count);
  }
};

void put_literal(BitWriter& w, uint32_t symbol) {
  if (symbol < 144) w.code(0x30 + symbol, 8);
  else if (symbol < 256) w.code(0x190 + (symbol - 144), 9);
  else if (symbol < 280) w.code(symbol - 256, 7);
  else w.code(0xC0 + (symbol - 280), 8);
}

void put_match(BitWriter& w, uint32_t length, uint32_t distance) {
  int l = 28;
  while (kLengthBase[l] > length) --l;
  put_literal(w, 257 + l);
  w.bits(length - kLengthBase[l], kLengthExtra[l]);
  int d = 29;
  while (kDistanceBase[d] > distance) --d;
  w.code(static_cast<uint32_t>(d), 5);
  w.bits(distance - kDistanceBase[d], kDistanceExtra[d]);
}

constexpr uint32_t kHashBits = 15, kHashSize = 1u << kHashBits, kWindow = 32768;
uint32_t hash3(const uint8_t* p) { return ((uint32_t{p[0]} << 10) ^ (uint32_t{p[1]} << 5) ^ p[2]) * 2654435761u >> (32 - kHashBits); }
}  // namespace

static bool deflate_once(ConstByteView in, ByteBuffer* out, uint32_t level, allocators::IAllocator& allocator, bool raw, bool sync, uint32_t window = 32768);

bool deflate_message(ConstByteView in, ByteBuffer* out, uint32_t level, allocators::IAllocator& allocator, uint32_t window_bits) {
  if (window_bits < 8) window_bits = 8;
  if (window_bits > 15) window_bits = 15;
  if (!deflate_once(in, out, level, allocator, true, true, 1u << window_bits)) return false;
  out->truncate(out->size() - 4);   // (the 00 00 FF FF that ends a sync flush is left off the wire)
  return true;
}

bool deflate(ConstByteView in, ByteBuffer* out, uint32_t level, allocators::IAllocator& allocator, bool raw) {
  const uint64_t start = out->size();
  if (!deflate_once(in, out, level, allocator, raw, false)) return false;
  // Data that does not compress (a photograph's noise, already compressed input) is better stored.
  if (level > 0 && out->size() - start > in.size() + 5 * (in.size() / 65535 + 1) + 6) {
    out->truncate(start);
    return deflate_once(in, out, 0, allocator, raw, false);
  }
  return true;
}

static bool deflate_once(ConstByteView in, ByteBuffer* out, uint32_t level, allocators::IAllocator& allocator, bool raw, bool sync, uint32_t window) {
  if (!raw && !(out->put8(0x78) && out->put8(level <= 1 ? 0x01 : level < 6 ? 0x5E : level == 6 ? 0x9C : 0xDA))) return false;
  BitWriter w{out};
  if (level == 0) {  // stored blocks of up to 65535 bytes
    uint64_t at = 0;
    do {
      const uint64_t n = in.size() - at < 65535 ? in.size() - at : 65535;
      const bool last = at + n >= in.size();
      w.bits(last && !sync ? 1 : 0, 1);
      w.bits(0, 2);
      w.flush();
      w.ok = w.ok && out->put16(static_cast<uint32_t>(n)) && out->put16(~static_cast<uint32_t>(n) & 0xFFFF) && out->append(in.subview(at, n));
      at += n;
    } while (at < in.size());
  } else {
    // One fixed-Huffman block with LZ77 matches found through hash chains.
    ArrayView<int32_t> head = allocate_view<int32_t>(allocator, kHashSize);
    ArrayView<int32_t> chain = allocate_view<int32_t>(allocator, in.size() ? in.size() : 1);
    if (head.empty() || chain.empty()) [[unlikely]] {
      release_view(allocator, head);
      release_view(allocator, chain);
      return false;
    }
    head.fill(-1);
    const uint32_t max_chain = level == 1 ? 4 : level < 4 ? 16 : level < 7 ? 48 : level == 8 ? 128 : 256;
    w.bits(sync ? 0 : 1, 1);  // final block (not with a sync flush: more follows, or the empty stored block)
    w.bits(1, 2);  // fixed Huffman
    const uint8_t* data = in.data();
    const uint64_t n = in.size();
    uint64_t i = 0;
    auto insert = [&](uint64_t pos) {
      if (pos + 2 < n) {
        const uint32_t h = hash3(data + pos);
        chain[pos] = head[h];
        head[h] = static_cast<int32_t>(pos);
      }
    };
    while (i < n) {
      uint32_t best_length = 0, best_distance = 0;
      if (i + 2 < n) {
        const uint32_t h = hash3(data + i);
        int32_t candidate = head[h];
        uint32_t tries = max_chain;
        const uint32_t limit = n - i < 258 ? static_cast<uint32_t>(n - i) : 258;
        while (candidate >= 0 && tries-- > 0 && i - static_cast<uint64_t>(candidate) <= window) {
          uint32_t length = 0;
          while (length < limit && data[candidate + length] == data[i + length]) ++length;
          if (length > best_length) {
            best_length = length;
            best_distance = static_cast<uint32_t>(i - static_cast<uint64_t>(candidate));
            if (length == limit) break;
          }
          candidate = chain[candidate];
        }
      }
      if (best_length >= 3) {
        put_match(w, best_length, best_distance);
        for (uint32_t k = 0; k < best_length; ++k) insert(i + k);
        i += best_length;
      } else {
        put_literal(w, data[i]);
        insert(i);
        ++i;
      }
    }
    w.code(0, 7);  // end of block (symbol 256)
    release_view(allocator, head);
    release_view(allocator, chain);
  }
  if (sync) {   // the empty stored block that a sync flush ends with: header bits, padding, then 00 00 FF FF
    w.bits(0, 1);
    w.bits(0, 2);
    w.flush();
    w.ok = w.ok && out->put16(0) && out->put16(0xFFFF);
  }
  w.flush();
  if (!raw) {
    const uint32_t a = adler32(in);
    w.ok = w.ok && out->put8(static_cast<uint8_t>(a >> 24)) && out->put8(static_cast<uint8_t>(a >> 16)) && out->put8(static_cast<uint8_t>(a >> 8)) &&
           out->put8(static_cast<uint8_t>(a));
  }
  return w.ok;
}

bool PacketDeflater::compress(ConstByteView in, ByteBuffer* out, uint32_t level, uint32_t window) {
  out->clear();
  if (in.size() > kMaxInput) [[unlikely]] return false;
  for (uint16_t& h : head_) h = kNone;
  BitWriter w{out};
  const uint32_t max_chain = level <= 1 ? 4 : level < 4 ? 16 : level < 7 ? 48 : level == 8 ? 128 : 256;
  w.bits(1, 1);  // final block
  w.bits(1, 2);  // fixed Huffman
  const uint8_t* data = in.data();
  const uint32_t n = static_cast<uint32_t>(in.size());
  auto hash = [&](uint32_t pos) { return ((uint32_t{data[pos]} << 10) ^ (uint32_t{data[pos + 1]} << 5) ^ data[pos + 2]) * 2654435761u >> (32 - kHashBits); };
  auto insert = [&](uint32_t pos) {
    if (pos + 2 < n) {
      const uint32_t h = hash(pos);
      chain_[pos] = head_[h];
      head_[h] = static_cast<uint16_t>(pos);
    }
  };
  for (uint32_t i = 0; i < n;) {
    uint32_t best_length = 0, best_distance = 0;
    if (i + 2 < n) {
      uint32_t candidate = head_[hash(i)];
      uint32_t tries = max_chain;
      const uint32_t limit = n - i < 258 ? n - i : 258;
      // (positions are inserted in increasing order, so a chain only goes back: candidate < i)
      while (candidate != kNone && tries-- > 0 && i - candidate <= window) {
        uint32_t length = 0;
        while (length < limit && data[candidate + length] == data[i + length]) ++length;
        if (length > best_length) {
          best_length = length;
          best_distance = i - candidate;
          if (length == limit) break;
        }
        candidate = chain_[candidate];
      }
    }
    if (best_length >= 3) {
      put_match(w, best_length, best_distance);
      for (uint32_t k = 0; k < best_length; ++k) insert(i + k);
      i += best_length;
    } else {
      put_literal(w, data[i]);
      insert(i);
      ++i;
    }
  }
  w.code(0, 7);  // end of block
  w.flush();
  if (!w.ok) [[unlikely]] return false;
  if (out->size() > in.size() + 5) {
    // (data that does not compress: one stored block is smaller)
    out->clear();
    BitWriter s{out};
    s.bits(1, 1);
    s.bits(0, 2);
    s.flush();
    s.ok = s.ok && out->put16(n) && out->put16(~n & 0xFFFF) && out->append(in);
    return s.ok;
  }
  return true;
}

StreamDeflater::StreamDeflater(allocators::IAllocator& allocator, uint32_t window_bits) : allocator_(allocator), data_(allocator) {
  window_bits = window_bits < 8 ? 8 : window_bits > 15 ? 15 : window_bits;
  window_ = 1u << window_bits;
}

StreamDeflater::~StreamDeflater() { release_view(allocator_, chain_); }

void StreamDeflater::reset() {
  data_.clear();
  history_ = pending_ = 0;
}

bool StreamDeflater::compress(ConstByteView in, ByteBuffer* out, uint32_t level) {
  out->clear();
  pending_ = 0;
  if (in.size() > kMaxInput) [[unlikely]] return false;
  if (chain_.empty()) {
    chain_ = allocate_view<int32_t>(allocator_, uint64_t{window_} + kMaxInput);
    if (chain_.empty()) [[unlikely]] return false;
  }
  data_.truncate(history_);
  if (!data_.append(in)) [[unlikely]] return false;
  const ConstByteView all = data_.view();
  const uint32_t n = static_cast<uint32_t>(all.size());
  for (int32_t& h : head_) h = -1;
  auto hash = [&](uint32_t pos) { return ((uint32_t{all[pos]} << 10) ^ (uint32_t{all[pos + 1]} << 5) ^ all[pos + 2]) * 2654435761u >> (32 - kHashBits); };
  auto insert = [&](uint32_t pos) {
    if (pos + 2 < n) {
      const uint32_t h = hash(pos);
      chain_[pos] = head_[h];
      head_[h] = static_cast<int32_t>(pos);
    }
  };
  for (uint32_t pos = 0; pos < history_; ++pos) insert(pos);   // (the context: matches may start there)
  const uint32_t max_chain = level <= 1 ? 4 : level < 4 ? 16 : level < 7 ? 48 : level == 8 ? 128 : 256;
  BitWriter w{out};
  w.bits(0, 1);  // not the final block: the stream goes on
  w.bits(1, 2);  // fixed Huffman
  for (uint32_t i = history_; i < n;) {
    uint32_t best_length = 0, best_distance = 0;
    if (i + 2 < n) {
      int32_t candidate = head_[hash(i)];
      uint32_t tries = max_chain;
      const uint32_t limit = n - i < 258 ? n - i : 258;
      // (positions go in in increasing order, so a chain only goes back: candidate < i)
      while (candidate >= 0 && tries-- > 0 && i - static_cast<uint32_t>(candidate) <= window_) {
        const uint32_t c = static_cast<uint32_t>(candidate);
        uint32_t length = 0;
        while (length < limit && all[c + length] == all[i + length]) ++length;
        if (length > best_length) {
          best_length = length;
          best_distance = i - c;
          if (length == limit) break;
        }
        candidate = chain_[c];
      }
    }
    if (best_length >= 3) {
      put_match(w, best_length, best_distance);
      for (uint32_t k = 0; k < best_length; ++k) insert(i + k);
      i += best_length;
    } else {
      put_literal(w, all[i]);
      insert(i);
      ++i;
    }
  }
  w.code(0, 7);  // end of block
  if (!w.ok) [[unlikely]] return false;
  if (out->size() > in.size() + 5) {
    // (a message that does not compress: a stored block is smaller)
    out->clear();
    w = BitWriter{out};
    w.bits(0, 1);
    w.bits(0, 2);
    w.flush();
    const uint32_t length = static_cast<uint32_t>(in.size());
    w.ok = w.ok && out->put16(length) && out->put16(~length & 0xFFFF) && out->append(in);
  }
  // The sync flush: an empty stored block (its header bits, padding to a byte, 00 00 FF FF).
  w.bits(0, 1);
  w.bits(0, 2);
  w.flush();
  w.ok = w.ok && out->put16(0) && out->put16(0xFFFF);
  if (!w.ok) [[unlikely]] return false;
  pending_ = static_cast<uint32_t>(in.size());
  return true;
}

void StreamDeflater::commit() {
  history_ += pending_;
  pending_ = 0;
  if (history_ <= window_) return;
  // Keep the last window_ bytes, moved to the front.
  ByteView all = data_.writable_view();
  const uint32_t drop = history_ - window_;
  for (uint32_t i = 0; i < window_; ++i) all[i] = all[drop + i];
  data_.truncate(window_);
  history_ = window_;
}

}  // namespace media
