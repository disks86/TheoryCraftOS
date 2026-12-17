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

#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// Adler-32 (RFC 1950), continuing from `adler` (1 to start).
uint32_t adler32(ConstByteView data, uint32_t adler = 1);

// Inflates a zlib stream (RFC 1950: a two byte header, deflate data, an Adler-32 check) - or, with `raw`, bare
// deflate data (RFC 1951) - appending to `out`. Stored, fixed-Huffman and dynamic-Huffman blocks are handled. False
// if the data is corrupt, ends early, fails its checksum, or would grow past `max_output` bytes (a guard against
// decompression bombs). `consumed` (optional) gets the input bytes used.
bool inflate(ConstByteView in, ByteBuffer* out, uint64_t max_output, bool raw = false, uint64_t* consumed = nullptr);

// Where inflate_stream() takes its input from and puts what comes out, a piece at a time.
class InflateStream {
 public:
  // The next bytes, up to out.size(); how many. 0: there are no more.
  virtual uint64_t read(ByteView out) = 0;
  // False ends it.
  [[nodiscard]] virtual bool write(ConstByteView bytes) = 0;

 protected:
  ~InflateStream() = default;
};
// Inflates bare deflate data (RFC 1951) of any length without having all of it in memory (about 1.5 MiB of working memory). False if the data is corrupt or ends
// early, write() returned false, or memory ran out; what came out until then was written.
[[nodiscard]] bool inflate_stream(InflateStream& stream, allocators::IAllocator& allocator);

// Inflates bare deflate data (RFC 1951) appending to `out`, where matches may reach back into the last `history` bytes that `out` already holds - the
// blocks before this one of an MSZIP stream, each of which is deflate data with the ones before it as its dictionary. False as for inflate().
bool inflate_with_history(ConstByteView in, ByteBuffer* out, uint64_t max_output, uint64_t history);

// Deflates `in` into a zlib stream appended to `out`: LZ77 matching over a 32 KiB window (hash chains) coded with the
// fixed Huffman codes of the standard - always valid, compresses repetition well but not as tightly as a dynamic
// code. `level` 0 stores, 1 to 9 search harder. False if memory ran out.
bool deflate(ConstByteView in, ByteBuffer* out, uint32_t level, allocators::IAllocator& allocator, bool raw = false);

// Inflates what deflate_message() makes - or the data of a permessage-deflate message from anyone else, with the 00 00 FF FF of its sync flush put back:
// raw deflate blocks that need not include a final one, ending where the input ends. Appends to `out`; false if the data is corrupt or would grow past
// `max_output` bytes. Matches may reach back into the last `history` bytes `out` already holds: a stream whose messages share one
// compression context (the earlier messages' output kept in `out` as the dictionary, as AnyConnect's CSTP deflate does).
bool inflate_message(ConstByteView in, ByteBuffer* out, uint64_t max_output, uint64_t history = 0);

// A message for permessage-deflate (RFC 7692): raw deflate data in non-final blocks, ended by the empty stored block of a sync flush, with that block's
// last four bytes (00 00 FF FF) left off. The receiver puts them back and inflates. `level` as for deflate(); matches reach back at most 2^window_bits bytes.
bool deflate_message(ConstByteView in, ByteBuffer* out, uint32_t level, allocators::IAllocator& allocator, uint32_t window_bits = 15);

// Raw deflate (RFC 1951) of small, independent messages such as network packets (IPComp, RFC 2394), with no allocation per call: the hash
// chains are this object's own and are reset each time, so one object serves any number of messages, one at a time. Each message becomes
// one final fixed-Huffman block (or a stored block, when that is smaller), with matches at most `window` bytes back (2048 for IPComp: what
// Linux and the RFC 2394 receivers decode with).
class PacketDeflater {
 public:
  static constexpr uint32_t kMaxInput = 16384;
  // Deflates `in` (at most kMaxInput bytes) into `out` (cleared first). `level` 1 to 9 searches harder. False if `in` is too large or memory
  // ran out.
  [[nodiscard]] bool compress(ConstByteView in, ByteBuffer* out, uint32_t level = 6, uint32_t window = 2048);

 private:
  static constexpr uint32_t kHashBits = 12, kNone = 0xFFFF;
  uint16_t head_[1u << kHashBits];
  uint16_t chain_[kMaxInput];
};

// Raw deflate (RFC 1951) of a stream of messages that share one compression context, each ended by a sync flush (what zlib's deflate() with
// Z_SYNC_FLUSH gives, the way AnyConnect's CSTP deflate sends every packet): a non-final fixed-Huffman block (or a stored block, when that is
// smaller) whose matches may reach back into the messages before, at most 2^window_bits bytes, then the empty stored block of the flush. The
// receiver inflates each with inflate_message(), the earlier messages' output as its history. No allocation per message after the first.
class StreamDeflater {
 public:
  static constexpr uint32_t kMaxInput = 65535;
  explicit StreamDeflater(allocators::IAllocator& allocator, uint32_t window_bits = 15);
  ~StreamDeflater();
  StreamDeflater(const StreamDeflater&) = delete;
  StreamDeflater& operator=(const StreamDeflater&) = delete;
  // Forgets the context (a new stream).
  void reset();
  // `in` into `out` (cleared first), the flush's 00 00 FF FF included. The message joins the context only with commit(): a message that is
  // not sent compressed after all must not be committed, as the receiver never saw it. False if `in` is larger than kMaxInput or memory ran out.
  [[nodiscard]] bool compress(ConstByteView in, ByteBuffer* out, uint32_t level = 6);
  // The message of the last compress() went out: later messages may refer to it.
  void commit();
  uint32_t window() const { return window_; }

 private:
  static constexpr uint32_t kHashBits = 12;
  allocators::IAllocator& allocator_;
  uint32_t window_ = 0;
  ByteBuffer data_;              // the context (the last window_ bytes committed), then the message being compressed
  uint32_t history_ = 0;         // bytes of context at the front of data_
  uint32_t pending_ = 0;         // bytes of the last compress()'s message after them (0: nothing to commit)
  int32_t head_[1u << kHashBits];
  ArrayView<int32_t> chain_;     // window_ + kMaxInput entries, made by the first compress()
};

}  // namespace media
