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

// The parts of the VNC encodings that work on data already in memory (RFC 6143 7.7, the Tight encoding of TightVNC/TigerVNC): pixel formats,
// the zlib streams that last a whole connection, ZRLE's tiles and Tight's filters. VncSession reads the data from the server and hands it
// here; everything is checked against the sizes given, so damaged data fails instead of reading or writing out of bounds.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::remote::vnc {

// RFC 6143 7.4 PIXEL_FORMAT.
struct PixelFormat {
  uint8_t bits_per_pixel = 32, depth = 24;
  bool big_endian = false, true_colour = true;
  uint16_t red_max = 255, green_max = 255, blue_max = 255;
  uint8_t red_shift = 16, green_shift = 8, blue_shift = 0;

  uint32_t bytes() const { return bits_per_pixel / 8u; }
  // The format can be used (8, 16 or 32 bits, shifts and maxima that fit, true colour).
  bool valid() const;
  // 16 bytes as the protocol sends it.
  void write(uint8_t out[16]) const;
  static bool read(ConstByteView in, PixelFormat* out);   // false if `in` is shorter than 16 bytes
  // The pixel at `p` (bytes() bytes) as 0xFFRRGGBB.
  uint32_t to_argb(ConstByteView p) const { return value_to_argb(load(p)); }
  uint32_t load(ConstByteView p) const;
  uint32_t value_to_argb(uint32_t value) const;
  // ZRLE's CPIXEL: 3 bytes when the format is 32 bits of depth 24 or less with every channel in the low (or high) three bytes; else bytes().
  uint32_t cpixel_bytes() const;
  uint32_t cpixel_to_argb(ConstByteView p) const;
  // Tight's TPIXEL: 3 bytes, red, green, blue, for 32 bits of depth 24 with 8-bit channels; else bytes().
  bool tight_rgb() const;
  uint32_t tpixel_bytes() const { return tight_rgb() ? 3 : bytes(); }
  uint32_t tpixel_to_argb(ConstByteView p) const;

  static PixelFormat rgb888();   // 32 bits, 8 bits per channel, the value 0x00RRGGBB little-endian
  static PixelFormat rgb565();
  static PixelFormat bgr233();
};

// One zlib stream that goes on over many messages (the Zlib and ZRLE encodings' one, Tight's four): each piece of compressed data continues
// the stream, its matches reaching back into what came before (RFC 6143 7.7.5: the server ends each piece with a sync flush).
class ZlibStream {
 public:
  explicit ZlibStream(allocators::IAllocator& allocator) : buffer_(allocator) {}
  // Starts over (Tight's reset bits): the next piece begins with the zlib header again.
  void reset() {
    buffer_.clear();
    history_ = 0;
    started_ = false;
  }
  // Inflates the next piece; false if it is not valid or makes more than `max_output` bytes. output() then holds what it made.
  [[nodiscard]] bool inflate(ConstByteView piece, uint64_t max_output);
  ConstByteView output() const { return buffer_.view().subview(history_); }

 private:
  static constexpr uint64_t kWindow = 32768;
  ByteBuffer buffer_;      // the last kWindow bytes made before (the history), then the last piece's output
  uint64_t history_ = 0;
  bool started_ = false;
};

// One ZRLE tile area (RFC 6143 7.7.6): the decompressed data of a whole rectangle `width` x `height` into `out` (width * height pixels).
// `consumed` gets the bytes used. False if the data is not valid or too short.
[[nodiscard]] bool decode_zrle(ConstByteView data, uint32_t width, uint32_t height, const PixelFormat& format, ArrayView<uint32_t> out, uint64_t* consumed);

// The size of Tight's filtered data for a rectangle: the copy filter (`palette_size` 0), the palette filter, the gradient filter.
uint64_t tight_data_size(uint32_t width, uint32_t height, const PixelFormat& format, uint32_t filter, uint32_t palette_size);
constexpr uint32_t kTightCopy = 0, kTightPalette = 1, kTightGradient = 2;
// Undoes the filter: `data` (tight_data_size() bytes) into `out` (width * height pixels). `palette` holds palette_size colours (0xFFRRGGBB)
// for the palette filter; `scratch` gives the gradient filter its row of channel values. False if anything is out of range or memory ran out.
[[nodiscard]] bool tight_unfilter(ConstByteView data, uint32_t width, uint32_t height, const PixelFormat& format, uint32_t filter, ArrayView<const uint32_t> palette,
                                  ArrayView<uint32_t> out, allocators::IAllocator& scratch);

// Latin-1 to UTF-8 (cut text and older servers' names), and UTF-8 to Latin-1 for the server (other characters become '?'). False if memory
// ran out.
[[nodiscard]] bool latin1_to_utf8(ConstByteView text, ByteBuffer* out);
[[nodiscard]] bool utf8_to_latin1(ConstByteView text, ByteBuffer* out);
bool is_valid_utf8(ConstByteView text);

// The Extended Clipboard pseudo-encoding (rfbproto, 0xC0A1E5CE): ClientCutText and ServerCutText with a negative length carry a 32-bit flags word
// (formats in bits 0..15, actions in 24..28) and then, for each action, its data.
namespace clip {
constexpr uint32_t kText = 1u << 0, kRtf = 1u << 1, kHtml = 1u << 2, kDib = 1u << 3, kFiles = 1u << 4, kFormats = 0xFFFFu;
constexpr uint32_t kCaps = 1u << 24, kRequest = 1u << 25, kPeek = 1u << 26, kNotify = 1u << 27, kProvide = 1u << 28, kActions = 0x1Fu << 24;
}  // namespace clip

// What a Caps message says: the formats and actions the sender takes, and for each format the largest data it wants sent unasked.
struct ClipboardCaps {
  uint32_t flags = 0;
  uint32_t sizes[16] = {};   // by format bit
  uint32_t max_size(uint32_t format_bit) const { return sizes[format_bit & 15]; }
};
// A Caps message's data after its flags: one 32-bit size for each format bit set in `flags`, in bit order. False if it is shorter than that
// (more is allowed: later versions may add to it).
[[nodiscard]] bool parse_clipboard_caps(ConstByteView data, uint32_t flags, ClipboardCaps* out);

// A Provide message's data after its flags: one zlib stream holding, for each format bit set in `flags` in bit order, a 32-bit size and that
// many bytes. The text format's data is UTF-8 with CR LF line ends and a terminating NUL: `text` gets it as UTF-8 with LF line ends and no NUL
// (text that is not valid UTF-8 is taken as Latin-1), and `has_text` whether the text format was there. Formats other than text are skipped.
// False if the stream is damaged, a size runs past the data, or it inflates to more than `max_size` bytes.
[[nodiscard]] bool decode_clipboard_provide(ConstByteView data, uint32_t flags, uint64_t max_size, allocators::IAllocator& allocator, ByteBuffer* text, bool* has_text);
// A whole ClientCutText message of the extended form: `flags` (an action and the formats), then `payload` as it is (a Caps message's sizes).
[[nodiscard]] bool encode_clipboard_message(uint32_t flags, ConstByteView payload, ByteBuffer* out);
// A whole ClientCutText Provide message with `text` (UTF-8, LF line ends; empty with `has_text` false: a Provide with no format, the answer to a
// Request for formats this end does not have): the text as CR LF with a NUL, zlib-compressed. False if memory ran out or it is too long.
[[nodiscard]] bool encode_clipboard_provide(ConstByteView text, bool has_text, allocators::IAllocator& allocator, ByteBuffer* out);

}  // namespace network::remote::vnc
