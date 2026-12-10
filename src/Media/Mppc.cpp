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

#include "Media/Mppc.hpp"

namespace media::mppc {

namespace {

constexpr uint32_t kMinMatch = 3, kMaxMatch = 8191, kMaxOffset = kHistoryBytes - 1;

// Most significant bit first, into a view; stops (and says so) once the output would reach `limit` bytes.
class BitWriter {
 public:
  BitWriter(ByteView out, uint32_t limit) : out_(out), limit_(limit) {}
  // Appends the low `n` bits of `value` (n <= 32).
  void put(uint32_t value, uint32_t n) {
    acc_ = (acc_ << n) | (value & ((uint64_t{1} << n) - 1));
    bits_ += n;
    while (bits_ >= 8) {
      bits_ -= 8;
      emit(static_cast<uint8_t>(acc_ >> bits_));
    }
  }
  // Pads the last byte with zero bits.
  void finish() {
    if (bits_) emit(static_cast<uint8_t>(acc_ << (8 - bits_)));
    bits_ = 0;
  }
  bool full() const { return full_; }
  uint32_t length() const { return length_; }

 private:
  void emit(uint8_t byte) {
    if (length_ >= limit_) [[unlikely]] {
      full_ = true;
      return;
    }
    out_[length_++] = byte;
  }
  ByteView out_;
  uint32_t limit_;
  uint64_t acc_ = 0;
  uint32_t bits_ = 0, length_ = 0;
  bool full_ = false;
};

// Most significant bit first, reading zero bits past the end; consumed() says how far it got, so the caller can tell.
class BitReader {
 public:
  explicit BitReader(ConstByteView in) : in_(in), total_(in.size() * 8) {}
  uint32_t peek(uint32_t n) {   // n <= 32
    while (have_ < n) {
      const uint8_t byte = next_ < in_.size() ? in_[next_] : 0;
      ++next_;
      acc_ = (acc_ << 8) | byte;
      have_ += 8;
    }
    return static_cast<uint32_t>((acc_ >> (have_ - n)) & ((uint64_t{1} << n) - 1));
  }
  void skip(uint32_t n) {
    have_ -= n;
    consumed_ += n;
  }
  uint32_t take(uint32_t n) {
    const uint32_t v = peek(n);
    skip(n);
    return v;
  }
  uint64_t consumed() const { return consumed_; }
  uint64_t total() const { return total_; }

 private:
  ConstByteView in_;
  uint64_t total_;
  uint64_t acc_ = 0;
  uint64_t next_ = 0, consumed_ = 0;
  uint32_t have_ = 0;
};

inline uint32_t hash3(const uint8_t* p) {
  const uint32_t v = (uint32_t{p[0]} << 16) | (uint32_t{p[1]} << 8) | p[2];
  return (v * 2654435761u) >> (32 - 12);
}

void put_literal(BitWriter& w, uint8_t byte) {
  // 0xxxxxxx, or 10 then the low 7 bits: one 9-bit form with the top bit set.
  if (byte < 0x80) w.put(byte, 8);
  else w.put(0x100u | (byte & 0x7F), 9);
}

void put_copy(BitWriter& w, uint32_t offset, uint32_t length) {
  if (offset < 64) w.put((0xFu << 6) | offset, 10);
  else if (offset < 320) w.put((0xEu << 8) | (offset - 64), 12);
  else w.put((0x6u << 13) | (offset - 320), 16);
  if (length == 3) {
    w.put(0, 1);
    return;
  }
  // n ones then a zero, then the length's low n+1 bits: the length lies in [2^(n+1), 2^(n+2)).
  const uint32_t top = 31 - static_cast<uint32_t>(__builtin_clz(length));   // 2 .. 12
  const uint32_t n = top - 1;
  w.put(((1u << n) - 1) << 1, n + 1);
  w.put(length, top);
}

}  // namespace

void Compressor::empty_history() {
  if (base_ > 0xF0000000u) [[unlikely]] {   // the stream positions would wrap: start them again
    for (uint32_t& t : table_) t = 0;
    base_ = kHistoryBytes;
  } else {
    base_ += position_ + 1;   // every position recorded so far is now below base_
  }
  position_ = 0;
}

bool Compressor::compress(ConstByteView in, ByteView out, bool flush, Packet* packet) {
  *packet = Packet{};
  const uint32_t n = static_cast<uint32_t>(in.size());
  if (out.size() < in.size()) [[unlikely]] return false;
  uint8_t flags = 0;
  if (flush || flush_next_) {
    empty_history();
    flags |= kFlushed;
    flush_next_ = false;
  }
  if (in.size() > kHistoryBytes) [[unlikely]] {   // cannot be compressed: sent as it is, and the history starts again after it
    out.first(in.size()).copy_from(in);
    packet->flags = flags;
    packet->length = n;
    flush_next_ = true;
    return true;
  }
  if (n > kHistoryBytes - position_) {   // no room after the last packet: to the front (B)
    empty_history();
    flags |= kAtFront;
  }
  const uint32_t start = position_;
  ByteView(history_).subview(start, n).copy_from(in);
  const uint32_t end = start + n;
  BitWriter w(out, n);   // anything not smaller than the input is sent as it is
  uint32_t i = start;
  while (i < end && !w.full()) {
    uint32_t best = 0, best_offset = 0;
    if (end - i >= kMinMatch) {
      const uint32_t h = hash3(history_ + i);
      const uint32_t candidate = table_[h];
      table_[h] = base_ + i;
      if (candidate >= base_ && candidate < base_ + i) {
        const uint32_t from = candidate - base_;
        const uint32_t limit = end - i < kMaxMatch ? end - i : kMaxMatch;
        uint32_t k = 0;
        while (k < limit && history_[from + k] == history_[i + k]) ++k;   // (may overlap the bytes being matched)
        if (k >= kMinMatch && i - from <= kMaxOffset) best = k, best_offset = i - from;
      }
    }
    if (best) {
      put_copy(w, best_offset, best);
      // Note the positions inside the match too, so later data can find them.
      const uint32_t stop = i + best;
      for (uint32_t j = i + 1; j + kMinMatch <= end && j < stop; ++j) table_[hash3(history_ + j)] = base_ + j;
      i = stop;
    } else {
      put_literal(w, history_[i]);
      ++i;
    }
  }
  w.finish();
  if (w.full() || w.length() >= n) {   // it did not get smaller (RFC 2118 3.1): as it is, and flushed after
    out.first(n).copy_from(in);
    packet->flags = flags;
    packet->length = n;
    position_ = end;
    flush_next_ = true;
    return true;
  }
  position_ = end;
  packet->flags = static_cast<uint8_t>(flags | kCompressed);
  packet->length = w.length();
  return true;
}

bool Decompressor::decompress(uint8_t flags, ConstByteView in, ByteView out, uint32_t* length) {
  *length = 0;
  if (flags & kFlushed) {
    position_ = 0;
    need_flush_ = false;
  }
  if (!(flags & kCompressed)) {
    // Sent as it is: needs no history, and the sender flushes its own before the next packet (RFC 2118 3.1), so it is not kept.
    if (in.size() > out.size()) [[unlikely]] return false;
    out.first(in.size()).copy_from(in);
    *length = static_cast<uint32_t>(in.size());
    return true;
  }
  if (need_flush_) return false;   // out of step until the sender flushes (not an error of this packet)
  if (flags & kAtFront) position_ = 0;
  const uint32_t start = position_;
  uint32_t at = start;
  BitReader r(in);
  bool ok = true;
  while (r.consumed() + 8 <= r.total()) {
    const uint32_t head = r.peek(4);
    if (!(head & 0x8)) {   // 0xxxxxxx
      const uint32_t byte = r.take(8);
      if (at >= kHistoryBytes) [[unlikely]] {
        ok = false;
        break;
      }
      history_[at++] = static_cast<uint8_t>(byte);
      continue;
    }
    if ((head & 0xC) == 0x8) {   // 10xxxxxxx
      const uint32_t byte = 0x80 | (r.take(9) & 0x7F);
      if (at >= kHistoryBytes) [[unlikely]] {
        ok = false;
        break;
      }
      history_[at++] = static_cast<uint8_t>(byte);
      continue;
    }
    uint32_t offset;
    if (head == 0xF) {
      r.skip(4);
      offset = r.take(6);
    } else if (head == 0xE) {
      r.skip(4);
      offset = r.take(8) + 64;
    } else {   // 110
      r.skip(3);
      offset = r.take(13) + 320;
    }
    // The length: up to 11 ones, a zero, then that many bits plus one.
    uint32_t ones = 0;
    while (ones < 12 && r.take(1)) ++ones;
    if (ones == 12) [[unlikely]] {
      ok = false;
      break;
    }
    const uint32_t match = ones == 0 ? 3 : (1u << (ones + 1)) | r.take(ones + 1);
    if (r.consumed() > r.total() || offset == 0 || offset > at || match > kHistoryBytes - at) [[unlikely]] {
      ok = false;   // past the data, before the history's start, or past its end
      break;
    }
    const uint32_t from = at - offset;
    for (uint32_t k = 0; k < match; ++k) history_[at + k] = history_[from + k];   // byte by byte: a copy may overlap itself
    at += match;
  }
  if (!ok || r.consumed() > r.total() || at - start > out.size()) [[unlikely]] {
    need_flush_ = true;
    return false;
  }
  out.first(at - start).copy_from(ConstByteView(history_).subview(start, at - start));
  position_ = at;
  *length = at - start;
  return true;
}

}  // namespace media::mppc
