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

#include "Knowledge/CompressedLength.hpp"
#include "Utility/ByteStream.hpp"

namespace knowledge {

namespace {

// Reads fields one after another at a moving position that never passes the limit.
class Walker {
 public:
  Walker(media::IByteSource& source, uint64_t start, uint64_t limit) : source_(source), start_(start), limit_(limit) {}

  uint64_t length() const { return at_; }
  // The next `count` (at most 32) bytes.
  [[nodiscard]] bool take(uint32_t count, ConstByteView* out) {
    if (count > sizeof(bytes_) || count > limit_ - at_ || start_ > UINT64_MAX - at_) [[unlikely]] return false;
    const ByteView room = ByteView(bytes_).first(count);
    if (!media::read_exact(source_, start_ + at_, room)) [[unlikely]] return false;
    at_ += count;
    *out = room;
    return true;
  }
  [[nodiscard]] bool skip(uint64_t count) {
    if (count > limit_ - at_) [[unlikely]] return false;
    at_ += count;
    return true;
  }

 private:
  media::IByteSource& source_;
  const uint64_t start_, limit_;
  uint64_t at_ = 0;
  uint8_t bytes_[32] = {};
};

// The variable-length integers of .xz (seven bits per byte, the lowest first, nine bytes at most).
[[nodiscard]] bool xz_number(Walker& in, uint64_t* out) {
  *out = 0;
  ConstByteView byte;
  for (uint32_t shift = 0; shift < 63; shift += 7) {
    if (!in.take(1, &byte)) [[unlikely]] return false;
    *out |= uint64_t{byte[0] & 0x7Fu} << shift;
    if (byte[0] < 0x80) return true;
  }
  return false;
}

// LZMA2 data: chunks that say how long they are, ended by a zero.
[[nodiscard]] bool skip_lzma2(Walker& in) {
  for (;;) {
    ConstByteView field;
    if (!in.take(1, &field)) [[unlikely]] return false;
    const uint8_t control = field[0];
    if (control == 0) return true;
    if (control >= 0x80) {      // compressed: the low half of the uncompressed size, the compressed size, perhaps new properties
      if (!in.skip(2) || !in.take(2, &field)) [[unlikely]] return false;
      if (!in.skip((uint64_t{field[0]} << 8 | field[1]) + 1 + (control >= 0xC0))) [[unlikely]] return false;
    } else {                    // stored
      if (control > 2 || !in.take(2, &field)) [[unlikely]] return false;
      if (!in.skip((uint64_t{field[0]} << 8 | field[1]) + 1)) [[unlikely]] return false;
    }
  }
}

}  // namespace

bool zstd_frame_length(media::IByteSource& source, uint64_t offset, uint64_t limit, uint64_t* length) {
  Walker in(source, offset, limit);
  ConstByteView field;
  if (!in.take(5, &field)) [[unlikely]] return false;
  if (ByteReader(field).le32() != 0xFD2FB528u) [[unlikely]] return false;
  const uint8_t descriptor = field[4];
  const bool single = (descriptor & 0x20) != 0, checksum = (descriptor & 4) != 0;
  static constexpr uint8_t kDictionary[] = {0, 1, 2, 4}, kContent[] = {0, 2, 4, 8};
  const uint32_t content = descriptor >> 6;
  if (!in.skip(uint64_t{!single} + kDictionary[descriptor & 3] + (content == 0 ? single : kContent[content]))) [[unlikely]] return false;
  for (bool last = false; !last;) {
    if (!in.take(3, &field)) [[unlikely]] return false;
    const uint32_t header = field[0] | uint32_t{field[1]} << 8 | uint32_t{field[2]} << 16, type = (header >> 1) & 3;
    last = (header & 1) != 0;
    if (type == 3 || !in.skip(type == 1 ? 1 : header >> 3)) [[unlikely]] return false;      // (1: one byte, repeated)
  }
  if (checksum && !in.skip(4)) [[unlikely]] return false;
  *length = in.length();
  return true;
}

bool xz_stream_length(media::IByteSource& source, uint64_t offset, uint64_t limit, uint64_t* length) {
  Walker in(source, offset, limit);
  ConstByteView field;
  if (!in.take(12, &field)) [[unlikely]] return false;
  static constexpr uint8_t kMagic[] = {0xFD, '7', 'z', 'X', 'Z', 0};
  if (!field.first(6).equals(ConstByteView(kMagic))) [[unlikely]] return false;
  static constexpr uint8_t kCheckSizes[16] = {0, 4, 4, 4, 8, 8, 8, 16, 16, 16, 32, 32, 32, 64, 64, 64};
  const uint32_t check = kCheckSizes[field[7] & 15];
  const auto align = [&in] { return in.skip((4 - in.length() % 4) % 4); };
  for (;;) {
    if (!in.take(1, &field)) [[unlikely]] return false;
    if (field[0] == 0) break;      // the index
    if (!in.skip((uint64_t{field[0]} + 1) * 4 - 1) || !skip_lzma2(in) || !align() || !in.skip(check)) [[unlikely]] return false;
  }
  uint64_t records = 0, size = 0;
  if (!xz_number(in, &records)) [[unlikely]] return false;
  for (uint64_t i = 0; i < records; ++i)
    if (!xz_number(in, &size) || !xz_number(in, &size)) [[unlikely]] return false;
  if (!align() || !in.skip(4 + 12)) [[unlikely]] return false;      // the index's CRC, the footer
  *length = in.length();
  return true;
}

}  // namespace knowledge
