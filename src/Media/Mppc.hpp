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

// MPPC, Microsoft Point-to-Point Compression (RFC 2118): LZ77 over an 8 KiB history that both ends keep in step, one packet at a time.
// The bit stream is most significant bit first:
//
//   literal  0xxxxxxx (below 0x80) or 10xxxxxxx (0x80 and above, the low 7 bits)
//   copy     an offset back into the history - 1111 + 6 bits (1 to 63), 1110 + 8 bits (64 to 319), 110 + 13 bits (320 to 8191) - then
//            a length: 0 (3), 10 + 2 bits (4 to 7), 110 + 3 bits (8 to 15), ... 111111111110 + 12 bits (4096 to 8191)
//
// and ends with zero bits to the byte. Each packet goes into the history after the last; one that does not fit starts again at the
// front (flag B). A flushed packet (flag A) starts from an empty history. A packet that would grow is sent as it is (flag C clear) and
// the history is flushed for the next one. The flags are those of the MPPC/MPPE header (RFC 2118 3, RFC 3078 3); the coherency count and
// the CCP Reset-Request that recovers from a lost packet belong to the PPP layer (Network/Vpn/Ppp).
//
// Neither direction allocates: the history and the match table live in the object (about 8 KiB for the decompressor, 24 KiB for the
// compressor).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace media::mppc {

constexpr uint32_t kHistoryBytes = 8192;
constexpr uint8_t kFlushed = 0x80;      // A: the history was emptied before this packet
constexpr uint8_t kAtFront = 0x40;      // B: this packet was put at the front of the history
constexpr uint8_t kCompressed = 0x20;   // C: the data is compressed
constexpr uint8_t kFlagMask = kFlushed | kAtFront | kCompressed;

class Compressor {
 public:
  Compressor() {
    for (uint32_t& t : table_) t = 0;
  }

  struct Packet {
    uint8_t flags = 0;     // kFlushed / kAtFront / kCompressed
    uint32_t length = 0;   // the bytes written to `out`
  };

  // Compresses `in` into `out`, which must hold in.size() bytes (a packet that does not get smaller is copied there as it is). `flush`
  // empties the history first (the packet is then flagged A); so does a reset() or an earlier packet that was sent uncompressed.
  // False only if `out` is too small.
  [[nodiscard]] bool compress(ConstByteView in, ByteView out, bool flush, Packet* packet);

  // The next packet starts from an empty history (after a CCP Reset-Request).
  void reset() { flush_next_ = true; }
  // Back to the start of a link (CCP up): an empty history, the next packet not flagged A.
  void restart() {
    empty_history();
    flush_next_ = false;
  }
  bool flush_pending() const { return flush_next_; }

 private:
  static constexpr uint32_t kHashBits = 12;
  void empty_history();

  uint8_t history_[kHistoryBytes];
  uint32_t table_[1u << kHashBits];   // per hash of 3 bytes: where they last started, as a stream position (base_ + index)
  uint32_t position_ = 0;             // where the next packet goes in history_
  uint32_t base_ = kHistoryBytes;     // the stream position of history_[0] (above the table's zeros)
  bool flush_next_ = false;           // (both ends start with an empty history)
};

class Decompressor {
 public:
  Decompressor() = default;

  // Decompresses one packet with header flags `flags` (the first header byte; other bits ignored) into `out`; `*length` bytes. False
  // for data that is corrupt, refers outside the history, does not fit `out`, or arrives while a flushed packet is awaited (after an
  // error or reset()): the history is then out of step, and only a packet flagged A brings it back (ask the sender with a CCP
  // Reset-Request).
  [[nodiscard]] bool decompress(uint8_t flags, ConstByteView in, ByteView out, uint32_t* length);

  void reset() { need_flush_ = true; }
  // Back to the start of a link (CCP up): an empty history, taken as in step.
  void restart() {
    position_ = 0;
    need_flush_ = false;
  }
  bool needs_flush() const { return need_flush_; }

 private:
  uint8_t history_[kHistoryBytes];
  uint32_t position_ = 0;
  bool need_flush_ = false;
};

}  // namespace media::mppc
