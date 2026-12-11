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

// The codecs of the graphics pipeline (MS-RDPEGFX 2.2.4) that are not shared with the older picture paths, decoding into a surface
// (Rdp/RdpGfx.hpp): every decoder writes 0xAARRGGBB pixels into a gfx::Target (a surface's pixels, row after row) and clips to it.
//
//  - ClearCodec (2.2.4.1, ClearDecoder): the residual layer (BGR runs), the bands layer (vertical bars built from the V-bar cache of 32,768
//    entries and the short V-bar cache of 16,384, filled round-robin, CLEARCODEC_FLAG_CACHE_RESET putting both cursors back to 0) and the
//    subcodec layer (uncompressed BGR, NSCodec through Rdp/RdpNsc.hpp, RLEX palettes with runs and suites), then the glyph cache (4,000
//    entries of at most 1,024 pixels: CLEARCODEC_FLAG_GLYPH_INDEX stores the decoded picture, CLEARCODEC_FLAG_GLYPH_HIT draws it again).
//    One decoder (its caches and its sequence numbers) serves the whole channel.
//  - RemoteFX Progressive (2.2.4.2, ProgressiveDecoder, one per surface and codec context): the Sync, Context, Frame Begin/End and Region
//    blocks, the Simple, First and Upgrade tiles; RLGR1 (Rdp/RdpRfx.hpp) for the first pass, the SRL and raw bit streams of the upgrade
//    passes, the progressive quantization (bit positions from the region's quantization plus the quality's progressive quantization),
//    coefficient differences against the tile's previous coefficients (RFX_TILE_DIFFERENCE), and the inverse wavelet transform of RemoteFX
//    or its reduce-extrapolate variant (RFX_DWT_REDUCE_EXTRAPOLATE: bands of 33/31, 17/16 and 9/8 coefficients).
//  - AVC420, AVC444 and AVC444v2 (2.2.4.4 to 2.2.4.6, AvcDecoder, one per surface): the metablocks (region rectangles with their
//    quantization and quality), H.264 through the software decoder (hardware::H264Decoder), the YUV 4:4:4 reconstruction of 3.3.8.3 (the
//    luma frame's chroma upsampled, the chroma frame's samples placed as version 1 or version 2 lays them out, the remaining quarter
//    reconstructed from the 4:2:0 average where it differs by more than 30) and the conversion to RGB with the matrix and range the stream's VUI
//    signals (BT.709 full range, 3.3.8.3's, when it signals none).
//  - Alpha (2.2.4.3, decode_alpha): the alpha channel of a rectangle, raw or run-length coded.
//  - Uncompressed (decode_gfx_uncompressed): 32-bit pixels, XRGB or ARGB.
// Planar (MS-RDPEGDI 2.2.2.5.1, Rdp/RdpCodecs.hpp, top-down here) and RemoteFX (Rdp/RdpRfx.hpp) are the older decoders.
//
// Every decoder checks its input against the sizes given and answers Corrupt rather than read or write outside them.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRfx.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {
class H264Decoder;
}

namespace network::remote::rdp::gfx {

enum class Status : uint8_t { Ok, Corrupt, OutOfMemory };
using Target = RfxDecoder::Target;   // a surface's pixels (0xAARRGGBB), `width` to a row
using Rect = RfxDecoder::Rect;       // right and bottom exclusive

// Copies a w x h picture (its rows `pitch` pixels apart) to (x, y) of `target`, clipped to it. False (nothing drawn) if `source` is too short.
bool put_pixels(Target& target, int32_t x, int32_t y, uint32_t w, uint32_t h, ArrayView<const uint32_t> source, uint32_t pitch);
// Copies the w x h rectangle at (x, y) of `target` into `out` (rows w apart); what lies outside the target becomes 0. False if `out` is too short.
bool get_pixels(const Target& target, int32_t x, int32_t y, uint32_t w, uint32_t h, ArrayView<uint32_t> out);
// The rectangle lies wholly inside a width x height surface (an empty one too).
inline bool rect_inside(const Rect& r, uint32_t width, uint32_t height) {
  return r.left >= 0 && r.top >= 0 && r.left <= r.right && r.top <= r.bottom && int64_t{r.right} <= int64_t{width} && int64_t{r.bottom} <= int64_t{height};
}

// --- ClearCodec -----------------------------------------------------------------------------------------------------------------------------

class ClearDecoder {
 public:
  static constexpr uint32_t kVBarEntries = 32768, kShortVBarEntries = 16384, kMaxVBarHeight = 52;
  static constexpr uint32_t kGlyphEntries = 4000, kMaxGlyphPixels = 1024;
  static constexpr uint8_t kFlagGlyphIndex = 0x01, kFlagGlyphHit = 0x02, kFlagCacheReset = 0x04;
  static constexpr uint8_t kSubcodecUncompressed = 0, kSubcodecNsc = 1, kSubcodecRlex = 2;

  explicit ClearDecoder(allocators::IAllocator& allocator);
  ~ClearDecoder();
  ClearDecoder(const ClearDecoder&) = delete;
  ClearDecoder& operator=(const ClearDecoder&) = delete;

  // A CLEARCODEC_BITMAP_STREAM of a width x height picture, drawn with its top left at (x, y) of `target` (clipped).
  [[nodiscard]] Status decode(ConstByteView stream, uint32_t width, uint32_t height, Target& target, int32_t x, int32_t y);
  // The graphics were reset: the sequence numbers start again from whatever comes next, the V-bar cursors from 0.
  void reset();

 private:
  struct Storage;
  Status ensure_storage();
  Status residual(ConstByteView data, ArrayView<uint32_t> picture, uint32_t width);
  Status bands(ConstByteView data, ArrayView<uint32_t> picture, uint32_t width, uint32_t height);
  Status subcodecs(ConstByteView data, ArrayView<uint32_t> picture, uint32_t width, uint32_t height);
  Status rlex(ConstByteView data, ArrayView<uint32_t> out, uint32_t count);

  allocators::IAllocator& allocator_;
  UniquePointer<Storage> storage_;   // the caches (made at the first ClearCodec picture: about 10 MB)
  List<uint32_t> picture_;           // the picture being composed
  List<uint32_t> sub_;               // a subcodec's picture
  List<uint8_t> nsc_scratch_;
  uint8_t next_sequence_ = 0;
  bool have_sequence_ = false;
};

// --- RemoteFX Progressive ---------------------------------------------------------------------------------------------------------------------

class ProgressiveDecoder {
 public:
  static constexpr uint16_t kBlockSync = 0xCCC0, kBlockFrameBegin = 0xCCC1, kBlockFrameEnd = 0xCCC2, kBlockContext = 0xCCC3, kBlockRegion = 0xCCC4,
                            kBlockTileSimple = 0xCCC5, kBlockTileFirst = 0xCCC6, kBlockTileUpgrade = 0xCCC7;
  static constexpr uint32_t kSyncMagic = 0xCACCACCAu;
  static constexpr uint8_t kContextSubbandDiffing = 0x01, kRegionReduceExtrapolate = 0x01, kTileDifference = 0x01;
  static constexpr uint8_t kFullQuality = 0xFF;

  explicit ProgressiveDecoder(allocators::IAllocator& allocator);
  ~ProgressiveDecoder();
  ProgressiveDecoder(const ProgressiveDecoder&) = delete;
  ProgressiveDecoder& operator=(const ProgressiveDecoder&) = delete;

  // The blocks of one RFX_PROGRESSIVE bitmap stream into `surface` (its size fixes the tile grid; a surface of another size starts the
  // tiles over). `*drawn` becomes the bounding box of what the regions covered.
  [[nodiscard]] Status decode(ConstByteView stream, Target& surface, Rect* drawn);

  // A component's quantization as MS-RDPEGFX 2.2.4.2.1.5 orders it (low nibble first: LL3, HL3, LH3, HH3, HL2, LH2, HH2, HL1, LH1, HH1).
  struct BandValues {
    uint8_t ll3 = 0, hl3 = 0, lh3 = 0, hh3 = 0, hl2 = 0, lh2 = 0, hh2 = 0, hl1 = 0, lh1 = 0, hh1 = 0;
  };
  static BandValues parse_band_values(ConstByteView five);

 private:
  struct Tile;
  struct Region;
  Status region(ConstByteView body, Target& surface, Rect* drawn);
  Status tile(uint16_t type, ConstByteView block, const Region& region, Target& surface, Rect* drawn);

  allocators::IAllocator& allocator_;
  List<UniquePointer<Tile>> tiles_;   // the grid, row after row (a tile's state is made when it first comes)
  UniquePointer<rfx::TileBuffers> buffers_;
  uint32_t grid_width_ = 0, grid_height_ = 0;
  uint32_t pixels_[rfx::kTileCoefficients] = {};
  bool synced_ = false, have_context_ = false, in_frame_ = false;
  uint8_t context_flags_ = 0;
};

// --- AVC420 / AVC444 -----------------------------------------------------------------------------------------------------------------------

class AvcDecoder {
 public:
  static constexpr uint32_t kMaxRegionRects = 65536;

  explicit AvcDecoder(allocators::IAllocator& allocator);
  ~AvcDecoder();
  AvcDecoder(const AvcDecoder&) = delete;
  AvcDecoder& operator=(const AvcDecoder&) = delete;

  // An RFX_AVC420_BITMAP_STREAM into `surface`; *drawn: the bounding box of the region rectangles.
  [[nodiscard]] Status decode_420(ConstByteView stream, Target& surface, Rect* drawn);
  // An RFX_AVC444_BITMAP_STREAM (version 1) or RFX_AVC444V2_BITMAP_STREAM (`v2`).
  [[nodiscard]] Status decode_444(ConstByteView stream, bool v2, Target& surface, Rect* drawn);

  // The YUV to RGB conversion of a picture, to 0xFFRRGGBB: the matrix and range the H.264 stream's VUI signals (video_signal_type_present_flag,
  // video_full_range_flag and matrix_coefficients of ITU-T H.264 Table E-5: 1 BT.709, 4 FCC, 5 and 6 BT.601, 7 SMPTE 240M, 9 and 10 BT.2020
  // (10, the constant-luminance form, is converted as the non-constant one), 0 GBR, 8 YCgCo, 2 and the reserved values BT.709); a stream
  // that signals nothing is MS-RDPEGFX 3.3.8.3's BT.709 with full-range samples. Coefficients in 16.16 fixed point.
  struct ColorMatrix {
    enum Layout : uint8_t { kYcbcr, kGbr, kYcgco };
    int32_t y_scale = 65536, y_offset = 0, c_scale = 65536;   // Y' = (Y - y_offset) * y_scale; C' = (C - 128) * c_scale (both 16.16)
    int32_t rv = 0, gu = 0, gv = 0, bu = 0;                     // R = Y' + rv V', G = Y' - gu U' - gv V', B = Y' + bu U' (16.16)
    Layout layout = kYcbcr;
  };
  static ColorMatrix color_matrix(bool signalled, uint8_t matrix_coefficients, bool full_range);
  static uint32_t yuv_to_rgb(const ColorMatrix& m, int32_t y, int32_t u, int32_t v);
  // The matrix of the last picture decoded (for the tests).
  const ColorMatrix& matrix() const { return matrix_; }

  struct Metablock {
    explicit Metablock(allocators::IAllocator& allocator) : rects(allocator), quality(allocator) {}
    List<Rect> rects;
    List<uint16_t> quality;   // qpVal (bits 0 to 5 the QP, bit 7 progressive) | qualityVal << 8, one per rectangle
    ConstByteView bitstream;  // the H.264 Annex B data after it
  };
  // RFX_AVC420_METABLOCK and the bitstream after it. False if it is not valid (a rectangle with right < left, a QP over 51, a quality over 100).
  [[nodiscard]] static bool parse_metablock(ConstByteView stream, Metablock* out);

 private:
  struct Frame;
  Status decode_frame(ConstByteView bitstream, Frame* out);
  Status ensure_planes(uint32_t width, uint32_t height);

  allocators::IAllocator& allocator_;
  UniquePointer<hardware::H264Decoder> decoder_;
  Metablock meta_, meta2_;
  List<uint8_t> y444_, u444_, v444_;   // AVC444's picture, kept between frames (a luma or chroma frame alone updates part of it)
  uint32_t plane_width_ = 0, plane_height_ = 0;
  ColorMatrix matrix_ = color_matrix(false, 2, true);
};

// --- Alpha and uncompressed ------------------------------------------------------------------------------------------------------------------

// An ALPHA_CODEC bitmap (2.2.4.3) of `rect` (inside `surface`): the alpha of each pixel there is replaced.
[[nodiscard]] Status decode_alpha(ConstByteView data, Target& surface, const Rect& rect);
// Uncompressed 32-bit pixels (B, G, R, A/X bytes, top-down, width * 4 to a row) of `rect`; `alpha`: keep A (ARGB_8888), else opaque.
[[nodiscard]] Status decode_gfx_uncompressed(ConstByteView data, Target& surface, const Rect& rect, bool alpha);

}  // namespace network::remote::rdp::gfx
