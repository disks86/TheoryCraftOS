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

// RemoteFX Progressive (MS-RDPEGFX 2.2.4.2, 3.3.8.2). See Rdp/RdpGfxCodecs.hpp.
//
// A tile's coefficients are kept after each pass (dequantized, before the inverse transform: `current`), with the values the first pass's
// RLGR gave (`sign`: which coefficients are known to be non-zero and their sign) and each band's bit position (the quantization plus the
// progressive quantization of the quality the tile has reached). An upgrade pass adds the bits between the old and the new bit position: for
// a coefficient already non-zero they are raw magnitude bits (RAW stream), for one still zero they come from the SRL stream (an adaptive
// run-length code of zeros, then a sign and a unary magnitude); the LL3 band takes raw bits alone.

#include "Network/RemoteDesktop/Rdp/RdpGfxCodecs.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp::gfx {

namespace {

constexpr uint32_t kBands = 10;
// The bands in the order their coefficients lie: HL1, LH1, HH1, HL2, LH2, HH2, HL3, LH3, HH3, LL3.
constexpr uint32_t kLl3 = 9;
constexpr uint16_t kOffsets[2][kBands] = {{0, 1024, 2048, 3072, 3328, 3584, 3840, 3904, 3968, 4032},
                                          {0, 1023, 2046, 3007, 3279, 3551, 3807, 3879, 3951, 4015}};   // (reduce-extrapolate)
constexpr uint16_t kLengths[2][kBands] = {{1024, 1024, 1024, 256, 256, 256, 64, 64, 64, 64}, {1023, 1023, 961, 272, 272, 256, 72, 72, 64, 81}};

// `out` holds kBands values.
void to_bands(const ProgressiveDecoder::BandValues& v, ArrayView<uint8_t> out) {
  const uint8_t values[kBands] = {v.hl1, v.lh1, v.hh1, v.hl2, v.lh2, v.hh2, v.hl3, v.lh3, v.hh3, v.ll3};
  (void)out.first(kBands).copy_from(ArrayView<const uint8_t>(values, kBands));
}

inline int16_t clamp16(int32_t v) { return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }
// (the coefficients are 16 bits, and arithmetic on them wraps as the reference decoder's INT16 does)
inline int16_t wrap16(int32_t v) { return static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint32_t>(v))); }

// One level of the reduce-extrapolate inverse transform in one direction (3.3.8.2.?: the band of `low` coefficients and the band of `high`
// ones, low = high + 1 or high + 2, to low + high values). `step_*` are the distances between successive coefficients of a line.
void idwt_line(ArrayView<const int16_t> low, uint64_t low_at, uint64_t low_step, ArrayView<const int16_t> high, uint64_t high_at, uint64_t high_step,
               ArrayView<int16_t> out, uint64_t out_at, uint64_t out_step, uint32_t low_count, uint32_t high_count) {
  uint64_t l = low_at, h = high_at, x = out_at;
  int16_t h0 = high[h], l0 = low[l];
  h += high_step, l += low_step;
  int16_t x0 = wrap16(l0 - h0), x2 = x0;
  for (uint32_t j = 0; j + 1 < high_count; ++j) {
    const int16_t h1 = high[h];
    l0 = low[l];
    h += high_step, l += low_step;
    x2 = wrap16(l0 - (h0 + h1) / 2);
    const int16_t x1 = wrap16((x0 + x2) / 2 + 2 * h0);
    out[x] = x0;
    out[x + out_step] = x1;
    x += 2 * out_step;
    x0 = x2;
    h0 = h1;
  }
  if (low_count == high_count + 1) {
    l0 = low[l];
    x0 = wrap16(l0 - h0);
    out[x] = x2;
    out[x + out_step] = wrap16((x0 + x2) / 2 + 2 * h0);
    out[x + 2 * out_step] = x0;
  } else {   // (low_count == high_count + 2)
    l0 = low[l];
    l += low_step;
    x0 = wrap16(l0 - h0 / 2);
    out[x] = x2;
    out[x + out_step] = wrap16((x0 + x2) / 2 + 2 * h0);
    out[x + 2 * out_step] = x0;
    l0 = low[l];
    out[x + 3 * out_step] = wrap16((x0 + l0) / 2);
  }
}

// One level of the reduce-extrapolate transform: the block at `base` holds HL, LH, HH and LL (L = 64 >> level plus one coefficients, H as
// many as make up the level's width) and becomes the (L + H) x (L + H) picture of the next level, in place.
void idwt_extrapolate_level(ArrayView<int16_t> c, uint32_t base, ArrayView<int16_t> temp, uint32_t level) {
  const uint32_t nl = (64u >> level) + 1, nh = level == 1 ? 31u : (64u + (1u << (level - 1))) >> level;
  const uint32_t n = nl + nh;
  const uint64_t hl = base, lh = hl + uint64_t{nh} * nl, hh = lh + uint64_t{nl} * nh, ll = hh + uint64_t{nh} * nh;
  const uint64_t l_rows = 0, h_rows = uint64_t{nl} * n;   // (in temp: the nl rows of L, then the nh rows of H, each n wide)
  // Horizontally: LL + HL into L (nl rows), LH + HH into H (nh rows).
  for (uint32_t row = 0; row < nl; ++row) idwt_line(c, ll + uint64_t{row} * nl, 1, c, hl + uint64_t{row} * nh, 1, temp, l_rows + uint64_t{row} * n, 1, nl, nh);
  for (uint32_t row = 0; row < nh; ++row) idwt_line(c, lh + uint64_t{row} * nl, 1, c, hh + uint64_t{row} * nh, 1, temp, h_rows + uint64_t{row} * n, 1, nl, nh);
  // Vertically: L + H into the picture, column by column.
  for (uint32_t column = 0; column < n; ++column) idwt_line(temp, l_rows + column, n, temp, h_rows + column, n, c, base + column, n, nl, nh);
}

void idwt_extrapolate(ArrayView<int16_t> c, ArrayView<int16_t> temp) {
  idwt_extrapolate_level(c, 3807, temp, 3);
  idwt_extrapolate_level(c, 3007, temp, 2);
  idwt_extrapolate_level(c, 0, temp, 1);
}

// An MSB-first bit stream that reads zeros past its end; `position` counts the bits taken.
struct BitStream {
  ConstByteView data;
  uint64_t position = 0;
  uint32_t bit() {
    const uint64_t byte = position >> 3;
    const uint32_t b = byte < data.size() ? (data[byte] >> (7 - (position & 7))) & 1u : 0u;
    ++position;
    return b;
  }
  uint32_t bits(uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v = (v << 1) | bit();
    return v;
  }
  bool used_exactly() const { return (position + 7) / 8 == data.size(); }
};

// The upgrade pass's state for one component: the SRL coder's parameter and run.
struct UpgradeState {
  BitStream srl, raw;
  uint32_t kp = 8, nz = 0;
  bool unary_next = false;

  // A coefficient that was zero: 0 for one more of a run of zeros, else a signed magnitude of 1 to 2^bits - 1.
  int32_t srl_read(uint32_t bits) {
    if (nz) {
      --nz;
      return 0;
    }
    const uint32_t k = kp / 8;
    if (!unary_next) {
      if (srl.bit() == 0) {   // a whole run of 2^k zeros
        nz = (1u << k) - 1;
        kp = kp + 4 > 80 ? 80 : kp + 4;
        return 0;
      }
      // a shorter run of k bits' length, then a value
      nz = k ? srl.bits(k) : 0;
      unary_next = true;
      if (nz) {
        --nz;
        return 0;
      }
    }
    unary_next = false;
    const uint32_t negative = srl.bit();
    kp = kp < 6 ? 0 : kp - 6;
    if (bits == 1) return negative ? -1 : 1;
    const uint32_t max = (1u << bits) - 1;
    uint32_t magnitude = 1;
    while (magnitude < max) {
      if (srl.bit()) break;
      ++magnitude;
    }
    return negative ? -static_cast<int32_t>(magnitude) : static_cast<int32_t>(magnitude);
  }
};

void upgrade_band(UpgradeState& state, ArrayView<int16_t> current, ArrayView<int16_t> sign, uint32_t shift, uint32_t bits, bool ll) {
  if (bits == 0) return;
  const uint64_t n = current.size();
  if (ll) {
    for (uint64_t i = 0; i < n; ++i) current[i] = clamp16(current[i] + (static_cast<int32_t>(state.raw.bits(bits)) << shift));
    return;
  }
  for (uint64_t i = 0; i < n; ++i) {
    int32_t input;
    if (sign[i] != 0) {
      const int32_t magnitude = static_cast<int32_t>(state.raw.bits(bits));
      input = sign[i] > 0 ? magnitude : -magnitude;
    } else {
      input = state.srl_read(bits);
      sign[i] = static_cast<int16_t>(input);
    }
    current[i] = clamp16(current[i] + input * (int32_t{1} << shift));
  }
}

}  // namespace

ProgressiveDecoder::BandValues ProgressiveDecoder::parse_band_values(ConstByteView five) {
  BandValues v;
  if (five.size() < 5) [[unlikely]] return v;
  v.ll3 = five[0] & 15, v.hl3 = five[0] >> 4;
  v.lh3 = five[1] & 15, v.hh3 = five[1] >> 4;
  v.hl2 = five[2] & 15, v.lh2 = five[2] >> 4;
  v.hh2 = five[3] & 15, v.hl1 = five[3] >> 4;
  v.lh1 = five[4] & 15, v.hh1 = five[4] >> 4;
  return v;
}

struct ProgressiveDecoder::Tile {
  int16_t current[3][rfx::kTileCoefficients];
  int16_t sign[3][rfx::kTileCoefficients];
  uint8_t bit_position[3][kBands];
  uint8_t pass = 0;
};

struct ProgressiveDecoder::Region {
  explicit Region(allocators::IAllocator& allocator) : rects(allocator), quant(allocator), progressive(allocator) {}
  List<Rect> rects;
  List<uint8_t> quant;         // numQuant entries of 3 components x kBands
  List<uint8_t> progressive;   // numProgQuant entries of 3 components x kBands
  uint32_t quant_count = 0, progressive_count = 0;
  bool extrapolate = false;
};

ProgressiveDecoder::ProgressiveDecoder(allocators::IAllocator& allocator) : allocator_(allocator), tiles_(allocator) {}

ProgressiveDecoder::~ProgressiveDecoder() = default;

Status ProgressiveDecoder::decode(ConstByteView stream, Target& surface, Rect* drawn) {
  *drawn = Rect();
  if (!buffers_) {
    buffers_ = UniquePointer<rfx::TileBuffers>::make(allocator_);
    if (!buffers_) [[unlikely]] return Status::OutOfMemory;
  }
  const uint32_t gw = (surface.width + 63) / 64, gh = (surface.height + 63) / 64;
  if (gw != grid_width_ || gh != grid_height_) {   // (a surface of another size: the tiles start over)
    tiles_.clear();
    if (!tiles_.resize(uint64_t{gw} * gh)) [[unlikely]] {
      grid_width_ = grid_height_ = 0;
      return Status::OutOfMemory;
    }
    grid_width_ = gw, grid_height_ = gh;
  }
  ByteReader r(stream);
  while (!r.at_end()) {
    const uint16_t type = r.le16();
    const uint32_t length = r.le32();
    if (!r.ok() || length < 6 || length - 6 > r.remaining()) [[unlikely]] return Status::Corrupt;
    const ConstByteView body = r.take(length - 6);
    ByteReader b(body);
    switch (type) {
      case kBlockSync:   // RFX_PROGRESSIVE_SYNC: magic, version 1.0
        if (b.le32() != kSyncMagic || b.le16() != 0x0100 || !b.ok() || !b.at_end()) [[unlikely]] return Status::Corrupt;
        synced_ = true;
        break;
      case kBlockContext: {   // RFX_PROGRESSIVE_CONTEXT: ctxId, tileSize (64), flags
        (void)b.u8();
        const uint16_t tile_size = b.le16();
        const uint8_t flags = b.u8();
        if (!b.ok() || !b.at_end() || tile_size != 64) [[unlikely]] return Status::Corrupt;
        context_flags_ = flags;
        have_context_ = true;
        break;
      }
      case kBlockFrameBegin:   // RFX_PROGRESSIVE_FRAME_BEGIN: frameIndex, regionCount
        (void)b.le32();
        (void)b.le16();
        if (!b.ok() || !b.at_end() || in_frame_) [[unlikely]] return Status::Corrupt;
        in_frame_ = true;
        break;
      case kBlockFrameEnd:
        if (!b.at_end() || !in_frame_) [[unlikely]] return Status::Corrupt;
        in_frame_ = false;
        break;
      case kBlockRegion:
        if (!in_frame_ || !have_context_) [[unlikely]] return Status::Corrupt;
        if (const Status s = region(body, surface, drawn); s != Status::Ok) [[unlikely]] return s;
        break;
      default:   // (tiles come only inside a region)
        return Status::Corrupt;
    }
  }
  return Status::Ok;
}

// RFX_PROGRESSIVE_REGION: tileSize, numRects, numQuant, numProgQuant, flags, numTiles, tileDataSize, the rectangles, the quantizations, the
// progressive quantizations (a quality and three components' values each), then numTiles tile blocks in tileDataSize bytes.
Status ProgressiveDecoder::region(ConstByteView body, Target& surface, Rect* drawn) {
  ByteReader b(body);
  const uint8_t tile_size = b.u8();
  const uint16_t rect_count = b.le16();
  const uint8_t quant_count = b.u8(), progressive_count = b.u8(), flags = b.u8();
  const uint16_t tile_count = b.le16();
  const uint32_t tile_bytes = b.le32();
  if (!b.ok() || tile_size != 64 || rect_count == 0) [[unlikely]] return Status::Corrupt;
  Region region(allocator_);
  region.extrapolate = (flags & kRegionReduceExtrapolate) != 0;
  region.quant_count = quant_count, region.progressive_count = progressive_count;
  if (!region.rects.reserve(rect_count) || !region.quant.resize(uint64_t{quant_count} * 3 * kBands) || !region.progressive.resize(uint64_t{progressive_count} * 3 * kBands))
      [[unlikely]]
    return Status::OutOfMemory;
  for (uint32_t i = 0; i < rect_count; ++i) {
    Rect rect;
    rect.left = b.le16();
    rect.top = b.le16();
    rect.right = rect.left + b.le16();
    rect.bottom = rect.top + b.le16();
    if (!region.rects.push_back(rect)) [[unlikely]] return Status::OutOfMemory;
  }
  for (uint32_t i = 0; i < uint32_t{quant_count} * 3; ++i) {
    to_bands(parse_band_values(b.take(5)), region.quant.view().subview(uint64_t{i} * kBands, kBands));
    for (uint32_t band = 0; band < kBands; ++band)
      if (region.quant.view()[uint64_t{i} * kBands + band] == 0) [[unlikely]] return Status::Corrupt;   // (a band's quantization is 1 to 15)
  }
  for (uint32_t i = 0; i < progressive_count; ++i) {
    (void)b.u8();   // quality (informative)
    for (uint32_t c = 0; c < 3; ++c) to_bands(parse_band_values(b.take(5)), region.progressive.view().subview((uint64_t{i} * 3 + c) * kBands, kBands));
  }
  if (!b.ok() || b.remaining() != tile_bytes) [[unlikely]] return Status::Corrupt;
  ByteReader tiles(b.rest());
  for (uint32_t i = 0; i < tile_count; ++i) {
    const uint16_t type = tiles.le16();
    const uint32_t length = tiles.le32();
    if (!tiles.ok() || length < 6 || length - 6 > tiles.remaining()) [[unlikely]] return Status::Corrupt;
    if (const Status s = tile(type, tiles.take(length - 6), region, surface, drawn); s != Status::Ok) [[unlikely]] return s;
  }
  return tiles.at_end() ? Status::Ok : Status::Corrupt;
}

Status ProgressiveDecoder::tile(uint16_t type, ConstByteView block, const Region& region, Target& surface, Rect* drawn) {
  ByteReader b(block);
  uint8_t quant_index[3];
  for (uint8_t& q : quant_index) q = b.u8();
  const uint16_t x_index = b.le16(), y_index = b.le16();
  uint8_t flags = 0, quality = kFullQuality;
  uint16_t lengths[6] = {};
  uint32_t parts = 0;
  switch (type) {
    case kBlockTileSimple:    // flags, yLen, cbLen, crLen, tailLen
    case kBlockTileFirst:     // flags, quality, yLen, cbLen, crLen, tailLen
      flags = b.u8();
      if (type == kBlockTileFirst) quality = b.u8();
      parts = 4;
      break;
    case kBlockTileUpgrade:   // quality, ySrlLen, yRawLen, cbSrlLen, cbRawLen, crSrlLen, crRawLen
      quality = b.u8();
      parts = 6;
      break;
    default:
      return Status::Corrupt;
  }
  uint64_t total = 0;
  for (uint32_t i = 0; i < parts; ++i) total += lengths[i] = b.le16();
  if (!b.ok() || total != b.remaining()) [[unlikely]] return Status::Corrupt;
  for (const uint8_t q : quant_index)
    if (q >= region.quant_count) [[unlikely]] return Status::Corrupt;
  if (quality != kFullQuality && quality >= region.progressive_count) [[unlikely]] return Status::Corrupt;
  if (x_index >= grid_width_ || y_index >= grid_height_) [[unlikely]] return Status::Corrupt;
  UniquePointer<Tile>& slot = tiles_.view()[uint64_t{y_index} * grid_width_ + x_index];
  if (type == kBlockTileUpgrade && (!slot || slot->pass == 0)) [[unlikely]] return Status::Corrupt;   // (an upgrade of a tile never sent)
  if (!slot) {
    slot = UniquePointer<Tile>::make(allocator_);
    if (!slot) [[unlikely]] return Status::OutOfMemory;
  }
  Tile& t = *slot;
  rfx::TileBuffers& buffers = *buffers_;
  ArrayView<int16_t> temp(buffers.temp, rfx::kTileCoefficients);
  ArrayView<int16_t> outputs[3] = {ArrayView<int16_t>(buffers.y, rfx::kTileCoefficients), ArrayView<int16_t>(buffers.cb, rfx::kTileCoefficients),
                                   ArrayView<int16_t>(buffers.cr, rfx::kTileCoefficients)};
  const uint32_t layout = region.extrapolate ? 1 : 0;
  ConstByteView data = b.rest();
  uint64_t at = 0;
  for (uint32_t c = 0; c < 3; ++c) {
    ArrayView<const uint8_t> quant = ArrayView<const uint8_t>(region.quant.view()).subview((uint64_t{quant_index[c]} * 3 + c) * kBands, kBands);
    uint8_t bit_position[kBands];
    for (uint32_t band = 0; band < kBands; ++band) {
      const uint32_t progressive = quality == kFullQuality ? 0 : region.progressive.view()[(uint64_t{quality} * 3 + c) * kBands + band];
      bit_position[band] = static_cast<uint8_t>(quant[band] + progressive);
    }
    ArrayView<int16_t> current(t.current[c], rfx::kTileCoefficients), sign(t.sign[c], rfx::kTileCoefficients), out = outputs[c];
    if (type != kBlockTileUpgrade) {
      // The first pass: RLGR1, LL3's differential coding, each band shifted to its bit position less one, added to the tile's coefficients
      // when they are differences.
      const ConstByteView component = data.subview(at, lengths[c]);
      at += lengths[c];
      if (!rfx::rlgr_decode(rfx::Entropy::Rlgr1, component, out)) [[unlikely]] return Status::Corrupt;
      (void)sign.copy_from(ArrayView<const int16_t>(out));
      rfx::differential_decode(out.subview(kOffsets[layout][kLl3], kLengths[layout][kLl3]));
      for (uint32_t band = 0; band < kBands; ++band) {
        const uint32_t shift = bit_position[band] - 1u;
        for (int16_t& v : out.subview(kOffsets[layout][band], kLengths[layout][band])) v = wrap16(int32_t{v} * (int32_t{1} << shift));
      }
      if (flags & kTileDifference)
        for (uint32_t i = 0; i < rfx::kTileCoefficients; ++i) out[i] = wrap16(int32_t{out[i]} + current[i]);
      (void)current.copy_from(ArrayView<const int16_t>(out));
    } else {
      // An upgrade: the bits from the old bit position down to the new one, from the SRL and RAW streams.
      UpgradeState state;
      state.srl.data = data.subview(at, lengths[c * 2]);
      at += lengths[c * 2];
      state.raw.data = data.subview(at, lengths[c * 2 + 1]);
      at += lengths[c * 2 + 1];
      for (uint32_t band = 0; band < kBands; ++band) {
        if (bit_position[band] > t.bit_position[c][band] || bit_position[band] == 0) [[unlikely]] return Status::Corrupt;
        upgrade_band(state, current.subview(kOffsets[layout][band], kLengths[layout][band]), sign.subview(kOffsets[layout][band], kLengths[layout][band]),
                     bit_position[band] - 1u, t.bit_position[c][band] - bit_position[band], band == kLl3);
      }
      if (!state.srl.used_exactly() || !state.raw.used_exactly()) [[unlikely]] return Status::Corrupt;
      (void)out.copy_from(ArrayView<const int16_t>(current));
    }
    for (uint32_t band = 0; band < kBands; ++band) t.bit_position[c][band] = bit_position[band];
    if (region.extrapolate) idwt_extrapolate(out, temp);
    else rfx::idwt_2d(out, temp);
  }
  t.pass = type == kBlockTileUpgrade ? static_cast<uint8_t>(t.pass < 255 ? t.pass + 1 : 255) : 1;
  ArrayView<uint32_t> pixels(pixels_, rfx::kTileCoefficients);
  rfx::ycbcr_to_rgb(outputs[0], outputs[1], outputs[2], pixels);

  // The tile is drawn where it meets the region's rectangles (and the surface).
  const int64_t tx = int64_t{x_index} * 64, ty = int64_t{y_index} * 64;
  for (const Rect& rect : region.rects) {
    const int64_t left = rect.left > tx ? rect.left : tx, top = rect.top > ty ? rect.top : ty;
    int64_t right = rect.right < tx + 64 ? rect.right : tx + 64, bottom = rect.bottom < ty + 64 ? rect.bottom : ty + 64;
    right = right < int64_t{surface.width} ? right : int64_t{surface.width};
    bottom = bottom < int64_t{surface.height} ? bottom : int64_t{surface.height};
    if (left >= right || top >= bottom) continue;
    const uint64_t n = static_cast<uint64_t>(right - left);
    for (int64_t y = top; y < bottom; ++y)
      (void)surface.pixels.subview(static_cast<uint64_t>(y) * surface.width + static_cast<uint64_t>(left), n)
          .copy_from(ArrayView<const uint32_t>(pixels).subview(static_cast<uint64_t>(y - ty) * 64 + static_cast<uint64_t>(left - tx), n));
    if (drawn->left == drawn->right) {
      *drawn = Rect{static_cast<int32_t>(left), static_cast<int32_t>(top), static_cast<int32_t>(right), static_cast<int32_t>(bottom)};
    } else {
      drawn->left = drawn->left < left ? drawn->left : static_cast<int32_t>(left);
      drawn->top = drawn->top < top ? drawn->top : static_cast<int32_t>(top);
      drawn->right = drawn->right > right ? drawn->right : static_cast<int32_t>(right);
      drawn->bottom = drawn->bottom > bottom ? drawn->bottom : static_cast<int32_t>(bottom);
    }
  }
  return Status::Ok;
}

}  // namespace network::remote::rdp::gfx
