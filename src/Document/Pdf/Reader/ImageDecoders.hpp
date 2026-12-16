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

// The compressions of pictures that PDF takes from elsewhere: fax (ITU-T T.4 and T.6), JBIG2 (ITU-T T.88) and JPEG 2000 (ITU-T T.800). (JPEG is
// hardware::JpegDecoder.)
//
// Data is untrusted. Each decoder gives what it could make of a file that is cut short or damaged, with the rest left white (or grey), and false only where
// there is nothing to show or memory ran out.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace document::pdf {

constexpr uint64_t kMaxImagePixels = uint64_t{1} << 29;

struct FaxParameters {
  int32_t k = 0;              // < 0: two-dimensional (T.6); 0: one-dimensional; > 0: both, as a bit before each row says (T.4)
  bool byte_align = false;    // every row begins at a byte
  bool end_of_block = true;   // the data says where it ends
  bool black_is_one = false;
  uint32_t columns = 1728;
  uint32_t rows = 0;          // 0: as many as there are
};
// Rows of one bit per pixel, each a whole number of bytes. `consumed` (may be null): how many bytes of `data` were read.
[[nodiscard]] bool decode_fax(ConstByteView data, const FaxParameters& parameters, ByteBuffer* out, uint64_t* consumed = nullptr);

// One bit per pixel in rows of whole bytes, 1 for black. `globals` comes before `data` (the segments several pictures share).
[[nodiscard]] bool decode_jbig2(allocators::IAllocator& allocator, ConstByteView globals, ConstByteView data, uint32_t width, uint32_t height, ByteBuffer* out);

// A picture out of a .jp2 file or a bare codestream.
struct Jpeg2000Image {
  explicit Jpeg2000Image(allocators::IAllocator& allocator) : samples(allocator) {}
  enum class Colors : uint8_t { Unknown, Gray, Rgb, Ycc, Cmyk };
  uint32_t width = 0, height = 0;
  uint32_t components = 0;        // those of colour come first
  int32_t alpha = -1;             // which component is opacity; -1: none
  bool alpha_multiplied = false;
  Colors colors = Colors::Unknown;   // what the file says about its colour space
  uint32_t bits = 8;              // of the first component in the file; the samples are scaled to 8
  List<uint8_t> samples;          // 8 bits each, the components of a pixel next to each other
};
// `reduce`: leaves out that many of the finest resolutions where there are enough (each halves the size), for a picture that is shown small.
[[nodiscard]] bool decode_jpeg2000(allocators::IAllocator& allocator, ConstByteView data, uint32_t reduce, Jpeg2000Image* out);

}  // namespace document::pdf
