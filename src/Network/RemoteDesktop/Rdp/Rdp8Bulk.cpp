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

#include "Network/RemoteDesktop/Rdp/Rdp8Bulk.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

// The prefix codes of MS-RDPEGFX 3.1.9.1.2, shortest first. A literal token is either "0" and the byte's 8 bits, or a code that stands for
// one byte (`base`); a match token's distance is `base` plus `value_bits` bits (distance 0: a run of unencoded bytes follows).
struct Token {
  uint8_t length;       // bits of the prefix
  uint16_t code;        // the prefix, most significant bit first
  uint8_t value_bits;   // bits read after the prefix
  bool match;
  uint32_t base;
};

constexpr Token kTokens[] = {
    {1, 0x000, 8, false, 0},          // 0
    {5, 0x011, 5, true, 0},           // 10001
    {5, 0x012, 7, true, 32},          // 10010
    {5, 0x013, 9, true, 160},         // 10011
    {5, 0x014, 10, true, 672},        // 10100
    {5, 0x015, 12, true, 1696},       // 10101
    {5, 0x018, 0, false, 0x00},       // 11000
    {5, 0x019, 0, false, 0x01},       // 11001
    {6, 0x02C, 14, true, 5792},       // 101100
    {6, 0x02D, 15, true, 22176},      // 101101
    {6, 0x034, 0, false, 0x02},       // 110100
    {6, 0x035, 0, false, 0x03},       // 110101
    {6, 0x036, 0, false, 0xFF},       // 110110
    {7, 0x05C, 18, true, 54944},      // 1011100
    {7, 0x05D, 20, true, 317088},     // 1011101
    {7, 0x06E, 0, false, 0x04},       // 1101110
    {7, 0x06F, 0, false, 0x05},       // 1101111
    {7, 0x070, 0, false, 0x06},       // 1110000
    {7, 0x071, 0, false, 0x07},       // 1110001
    {7, 0x072, 0, false, 0x08},       // 1110010
    {7, 0x073, 0, false, 0x09},       // 1110011
    {7, 0x074, 0, false, 0x0A},       // 1110100
    {7, 0x075, 0, false, 0x0B},       // 1110101
    {7, 0x076, 0, false, 0x3A},       // 1110110
    {7, 0x077, 0, false, 0x3B},       // 1110111
    {7, 0x078, 0, false, 0x3C},       // 1111000
    {7, 0x079, 0, false, 0x3D},       // 1111001
    {7, 0x07A, 0, false, 0x3E},       // 1111010
    {7, 0x07B, 0, false, 0x3F},       // 1111011
    {7, 0x07C, 0, false, 0x40},       // 1111100
    {7, 0x07D, 0, false, 0x80},       // 1111101
    {8, 0x0BC, 20, true, 1365664},    // 10111100
    {8, 0x0BD, 21, true, 2414240},    // 10111101
    {8, 0x0FC, 0, false, 0x0C},       // 11111100
    {8, 0x0FD, 0, false, 0x38},       // 11111101
    {8, 0x0FE, 0, false, 0x39},       // 11111110
    {8, 0x0FF, 0, false, 0x66},       // 11111111
    {9, 0x17C, 22, true, 4511392},    // 101111100
    {9, 0x17D, 23, true, 8705696},    // 101111101
    {9, 0x17E, 24, true, 17094304},   // 101111110
};
constexpr uint32_t kMaxPrefix = 9;

// The bits of a block, most significant first, `total` of them (the padding of the last data byte left out).
class BitReader {
 public:
  BitReader(ConstByteView bytes, uint64_t total) : bytes_(bytes), total_(total) {}
  uint64_t left() const { return total_ - at_; }
  // `count` (at most 32) bits; false if fewer are left.
  bool bits(uint32_t count, uint32_t* out) {
    if (count > left()) [[unlikely]] return false;
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i, ++at_) value = (value << 1) | ((bytes_[at_ >> 3] >> (7 - (at_ & 7))) & 1u);
    *out = value;
    return true;
  }
  // Skips to the next byte boundary and takes `count` whole bytes from there (an unencoded run).
  bool bytes(uint64_t count, ConstByteView* out) {
    const uint64_t aligned = (at_ + 7) & ~uint64_t{7};
    if (aligned > total_ || count > (total_ - aligned) / 8) [[unlikely]] return false;
    *out = bytes_.subview(aligned >> 3, count);
    at_ = aligned + count * 8;
    return true;
  }

 private:
  ConstByteView bytes_;
  uint64_t total_;
  uint64_t at_ = 0;
};

}  // namespace

bool Rdp8Decompressor::initialize() {
  history_.clear();
  position_ = 0;
  return history_.put_zeros(history_size_);
}

void Rdp8Decompressor::reset() {
  history_.writable_view().fill(0);
  position_ = 0;
}

Rdp8Status Rdp8Decompressor::decompress_bulk(ConstByteView data, ByteBuffer* out) {
  if (history_.size() != history_size_ || data.empty()) [[unlikely]] return Rdp8Status::Invalid;
  const uint8_t header = data[0];
  const uint8_t type = header & 0x0F;
  if (type != kTypeRdp8 && type != kTypeRdp8Lite) [[unlikely]] return Rdp8Status::Invalid;
  const ConstByteView body = data.subview(1);
  if (!(header & kPacketCompressed)) {   // the bytes as they are; they go into the history all the same
    if (body.size() > kMaxSegmentOutput) [[unlikely]] return Rdp8Status::TooLarge;
    if (!out->append(body)) [[unlikely]] return Rdp8Status::OutOfMemory;
    for (uint8_t b : body) remember(b);
    return Rdp8Status::Ok;
  }
  if (body.empty()) [[unlikely]] return Rdp8Status::Invalid;
  const uint8_t padding = body[body.size() - 1];
  if (padding > 7 || (body.size() == 1 && padding != 0)) [[unlikely]] return Rdp8Status::Invalid;
  BitReader bits(body.first(body.size() - 1), (body.size() - 1) * 8 - padding);
  const uint64_t start = out->size();
  ArrayView<uint8_t> history = history_.writable_view();
  while (bits.left() > 0) {
    // The token: one more bit of prefix at a time, against the codes of that length.
    uint32_t prefix = 0;
    const Token* token = nullptr;
    for (uint32_t length = 1; length <= kMaxPrefix && !token; ++length) {
      uint32_t bit = 0;
      if (!bits.bits(1, &bit)) [[unlikely]] return Rdp8Status::Invalid;
      prefix = (prefix << 1) | bit;
      for (const Token& t : kTokens)
        if (t.length == length && t.code == prefix) {
          token = &t;
          break;
        }
    }
    if (!token) [[unlikely]] return Rdp8Status::Invalid;
    uint32_t value = 0;
    if (!bits.bits(token->value_bits, &value)) [[unlikely]] return Rdp8Status::Invalid;
    if (!token->match) {
      if (out->size() - start >= kMaxSegmentOutput) [[unlikely]] return Rdp8Status::TooLarge;
      const uint8_t byte = static_cast<uint8_t>(token->base + value);
      if (!out->put8(byte)) [[unlikely]] return Rdp8Status::OutOfMemory;
      remember(byte);
      continue;
    }
    const uint32_t distance = token->base + value;
    if (distance == 0) {   // unencoded bytes: their count in 15 bits, then the bytes from the next byte boundary
      uint32_t count = 0;
      ConstByteView raw;
      if (!bits.bits(15, &count) || !bits.bytes(count, &raw)) [[unlikely]] return Rdp8Status::Invalid;
      if (count > kMaxSegmentOutput - (out->size() - start)) [[unlikely]] return Rdp8Status::TooLarge;
      if (!out->append(raw)) [[unlikely]] return Rdp8Status::OutOfMemory;
      for (uint8_t b : raw) remember(b);
      continue;
    }
    // A match: its length is 3, or 4 doubled for every further 1 bit, plus as many bits as the doublings and 2.
    uint32_t bit = 0, count = 3;
    if (!bits.bits(1, &bit)) [[unlikely]] return Rdp8Status::Invalid;
    if (bit) {
      count = 4;
      uint32_t extra = 2;
      for (;;) {
        if (!bits.bits(1, &bit)) [[unlikely]] return Rdp8Status::Invalid;
        if (!bit) break;
        if (extra >= 16) [[unlikely]] return Rdp8Status::Invalid;   // (longer than any segment)
        count <<= 1;
        ++extra;
      }
      uint32_t more = 0;
      if (!bits.bits(extra, &more)) [[unlikely]] return Rdp8Status::Invalid;
      count += more;
    }
    if (distance > history_size_) [[unlikely]] return Rdp8Status::Invalid;
    if (count > kMaxSegmentOutput - (out->size() - start)) [[unlikely]] return Rdp8Status::TooLarge;
    // Byte by byte: the match may overlap what it writes (a distance shorter than the length repeats it).
    uint32_t from = position_ >= distance ? position_ - distance : position_ + history_size_ - distance;
    const uint64_t at = out->size();
    if (!out->append_unwritten(count)) [[unlikely]] return Rdp8Status::OutOfMemory;
    ByteView dest = out->writable_view().subview(at, count);
    for (uint8_t& d : dest) {
      const uint8_t byte = history[from];
      from = from + 1 == history_size_ ? 0 : from + 1;
      d = byte;
      remember(byte);
    }
  }
  return Rdp8Status::Ok;
}

Rdp8Status Rdp8Decompressor::decompress_segmented(ConstByteView data, ByteBuffer* out, uint64_t max_output) {
  ByteReader r(data);
  const uint8_t descriptor = r.u8();
  if (!r.ok()) [[unlikely]] return Rdp8Status::Invalid;
  const uint64_t start = out->size();
  if (descriptor == kSegmentedSingle) {
    const Rdp8Status status = decompress_bulk(r.rest(), out);
    if (status != Rdp8Status::Ok) [[unlikely]] return status;
    if (out->size() - start > max_output) [[unlikely]] return Rdp8Status::TooLarge;
    return Rdp8Status::Ok;
  }
  if (descriptor != kSegmentedMultipart) [[unlikely]] return Rdp8Status::Invalid;
  const uint16_t segments = r.le16();
  const uint32_t total = r.le32();
  if (!r.ok() || segments == 0) [[unlikely]] return Rdp8Status::Invalid;
  if (total > max_output) [[unlikely]] return Rdp8Status::TooLarge;
  for (uint16_t i = 0; i < segments; ++i) {
    const uint32_t size = r.le32();
    const ConstByteView segment = r.take(size);
    if (!r.ok()) [[unlikely]] return Rdp8Status::Invalid;
    const Rdp8Status status = decompress_bulk(segment, out);
    if (status != Rdp8Status::Ok) [[unlikely]] return status;
    if (out->size() - start > total) [[unlikely]] return Rdp8Status::TooLarge;
  }
  if (!r.at_end() || out->size() - start != total) [[unlikely]] return Rdp8Status::Invalid;
  return Rdp8Status::Ok;
}

}  // namespace network::remote::rdp
