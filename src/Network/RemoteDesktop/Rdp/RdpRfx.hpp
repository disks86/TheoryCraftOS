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

// The RemoteFX codec, decoder side (MS-RDPRFX).
//
// A tile is 64 x 64 pixels in three components (Y, Cb, Cr). Each component's 4096 coefficients are entropy coded with RLGR1 or RLGR3
// (3.1.8.1.7), the LL3 band differentially (3.1.8.1.6), each band quantized (3.1.8.1.5: a shift by its quantization value - 1), and the
// whole a three-level discrete wavelet transform (3.1.8.1.4, the 5/3 lifting of the specification); the colour conversion (3.1.8.1.3)
// takes the 11.5 fixed point Y, Cb, Cr to 8-bit RGB. The coefficients of a component lie band after band: HL1 at 0, LH1 1024, HH1 2048,
// HL2 3072, LH2 3328, HH2 3584, HL3 3840, LH3 3904, HH3 3968, LL3 4032.
//
// The pieces are free functions (namespace rfx) so that the RemoteFX Progressive codec of the graphics pipeline can use them; RfxDecoder takes
// the message stream a Set Surface Bits or Stream Surface Bits command carries (2.2.2: the header messages Sync, Context, Codec Versions and
// Channels, then frames of Frame Begin, Region, Tileset and Frame End), in image mode (all of them in every command) or video mode (the
// header messages once, then frames), and draws the tiles into a picture clipped to the region's rectangles.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

namespace rfx {

constexpr uint32_t kTileSide = 64, kTileCoefficients = kTileSide * kTileSide;
// Where the bands of a component start.
constexpr uint32_t kHl1 = 0, kLh1 = 1024, kHh1 = 2048, kHl2 = 3072, kLh2 = 3328, kHh2 = 3584, kHl3 = 3840, kLh3 = 3904, kHh3 = 3968, kLl3 = 4032;

enum class Entropy : uint8_t { Rlgr1 = 0x01, Rlgr3 = 0x04 };   // CLW_ENTROPY_RLGR1, CLW_ENTROPY_RLGR3

// TS_RFX_CODEC_QUANT: the quantization value (6 to 15, and the decoder takes 1 to 15) of each band.
struct Quant {
  uint8_t ll3 = 6, lh3 = 6, hl3 = 6, hh3 = 6, lh2 = 6, hl2 = 6, hh2 = 6, lh1 = 6, hl1 = 6, hh1 = 6;
};
// The five bytes of a TS_RFX_CODEC_QUANT (low nibble first: LL3, LH3, HL3, HH3, LH2, HL2, HH2, LH1, HL1, HH1). False if one is 0.
[[nodiscard]] bool parse_quant(ConstByteView five, Quant* out);

// RLGR1 or RLGR3 into `out` (filled whole: what the data does not reach is zero). False if the data is not valid RLGR (a code longer than
// any value, a value that does not fit 16 bits) or it holds more values than `out` (more than a few bits of padding after the last).
[[nodiscard]] bool rlgr_decode(Entropy mode, ConstByteView in, ArrayView<int16_t> out);
// The LL3 band's differential coding: each value is the sum of those up to it.
void differential_decode(ArrayView<int16_t> band);
// Multiplies each band of the 4096 coefficients by 2^(quantization value - 1).
void dequantize(ArrayView<int16_t> coefficients, const Quant& quant);
// The inverse transform of the 4096 coefficients, in place; `temp` holds 4096 too.
void idwt_2d(ArrayView<int16_t> coefficients, ArrayView<int16_t> temp);
// 4096 Y, Cb, Cr values (11.5 fixed point, Y less 4096) to 0xFFRRGGBB pixels, row after row.
void ycbcr_to_rgb(ArrayView<const int16_t> y, ArrayView<const int16_t> cb, ArrayView<const int16_t> cr, ArrayView<uint32_t> out);

// A component's whole decode: RLGR, LL3's differential, dequantization and the inverse transform; `out` and `temp` hold 4096 each.
[[nodiscard]] bool decode_component(Entropy mode, ConstByteView in, const Quant& quant, ArrayView<int16_t> out, ArrayView<int16_t> temp);

// The memory a tile's decode works in.
struct alignas(kCacheLineBytes) TileBuffers {
  int16_t y[kTileCoefficients], cb[kTileCoefficients], cr[kTileCoefficients], temp[kTileCoefficients];
};
// A tile's three components to 64 x 64 0xFFRRGGBB pixels (row after row) in `out`.
[[nodiscard]] bool decode_tile(Entropy mode, ConstByteView y, ConstByteView cb, ConstByteView cr, const Quant& quant_y, const Quant& quant_cb,
                               const Quant& quant_cr, TileBuffers& buffers, ArrayView<uint32_t> out);

}  // namespace rfx

class RfxDecoder {
 public:
  explicit RfxDecoder(allocators::IAllocator& allocator);

  enum class Status : uint8_t { Ok, Corrupt, OutOfMemory };
  // A rectangle of the picture, right and bottom exclusive.
  struct Rect {
    int32_t left = 0, top = 0, right = 0, bottom = 0;
  };
  // The picture the tiles go into: `pixels` row after row, `width` to a row.
  struct Target {
    ArrayView<uint32_t> pixels;
    uint32_t width = 0, height = 0;
  };

  // The messages of one surface command, drawn with their top left at (left, top) of `target` and clipped to `clip` (the command's
  // destination rectangle) and the picture. `*drawn` becomes the union of what the regions covered.
  [[nodiscard]] Status decode(ConstByteView messages, Target& target, int32_t left, int32_t top, const Rect& clip, Rect* drawn);
  // Starts over (a new connection, or a Deactivate All: the header messages come again).
  void reset();

 private:
  Status tileset(ConstByteView body, Target& target, int32_t left, int32_t top, const Rect& clip);

  allocators::IAllocator& allocator_;
  UniquePointer<rfx::TileBuffers> buffers_;
  List<Rect> rects_;          // the current region's rectangles (of the channel)
  List<rfx::Quant> quants_;
  uint32_t tile_[rfx::kTileCoefficients] = {};
  rfx::Entropy entropy_ = rfx::Entropy::Rlgr1;
  uint16_t width_ = 0, height_ = 0;   // the channel's
  bool synced_ = false, have_context_ = false, have_channels_ = false, have_versions_ = false, in_frame_ = false, have_region_ = false;
};

}  // namespace network::remote::rdp
