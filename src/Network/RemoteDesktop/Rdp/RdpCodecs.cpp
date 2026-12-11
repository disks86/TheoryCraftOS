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

#include "Network/RemoteDesktop/Rdp/RdpCodecs.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint32_t kOpaque = 0xFF000000u;

uint32_t expand5(uint32_t v) { return (v << 3) | (v >> 2); }
uint32_t expand6(uint32_t v) { return (v << 2) | (v >> 4); }

// A pixel value of the given depth (as it travels: 5-5-5, 5-6-5, B G R) as 0xFFRRGGBB.
uint32_t to_argb(uint32_t value, uint32_t bpp, const uint32_t* palette) {
  switch (bpp) {
    case 8: return palette[value & 0xFF] | kOpaque;
    case 15: return kOpaque | (expand5((value >> 10) & 31) << 16) | (expand5((value >> 5) & 31) << 8) | expand5(value & 31);
    case 16: return kOpaque | (expand5((value >> 11) & 31) << 16) | (expand6((value >> 5) & 63) << 8) | expand5(value & 31);
    default: return kOpaque | (value & 0xFFFFFF);   // 24 and 32: B, G, R bytes read little-endian are 0xRRGGBB
  }
}

uint32_t bytes_per_pixel(uint32_t bpp) { return (bpp + 7) / 8; }

bool valid_depth(uint32_t bpp, const uint32_t* palette) {
  return (bpp == 8 && palette) || bpp == 15 || bpp == 16 || bpp == 24 || bpp == 32;
}

uint32_t load_pixel(const uint8_t* p, uint32_t bytes) {
  uint32_t v = p[0];
  if (bytes > 1) v |= uint32_t{p[1]} << 8;
  if (bytes > 2) v |= uint32_t{p[2]} << 16;
  return v;
}

// --- interleaved RLE (MS-RDPBCGR 3.1.9) ---

enum : uint32_t {
  kRegularBgRun = 0x0,
  kRegularFgRun = 0x1,
  kRegularFgBgImage = 0x2,
  kRegularColorRun = 0x3,
  kRegularColorImage = 0x4,
  kLiteSetFgFgRun = 0xC,
  kLiteSetFgFgBgImage = 0xD,
  kLiteDitheredRun = 0xE,
  kMegaBgRun = 0xF0,
  kMegaFgRun = 0xF1,
  kMegaFgBgImage = 0xF2,
  kMegaColorRun = 0xF3,
  kMegaColorImage = 0xF4,
  kMegaSetFgRun = 0xF6,
  kMegaSetFgBgImage = 0xF7,
  kMegaDitheredRun = 0xF8,
  kSpecialFgBg1 = 0xF9,
  kSpecialFgBg2 = 0xFA,
  kWhite = 0xFD,
  kBlack = 0xFE,
};

uint32_t code_of(uint8_t header) {
  if ((header & 0xC0) != 0xC0) return header >> 5;   // regular: 3-bit code, 5-bit length
  if ((header & 0xF0) == 0xF0) return header;        // MEGA_MEGA and the single-byte orders
  return header >> 4;                                // lite: 4-bit code, 4-bit length
}

// The decoder writes native pixel values (the depth's own bits) into `pixels`, row after row as the data comes (bottom row first): the
// XORs with the row above work on those values, as the encoder computed them.
class RleDecoder {
 public:
  RleDecoder(ConstByteView src, uint32_t width, uint32_t bpp, ArrayView<uint32_t> pixels)
      : in_(src), width_(width), bytes_(bytes_per_pixel(bpp)), pixels_(pixels) {
    white_ = bpp == 8 ? 0xFF : bpp == 15 ? 0x7FFF : bpp == 16 ? 0xFFFF : 0xFFFFFF;
  }

  bool run() {
    uint32_t fg = white_;
    bool insert_fg = false;
    while (!in_.at_end()) {
      if (first_line_ && at_ >= width_) {
        first_line_ = false;
        insert_fg = false;
      }
      const uint8_t header = in_.u8();
      const uint32_t code = code_of(header);
      if (code == kRegularBgRun || code == kMegaBgRun) {
        uint32_t length;
        if (!run_length(header, code, &length)) return false;
        // Two background runs in a row: the first pixel of the second is a foreground pixel (there would be no reason to split the run).
        if (insert_fg && length > 0) {
          if (!put(first_line_ ? fg : above() ^ fg)) return false;
          --length;
        }
        for (; length; --length)
          if (!put(first_line_ ? 0 : above())) return false;
        insert_fg = true;
        continue;
      }
      insert_fg = false;
      uint32_t length = 1;
      switch (code) {
        case kRegularFgRun:
        case kMegaFgRun:
        case kLiteSetFgFgRun:
        case kMegaSetFgRun:
          if (!run_length(header, code, &length)) return false;
          if ((code == kLiteSetFgFgRun || code == kMegaSetFgRun) && !read_pixel(&fg)) return false;
          for (; length; --length)
            if (!put(first_line_ ? fg : above() ^ fg)) return false;
          break;
        case kLiteDitheredRun:
        case kMegaDitheredRun: {
          uint32_t a, b;
          if (!run_length(header, code, &length) || !read_pixel(&a) || !read_pixel(&b)) return false;
          for (; length; --length)
            if (!put(a) || !put(b)) return false;
          break;
        }
        case kRegularColorRun:
        case kMegaColorRun: {
          uint32_t c;
          if (!run_length(header, code, &length) || !read_pixel(&c)) return false;
          for (; length; --length)
            if (!put(c)) return false;
          break;
        }
        case kRegularFgBgImage:
        case kMegaFgBgImage:
        case kLiteSetFgFgBgImage:
        case kMegaSetFgBgImage:
          if (!run_length(header, code, &length)) return false;
          if ((code == kLiteSetFgFgBgImage || code == kMegaSetFgBgImage) && !read_pixel(&fg)) return false;
          while (length > 0) {
            const uint32_t n = length < 8 ? length : 8;
            const uint8_t mask = in_.u8();
            if (!in_.ok() || !fg_bg(mask, fg, n)) return false;
            length -= n;
          }
          break;
        case kRegularColorImage:
        case kMegaColorImage:
          if (!run_length(header, code, &length)) return false;
          for (; length; --length) {
            uint32_t c;
            if (!read_pixel(&c) || !put(c)) return false;
          }
          break;
        case kSpecialFgBg1:
          if (!fg_bg(0x03, fg, 8)) return false;
          break;
        case kSpecialFgBg2:
          if (!fg_bg(0x05, fg, 8)) return false;
          break;
        case kWhite:
          if (!put(white_)) return false;
          break;
        case kBlack:
          if (!put(0)) return false;
          break;
        default: return false;
      }
    }
    return in_.ok();
  }
  uint64_t written() const { return at_; }

 private:
  bool run_length(uint8_t header, uint32_t code, uint32_t* out) {
    switch (code) {
      case kRegularFgBgImage:
        *out = header & 0x1F;
        *out = *out ? *out * 8 : in_.u8() + 1u;
        break;
      case kLiteSetFgFgBgImage:
        *out = header & 0x0F;
        *out = *out ? *out * 8 : in_.u8() + 1u;
        break;
      case kRegularBgRun:
      case kRegularFgRun:
      case kRegularColorRun:
      case kRegularColorImage:
        *out = header & 0x1F;
        if (!*out) *out = in_.u8() + 32u;
        break;
      case kLiteSetFgFgRun:
      case kLiteDitheredRun:
        *out = header & 0x0F;
        if (!*out) *out = in_.u8() + 16u;
        break;
      default:   // MEGA_MEGA: a 16-bit count
        *out = in_.le16();
        break;
    }
    return in_.ok();
  }
  bool read_pixel(uint32_t* out) {
    const ConstByteView p = in_.take(bytes_);
    if (!in_.ok()) [[unlikely]] return false;
    *out = load_pixel(p.data(), bytes_);
    return true;
  }
  uint32_t above() const { return pixels_[at_ - width_]; }   // (only called past the first row)
  bool put(uint32_t value) {
    if (at_ >= pixels_.size()) [[unlikely]] return false;
    pixels_[at_++] = value;
    return true;
  }
  // `count` pixels of a foreground/background image: bit i set is foreground (the row above XOR fg, or fg on the first row), clear is
  // background (the row above, or black).
  bool fg_bg(uint8_t mask, uint32_t fg, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
      // (the first-line state is the one at the start of the order, for all of it, as in the reference decoder)
      const bool set = (mask >> i) & 1;
      uint32_t value;
      if (first_line_) value = set ? fg : 0;
      else value = set ? above() ^ fg : above();
      if (!put(value)) return false;
    }
    return true;
  }

  ByteReader in_;
  uint32_t width_, bytes_;
  ArrayView<uint32_t> pixels_;
  uint64_t at_ = 0;
  uint32_t white_ = 0;
  bool first_line_ = true;
};

// --- planar (MS-RDPEGDI 2.2.2.5.1, 3.1.9) ---

constexpr uint8_t kPlanarCll = 0x07, kPlanarCs = 0x08, kPlanarRle = 0x10, kPlanarNoAlpha = 0x20;

// One RLE-coded plane (MS-RDPEGDI 2.2.2.5.1.1): every scan line a list of segments (a control byte: raw bytes in the high nibble, run length
// in the low one, with the run lengths 1 and 2 meaning 16 + raw and 32 + raw and no raw bytes). The first line holds values, the others
// differences from the line before in sign-magnitude form (v >> 1, negated and less one when v is odd); a run repeats the last value (or
// difference). Writes width * height bytes to `out`.
bool decode_rle_plane(ByteReader& in, uint32_t width, uint32_t height, ByteView out) {
  for (uint32_t y = 0; y < height; ++y) {
    ByteView row = out.subview(uint64_t{y} * width, width);
    ConstByteView previous = y ? ConstByteView(out.subview(uint64_t{y - 1} * width, width)) : ConstByteView();
    uint32_t x = 0;
    int32_t value = 0;   // the last value (first line) or difference (the others)
    while (x < width) {
      const uint8_t control = in.u8();
      if (!in.ok()) [[unlikely]] return false;
      uint32_t run = control & 0x0F, raw = control >> 4;
      if (run == 1) {
        run = raw + 16;
        raw = 0;
      } else if (run == 2) {
        run = raw + 32;
        raw = 0;
      }
      if (raw + run > width - x) [[unlikely]] return false;
      for (; raw; --raw, ++x) {
        const uint8_t v = in.u8();
        if (!in.ok()) [[unlikely]] return false;
        if (y == 0) {
          value = v;
          row[x] = v;
        } else {
          value = (v & 1) ? -static_cast<int32_t>((v >> 1) + 1) : static_cast<int32_t>(v >> 1);
          row[x] = static_cast<uint8_t>(previous[x] + value);
        }
      }
      for (; run; --run, ++x) row[x] = y == 0 ? static_cast<uint8_t>(value) : static_cast<uint8_t>(previous[x] + value);
    }
  }
  return true;
}

bool read_plane(ByteReader& in, bool rle, uint32_t width, uint32_t height, ByteView out) {
  if (rle) return decode_rle_plane(in, width, height, out);
  const ConstByteView raw = in.take(uint64_t{width} * height);
  return in.ok() && out.copy_from(raw);
}

uint8_t clamp(int32_t v) { return v < 0 ? 0 : v > 255 ? 255 : static_cast<uint8_t>(v); }

}  // namespace

bool decode_uncompressed(ConstByteView src, uint32_t width, uint32_t height, uint32_t bpp, const uint32_t* palette, ArrayView<uint32_t> out) {
  if (!valid_depth(bpp, palette) || uint64_t{width} * height > out.size()) [[unlikely]] return false;
  const uint32_t bytes = bytes_per_pixel(bpp);
  const uint64_t stride = (uint64_t{width} * bytes + 3) & ~uint64_t{3};
  if (stride * height > src.size()) [[unlikely]] return false;
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* row = src.data() + (uint64_t{height - 1 - y} * stride);
    ArrayView<uint32_t> line = out.subview(uint64_t{y} * width, width);
    for (uint32_t x = 0; x < width; ++x) line[x] = to_argb(load_pixel(row + uint64_t{x} * bytes, bytes > 3 ? 3 : bytes), bpp, palette);
  }
  return true;
}

bool decode_interleaved(ConstByteView src, uint32_t width, uint32_t height, uint32_t bpp, const uint32_t* palette, ArrayView<uint32_t> out,
                        allocators::IAllocator& scratch) {
  if (bpp == 32 || !valid_depth(bpp, palette) || width == 0 || height == 0) [[unlikely]] return false;
  const uint64_t count = uint64_t{width} * height;
  if (count > out.size() || count > (uint64_t{1} << 26)) [[unlikely]] return false;
  List<uint32_t> pixels(scratch);
  if (!pixels.resize(count)) [[unlikely]] return false;
  RleDecoder decoder(src, width, bpp, pixels.view());
  const bool ok = decoder.run();
  // Bottom-up rows into top-down ones (whatever was decoded: a short picture leaves the rest black).
  for (uint32_t y = 0; y < height; ++y) {
    ArrayView<uint32_t> line = out.subview(uint64_t{y} * width, width);
    const ArrayView<const uint32_t> from = ArrayView<const uint32_t>(pixels.view()).subview(uint64_t{height - 1 - y} * width, width);
    for (uint32_t x = 0; x < width; ++x) line[x] = to_argb(from[x], bpp, palette);
  }
  return ok && decoder.written() == count;
}

bool decode_planar(ConstByteView src, uint32_t width, uint32_t height, ArrayView<uint32_t> out, allocators::IAllocator& scratch, bool top_down) {
  if (width == 0 || height == 0 || src.empty()) [[unlikely]] return false;
  const uint64_t count = uint64_t{width} * height;
  if (count > out.size() || count > (uint64_t{1} << 26)) [[unlikely]] return false;
  ByteReader in(src);
  const uint8_t header = in.u8();
  const uint32_t cll = header & kPlanarCll;
  const bool cs = header & kPlanarCs, rle = header & kPlanarRle, alpha = !(header & kPlanarNoAlpha);
  if (cs && cll == 0) [[unlikely]] return false;   // (subsampling is of chroma planes only)
  if (header & 0xC0) [[unlikely]] return false;    // reserved bits
  const uint32_t cw = cs ? (width + 1) / 2 : width, ch = cs ? (height + 1) / 2 : height;
  const uint64_t chroma = uint64_t{cw} * ch;
  ByteBuffer planes(scratch);
  if (!planes.append_unwritten(count * 2 + chroma * 2)) [[unlikely]] return false;
  ByteView all = planes.writable_view();
  ByteView a = all.subview(0, count), p1 = all.subview(count, count), p2 = all.subview(count * 2, chroma), p3 = all.subview(count * 2 + chroma, chroma);
  if (alpha) {
    if (!read_plane(in, rle, width, height, a)) return false;
  } else {
    a.fill(0xFF);
  }
  if (!read_plane(in, rle, width, height, p1) || !read_plane(in, rle, cw, ch, p2) || !read_plane(in, rle, cw, ch, p3)) return false;
  // (raw planes are followed by a pad byte, which is not needed to decode them)

  // The planes' first line is the picture's bottom one (bitmap updates carry bottom-up pictures), or its top one (`top_down`).
  const uint32_t shift = cll ? cll - 1 : 0;
  for (uint32_t y = 0; y < height; ++y) {
    const uint32_t py = top_down ? y : height - 1 - y;
    ArrayView<uint32_t> line = out.subview(uint64_t{y} * width, width);
    for (uint32_t x = 0; x < width; ++x) {
      const uint64_t i = uint64_t{py} * width + x;
      const uint64_t c = cs ? uint64_t{py / 2} * cw + x / 2 : i;
      uint32_t r, g, b;
      if (cll == 0) {
        r = p1[i];
        g = p2[c];
        b = p3[c];
      } else {
        // AYCoCg (3.1.9.1.2): Co = R - B and Cg = G - (R + B) / 2, both halved and shifted right by the colour loss level when encoded; shifting
        // back by the level less one restores them halved, which the inverse below expects.
        const int32_t luma = p1[i];
        const int32_t co = static_cast<int8_t>(static_cast<uint8_t>(p2[c] << shift));
        const int32_t cg = static_cast<int8_t>(static_cast<uint8_t>(p3[c] << shift));
        const int32_t t = luma - cg;
        r = clamp(t + co);
        g = clamp(luma + cg);
        b = clamp(t - co);
      }
      line[x] = (uint32_t{a[i]} << 24) | (r << 16) | (g << 8) | b;
    }
  }
  return true;
}

bool decode_pointer(uint32_t xor_bpp, uint32_t width, uint32_t height, ConstByteView xor_mask, ConstByteView and_mask, const uint32_t* palette,
                    ArrayView<uint32_t> out) {
  if (xor_bpp != 1 && xor_bpp != 4 && xor_bpp != 8 && xor_bpp != 15 && xor_bpp != 16 && xor_bpp != 24 && xor_bpp != 32) [[unlikely]] return false;
  if ((xor_bpp == 4 || xor_bpp == 8) && !palette) [[unlikely]] return false;
  if (width == 0 || height == 0 || width > 384 || height > 384 || uint64_t{width} * height > out.size()) [[unlikely]] return false;
  const uint64_t xor_stride = ((uint64_t{width} * xor_bpp + 7) / 8 + 1) & ~uint64_t{1};
  const uint64_t and_stride = ((uint64_t{width} + 7) / 8 + 1) & ~uint64_t{1};
  if (xor_mask.size() < xor_stride * height) [[unlikely]] return false;
  const bool has_and = !and_mask.empty();
  if (has_and && and_mask.size() < and_stride * height) [[unlikely]] return false;
  // Colour masks are bottom-up; a monochrome pointer's masks are top-down (as Windows and the reference client take them).
  const bool flip = xor_bpp != 1;
  const uint32_t bytes = xor_bpp >= 8 ? (xor_bpp + 7) / 8 : 0;

  // A 32-bit mask with any alpha in it is a picture with alpha.
  bool alpha = false;
  if (xor_bpp == 32)
    for (uint32_t y = 0; y < height && !alpha; ++y)
      for (uint32_t x = 0; x < width && !alpha; ++x) alpha = xor_mask[y * xor_stride + x * 4 + 3] != 0;

  constexpr uint32_t kInvert = 0x00FFFFFEu;   // (marker, replaced below: never a colour a pixel ends with)
  bool inverting = false;
  for (uint32_t y = 0; y < height; ++y) {
    const uint64_t row = flip ? height - 1 - y : y;
    const uint8_t* xr = xor_mask.data() + row * xor_stride;
    const uint8_t* ar = has_and ? and_mask.data() + row * and_stride : nullptr;
    for (uint32_t x = 0; x < width; ++x) {
      const bool and_bit = ar && ((ar[x / 8] >> (7 - x % 8)) & 1);
      uint32_t color;
      bool black;
      if (xor_bpp == 1) {
        const bool xor_bit = (xr[x / 8] >> (7 - x % 8)) & 1;
        color = xor_bit ? 0xFFFFFFFFu : 0xFF000000u;
        black = !xor_bit;
      } else if (xor_bpp == 4) {
        const uint8_t index = (x & 1) ? (xr[x / 2] & 0x0F) : (xr[x / 2] >> 4);
        color = palette[index] | kOpaque;
        black = (color & 0xFFFFFF) == 0;
      } else {
        const uint32_t v = load_pixel(xr + uint64_t{x} * bytes, bytes > 3 ? 3 : bytes);
        if (xor_bpp == 32 && alpha) {
          color = (uint32_t{xr[uint64_t{x} * 4 + 3]} << 24) | v;
          out[uint64_t{y} * width + x] = and_bit && (color >> 24) == 0 ? 0 : color;
          continue;
        }
        color = to_argb(v, xor_bpp == 32 ? 24 : xor_bpp, palette);
        black = (color & 0xFFFFFF) == 0;
      }
      uint32_t result = color;
      if (and_bit) {
        if (black) result = 0;   // transparent
        else {
          result = kInvert;      // the screen inverted
          inverting = true;
        }
      }
      out[uint64_t{y} * width + x] = result;
    }
  }
  if (inverting) {
    // Inverting pixels become black, and the transparent pixels around them white, so the shape shows on any background.
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        uint32_t& p = out[uint64_t{y} * width + x];
        if (p != 0) continue;
        bool near = false;
        for (int32_t dy = -1; dy <= 1 && !near; ++dy)
          for (int32_t dx = -1; dx <= 1 && !near; ++dx) {
            const int64_t nx = int64_t{x} + dx, ny = int64_t{y} + dy;
            near = nx >= 0 && ny >= 0 && nx < width && ny < height && out[uint64_t(ny) * width + uint64_t(nx)] == kInvert;
          }
        if (near) p = 0x01FFFFFFu;   // (marked: white once the loop is done, so it does not spread)
      }
    for (uint32_t& p : out.first(uint64_t{width} * height)) p = p == kInvert ? 0xFF000000u : p == 0x01FFFFFFu ? 0xFFFFFFFFu : p;
  }
  return true;
}

}  // namespace network::remote::rdp
