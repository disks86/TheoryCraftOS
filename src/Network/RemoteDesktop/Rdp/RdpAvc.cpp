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

// AVC420, AVC444 and AVC444v2 (MS-RDPEGFX 2.2.4.4 to 2.2.4.6, 3.3.8.3), the alpha codec (2.2.4.3) and uncompressed pictures. See
// Rdp/RdpGfxCodecs.hpp.
//
// The server's H.264 pictures cover the whole surface (its size rounded up to macroblocks); the metablock's rectangles say which parts of
// the surface the picture changed. AVC444 sends a 4:4:4 picture as two 4:2:0 pictures of one H.264 stream, a luma picture (the picture's own
// 4:2:0 form) and a chroma picture holding the chroma samples 4:2:0 leaves out; either may come alone (LC 1: luma only, LC 2: chroma only),
// and the 4:4:4 picture kept here is updated with what came.

#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGfxCodecs.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp::gfx {

namespace {

inline uint32_t clip8(int32_t v) { return static_cast<uint32_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

// A plane of a decoded picture as a view. The decoder's picture buffers hold `stride` bytes for each of the plane's rows (and more for the
// padding), and stay valid until the decoder's next call, which happens only after the caller is done with the view.
ConstByteView plane_view(const hardware::VideoFrame& frame, uint32_t index, uint32_t rows) {
  return ConstByteView(frame.plane[index], uint64_t{frame.stride[index]} * rows);
}

// The rectangle clipped to w x h, made even on every side when `even` (the chroma of 4:2:0 covers 2 x 2 pixels). False if nothing is left.
bool clip_to(const Rect& in, uint32_t w, uint32_t h, bool even, Rect* out) {
  int64_t left = in.left < 0 ? 0 : in.left, top = in.top < 0 ? 0 : in.top;
  int64_t right = in.right < int64_t{w} ? in.right : int64_t{w}, bottom = in.bottom < int64_t{h} ? in.bottom : int64_t{h};
  if (even) {
    left &= ~int64_t{1}, top &= ~int64_t{1};
    right = (right + 1) & ~int64_t{1}, bottom = (bottom + 1) & ~int64_t{1};
    right = right < int64_t{w} ? right : int64_t{w}, bottom = bottom < int64_t{h} ? bottom : int64_t{h};
  }
  if (left >= right || top >= bottom) return false;
  *out = Rect{static_cast<int32_t>(left), static_cast<int32_t>(top), static_cast<int32_t>(right), static_cast<int32_t>(bottom)};
  return true;
}

void grow(Rect* box, const Rect& r) {
  if (box->left == box->right) {
    *box = r;
    return;
  }
  box->left = box->left < r.left ? box->left : r.left;
  box->top = box->top < r.top ? box->top : r.top;
  box->right = box->right > r.right ? box->right : r.right;
  box->bottom = box->bottom > r.bottom ? box->bottom : r.bottom;
}

}  // namespace

AvcDecoder::ColorMatrix AvcDecoder::color_matrix(bool signalled, uint8_t matrix_coefficients, bool full_range) {
  // Kr and Kb of each matrix (ITU-T H.264 Table E-5) in millionths; Kg = 1 - Kr - Kb.
  ColorMatrix m;
  if (!signalled) full_range = true, matrix_coefficients = 1;   // (MS-RDPEGFX 3.3.8.3: BT.709, full range)
  int64_t kr = 212600, kb = 72200;                               // BT.709 (1), and unspecified (2) or reserved
  switch (matrix_coefficients) {
    case 0: m.layout = ColorMatrix::kGbr; break;
    case 4: kr = 300000, kb = 110000; break;                     // FCC
    case 5:
    case 6: kr = 299000, kb = 114000; break;                     // BT.601 (BT.470 B/G, SMPTE 170M)
    case 7: kr = 212000, kb = 87000; break;                      // SMPTE 240M
    case 8: m.layout = ColorMatrix::kYcgco; break;
    case 9:
    case 10: kr = 262700, kb = 59300; break;                     // BT.2020
    default: break;
  }
  constexpr int64_t kOne = 1000000;
  auto fixed = [](int64_t num, int64_t den) { return static_cast<int32_t>((num * 65536 + den / 2) / den); };
  // Limited range: Y 16..235 and chroma 16..240 stretched to 0..255 (GBR: every component has the luma's range).
  m.y_offset = full_range ? 0 : 16;
  m.y_scale = full_range ? 65536 : fixed(255, 219);
  m.c_scale = full_range ? 65536 : fixed(255, m.layout == ColorMatrix::kGbr ? 219 : 224);
  const int64_t kg = kOne - kr - kb;
  m.rv = fixed(2 * (kOne - kr), kOne);
  m.bu = fixed(2 * (kOne - kb), kOne);
  m.gu = fixed(2 * kb * (kOne - kb), kg * kOne);
  m.gv = fixed(2 * kr * (kOne - kr), kg * kOne);
  return m;
}

uint32_t AvcDecoder::yuv_to_rgb(const ColorMatrix& m, int32_t y, int32_t u, int32_t v) {
  const int64_t yy = int64_t{y - m.y_offset} * m.y_scale;   // 16.16
  int64_t r, g, b;
  switch (m.layout) {
    case ColorMatrix::kGbr:   // (Y is G, Cb is B, Cr is R, each with the luma's offset)
      g = yy, b = int64_t{u - m.y_offset} * m.c_scale, r = int64_t{v - m.y_offset} * m.c_scale;
      break;
    case ColorMatrix::kYcgco: {
      const int64_t cg = int64_t{u - 128} * m.c_scale, co = int64_t{v - 128} * m.c_scale, t = yy - cg;
      g = yy + cg, b = t - co, r = t + co;
      break;
    }
    default: {
      const int64_t d = int64_t{u - 128} * m.c_scale, e = int64_t{v - 128} * m.c_scale;   // (16.16: the coefficients' products are 32.32)
      r = yy + ((m.rv * e) >> 16), g = yy - ((m.gu * d + m.gv * e) >> 16), b = yy + ((m.bu * d) >> 16);
      break;
    }
  }
  auto out = [](int64_t x) { return clip8(static_cast<int32_t>((x + 32768) >> 16)); };
  return 0xFF000000u | (out(r) << 16) | (out(g) << 8) | out(b);
}

struct AvcDecoder::Frame {
  uint32_t width = 0, height = 0;
  ConstByteView y, u, v;
  uint32_t y_stride = 0, c_stride = 0;
};

AvcDecoder::AvcDecoder(allocators::IAllocator& allocator)
    : allocator_(allocator), meta_(allocator), meta2_(allocator), y444_(allocator), u444_(allocator), v444_(allocator) {}

AvcDecoder::~AvcDecoder() = default;

bool AvcDecoder::parse_metablock(ConstByteView stream, Metablock* out) {
  // RFX_AVC420_METABLOCK (2.2.4.4.1): numRegionRects, the RDPGFX_RECT16s, a RDPGFX_H264_QUANT_QUALITY (qpVal, qualityVal) for each.
  out->rects.clear();
  out->quality.clear();
  ByteReader r(stream);
  const uint32_t count = r.le32();
  if (!r.ok() || count > kMaxRegionRects || uint64_t{count} * 10 > r.remaining()) [[unlikely]] return false;
  if (!out->rects.reserve(count) || !out->quality.reserve(count)) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    Rect rect;
    rect.left = r.le16();
    rect.top = r.le16();
    rect.right = r.le16();
    rect.bottom = r.le16();
    if (rect.right < rect.left || rect.bottom < rect.top || !out->rects.push_back(rect)) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t qp = r.u8(), quality = r.u8();
    if ((qp & 0x3F) > 51 || quality > 100 || !out->quality.push_back(static_cast<uint16_t>(qp | (quality << 8)))) [[unlikely]] return false;
  }
  if (!r.ok()) [[unlikely]] return false;
  out->bitstream = r.rest();
  return true;
}

Status AvcDecoder::decode_frame(ConstByteView bitstream, Frame* out) {
  if (!decoder_) {
    decoder_ = UniquePointer<hardware::H264Decoder>::make(allocator_, allocator_);
    if (!decoder_) [[unlikely]] return Status::OutOfMemory;
  }
  // Each picture is shown as soon as it is decoded (the server sends no pictures out of order): the decoder gives it up at once.
  if (!decoder_->decode(bitstream, 0)) [[unlikely]] return Status::Corrupt;
  decoder_->flush();
  hardware::VideoFrame frame;
  if (!decoder_->receive(&frame) || frame.format.width == 0 || frame.format.height == 0 || !frame.plane[0] || !frame.plane[1] || !frame.plane[2]) [[unlikely]]
    return Status::Corrupt;
  matrix_ = color_matrix(frame.video_signal_type, frame.matrix_coefficients, !frame.limited_range);
  out->width = frame.format.width;
  out->height = frame.format.height;
  out->y_stride = frame.stride[0];
  out->c_stride = frame.stride[1];
  if (frame.stride[1] != frame.stride[2] || out->y_stride < out->width || out->c_stride < (out->width + 1) / 2) [[unlikely]] return Status::Corrupt;
  out->y = plane_view(frame, 0, out->height);
  out->u = plane_view(frame, 1, (out->height + 1) / 2);
  out->v = plane_view(frame, 2, (out->height + 1) / 2);
  return Status::Ok;
}

Status AvcDecoder::decode_420(ConstByteView stream, Target& surface, Rect* drawn) {
  *drawn = Rect();
  if (!parse_metablock(stream, &meta_)) [[unlikely]] return Status::Corrupt;
  Frame f;
  if (const Status s = decode_frame(meta_.bitstream, &f); s != Status::Ok) [[unlikely]] return s;
  const uint32_t w = f.width < surface.width ? f.width : surface.width, h = f.height < surface.height ? f.height : surface.height;
  const ColorMatrix m = matrix_;
  for (const Rect& region : meta_.rects) {
    Rect rect;
    if (!clip_to(region, w, h, false, &rect)) continue;
    const uint32_t n = static_cast<uint32_t>(rect.right - rect.left);
    for (int32_t y = rect.top; y < rect.bottom; ++y) {
      ConstByteView ys = f.y.subview(uint64_t(y) * f.y_stride + uint32_t(rect.left), n);
      ConstByteView us = f.u.subview(uint64_t(y / 2) * f.c_stride), vs = f.v.subview(uint64_t(y / 2) * f.c_stride);
      ArrayView<uint32_t> out = surface.pixels.subview(uint64_t(y) * surface.width + uint32_t(rect.left), n);
      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t x = uint32_t(rect.left) + i;
        out[i] = yuv_to_rgb(m, ys[i], us[x / 2], vs[x / 2]);
      }
    }
    grow(drawn, rect);
  }
  return Status::Ok;
}

Status AvcDecoder::ensure_planes(uint32_t width, uint32_t height) {
  if (width == plane_width_ && height == plane_height_) return Status::Ok;
  const uint64_t count = uint64_t{width} * height;
  y444_.clear(), u444_.clear(), v444_.clear();
  plane_width_ = plane_height_ = 0;
  if (!y444_.resize(count) || !u444_.resize(count) || !v444_.resize(count)) [[unlikely]] return Status::OutOfMemory;
  y444_.view().fill(0);
  u444_.view().fill(128);
  v444_.view().fill(128);
  plane_width_ = width, plane_height_ = height;
  return Status::Ok;
}

Status AvcDecoder::decode_444(ConstByteView stream, bool v2, Target& surface, Rect* drawn) {
  *drawn = Rect();
  // RFX_AVC444_BITMAP_STREAM (2.2.4.5) / RFX_AVC444V2_BITMAP_STREAM (2.2.4.6): avc420EncodedBitstreamInfo (the first stream's size in bits 0
  // to 29, LC in bits 30 and 31), the first RFX_AVC420_BITMAP_STREAM, and with LC 0 the second.
  ByteReader r(stream);
  const uint32_t info = r.le32();
  const uint32_t first_size = info & 0x3FFFFFFFu, lc = info >> 30;
  const ConstByteView first = r.take(first_size);
  const ConstByteView second = r.rest();
  if (!r.ok() || lc == 3 || (lc != 0 && !second.empty())) [[unlikely]] return Status::Corrupt;
  const bool luma = lc != 2, chroma = lc != 1;
  if (luma && !parse_metablock(first, &meta_)) [[unlikely]] return Status::Corrupt;
  if (chroma && !parse_metablock(lc == 0 ? second : first, &meta2_)) [[unlikely]] return Status::Corrupt;
  if (!luma) meta_.rects.clear();
  if (!chroma) meta2_.rects.clear();

  Frame f;
  if (luma) {
    // The luma picture: Y as it is, and its chroma for all four pixels of each 2 x 2 block (the chroma picture refines three of them).
    if (const Status s = decode_frame(meta_.bitstream, &f); s != Status::Ok) [[unlikely]] return s;
    if (const Status s = ensure_planes(f.width, f.height); s != Status::Ok) [[unlikely]] return s;
    ArrayView<uint8_t> y444 = y444_.view(), u444 = u444_.view(), v444 = v444_.view();
    for (const Rect& region : meta_.rects) {
      Rect rect;
      if (!clip_to(region, plane_width_, plane_height_, true, &rect)) continue;
      const uint32_t n = static_cast<uint32_t>(rect.right - rect.left);
      for (int32_t y = rect.top; y < rect.bottom; ++y) {
        const uint64_t row = uint64_t(y) * plane_width_ + uint32_t(rect.left);
        (void)y444.subview(row, n).copy_from(f.y.subview(uint64_t(y) * f.y_stride + uint32_t(rect.left), n));
        ConstByteView us = f.u.subview(uint64_t(y / 2) * f.c_stride), vs = f.v.subview(uint64_t(y / 2) * f.c_stride);
        ArrayView<uint8_t> uo = u444.subview(row, n), vo = v444.subview(row, n);
        for (uint32_t i = 0; i < n; ++i) {
          const uint32_t x = (uint32_t(rect.left) + i) / 2;
          uo[i] = us[x];
          vo[i] = vs[x];
        }
      }
    }
  }
  if (chroma) {
    if (const Status s = decode_frame(meta2_.bitstream, &f); s != Status::Ok) [[unlikely]] return s;
    if (f.width != plane_width_ || f.height != plane_height_) {
      // (a chroma picture alone, of a size no luma picture had: it refines a picture that is not there)
      if (luma || plane_width_ != 0) [[unlikely]] return Status::Corrupt;
      if (const Status s = ensure_planes(f.width, f.height); s != Status::Ok) [[unlikely]] return s;
    }
    const uint32_t width = plane_width_, height = plane_height_;
    ArrayView<uint8_t> u444 = u444_.view(), v444 = v444_.view();
    for (const Rect& region : meta2_.rects) {
      Rect rect;
      if (!clip_to(region, width, height, true, &rect)) continue;
      for (int32_t y = rect.top; y < rect.bottom; ++y) {
        const uint64_t row = uint64_t(y) * width;
        if (!v2) {
          // Version 1 (3.3.8.3.1): the chroma picture's Y plane holds the odd rows of U and V, in groups of 8 rows (8 of U, then 8 of V,
          // for every 16 rows of the Y plane); its U and V planes hold the odd columns of the even rows.
          if (y & 1) {
            const uint32_t k = uint32_t(y) >> 1;
            const uint32_t u_row = (k / 8) * 16 + k % 8, v_row = u_row + 8;
            if (v_row >= f.height) continue;
            const uint32_t n = static_cast<uint32_t>(rect.right - rect.left);
            (void)u444.subview(row + uint32_t(rect.left), n).copy_from(f.y.subview(uint64_t(u_row) * f.y_stride + uint32_t(rect.left), n));
            (void)v444.subview(row + uint32_t(rect.left), n).copy_from(f.y.subview(uint64_t(v_row) * f.y_stride + uint32_t(rect.left), n));
          } else {
            ConstByteView us = f.u.subview(uint64_t(y / 2) * f.c_stride), vs = f.v.subview(uint64_t(y / 2) * f.c_stride);
            for (int32_t x = rect.left + 1; x < rect.right; x += 2) {
              u444[row + uint32_t(x)] = us[uint32_t(x) >> 1];
              v444[row + uint32_t(x)] = vs[uint32_t(x) >> 1];
            }
          }
        } else {
          // Version 2 (3.3.8.3.2): the Y plane's left half holds the odd columns of U, its right half those of V (every row); on the odd
          // rows, the U plane holds the columns 4k of U (left half) and V (right half), the V plane the columns 4k + 2.
          ConstByteView ys = f.y.subview(uint64_t(y) * f.y_stride);
          const uint32_t half = width / 2, quarter = width / 4;
          for (int32_t x = rect.left + 1; x < rect.right; x += 2) {
            u444[row + uint32_t(x)] = ys[uint32_t(x) >> 1];
            v444[row + uint32_t(x)] = ys[half + (uint32_t(x) >> 1)];
          }
          if (y & 1) {
            ConstByteView us = f.u.subview(uint64_t(y / 2) * f.c_stride), vs = f.v.subview(uint64_t(y / 2) * f.c_stride);
            for (int32_t x = rect.left; x < rect.right; x += 2) {
              const uint32_t col = uint32_t(x) >> 2;
              ConstByteView source = (x & 2) ? vs : us;
              u444[row + uint32_t(x)] = source[col];
              v444[row + uint32_t(x)] = source[quarter + col];
            }
          }
        }
      }
      // The even rows' even columns: the luma picture gave the average of each 2 x 2 block; the sample is what makes that average with the
      // other three, where it differs from the average by more than 30 (else the average is kept: the difference is the coding's noise).
      for (int32_t y = rect.top; y + 1 < rect.bottom; y += 2) {
        const uint64_t row = uint64_t(y) * width, next = row + width;
        for (int32_t x = rect.left; x + 1 < rect.right; x += 2) {
          const uint64_t at = row + uint32_t(x), below = next + uint32_t(x);
          const int32_t ua = u444[at], va = v444[at];
          const int32_t u = 4 * ua - u444[at + 1] - u444[below] - u444[below + 1];
          const int32_t v = 4 * va - v444[at + 1] - v444[below] - v444[below + 1];
          const int32_t du = u - ua, dv = v - va;
          u444[at] = static_cast<uint8_t>((du > 30) | (du < -30) ? clip8(u) : uint32_t(ua));
          v444[at] = static_cast<uint8_t>((dv > 30) | (dv < -30) ? clip8(v) : uint32_t(va));
        }
      }
    }
  }

  // The 4:4:4 picture to RGB where either picture changed it.
  const uint32_t w = plane_width_ < surface.width ? plane_width_ : surface.width, h = plane_height_ < surface.height ? plane_height_ : surface.height;
  ArrayView<const uint8_t> y444 = y444_.view(), u444 = u444_.view(), v444 = v444_.view();
  const ColorMatrix m = matrix_;
  const List<Rect>* sets[2] = {&meta_.rects, &meta2_.rects};
  for (const List<Rect>* rects : sets) {
    for (const Rect& region : *rects) {
      Rect rect;
      if (!clip_to(region, w, h, false, &rect)) continue;
      const uint32_t n = static_cast<uint32_t>(rect.right - rect.left);
      for (int32_t y = rect.top; y < rect.bottom; ++y) {
        const uint64_t row = uint64_t(y) * plane_width_ + uint32_t(rect.left);
        ArrayView<const uint8_t> ys = y444.subview(row, n), us = u444.subview(row, n), vs = v444.subview(row, n);
        ArrayView<uint32_t> out = surface.pixels.subview(uint64_t(y) * surface.width + uint32_t(rect.left), n);
        for (uint32_t i = 0; i < n; ++i) out[i] = yuv_to_rgb(m, ys[i], us[i], vs[i]);
      }
      grow(drawn, rect);
    }
  }
  return Status::Ok;
}

// --- alpha and uncompressed ---------------------------------------------------------------------------------------------------------------------

Status decode_alpha(ConstByteView data, Target& surface, const Rect& rect) {
  // ALPHA_CODEC_UNCOMPRESSED / _COMPRESSED (2.2.4.3): alphaSig "AL" (0x414C), compressed, then one byte per pixel or ALPHA_RLE_SEGMENTs (a value
  // and a run length of 1, 3 or 7 bytes) covering the rectangle exactly.
  if (!rect_inside(rect, surface.width, surface.height)) [[unlikely]] return Status::Corrupt;
  ByteReader r(data);
  const uint16_t signature = r.le16(), compressed = r.le16();
  if (!r.ok() || signature != 0x414C || compressed > 1) [[unlikely]] return Status::Corrupt;
  const uint32_t w = uint32_t(rect.right - rect.left), h = uint32_t(rect.bottom - rect.top);
  const uint64_t count = uint64_t{w} * h;
  uint64_t at = 0;
  auto set = [&](uint8_t alpha, uint64_t run) {
    while (run) {
      const uint64_t y = at / w, x = at % w;
      const uint64_t n = run < w - x ? run : w - x;
      for (uint32_t& p : surface.pixels.subview((uint64_t(rect.top) + y) * surface.width + uint32_t(rect.left) + x, n)) p = (p & 0x00FFFFFFu) | (uint32_t{alpha} << 24);
      at += n, run -= n;
    }
  };
  if (!compressed) {
    const ConstByteView alpha = r.take(count);
    if (!r.ok() || !r.at_end()) [[unlikely]] return Status::Corrupt;
    for (const uint8_t a : alpha) set(a, 1);
    return Status::Ok;
  }
  while (!r.at_end()) {
    const uint8_t alpha = r.u8();
    uint32_t run = r.u8();
    if (run == 0xFF) {
      run = r.le16();
      if (run == 0xFFFF) run = r.le32();
    }
    if (!r.ok() || run > count - at) [[unlikely]] return Status::Corrupt;
    set(alpha, run);
  }
  return at == count ? Status::Ok : Status::Corrupt;
}

Status decode_gfx_uncompressed(ConstByteView data, Target& surface, const Rect& rect, bool alpha) {
  if (!rect_inside(rect, surface.width, surface.height)) [[unlikely]] return Status::Corrupt;
  const uint32_t w = uint32_t(rect.right - rect.left), h = uint32_t(rect.bottom - rect.top);
  if (data.size() < uint64_t{w} * h * 4) [[unlikely]] return Status::Corrupt;
  const uint32_t opaque = alpha ? 0 : 0xFF000000u;
  for (uint32_t y = 0; y < h; ++y) {
    ConstByteView in = data.subview(uint64_t{y} * w * 4, uint64_t{w} * 4);
    ArrayView<uint32_t> out = surface.pixels.subview((uint64_t(rect.top) + y) * surface.width + uint32_t(rect.left), w);
    for (uint32_t x = 0; x < w; ++x)
      out[x] = (uint32_t{in[x * 4 + 3]} << 24 | uint32_t{in[x * 4 + 2]} << 16 | uint32_t{in[x * 4 + 1]} << 8 | in[x * 4]) | opaque;
  }
  return Status::Ok;
}

}  // namespace network::remote::rdp::gfx
