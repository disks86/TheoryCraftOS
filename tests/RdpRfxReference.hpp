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

// Reference encoders for RemoteFX (MS-RDPRFX 3.1.8.1: RGB to YCbCr, the forward 5/3 wavelet transform, quantization, LL3's differential
// coding, RLGR1 and RLGR3, and the message stream) and NSCodec (MS-RDPNSC 3.1.8: RGB to YCoCg, colour loss, chroma subsampling and the
// run-length coding), written for the tests from the specifications. Used by RdpRfxTest and by the fake server of RdpTest.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <vector>

namespace rfxref {

using Bytes = std::vector<uint8_t>;

inline void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
inline void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }

struct BitWriter {
  Bytes out;
  uint32_t acc = 0, n = 0;
  void put(uint32_t value, uint32_t bits) {
    for (uint32_t i = bits; i-- > 0;) {
      acc = (acc << 1) | ((value >> i) & 1);
      if (++n == 8) out.push_back(uint8_t(acc)), acc = 0, n = 0;
    }
  }
  void ones(uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) put(1, 1);
  }
  Bytes finish() {
    if (n) out.push_back(uint8_t(acc << (8 - n))), acc = 0, n = 0;
    return out;
  }
};

// --- RLGR (3.1.8.1.7) ------------------------------------------------------------------------------------------------------------------
inline Bytes rlgr_encode(bool rlgr3, const std::vector<int16_t>& in) {
  constexpr int kKpMax = 80, kLsGr = 3, kUpGr = 4, kDnGr = 6, kUqGr = 3, kDqGr = 3;
  auto update = [&](int& p, int d, int& k) {
    p += d;
    p = p < 0 ? 0 : (p > kKpMax ? kKpMax : p);
    k = p >> kLsGr;
  };
  BitWriter w;
  int k = 1, kp = 8, kr = 1, krp = 8;
  auto gr = [&](uint32_t value) {
    const uint32_t vk = value >> kr;
    w.ones(vk);
    w.put(0, 1);
    w.put(value & ((1u << kr) - 1), uint32_t(kr));
    if (vk == 0) update(krp, -2, kr);
    else if (vk != 1) update(krp, int(vk), kr);
  };
  auto two_ms = [](int v) { return uint32_t(v < 0 ? -2 * v - 1 : 2 * v); };
  size_t i = 0;
  while (i < in.size()) {
    if (k) {
      uint32_t zeros = 0;
      while (i < in.size() && in[i] == 0) ++zeros, ++i;
      if (i == in.size()) break;   // (the zeros up to the end are implied)
      while (zeros >= (1u << k)) {
        w.put(0, 1);
        zeros -= 1u << k;
        update(kp, kUpGr, k);
      }
      w.put(1, 1);
      w.put(zeros, uint32_t(k));
      const int v = in[i++];
      w.put(v < 0 ? 1 : 0, 1);
      gr(uint32_t(abs(v)) - 1);
      update(kp, -kDnGr, k);
    } else if (!rlgr3) {
      const uint32_t m = two_ms(in[i++]);
      gr(m);
      if (m == 0) update(kp, kUqGr, k);
      else update(kp, -kDqGr, k);
    } else {
      const uint32_t m1 = two_ms(in[i++]);
      const uint32_t m2 = i < in.size() ? two_ms(in[i++]) : 0;
      const uint32_t sum = m1 + m2;
      gr(sum);
      const uint32_t bits = sum ? 32 - uint32_t(__builtin_clz(sum)) : 0;
      w.put(m1, bits);
      if (m1 && m2) update(kp, -2 * kDqGr, k);
      else if (!m1 && !m2) update(kp, 2 * kUqGr, k);
    }
  }
  return w.finish();
}

// --- the forward transform (the exact inverse of the decoder's lifting) ---------------------------------------------------------------------
// One level on the block of side 2n at `c` (row after row): the bands HL, LH, HH, LL in its place.
inline void dwt_block(int16_t* c, uint32_t n) {
  const uint32_t t = 2 * n;
  std::vector<int> l(n * t), h(n * t);
  // Vertical: columns to L (n rows) and H (n rows).
  for (uint32_t x = 0; x < t; ++x)
    for (uint32_t i = 0; i < n; ++i) {
      const int e0 = c[(2 * i) * t + x], o = c[(2 * i + 1) * t + x], e2 = i + 1 < n ? c[(2 * i + 2) * t + x] : e0;
      h[i * t + x] = (o - ((e0 + e2) >> 1)) >> 1;
    }
  for (uint32_t x = 0; x < t; ++x)
    for (uint32_t i = 0; i < n; ++i) {
      const int hp = i ? h[(i - 1) * t + x] : h[x];
      l[i * t + x] = c[(2 * i) * t + x] + ((hp + h[i * t + x] + 1) >> 1);
    }
  // Horizontal: each row of L to LL and HL, each of H to LH and HH.
  std::vector<int16_t> out(4 * n * n);
  int16_t *hl = &out[0], *lh = &out[n * n], *hh = &out[2 * n * n], *ll = &out[3 * n * n];
  auto split = [&](const int* row, int16_t* low, int16_t* high) {
    std::vector<int> hi(n);
    for (uint32_t i = 0; i < n; ++i) {
      const int e0 = row[2 * i], o = row[2 * i + 1], e2 = i + 1 < n ? row[2 * i + 2] : e0;
      hi[i] = (o - ((e0 + e2) >> 1)) >> 1;
    }
    for (uint32_t i = 0; i < n; ++i) {
      const int hp = i ? hi[i - 1] : hi[0];
      low[i] = int16_t(row[2 * i] + ((hp + hi[i] + 1) >> 1));
      high[i] = int16_t(hi[i]);
    }
  };
  for (uint32_t y = 0; y < n; ++y) {
    split(&l[y * t], ll + y * n, hl + y * n);
    split(&h[y * t], lh + y * n, hh + y * n);
  }
  for (uint32_t i = 0; i < 4 * n * n; ++i) c[i] = out[i];
}

inline void dwt_2d(int16_t* c) {
  dwt_block(c, 32);
  dwt_block(c + 3072, 16);
  dwt_block(c + 3840, 8);
}

struct Quant {
  uint8_t ll3 = 6, lh3 = 6, hl3 = 6, hh3 = 6, lh2 = 7, hl2 = 7, hh2 = 8, lh1 = 8, hl1 = 8, hh1 = 9;
  Bytes bytes() const {
    return {uint8_t(ll3 | lh3 << 4), uint8_t(hl3 | hh3 << 4), uint8_t(lh2 | hl2 << 4), uint8_t(hh2 | lh1 << 4), uint8_t(hl1 | hh1 << 4)};
  }
};

inline void quantize(int16_t* c, const Quant& q) {
  auto band = [&](uint32_t start, uint32_t count, uint8_t value) {
    const int shift = value - 1;
    for (uint32_t i = start; i < start + count; ++i) {
      if (!shift) continue;
      const int v = c[i], half = 1 << (shift - 1);
      c[i] = int16_t(v >= 0 ? (v + half) >> shift : -((-v + half) >> shift));
    }
  };
  band(0, 1024, q.hl1), band(1024, 1024, q.lh1), band(2048, 1024, q.hh1);
  band(3072, 256, q.hl2), band(3328, 256, q.lh2), band(3584, 256, q.hh2);
  band(3840, 64, q.hl3), band(3904, 64, q.lh3), band(3968, 64, q.hh3), band(4032, 64, q.ll3);
}

// A 64 x 64 tile of 0xXXRRGGBB pixels to its three RLGR streams.
inline void encode_tile(const uint32_t* rgb, uint32_t pitch, bool rlgr3, const Quant& q, Bytes out[3]) {
  std::vector<int16_t> comp[3];
  for (auto& c : comp) c.resize(4096);
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < 64; ++x) {
      const uint32_t p = rgb[y * pitch + x];
      const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
      auto clamp = [](int v) { return int16_t(v < -4096 ? -4096 : (v > 4095 ? 4095 : v)); };
      comp[0][y * 64 + x] = clamp(((r * 9798 + g * 19235 + b * 3735) >> 10) - 4096);
      comp[1][y * 64 + x] = clamp((r * -5535 + g * -10868 + b * 16403) >> 10);
      comp[2][y * 64 + x] = clamp((r * 16377 + g * -13714 + b * -2663) >> 10);
    }
  for (int i = 0; i < 3; ++i) {
    int16_t* c = comp[i].data();
    dwt_2d(c);
    quantize(c, q);
    for (uint32_t j = 4095; j > 4032; --j) c[j] = int16_t(c[j] - c[j - 1]);
    out[i] = rlgr_encode(rlgr3, comp[i]);
  }
}

// --- the message stream (MS-RDPRFX 2.2.2) ------------------------------------------------------------------------------------------------
inline void block(Bytes& v, uint16_t type, const Bytes& body, bool channel = false, uint8_t channel_id = 0) {
  le16(v, type);
  le32(v, uint32_t(body.size() + 6 + (channel ? 2 : 0)));
  if (channel) v.push_back(1), v.push_back(channel_id);
  v.insert(v.end(), body.begin(), body.end());
}

// Sync, Codec Versions, Channels (one, width x height) and Context.
inline Bytes header(uint16_t width, uint16_t height, bool rlgr3) {
  Bytes v, b;
  le32(b, 0xCACCACCA), le16(b, 0x0100);
  block(v, 0xCCC0, b);
  b = {1, 1};
  le16(b, 0x0100);
  block(v, 0xCCC1, b);
  b = {1, 0};
  le16(b, width), le16(b, height);
  block(v, 0xCCC2, b);
  b = {0};
  le16(b, 64);
  le16(b, 0x02 | 1 << 3 | 1 << 5 | (rlgr3 ? 4 : 1) << 9 | 1 << 13);   // image mode, ICT, DWT 5/3, the entropy, scalar quantization
  block(v, 0xCCC3, b, true, 0xFF);
  return v;
}

struct Rect {
  uint16_t x, y, w, h;
};
struct Tile {
  uint16_t x_index, y_index;
  Bytes y, cb, cr;
  uint8_t qy = 0, qcb = 0, qcr = 0;
};

// Frame Begin, Region (rects), Tileset (tiles), Frame End.
inline Bytes frame(uint32_t index, const std::vector<Rect>& rects, const std::vector<Quant>& quants, const std::vector<Tile>& tiles, bool rlgr3) {
  Bytes v, b;
  le32(b, index), le16(b, 1);
  block(v, 0xCCC4, b, true);
  b = {1};
  le16(b, uint32_t(rects.size()));
  for (const Rect& r : rects) le16(b, r.x), le16(b, r.y), le16(b, r.w), le16(b, r.h);
  le16(b, 0xCAC1), le16(b, 1);
  block(v, 0xCCC6, b, true);
  Bytes tiles_data;
  for (const Tile& t : tiles) {
    Bytes tb = {t.qy, t.qcb, t.qcr};
    le16(tb, t.x_index), le16(tb, t.y_index), le16(tb, uint32_t(t.y.size())), le16(tb, uint32_t(t.cb.size())), le16(tb, uint32_t(t.cr.size()));
    tb.insert(tb.end(), t.y.begin(), t.y.end());
    tb.insert(tb.end(), t.cb.begin(), t.cb.end());
    tb.insert(tb.end(), t.cr.begin(), t.cr.end());
    block(tiles_data, 0xCAC3, tb);
  }
  b.clear();
  le16(b, 0xCAC2), le16(b, 0);
  le16(b, 1 | 1 << 4 | 1 << 6 | (rlgr3 ? 4 : 1) << 10 | 1 << 14);
  b.push_back(uint8_t(quants.size())), b.push_back(64);
  le16(b, uint32_t(tiles.size()));
  le32(b, uint32_t(tiles_data.size()));
  for (const Quant& q : quants) {
    const Bytes qb = q.bytes();
    b.insert(b.end(), qb.begin(), qb.end());
  }
  b.insert(b.end(), tiles_data.begin(), tiles_data.end());
  block(v, 0xCCC7, b, true);
  block(v, 0xCCC5, {}, true);
  return v;
}

// A whole picture (width x height of 0xXXRRGGBB, row after row) as the tiles that cover `rects`.
inline Bytes encode_picture(const std::vector<uint32_t>& rgb, uint16_t width, uint16_t height, const std::vector<Rect>& rects, bool rlgr3, bool with_header,
                            uint32_t frame_index = 0) {
  Quant q;
  std::vector<Tile> tiles;
  std::vector<uint32_t> tile(64 * 64);
  for (uint16_t ty = 0; ty * 64 < height; ++ty)
    for (uint16_t tx = 0; tx * 64 < width; ++tx) {
      bool covered = false;
      for (const Rect& r : rects) covered |= r.x < tx * 64 + 64 && r.x + r.w > tx * 64 && r.y < ty * 64 + 64 && r.y + r.h > ty * 64;
      if (!covered) continue;
      for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
          const uint32_t sx = tx * 64u + x < width ? tx * 64u + x : width - 1u, sy = ty * 64u + y < height ? ty * 64u + y : height - 1u;
          tile[y * 64 + x] = rgb[sy * width + sx];
        }
      Tile t;
      t.x_index = tx, t.y_index = ty;
      Bytes parts[3];
      encode_tile(tile.data(), 64, rlgr3, q, parts);
      t.y = parts[0], t.cb = parts[1], t.cr = parts[2];
      tiles.push_back(t);
    }
  Bytes v = with_header ? header(width, height, rlgr3) : Bytes();
  const Bytes f = frame(frame_index, rects, {q}, tiles, rlgr3);
  v.insert(v.end(), f.begin(), f.end());
  return v;
}

// --- NSCodec ---------------------------------------------------------------------------------------------------------------------------
inline Bytes nsc_rle(const Bytes& in) {
  Bytes out;
  const size_t size = in.size();
  size_t p = 0;
  while (size - p > 4) {
    if (size - p == 5) {
      out.push_back(in[p++]);
      continue;
    }
    size_t run = 1;
    while (p + run < size - 4 && in[p + run] == in[p]) ++run;
    if (run >= 2) {
      out.push_back(in[p]), out.push_back(in[p]);
      if (run - 2 < 0xFF) out.push_back(uint8_t(run - 2));
      else out.push_back(0xFF), le32(out, uint32_t(run));
      p += run;
    } else {
      out.push_back(in[p++]);
    }
  }
  out.insert(out.end(), in.end() - 4, in.end());
  return out;
}

// A picture (row after row, in the order the stream holds them) as an NSCODEC_BITMAP_STREAM.
inline Bytes nsc_encode(const std::vector<uint32_t>& rgb, uint32_t width, uint32_t height, uint8_t loss, bool subsample, bool use_rle = true,
                        bool empty_alpha = true) {
  const uint32_t rw = subsample ? (width + 7) & ~7u : width, rh = subsample ? (height + 1) & ~1u : height;
  Bytes planes[4];
  planes[0].resize(size_t(rw) * height);
  const uint32_t cw = subsample ? rw / 2 : width, ch = subsample ? rh / 2 : height;
  planes[1].resize(size_t(cw) * ch), planes[2].resize(size_t(cw) * ch);
  planes[3].assign(size_t(width) * height, 0xFF);
  std::vector<int> co(size_t(rw) * rh), cg(size_t(rw) * rh);
  for (uint32_t y = 0; y < rh; ++y)
    for (uint32_t x = 0; x < rw; ++x) {
      const uint32_t p = rgb[size_t(y < height ? y : height - 1) * width + (x < width ? x : width - 1)];
      const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
      if (y < height) planes[0][size_t(y) * rw + x] = uint8_t((r >> 2) + (g >> 1) + (b >> 2));
      co[size_t(y) * rw + x] = r - b;
      cg[size_t(y) * rw + x] = g - (r >> 1) - (b >> 1);
    }
  for (uint32_t y = 0; y < ch; ++y)
    for (uint32_t x = 0; x < cw; ++x) {
      int c1, c2;
      if (subsample) {
        const size_t a = size_t(2 * y) * rw + 2 * x;
        c1 = (co[a] + co[a + 1] + co[a + rw] + co[a + rw + 1]) >> 2;
        c2 = (cg[a] + cg[a + 1] + cg[a + rw] + cg[a + rw + 1]) >> 2;
      } else {
        c1 = co[size_t(y) * rw + x], c2 = cg[size_t(y) * rw + x];
      }
      planes[1][size_t(y) * cw + x] = uint8_t(c1 >> loss);
      planes[2][size_t(y) * cw + x] = uint8_t(c2 >> loss);
    }
  Bytes coded[4];
  for (int i = 0; i < 4; ++i) {
    if (i == 3 && empty_alpha) continue;   // (size 0: all 0xFF)
    coded[i] = planes[i];
    if (use_rle) {
      const Bytes rle = nsc_rle(planes[i]);
      if (rle.size() < planes[i].size()) coded[i] = rle;
    }
  }
  Bytes v;
  for (const Bytes& c : coded) le32(v, uint32_t(c.size()));
  v.push_back(loss), v.push_back(subsample ? 1 : 0), le16(v, 0);
  for (const Bytes& c : coded) v.insert(v.end(), c.begin(), c.end());
  return v;
}

}  // namespace rfxref
