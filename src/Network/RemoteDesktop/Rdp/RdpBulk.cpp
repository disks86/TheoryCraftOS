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

#include "Network/RemoteDesktop/Rdp/RdpBulk.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {



namespace {

using Status = BulkDecompressor::Status;

// --- the RDP 6.0 Huffman decoding tables, made at compile time ---------------------------------------------------------------------------
// Codes are read least significant bit first, so the next `kMaxBits` bits of the stream (as a number, first bit lowest) index a table whose
// entry is the symbol and its code length. Every code fills the entries that agree with it in its low `length` bits. A zero entry is a bit
// pattern no code starts with.
template <uint32_t kBits, uint32_t kCount>
struct DecodeTable {
  uint16_t entries[1u << kBits] = {};   // symbol | length << 9
};

template <uint32_t kBits, uint32_t kCount>
constexpr DecodeTable<kBits, kCount> make_table(const uint8_t (&lengths)[kCount], const uint16_t (&codes)[kCount]) {
  DecodeTable<kBits, kCount> t;
  for (uint32_t symbol = 0; symbol < kCount; ++symbol) {
    const uint32_t length = lengths[symbol];
    for (uint32_t high = 0; high < (1u << (kBits - length)); ++high)
      t.entries[codes[symbol] | (high << length)] = static_cast<uint16_t>(symbol | (length << 9));
  }
  return t;
}

constexpr uint32_t kLecBits = 13, kLomBitsMax = 9;
constexpr DecodeTable<kLecBits, 294> kLecTable = make_table<kLecBits, 294>(bulk::kLecLengths, bulk::kLecCodes);
constexpr DecodeTable<kLomBitsMax, 32> kLomTable = make_table<kLomBitsMax, 32>(bulk::kLomLengths, bulk::kLomCodes);

// --- bit readers -------------------------------------------------------------------------------------------------------------------------

// MPPC: most significant bit first. peek() gives the next 32 bits (zeros past the end; left() says how many are real).
class MsbBits {
 public:
  explicit MsbBits(ConstByteView in) : in_(in) {}
  uint64_t left() const { return in_.size() * 8 - position_; }
  uint32_t peek() const {
    const uint64_t at = position_ >> 3;
    uint64_t window = 0;
    for (uint64_t i = 0; i < 5; ++i) {
      uint8_t b = 0;
      (void)in_.try_get(at + i, &b);
      window = (window << 8) | b;
    }
    return static_cast<uint32_t>(window >> (8 - (position_ & 7)));
  }
  void skip(uint32_t bits) { position_ += bits; }

 private:
  ConstByteView in_;
  uint64_t position_ = 0;
};

// RDP 6.0: least significant bit first.
class LsbBits {
 public:
  explicit LsbBits(ConstByteView in) : in_(in) {}
  uint64_t left() const { return in_.size() * 8 - position_; }
  uint32_t peek() const {
    const uint64_t at = position_ >> 3;
    uint64_t window = 0;
    for (uint64_t i = 0; i < 5; ++i) {
      uint8_t b = 0;
      (void)in_.try_get(at + i, &b);
      window |= uint64_t{b} << (8 * i);
    }
    return static_cast<uint32_t>(window >> (position_ & 7));
  }
  // Takes `bits` (at most 24) bits; false if fewer are left.
  [[nodiscard]] bool take(uint32_t bits, uint32_t* value) {
    if (bits > left()) [[unlikely]] return false;
    *value = bits ? peek() & ((1u << bits) - 1) : 0;
    position_ += bits;
    return true;
  }
  void skip(uint32_t bits) { position_ += bits; }

 private:
  ConstByteView in_;
  uint64_t position_ = 0;
};

[[nodiscard]] bool ensure_history(List<uint8_t>& history, uint32_t size) {
  if (history.count() == size) return true;
  history.clear();
  return history.resize(size);   // (zeros: a new history is all zeros)
}

}  // namespace

BulkDecompressor::BulkDecompressor(allocators::IAllocator& allocator)
    : mppc_(allocator), inner_(allocator), ncrush_history_(allocator), xcrush_history_(allocator) {}

void BulkDecompressor::reset() {
  Mppc* const states[] = {&mppc_, &inner_};
  for (Mppc* state : states) {
    state->history.clear();
    state->offset = 0;
    state->type = 0xFF;
  }
  ncrush_history_.clear();
  ncrush_offset_ = 0;
  for (uint32_t& entry : offset_cache_) entry = 0;
  xcrush_history_.clear();
  xcrush_offset_ = 0;
}

BulkDecompressor::Status BulkDecompressor::decompress(uint8_t flags, ConstByteView in, ConstByteView* out) {
  *out = ConstByteView();
  switch (flags & bulk::kTypeMask) {
    case bulk::kType8K:
    case bulk::kType64K: return mppc(mppc_, flags, in, out);
    case bulk::kTypeRdp6: return ncrush(flags, in, out);
    case bulk::kTypeRdp61: return xcrush(flags, in, out);
    default: return Status::Corrupt;
  }
}

// --- RDP 4.0 and 5.0 (MS-RDPBCGR 3.1.8.4) -------------------------------------------------------------------------------------------------

BulkDecompressor::Status BulkDecompressor::mppc(Mppc& state, uint8_t flags, ConstByteView in, ConstByteView* out) {
  const uint8_t type = flags & bulk::kTypeMask;
  const bool big = type == bulk::kType64K;
  const uint32_t size = big ? bulk::kHistory64K : bulk::kHistory8K;
  if (state.type != type) {   // (a new context, or the server changed the type: start from an empty history)
    if (!ensure_history(state.history, size)) [[unlikely]] return Status::OutOfMemory;
    state.history.view().fill(0);
    state.offset = 0;
    state.type = type;
  }
  ArrayView<uint8_t> history = state.history.view();
  if (flags & bulk::kFlushed) {
    history.fill(0);
    state.offset = 0;
  }
  if (flags & bulk::kAtFront) state.offset = 0;
  if (!(flags & bulk::kCompressed)) {
    *out = in;
    return Status::Ok;
  }
  const uint32_t mask = size - 1, max_ones = big ? 14 : 11;
  uint32_t at = state.offset;
  const uint32_t start = at;
  MsbBits bits(in);
  while (bits.left() >= 8) {
    uint32_t a = bits.peek();
    if (!(a & 0x80000000u)) {   // 0xxxxxxx: a literal below 0x80
      if (at >= size) [[unlikely]] return Status::Corrupt;
      history[at++] = static_cast<uint8_t>(a >> 24);
      bits.skip(8);
      continue;
    }
    if ((a & 0xC0000000u) == 0x80000000u) {   // 10xxxxxxx: a literal of 0x80 and above
      if (bits.left() < 9 || at >= size) [[unlikely]] return Status::Corrupt;
      history[at++] = static_cast<uint8_t>(0x80 | ((a >> 23) & 0x7F));
      bits.skip(9);
      continue;
    }
    // A copy: the offset back into the history, then the length.
    uint32_t offset, used;
    if (big) {
      if ((a & 0xF8000000u) == 0xF8000000u) offset = (a >> 21) & 0x3F, used = 11;                 // 11111 + 6 bits
      else if ((a & 0xF8000000u) == 0xF0000000u) offset = ((a >> 19) & 0xFF) + 64, used = 13;      // 11110 + 8 bits
      else if ((a & 0xF0000000u) == 0xE0000000u) offset = ((a >> 17) & 0x7FF) + 320, used = 15;    // 1110 + 11 bits
      else offset = ((a >> 13) & 0xFFFF) + 2368, used = 19;                                         // 110 + 16 bits
    } else {
      if ((a & 0xF0000000u) == 0xF0000000u) offset = (a >> 22) & 0x3F, used = 10;                  // 1111 + 6 bits
      else if ((a & 0xF0000000u) == 0xE0000000u) offset = ((a >> 20) & 0xFF) + 64, used = 12;      // 1110 + 8 bits
      else offset = ((a >> 16) & 0x1FFF) + 320, used = 16;                                          // 110 + 13 bits
    }
    if (bits.left() < used || offset == 0 || offset >= size) [[unlikely]] return Status::Corrupt;
    bits.skip(used);
    a = bits.peek();
    const uint32_t ones = static_cast<uint32_t>(__builtin_clz(~a | 1u));   // (~a | 1: never zero, at most 31 ones counted)
    if (ones > max_ones) [[unlikely]] return Status::Corrupt;
    uint32_t length;
    if (ones == 0) {
      length = 3;
      used = 1;
    } else {
      // n ones and a zero, then n + 1 bits: (1 << (n + 1)) + those bits.
      const uint32_t extra = ones + 1;
      length = (1u << extra) | ((a << extra) >> (32 - extra));
      used = 2 * extra;
    }
    if (bits.left() < used || length > size - at) [[unlikely]] return Status::Corrupt;
    bits.skip(used);
    uint32_t from = (at - offset) & mask;   // (the history wraps: after PACKET_AT_FRONT the older bytes are at its end)
    for (uint32_t i = 0; i < length; ++i) {
      history[at++] = history[from];
      from = (from + 1) & mask;
    }
  }
  state.offset = at;
  *out = ConstByteView(history.data() + start, at - start);
  return Status::Ok;
}

// --- RDP 6.0 (MS-RDPEGDI 3.1.8.1) ---------------------------------------------------------------------------------------------------------

BulkDecompressor::Status BulkDecompressor::ncrush(uint8_t flags, ConstByteView in, ConstByteView* out) {
  constexpr uint32_t kSize = bulk::kHistory64K, kHalf = kSize / 2;
  if (ncrush_history_.count() != kSize) {
    if (!ensure_history(ncrush_history_, kSize)) [[unlikely]] return Status::OutOfMemory;
    ncrush_offset_ = 0;
  }
  ArrayView<uint8_t> history = ncrush_history_.view();
  if (flags & bulk::kFlushed) {
    history.fill(0);
    ncrush_offset_ = 0;
    for (uint32_t& o : offset_cache_) o = 0;
  }
  if (flags & bulk::kAtFront) {
    // The last 32 KB of the history move to its front (they stay reachable by offset); the rest is emptied and the data goes after them.
    const uint32_t keep = ncrush_offset_ < kHalf ? ncrush_offset_ : kHalf;
    for (uint32_t i = 0; i < keep; ++i) history[kHalf - keep + i] = history[ncrush_offset_ - keep + i];
    history.first(kHalf - keep).fill(0);
    history.subview(kHalf).fill(0);
    ncrush_offset_ = kHalf;
  }
  if (!(flags & bulk::kCompressed)) {
    *out = in;
    return Status::Ok;
  }
  uint32_t at = ncrush_offset_;
  const uint32_t start = at;
  LsbBits bits(in);
  for (;;) {
    const uint16_t entry = kLecTable.entries[bits.peek() & ((1u << kLecBits) - 1)];
    const uint32_t length = entry >> 9, symbol = entry & 0x1FF;
    if (length == 0 || length > bits.left()) [[unlikely]] return Status::Corrupt;   // (no such code, or the stream ended without its EOS)
    bits.skip(length);
    if (symbol < 256) {
      if (at >= kSize) [[unlikely]] return Status::Corrupt;
      history[at++] = static_cast<uint8_t>(symbol);
      continue;
    }
    if (symbol == 256) break;   // EOS
    uint32_t offset;
    if (symbol < 289) {
      const uint32_t index = symbol - 257;
      uint32_t extra = 0;
      if (!bits.take(bulk::kCopyOffsetBits[index], &extra)) [[unlikely]] return Status::Corrupt;
      offset = bulk::kCopyOffsetBase[index] - 1 + extra;
      offset_cache_[3] = offset_cache_[2];
      offset_cache_[2] = offset_cache_[1];
      offset_cache_[1] = offset_cache_[0];
      offset_cache_[0] = offset;
    } else {
      const uint32_t index = symbol - 289;
      if (index >= 4) [[unlikely]] return Status::Corrupt;   // (symbol 293: a code no encoder sends)
      offset = offset_cache_[index];
      offset_cache_[index] = offset_cache_[0];
      offset_cache_[0] = offset;
    }
    const uint16_t lom_entry = kLomTable.entries[bits.peek() & ((1u << kLomBitsMax) - 1)];
    const uint32_t lom_length = lom_entry >> 9, lom_index = lom_entry & 0x1FF;
    if (lom_length == 0 || lom_length > bits.left() || lom_index >= 30) [[unlikely]] return Status::Corrupt;
    bits.skip(lom_length);
    uint32_t extra = 0;
    if (!bits.take(bulk::kLomBits[lom_index], &extra)) [[unlikely]] return Status::Corrupt;
    const uint32_t match = bulk::kLomBase[lom_index] + extra;
    if (offset == 0 || offset > at || match > kSize - at) [[unlikely]] return Status::Corrupt;
    for (uint32_t from = at - offset, end = at + match; at < end;) history[at++] = history[from++];
  }
  ncrush_offset_ = at;
  *out = ConstByteView(history.data() + start, at - start);
  return Status::Ok;
}

// --- RDP 6.1 (MS-RDPEGDI 3.1.8.2) ---------------------------------------------------------------------------------------------------------

BulkDecompressor::Status BulkDecompressor::xcrush(uint8_t flags, ConstByteView in, ConstByteView* out) {
  if (xcrush_history_.count() != bulk::kHistoryRdp61) {
    if (!ensure_history(xcrush_history_, bulk::kHistoryRdp61)) [[unlikely]] return Status::OutOfMemory;
    xcrush_offset_ = 0;
  }
  if (flags & bulk::kFlushed) {
    xcrush_history_.view().fill(0);
    xcrush_offset_ = 0;
  }
  if (!(flags & bulk::kCompressed)) {
    *out = in;
    return Status::Ok;
  }
  ByteReader r(in);
  const uint8_t level1 = r.u8(), level2 = r.u8();
  if (!r.ok()) [[unlikely]] return Status::Corrupt;
  ConstByteView data = r.rest();
  if (level1 & bulk::kL1InnerCompression) {
    // The level-2 data is RDP 5.0 with its own history; its flags are those of an RDP 5.0 packet.
    const Status s = mppc(inner_, static_cast<uint8_t>((level2 & 0xF0) | bulk::kType64K), data, &data);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return xcrush_level1(level1, data, out);
}

BulkDecompressor::Status BulkDecompressor::xcrush_level1(uint8_t flags, ConstByteView in, ConstByteView* out) {
  constexpr uint32_t kSize = bulk::kHistoryRdp61;
  ArrayView<uint8_t> history = xcrush_history_.view();
  if (flags & bulk::kL1AtFront) {
    history.fill(0);
    xcrush_offset_ = 0;
  }
  uint32_t at = xcrush_offset_;
  const uint32_t start = at;
  ConstByteView literals = in;
  if (!(flags & bulk::kL1NoCompression)) {
    if (!(flags & bulk::kL1Compressed)) [[unlikely]] return Status::Corrupt;
    ByteReader r(in);
    const uint16_t count = r.le16();
    const ConstByteView details = r.take(uint64_t{count} * 8);
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    ByteReader lit(r.rest());
    ByteReader d(details);
    uint32_t output = 0;   // (bytes of this packet's output so far)
    for (uint16_t i = 0; i < count; ++i) {
      const uint32_t length = d.le16(), output_offset = d.le16(), history_offset = d.le32();
      // The literals up to the match, then the match itself (byte by byte: it may overlap what it writes).
      if (output_offset < output) [[unlikely]] return Status::Corrupt;
      const uint32_t gap = output_offset - output;
      const ConstByteView bytes = lit.take(gap);
      if (!lit.ok() || gap > kSize - at) [[unlikely]] return Status::Corrupt;
      for (uint8_t b : bytes) history[at++] = b;
      if (length > kSize - at || history_offset > kSize || length > kSize - history_offset) [[unlikely]] return Status::Corrupt;
      for (uint32_t from = history_offset, end = at + length; at < end;) history[at++] = history[from++];
      output = output_offset + length;
    }
    literals = lit.rest();
  }
  if (literals.size() > kSize - at) [[unlikely]] return Status::Corrupt;
  for (uint8_t b : literals) history[at++] = b;
  xcrush_offset_ = at;
  *out = ConstByteView(history.data() + start, at - start);
  return Status::Ok;
}

}  // namespace network::remote::rdp
