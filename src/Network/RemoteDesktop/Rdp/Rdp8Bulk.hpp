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

// RDP 8.0 bulk compression, the decompressing side (MS-RDPEGFX 2.2.5 and 3.1.9.1; "ZGFX"). The graphics pipeline sends its PDUs as
// RDP_SEGMENTED_DATA (one segment, or several with the total size first), each segment an RDP8_BULK_ENCODED_DATA: a header byte (the
// compression type 4 and PACKET_COMPRESSED) and either the bytes as they are or a bit stream of literals, matches against a history of
// 2,500,000 bytes and runs of unencoded bytes, whose last byte says how many bits of the one before it are padding. Dynamic virtual channels
// of version 3 (MS-RDPEDYC 2.2.3.3) use the same coding with a history of 8,192 bytes ("RDP 8.0 Lite") on single bulk-encoded blocks.
//
// One decompressor keeps the history of one stream (the GFX channel; the DVC data of a connection): every block, compressed or not, goes into
// it in order. After a failure the history is no longer the sender's: the stream cannot go on (the session ends).
#pragma once
#include "Utility/ByteBuffer.hpp"

namespace network::remote::rdp {

enum class Rdp8Status : uint8_t {
  Ok,
  Invalid,       // not a valid block: an unknown header or descriptor, a code that is not in the table, a distance beyond the history, data cut short
  TooLarge,      // more output than a segment (65,535 bytes) or the caller allows
  OutOfMemory,
};

class Rdp8Decompressor {
 public:
  static constexpr uint32_t kHistorySize = 2500000;   // RDP 8.0 (MS-RDPEGFX 3.1.9.1.1)
  static constexpr uint32_t kLiteHistorySize = 8192;  // RDP 8.0 Lite (MS-RDPEDYC 3.1.5.1)
  static constexpr uint32_t kMaxSegmentOutput = 65535;
  // RDP8_BULK_ENCODED_DATA header: the compression type in the low nibble, the flags above.
  static constexpr uint8_t kTypeRdp8 = 0x04, kTypeRdp8Lite = 0x06, kPacketCompressed = 0x20;
  // RDP_SEGMENTED_DATA descriptors.
  static constexpr uint8_t kSegmentedSingle = 0xE0, kSegmentedMultipart = 0xE1;

  explicit Rdp8Decompressor(allocators::IAllocator& allocator, uint32_t history_size = kHistorySize) : history_(allocator), history_size_(history_size) {}
  Rdp8Decompressor(const Rdp8Decompressor&) = delete;
  Rdp8Decompressor& operator=(const Rdp8Decompressor&) = delete;

  // Allocates the history (zeroed). False if memory ran out.
  [[nodiscard]] bool initialize();
  // Forgets the history (a new stream).
  void reset();
  uint32_t history_size() const { return history_size_; }

  // An RDP_SEGMENTED_DATA (descriptor SEGMENTED_SINGLE or SEGMENTED_MULTIPART), appended to *out; at most `max_output` bytes in all (a
  // multipart's uncompressedSize must match what its segments give).
  [[nodiscard]] Rdp8Status decompress_segmented(ConstByteView data, ByteBuffer* out, uint64_t max_output);
  // One RDP8_BULK_ENCODED_DATA (the header byte and its data), appended to *out (at most kMaxSegmentOutput bytes). The compression type must
  // be RDP 8.0 (4) or RDP 8.0 Lite (6).
  [[nodiscard]] Rdp8Status decompress_bulk(ConstByteView data, ByteBuffer* out);

 private:
  void remember(uint8_t byte) {
    history_.writable_view()[position_] = byte;
    position_ = position_ + 1 == history_size_ ? 0 : position_ + 1;
  }

  ByteBuffer history_;
  uint32_t history_size_;
  uint32_t position_ = 0;   // where the next byte goes into the history
};

}  // namespace network::remote::rdp
