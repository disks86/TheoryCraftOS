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

#include "Media/Lzs.hpp"

namespace media {

namespace {

// Bits most significant first, appended to a ByteBuffer.
struct BitWriter {
  ByteBuffer* out;
  uint32_t buffer = 0;   // the pending bits, in the low `count` bits
  uint32_t count = 0;
  bool ok = true;
  void bits(uint32_t value, uint32_t n) {   // (n <= 16)
    buffer = (buffer << n) | (value & ((1u << n) - 1));
    count += n;
    while (count >= 8) {
      count -= 8;
      ok = ok && out->put8(static_cast<uint8_t>(buffer >> count));
    }
    buffer &= (1u << count) - 1;
  }
  void flush() {
    if (count) bits(0, 8 - count);
  }
};

struct BitReader {
  ConstByteView in;
  uint64_t at = 0;   // in bits
  bool ok = true;
  uint32_t bits(uint32_t n) {
    if (n > in.size() * 8 - at) [[unlikely]] {
      ok = false;
      return 0;
    }
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i, ++at) v = (v << 1) | ((in[at >> 3] >> (7 - (at & 7))) & 1);
    return v;
  }
};

void put_length(BitWriter& w, uint32_t length) {
  // 2..7 from a table of (code, bits); 8 and more as nibbles.
  static constexpr uint8_t kCode[6] = {0b00, 0b01, 0b10, 0b1100, 0b1101, 0b1110};
  static constexpr uint8_t kBits[6] = {2, 2, 2, 4, 4, 4};
  if (length < 8) {
    w.bits(kCode[length - 2], kBits[length - 2]);
    return;
  }
  w.bits(0b1111, 4);
  uint32_t rest = length - 8;
  for (; rest >= 15; rest -= 15) w.bits(0b1111, 4);
  w.bits(rest, 4);
}

}  // namespace

bool LzsCompressor::compress(ConstByteView in, ByteBuffer* out, uint32_t level) {
  out->clear();
  if (in.size() > kMaxInput) [[unlikely]] return false;
  for (uint16_t& h : head_) h = kNone;
  BitWriter w{out};
  const uint8_t* data = in.data();
  const uint32_t n = static_cast<uint32_t>(in.size());
  const uint32_t max_chain = level <= 1 ? 4 : level < 4 ? 16 : level < 7 ? 48 : level == 8 ? 128 : 256;
  // (matches are at least 2 bytes long, so the hash covers two)
  auto hash = [&](uint32_t pos) { return ((uint32_t{data[pos]} << 8) | data[pos + 1]) * 2654435761u >> (32 - kHashBits); };
  auto insert = [&](uint32_t pos) {
    if (pos + 1 < n) {
      const uint32_t h = hash(pos);
      chain_[pos] = head_[h];
      head_[h] = static_cast<uint16_t>(pos);
    }
  };
  for (uint32_t i = 0; i < n;) {
    uint32_t best_length = 0, best_offset = 0;
    if (i + 1 < n) {
      uint32_t candidate = head_[hash(i)];
      uint32_t tries = max_chain;
      const uint32_t limit = n - i;
      while (candidate != kNone && tries-- > 0 && i - candidate <= kWindow) {
        uint32_t length = 0;
        while (length < limit && data[candidate + length] == data[i + length]) ++length;
        // (of two equally long matches the nearer is cheaper when it fits the 7-bit offset: the chain gives nearer ones first)
        if (length > best_length) {
          best_length = length;
          best_offset = i - candidate;
          if (length == limit) break;
        }
        candidate = chain_[candidate];
      }
    }
    if (best_length >= 2) {
      w.bits(1, 1);
      if (best_offset < 128) w.bits(0x80 | best_offset, 8);
      else w.bits(best_offset, 12);   // (the leading 0 of the 11-bit form is the 12th bit)
      put_length(w, best_length);
      for (uint32_t k = 0; k < best_length; ++k) insert(i + k);
      i += best_length;
    } else {
      w.bits(data[i], 9);   // (0, then the byte)
      insert(i);
      ++i;
    }
  }
  w.bits(0b110000000, 9);   // end marker
  w.flush();
  return w.ok;
}

bool lzs_decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output) {
  const uint64_t start = out->size();
  BitReader r{in};
  for (;;) {
    const uint32_t flag = r.bits(1);
    if (!r.ok) [[unlikely]] break;
    if (flag == 0) {
      const uint32_t byte = r.bits(8);
      if (!r.ok || out->size() - start >= max_output || !out->put8(static_cast<uint8_t>(byte))) [[unlikely]] break;
      continue;
    }
    uint32_t offset = 0;
    if (r.bits(1)) {
      offset = r.bits(7);
      if (r.ok && offset == 0) return true;   // the end marker
    } else {
      offset = r.bits(11);
      if (offset == 0) [[unlikely]] break;
    }
    uint64_t length = 0;
    const uint32_t a = r.bits(2);
    if (a < 3) {
      length = 2 + a;
    } else {
      const uint32_t b = r.bits(2);
      if (b < 3) {
        length = 5 + b;
      } else {
        // 8, plus each nibble; a nibble of 15 means another follows
        length = 8;
        for (;;) {
          const uint32_t nibble = r.bits(4);
          if (!r.ok) [[unlikely]] break;
          length += nibble;
          if (nibble != 15) break;
          if (length > max_output) [[unlikely]] break;
        }
      }
    }
    if (!r.ok) [[unlikely]] break;
    const uint64_t produced = out->size() - start;
    if (offset > produced || length > max_output - produced) [[unlikely]] break;
    // (an overlapping match repeats what it copies: byte by byte)
    for (uint64_t k = 0; k < length; ++k) {
      const uint8_t byte = out->view()[out->size() - offset];
      if (!out->put8(byte)) [[unlikely]] {
        out->truncate(start);
        return false;
      }
    }
  }
  out->truncate(start);
  return false;
}

}  // namespace media
