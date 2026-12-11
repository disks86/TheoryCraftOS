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

// ClearCodec (MS-RDPEGFX 2.2.4.1), and the pixel copies the graphics pipeline's codecs share. See Rdp/RdpGfxCodecs.hpp.

#include "Network/RemoteDesktop/Rdp/RdpGfxCodecs.hpp"
#include "Network/RemoteDesktop/Rdp/RdpNsc.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp::gfx {

// --- pixel copies -------------------------------------------------------------------------------------------------------------------------------

namespace {

// The part of the w x h rectangle at (x, y) that lies inside a tw x th target: [x0, x1) x [y0, y1). False if nothing does.
bool clip_rect(int32_t x, int32_t y, uint32_t w, uint32_t h, uint32_t tw, uint32_t th, int64_t* x0, int64_t* y0, int64_t* x1, int64_t* y1) {
  *x0 = x < 0 ? 0 : x;
  *y0 = y < 0 ? 0 : y;
  const int64_t right = int64_t{x} + w, bottom = int64_t{y} + h;
  *x1 = right < int64_t{tw} ? right : int64_t{tw};
  *y1 = bottom < int64_t{th} ? bottom : int64_t{th};
  return *x0 < *x1 && *y0 < *y1;
}

inline uint32_t bgr(uint8_t b, uint8_t g, uint8_t r) { return 0xFF000000u | (uint32_t{r} << 16) | (uint32_t{g} << 8) | b; }

}  // namespace

bool put_pixels(Target& target, int32_t x, int32_t y, uint32_t w, uint32_t h, ArrayView<const uint32_t> source, uint32_t pitch) {
  if (h != 0 && (pitch < w || uint64_t{pitch} * (h - 1) + w > source.size())) [[unlikely]] return false;
  int64_t x0, y0, x1, y1;
  if (!clip_rect(x, y, w, h, target.width, target.height, &x0, &y0, &x1, &y1)) return true;
  const uint64_t n = static_cast<uint64_t>(x1 - x0);
  for (int64_t row = y0; row < y1; ++row) {
    const uint64_t from = static_cast<uint64_t>(row - y) * pitch + static_cast<uint64_t>(x0 - x);
    (void)target.pixels.subview(static_cast<uint64_t>(row) * target.width + static_cast<uint64_t>(x0), n).copy_from(source.subview(from, n));
  }
  return true;
}

bool get_pixels(const Target& target, int32_t x, int32_t y, uint32_t w, uint32_t h, ArrayView<uint32_t> out) {
  const uint64_t count = uint64_t{w} * h;
  if (count > out.size()) [[unlikely]] return false;
  int64_t x0, y0, x1, y1;
  if (!clip_rect(x, y, w, h, target.width, target.height, &x0, &y0, &x1, &y1)) {
    out.first(count).fill(0);
    return true;
  }
  const bool partial = x0 != x || y0 != y || x1 != int64_t{x} + w || y1 != int64_t{y} + h;
  if (partial) out.first(count).fill(0);
  const uint64_t n = static_cast<uint64_t>(x1 - x0);
  for (int64_t row = y0; row < y1; ++row) {
    const uint64_t to = static_cast<uint64_t>(row - y) * w + static_cast<uint64_t>(x0 - x);
    (void)out.subview(to, n).copy_from(ArrayView<const uint32_t>(target.pixels).subview(static_cast<uint64_t>(row) * target.width + static_cast<uint64_t>(x0), n));
  }
  return true;
}

// --- ClearCodec ---------------------------------------------------------------------------------------------------------------------------------

struct ClearDecoder::Storage {
  explicit Storage(allocators::IAllocator& allocator) : vbars(allocator), short_vbars(allocator) {}
  struct Glyph {
    uint32_t pixels[kMaxGlyphPixels];
  };
  List<uint32_t> vbars;        // kVBarEntries bars of kMaxVBarHeight pixels
  List<uint32_t> short_vbars;  // kShortVBarEntries bars of up to kMaxVBarHeight pixels
  uint8_t vbar_count[kVBarEntries] = {};         // (0: never written)
  uint8_t short_count[kShortVBarEntries] = {};
  bool short_written[kShortVBarEntries] = {};
  uint32_t vbar_cursor = 0, short_cursor = 0;
  UniquePointer<Glyph> glyphs[kGlyphEntries];
  uint16_t glyph_count[kGlyphEntries] = {};
};

ClearDecoder::ClearDecoder(allocators::IAllocator& allocator) : allocator_(allocator), picture_(allocator), sub_(allocator), nsc_scratch_(allocator) {}

ClearDecoder::~ClearDecoder() = default;

void ClearDecoder::reset() {
  have_sequence_ = false;
  if (storage_) storage_->vbar_cursor = storage_->short_cursor = 0;
}

Status ClearDecoder::ensure_storage() {
  if (storage_) return Status::Ok;
  storage_ = UniquePointer<Storage>::make(allocator_, allocator_);
  if (!storage_ || !storage_->vbars.resize(uint64_t{kVBarEntries} * kMaxVBarHeight) || !storage_->short_vbars.resize(uint64_t{kShortVBarEntries} * kMaxVBarHeight))
      [[unlikely]] {
    storage_ = UniquePointer<Storage>();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

Status ClearDecoder::decode(ConstByteView stream, uint32_t width, uint32_t height, Target& target, int32_t x, int32_t y) {
  ByteReader r(stream);
  const uint8_t flags = r.u8(), sequence = r.u8();
  if (!r.ok() || (flags & ~(kFlagGlyphIndex | kFlagGlyphHit | kFlagCacheReset)) != 0) [[unlikely]] return Status::Corrupt;
  // (seqNumber counts the ClearCodec pictures of the channel, wrapping at 256)
  if (have_sequence_ && sequence != next_sequence_) [[unlikely]] return Status::Corrupt;
  have_sequence_ = true;
  next_sequence_ = static_cast<uint8_t>(sequence + 1);
  const uint64_t count = uint64_t{width} * height;
  if (count == 0 || width > 0xFFFF || height > 0xFFFF) [[unlikely]] return Status::Corrupt;
  if (const Status s = ensure_storage(); s != Status::Ok) [[unlikely]] return s;
  Storage& st = *storage_;
  if (flags & kFlagCacheReset) st.vbar_cursor = st.short_cursor = 0;

  uint32_t glyph = kGlyphEntries;
  if (flags & kFlagGlyphIndex) {
    glyph = r.le16();
    if (!r.ok() || glyph >= kGlyphEntries || count > kMaxGlyphPixels) [[unlikely]] return Status::Corrupt;
  }
  if (flags & kFlagGlyphHit) {
    // The picture is the glyph stored under glyphIndex; nothing follows.
    if (glyph == kGlyphEntries || !r.at_end() || !st.glyphs[glyph] || st.glyph_count[glyph] < count) [[unlikely]] return Status::Corrupt;
    (void)put_pixels(target, x, y, width, height, ArrayView<const uint32_t>(st.glyphs[glyph]->pixels, kMaxGlyphPixels), width);
    return Status::Ok;
  }

  // The composition payload: the byte counts of the three layers, then the layers. Each draws over the one before; without a residual
  // layer the picture starts as what the surface holds there.
  const uint32_t residual_bytes = r.le32(), band_bytes = r.le32(), subcodec_bytes = r.le32();
  if (!r.ok() || uint64_t{residual_bytes} + band_bytes + subcodec_bytes != r.remaining()) [[unlikely]] return Status::Corrupt;
  picture_.clear();
  if (!picture_.resize(count)) [[unlikely]] return Status::OutOfMemory;
  ArrayView<uint32_t> picture = picture_.view();
  if (residual_bytes == 0) (void)get_pixels(target, x, y, width, height, picture);
  Status s = Status::Ok;
  if (residual_bytes) s = residual(r.take(residual_bytes), picture, width);
  if (s == Status::Ok && band_bytes) s = bands(r.take(band_bytes), picture, width, height);
  if (s == Status::Ok && subcodec_bytes) s = subcodecs(r.take(subcodec_bytes), picture, width, height);
  if (s != Status::Ok) [[unlikely]] return s;

  if (glyph != kGlyphEntries) {
    if (!st.glyphs[glyph]) {
      st.glyphs[glyph] = UniquePointer<Storage::Glyph>::make(allocator_);
      if (!st.glyphs[glyph]) [[unlikely]] return Status::OutOfMemory;
    }
    (void)ArrayView<uint32_t>(st.glyphs[glyph]->pixels, kMaxGlyphPixels).copy_from(ArrayView<const uint32_t>(picture));
    st.glyph_count[glyph] = static_cast<uint16_t>(count);
  }
  (void)put_pixels(target, x, y, width, height, picture, width);
  return Status::Ok;
}

// The residual layer (2.2.4.1.1.1): CLEARCODEC_RGB_RUN_SEGMENTs (B, G, R and a run length of 1, 3 or 7 bytes) covering the picture exactly.
Status ClearDecoder::residual(ConstByteView data, ArrayView<uint32_t> picture, uint32_t width) {
  (void)width;
  ByteReader r(data);
  uint64_t at = 0;
  while (!r.at_end()) {
    const uint8_t b = r.u8(), g = r.u8(), red = r.u8();
    uint32_t run = r.u8();
    if (run == 0xFF) {
      run = r.le16();
      if (run == 0xFFFF) run = r.le32();
    }
    if (!r.ok() || run > picture.size() - at) [[unlikely]] return Status::Corrupt;
    picture.subview(at, run).fill(bgr(b, g, red));
    at += run;
  }
  return at == picture.size() ? Status::Ok : Status::Corrupt;
}

// The bands layer (2.2.4.1.1.2): CLEARCODEC_BANDs, each a background colour and one vertical bar per column from xStart to xEnd, every bar
// yEnd - yStart + 1 (at most 52) pixels high, as a V-bar cache hit, a short V-bar cache hit (with yOn) or a short V-bar cache miss (yOn,
// yOff and the pixels between). A bar built from a short bar (the background above yOn and below its pixels) goes into the V-bar cache.
Status ClearDecoder::bands(ConstByteView data, ArrayView<uint32_t> picture, uint32_t width, uint32_t height) {
  Storage& st = *storage_;
  ArrayView<uint32_t> vbars = st.vbars.view(), short_vbars = st.short_vbars.view();
  ByteReader r(data);
  uint32_t bar[kMaxVBarHeight];
  while (!r.at_end()) {
    const uint16_t x_start = r.le16(), x_end = r.le16(), y_start = r.le16(), y_end = r.le16();
    const uint8_t bb = r.u8(), bg = r.u8(), br = r.u8();
    if (!r.ok() || x_end < x_start || y_end < y_start || y_end - y_start + 1u > kMaxVBarHeight) [[unlikely]] return Status::Corrupt;
    const uint32_t background = bgr(bb, bg, br);
    const uint32_t bar_height = y_end - y_start + 1u;
    for (uint32_t column = x_start; column <= x_end; ++column) {
      const uint16_t header = r.le16();
      if (!r.ok()) [[unlikely]] return Status::Corrupt;
      ArrayView<const uint32_t> pixels;
      if (header & 0x8000) {   // VBAR_CACHE_HIT: a bar of the V-bar cache
        const uint32_t index = header & 0x7FFFu;
        if (st.vbar_count[index] != bar_height) [[unlikely]] return Status::Corrupt;
        pixels = vbars.subview(uint64_t{index} * kMaxVBarHeight, bar_height);
      } else {
        uint32_t y_on, short_index;
        if (header & 0x4000) {   // SHORT_VBAR_CACHE_HIT: a short bar of the cache, placed at yOn
          short_index = header & 0x3FFFu;
          y_on = r.u8();
          if (!r.ok() || !st.short_written[short_index]) [[unlikely]] return Status::Corrupt;
        } else {   // SHORT_VBAR_CACHE_MISS: yOn, yOff and the pixels between, into the short V-bar cache
          y_on = header & 0xFFu;
          const uint32_t y_off = (header >> 8) & 0x3Fu;
          if (y_off < y_on || y_off - y_on > kMaxVBarHeight) [[unlikely]] return Status::Corrupt;
          const uint32_t n = y_off - y_on;
          short_index = st.short_cursor;
          ArrayView<uint32_t> slot = short_vbars.subview(uint64_t{short_index} * kMaxVBarHeight, kMaxVBarHeight);
          for (uint32_t i = 0; i < n; ++i) {
            const uint8_t b = r.u8(), g = r.u8(), red = r.u8();
            slot[i] = bgr(b, g, red);
          }
          if (!r.ok()) [[unlikely]] return Status::Corrupt;
          st.short_count[short_index] = static_cast<uint8_t>(n);
          st.short_written[short_index] = true;
          st.short_cursor = (st.short_cursor + 1) % kShortVBarEntries;
        }
        // The whole bar: the background, the short bar's pixels from yOn, the background below them (all within the bar's height).
        const uint32_t n = st.short_count[short_index];
        ArrayView<const uint32_t> short_pixels = ArrayView<const uint32_t>(short_vbars).subview(uint64_t{short_index} * kMaxVBarHeight, n);
        for (uint32_t i = 0; i < bar_height; ++i) {
          const bool in_short = i >= y_on && i - y_on < n;
          bar[i] = in_short ? short_pixels[i - y_on] : background;
        }
        const uint32_t slot = st.vbar_cursor;
        (void)vbars.subview(uint64_t{slot} * kMaxVBarHeight, bar_height).copy_from(ArrayView<const uint32_t>(bar, bar_height));
        st.vbar_count[slot] = static_cast<uint8_t>(bar_height);
        st.vbar_cursor = (st.vbar_cursor + 1) % kVBarEntries;
        pixels = vbars.subview(uint64_t{slot} * kMaxVBarHeight, bar_height);
      }
      // The bar goes in the picture at (column, yStart); what falls outside the picture is not drawn.
      if (column >= width) continue;
      for (uint32_t i = 0; i < bar_height && y_start + i < height; ++i) picture[uint64_t{y_start + i} * width + column] = pixels[i];
    }
  }
  return Status::Ok;
}

// RLEX (2.2.4.1.1.3.1.1): a palette of 1 to 127 colours, then segments of a byte holding stopIndex (the low numBits bits, numBits enough
// for paletteCount - 1) and suiteDepth (the bits above), a run length of 1, 3 or 7 bytes: the run repeats the colour stopIndex - suiteDepth,
// then the suite gives the colours from there to stopIndex, one pixel each.
Status ClearDecoder::rlex(ConstByteView data, ArrayView<uint32_t> out, uint32_t count) {
  ByteReader r(data);
  const uint8_t palette_count = r.u8();
  if (!r.ok() || palette_count == 0 || palette_count > 127) [[unlikely]] return Status::Corrupt;
  uint32_t palette[127];
  for (uint32_t i = 0; i < palette_count; ++i) {
    const uint8_t b = r.u8(), g = r.u8(), red = r.u8();
    palette[i] = bgr(b, g, red);
  }
  if (!r.ok()) [[unlikely]] return Status::Corrupt;
  const uint32_t bits = palette_count == 1 ? 1 : 32 - static_cast<uint32_t>(__builtin_clz(uint32_t{palette_count} - 1u));
  uint64_t at = 0;
  while (!r.at_end()) {
    const uint8_t packed = r.u8();
    uint32_t run = r.u8();
    if (run == 0xFF) {
      run = r.le16();
      if (run == 0xFFFF) run = r.le32();
    }
    if (!r.ok()) [[unlikely]] return Status::Corrupt;
    const uint32_t stop = packed & ((1u << bits) - 1u), depth = uint32_t{packed} >> bits;
    if (stop >= palette_count || depth > stop) [[unlikely]] return Status::Corrupt;
    const uint32_t start = stop - depth;
    if (run > count - at || depth + 1 > count - at - run) [[unlikely]] return Status::Corrupt;
    out.subview(at, run).fill(palette[start]);
    at += run;
    for (uint32_t i = start; i <= stop; ++i) out[at++] = palette[i];
  }
  return at == count ? Status::Ok : Status::Corrupt;
}

// The subcodec layer (2.2.4.1.1.3): CLEARCODEC_SUBCODECs, each a rectangle of the picture and its pixels in one of three codings.
Status ClearDecoder::subcodecs(ConstByteView data, ArrayView<uint32_t> picture, uint32_t width, uint32_t height) {
  ByteReader r(data);
  while (!r.at_end()) {
    const uint16_t x_start = r.le16(), y_start = r.le16(), w = r.le16(), h = r.le16();
    const uint32_t bytes = r.le32();
    const uint8_t id = r.u8();
    const ConstByteView body = r.take(bytes);
    if (!r.ok() || w == 0 || h == 0 || uint32_t{x_start} + w > width || uint32_t{y_start} + h > height) [[unlikely]] return Status::Corrupt;
    const uint32_t count = uint32_t{w} * h;
    sub_.clear();
    if (!sub_.resize(count)) [[unlikely]] return Status::OutOfMemory;
    ArrayView<uint32_t> out = sub_.view();
    switch (id) {
      case kSubcodecUncompressed: {   // B, G, R for each pixel
        if (body.size() != uint64_t{count} * 3) [[unlikely]] return Status::Corrupt;
        for (uint32_t i = 0; i < count; ++i) out[i] = bgr(body[i * 3], body[i * 3 + 1], body[i * 3 + 2]);
        break;
      }
      case kSubcodecNsc:
        switch (nsc_decode(body, w, h, nsc_scratch_, out)) {
          case NscStatus::Ok:
            break;
          case NscStatus::OutOfMemory:
            return Status::OutOfMemory;
          default:
            return Status::Corrupt;
        }
        break;
      case kSubcodecRlex:
        if (const Status s = rlex(body, out, count); s != Status::Ok) [[unlikely]] return s;
        break;
      default:
        return Status::Corrupt;
    }
    for (uint32_t row = 0; row < h; ++row)
      (void)picture.subview(uint64_t{y_start + row} * width + x_start, w).copy_from(ArrayView<const uint32_t>(out).subview(uint64_t{row} * w, w));
  }
  return Status::Ok;
}

}  // namespace network::remote::rdp::gfx
