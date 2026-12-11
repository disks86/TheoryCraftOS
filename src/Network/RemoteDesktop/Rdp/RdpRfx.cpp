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

#include "Network/RemoteDesktop/Rdp/RdpRfx.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace rfx {

namespace {

// Most significant bit first. Past the end the stream reads as zeros; `overrun()` says how many such bits were taken.
class Bits {
 public:
  explicit Bits(ConstByteView in) : in_(in) { refill(); }
  uint64_t left() const { return in_.size() * 8 > taken_ ? in_.size() * 8 - taken_ : 0; }
  bool overrun() const { return taken_ > in_.size() * 8 + 32; }   // (well past the end: a code that never ends)
  // The next `n` (at most 32) bits.
  uint32_t get(uint32_t n) {
    if (n == 0) return 0;
    if (count_ < n) refill();
    const uint32_t v = static_cast<uint32_t>(acc_ >> (64 - n));
    acc_ <<= n;
    count_ -= n;
    taken_ += n;
    return v;
  }
  // The 1 bits before the next 0, the 0 taken too. A unary code may be long (a large value while the parameter is small), but one longer than
  // any pair of 16-bit values needs, or one running past the end, is corrupt: it counts as kTooLong.
  uint32_t ones() {
    uint32_t n = 0;
    for (;;) {
      if (count_ < 32) refill();
      const uint64_t inverted = ~acc_;
      const uint32_t run = inverted ? static_cast<uint32_t>(__builtin_clzll(inverted)) : 64;
      if (run < count_) {
        consume(run + 1);
        return n + run;
      }
      n += count_;
      taken_ += count_;
      acc_ = 0;
      count_ = 0;
      if (n >= kTooLong || overrun()) return kTooLong;
    }
  }
  // The 0 bits before the next 1, the 1 taken too; stops (returning the zeros so far) at the end of the data.
  uint32_t zeros(bool* ended) {
    uint32_t n = 0;
    for (;;) {
      if (count_ < 32) refill();
      if (acc_) {
        const uint32_t run = static_cast<uint32_t>(__builtin_clzll(acc_));
        if (run < count_) {
          consume(run + 1);
          *ended = false;
          return n + run;
        }
      }
      const uint32_t real = static_cast<uint32_t>(left() < count_ ? left() : count_);
      n += real;
      taken_ += real;
      acc_ = 0;
      count_ = 0;
      if (left() == 0) {
        *ended = true;
        return n;
      }
    }
  }

 public:
  static constexpr uint32_t kTooLong = 0x20000;

 private:
  void consume(uint32_t n) {   // (n at most count_, and count_ at most 64)
    acc_ = n < 64 ? acc_ << n : 0;
    count_ -= n;
    taken_ += n;
  }
  void refill() {
    while (count_ <= 56) {
      uint8_t b = 0;
      (void)in_.try_get(next_++, &b);
      acc_ |= uint64_t{b} << (56 - count_);
      count_ += 8;
    }
  }
  ConstByteView in_;
  uint64_t acc_ = 0, next_ = 0, taken_ = 0;
  uint32_t count_ = 0;
};

constexpr int32_t kKpMax = 80, kLsGr = 3, kUpGr = 4, kDnGr = 6, kUqGr = 3, kDqGr = 3;

inline void update(int32_t* param, int32_t delta, int32_t* k) {
  int32_t p = *param + delta;
  p = p < 0 ? 0 : p;
  p = p > kKpMax ? kKpMax : p;
  *param = p;
  *k = p >> kLsGr;
}

// The Golomb-Rice code with its adaptive parameter.
inline bool gr_code(Bits& bits, int32_t* krp, int32_t* kr, uint32_t* out) {
  const uint32_t vk = bits.ones();
  if (vk >= Bits::kTooLong) [[unlikely]] return false;
  const uint64_t mag = (uint64_t{vk} << *kr) | bits.get(static_cast<uint32_t>(*kr));
  if (vk == 0) update(krp, -2, kr);
  else if (vk != 1) update(krp, static_cast<int32_t>(vk), kr);
  if (mag > 0x1FFFE) [[unlikely]] return false;   // (RLGR3's sum of two 16-bit magnitudes at most)
  *out = static_cast<uint32_t>(mag);
  return true;
}

inline int32_t from_2mag_sign(uint32_t two_ms) {
  return (two_ms & 1) ? -static_cast<int32_t>((two_ms + 1) >> 1) : static_cast<int32_t>(two_ms >> 1);
}

}  // namespace

bool parse_quant(ConstByteView five, Quant* out) {
  if (five.size() < 5) [[unlikely]] return false;
  uint8_t n[10];
  for (uint32_t i = 0; i < 5; ++i) {
    n[2 * i] = five[i] & 0x0F;
    n[2 * i + 1] = five[i] >> 4;
  }
  for (uint8_t v : n)
    if (v == 0) [[unlikely]] return false;
  *out = Quant{n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7], n[8], n[9]};
  return true;
}

bool rlgr_decode(Entropy mode, ConstByteView in, ArrayView<int16_t> out) {
  out.fill(0);
  Bits bits(in);
  int32_t k = 1, kp = 1 << kLsGr, kr = 1, krp = 1 << kLsGr;
  const uint64_t size = out.size();
  uint64_t at = 0;
  auto put = [&](int32_t value) -> bool {
    if (value < -32768 || value > 32767) [[unlikely]] return false;
    if (at < size) out[at] = static_cast<int16_t>(value);
    ++at;
    return true;
  };
  while (at < size && bits.left() > 0) {
    if (k) {
      // Run-length mode: each 0 is a run of 2^k zeros; after the 1, k bits more of the run, the sign, and the value's magnitude - 1.
      bool ended = false;
      for (;;) {
        // (one 0 at a time: k changes after each)
        if (bits.left() == 0) {
          ended = true;
          break;
        }
        if (bits.get(1)) break;
        at += uint64_t{1} << k;
        update(&kp, kUpGr, &k);
        if (at >= size) break;
      }
      if (ended || at >= size) break;
      at += bits.get(static_cast<uint32_t>(k));
      const uint32_t sign = bits.get(1);
      uint32_t mag = 0;
      if (!gr_code(bits, &krp, &kr, &mag)) [[unlikely]] return false;
      const int32_t value = static_cast<int32_t>(mag) + 1;
      if (at > size) [[unlikely]] return false;
      if (!put(sign ? -value : value)) [[unlikely]] return false;
      update(&kp, -kDnGr, &k);
    } else {
      uint32_t mag = 0;
      if (!gr_code(bits, &krp, &kr, &mag)) [[unlikely]] return false;
      if (mode == Entropy::Rlgr1) {
        if (mag == 0) {
          if (!put(0)) [[unlikely]] return false;
          update(&kp, kUqGr, &k);
        } else {
          if (!put(from_2mag_sign(mag))) [[unlikely]] return false;
          update(&kp, -kDqGr, &k);
        }
      } else {
        // RLGR3: the code holds the sum of two magnitudes; the first follows in as many bits as the sum needs.
        const uint32_t n = mag ? 32 - static_cast<uint32_t>(__builtin_clz(mag)) : 0;
        const uint32_t val1 = bits.get(n);
        if (val1 > mag) [[unlikely]] return false;
        const uint32_t val2 = mag - val1;
        if (val1 && val2) update(&kp, -2 * kDqGr, &k);
        else if (!val1 && !val2) update(&kp, 2 * kUqGr, &k);
        if (!put(from_2mag_sign(val1)) || !put(from_2mag_sign(val2))) [[unlikely]] return false;
      }
    }
    if (bits.overrun()) [[unlikely]] return false;
  }
  // (A run of zeros may reach past the end: an encoder ends the last run with whole 2^k pieces.)
  return !bits.overrun();
}

void differential_decode(ArrayView<int16_t> band) {
  for (uint64_t i = 1; i < band.size(); ++i) band[i] = static_cast<int16_t>(band[i] + band[i - 1]);
}

void dequantize(ArrayView<int16_t> c, const Quant& q) {
  auto band = [&](uint32_t start, uint32_t count, uint8_t value) {
    const uint32_t shift = value - 1u;
    for (int16_t& v : c.subview(start, count)) v = static_cast<int16_t>(static_cast<uint16_t>(v) << shift);
  };
  band(kHl1, 1024, q.hl1), band(kLh1, 1024, q.lh1), band(kHh1, 1024, q.hh1);
  band(kHl2, 256, q.hl2), band(kLh2, 256, q.lh2), band(kHh2, 256, q.hh2);
  band(kHl3, 64, q.hl3), band(kLh3, 64, q.lh3), band(kHh3, 64, q.hh3), band(kLl3, 64, q.ll3);
}

namespace {

// One level: the four bands of side `n` (HL, LH, HH, LL in that order at `buffer`) to a block of side 2n in their place.
void idwt_block(ArrayView<int16_t> buffer, ArrayView<int16_t> idwt, uint32_t n) {
  const uint32_t band = n * n, total = 2 * n;
  ArrayView<const int16_t> hl = buffer.subview(0, band), lh = buffer.subview(band, band), hh = buffer.subview(2 * band, band),
                           ll = buffer.subview(3 * band, band);
  // Horizontal: L (from LL and HL) in the first half of `idwt`, H (from LH and HH) in the second, each n rows of 2n.
  ArrayView<int16_t> l_dst = idwt.subview(0, 2 * band), h_dst = idwt.subview(2 * band, 2 * band);
  for (uint32_t y = 0; y < n; ++y) {
    ArrayView<const int16_t> ll_row = ll.subview(y * n, n), hl_row = hl.subview(y * n, n), lh_row = lh.subview(y * n, n), hh_row = hh.subview(y * n, n);
    ArrayView<int16_t> l_row = l_dst.subview(y * total, total), h_row = h_dst.subview(y * total, total);
    l_row[0] = static_cast<int16_t>(ll_row[0] - ((hl_row[0] + hl_row[0] + 1) >> 1));
    h_row[0] = static_cast<int16_t>(lh_row[0] - ((hh_row[0] + hh_row[0] + 1) >> 1));
    for (uint32_t i = 1; i < n; ++i) {
      l_row[2 * i] = static_cast<int16_t>(ll_row[i] - ((hl_row[i - 1] + hl_row[i] + 1) >> 1));
      h_row[2 * i] = static_cast<int16_t>(lh_row[i] - ((hh_row[i - 1] + hh_row[i] + 1) >> 1));
    }
    for (uint32_t i = 0; i + 1 < n; ++i) {
      l_row[2 * i + 1] = static_cast<int16_t>((hl_row[i] << 1) + ((l_row[2 * i] + l_row[2 * i + 2]) >> 1));
      h_row[2 * i + 1] = static_cast<int16_t>((hh_row[i] << 1) + ((h_row[2 * i] + h_row[2 * i + 2]) >> 1));
    }
    l_row[2 * n - 1] = static_cast<int16_t>((hl_row[n - 1] << 1) + l_row[2 * n - 2]);
    h_row[2 * n - 1] = static_cast<int16_t>((hh_row[n - 1] << 1) + h_row[2 * n - 2]);
  }
  // Vertical: rows of L and H to the 2n rows of the block (row by row, so each pass walks memory in order and vectorizes).
  ArrayView<int16_t> dst = buffer.subview(0, total * total);
  auto row = [&](ArrayView<int16_t> v, uint32_t r) { return v.subview(r * total, total); };
  {
    ArrayView<const int16_t> l0 = row(l_dst, 0), h0 = row(h_dst, 0);
    ArrayView<int16_t> d0 = row(dst, 0);
    for (uint32_t x = 0; x < total; ++x) d0[x] = static_cast<int16_t>(l0[x] - ((h0[x] * 2 + 1) >> 1));
  }
  for (uint32_t i = 1; i < n; ++i) {
    ArrayView<const int16_t> l = row(l_dst, i), h = row(h_dst, i), hp = row(h_dst, i - 1);
    ArrayView<int16_t> even = row(dst, 2 * i);
    for (uint32_t x = 0; x < total; ++x) even[x] = static_cast<int16_t>(l[x] - ((hp[x] + h[x] + 1) >> 1));
  }
  for (uint32_t i = 0; i + 1 < n; ++i) {
    ArrayView<const int16_t> h = row(h_dst, i), e0 = row(dst, 2 * i), e2 = row(dst, 2 * i + 2);
    ArrayView<int16_t> odd = row(dst, 2 * i + 1);
    for (uint32_t x = 0; x < total; ++x) odd[x] = static_cast<int16_t>((h[x] << 1) + ((e0[x] + e2[x]) >> 1));
  }
  {
    ArrayView<const int16_t> h = row(h_dst, n - 1), e = row(dst, 2 * n - 2);
    ArrayView<int16_t> odd = row(dst, 2 * n - 1);
    for (uint32_t x = 0; x < total; ++x) odd[x] = static_cast<int16_t>((h[x] << 1) + e[x]);
  }
}

}  // namespace

void idwt_2d(ArrayView<int16_t> c, ArrayView<int16_t> temp) {
  idwt_block(c.subview(kHl3, 256), temp, 8);
  idwt_block(c.subview(kHl2, 1024), temp, 16);
  idwt_block(c.subview(0, kTileCoefficients), temp, 32);
}

void ycbcr_to_rgb(ArrayView<const int16_t> y, ArrayView<const int16_t> cb, ArrayView<const int16_t> cr, ArrayView<uint32_t> out) {
  // (MS-RDPRFX 3.1.8.1.3 with 16 fractional bits, as Windows: then the 5 fractional bits of the 11.5 values go.)
  const uint64_t n = out.size() < y.size() ? out.size() : y.size();
  const ArrayView<const int16_t> yv = y.first(n), cbv = cb.first(n), crv = cr.first(n);
  const ArrayView<uint32_t> o = out.first(n);
  for (uint64_t i = 0; i < n; ++i) {
    // (Valid values are within the 11.5 range; damaged ones are held to it, so that the products fit 32 bits.)
    int32_t yy = yv[i], Cb = cbv[i], Cr = crv[i];
    yy = yy < -4096 ? -4096 : (yy > 4095 ? 4095 : yy);
    Cb = Cb < -4096 ? -4096 : (Cb > 4095 ? 4095 : Cb);
    Cr = Cr < -4096 ? -4096 : (Cr > 4095 ? 4095 : Cr);
    const int32_t Y = (yy + 4096) * 65536;
    int32_t r = ((Y + Cr * 91915) >> 16) >> 5;
    int32_t g = ((Y - Cb * 22526 - Cr * 46818) >> 16) >> 5;
    int32_t b = ((Y + Cb * 115992) >> 16) >> 5;
    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);
    o[i] = 0xFF000000u | static_cast<uint32_t>(r) << 16 | static_cast<uint32_t>(g) << 8 | static_cast<uint32_t>(b);
  }
}

bool decode_component(Entropy mode, ConstByteView in, const Quant& quant, ArrayView<int16_t> out, ArrayView<int16_t> temp) {
  if (out.size() < kTileCoefficients || temp.size() < kTileCoefficients) [[unlikely]] return false;
  ArrayView<int16_t> c = out.first(kTileCoefficients);
  if (!rlgr_decode(mode, in, c)) [[unlikely]] return false;
  differential_decode(c.subview(kLl3, 64));
  dequantize(c, quant);
  idwt_2d(c, temp.first(kTileCoefficients));
  return true;
}

bool decode_tile(Entropy mode, ConstByteView y, ConstByteView cb, ConstByteView cr, const Quant& qy, const Quant& qcb, const Quant& qcr, TileBuffers& b,
                 ArrayView<uint32_t> out) {
  if (out.size() < kTileCoefficients) [[unlikely]] return false;
  if (!decode_component(mode, y, qy, b.y, b.temp) || !decode_component(mode, cb, qcb, b.cb, b.temp) || !decode_component(mode, cr, qcr, b.cr, b.temp))
    [[unlikely]]
    return false;
  ycbcr_to_rgb(b.y, b.cb, b.cr, out.first(kTileCoefficients));
  return true;
}

}  // namespace rfx

// --- the message stream (MS-RDPRFX 2.2.2) --------------------------------------------------------------------------------------------------

namespace {
constexpr uint16_t kWbtSync = 0xCCC0, kWbtCodecVersions = 0xCCC1, kWbtChannels = 0xCCC2, kWbtContext = 0xCCC3, kWbtFrameBegin = 0xCCC4,
                   kWbtFrameEnd = 0xCCC5, kWbtRegion = 0xCCC6, kWbtExtension = 0xCCC7, kCbtRegion = 0xCAC1, kCbtTileset = 0xCAC2, kCbtTile = 0xCAC3;
constexpr uint32_t kSyncMagic = 0xCACCACCA;
constexpr uint32_t kMaxSide = 8192;
}  // namespace

RfxDecoder::RfxDecoder(allocators::IAllocator& allocator) : allocator_(allocator), rects_(allocator), quants_(allocator) {}

void RfxDecoder::reset() {
  synced_ = have_context_ = have_channels_ = have_versions_ = in_frame_ = have_region_ = false;
  width_ = height_ = 0;
  rects_.clear();
  quants_.clear();
}

RfxDecoder::Status RfxDecoder::decode(ConstByteView messages, Target& target, int32_t left, int32_t top, const Rect& clip, Rect* drawn) {
  *drawn = Rect();
  if (!buffers_) {
    buffers_ = UniquePointer<rfx::TileBuffers>::make(allocator_);
    if (!buffers_) [[unlikely]] return Status::OutOfMemory;
  }
  ByteReader r(messages);
  while (!r.at_end()) {
    const uint16_t type = r.le16();
    const uint32_t length = r.le32();
    if (!r.ok() || length < 6 || length - 6 > r.remaining()) [[unlikely]] return Status::Corrupt;
    ByteReader b(r.take(length - 6));
    const bool channel_block = type >= kWbtContext && type <= kWbtExtension;
    if (channel_block) {
      const uint8_t codec = b.u8(), channel = b.u8();
      if (!b.ok() || codec != 1 || channel != (type == kWbtContext ? 0xFF : 0)) [[unlikely]] return Status::Corrupt;
      if (type != kWbtContext && !(synced_ && have_context_ && have_channels_)) [[unlikely]] return Status::Corrupt;   // (a frame before the header)
    }
    switch (type) {
      case kWbtSync:
        if (b.le32() != kSyncMagic || b.le16() != 0x0100 || !b.ok()) [[unlikely]] return Status::Corrupt;
        synced_ = true;
        break;
      case kWbtCodecVersions: {
        const uint8_t count = b.u8();
        bool found = false;
        for (uint8_t i = 0; i < count; ++i) {
          const uint8_t id = b.u8();
          const uint16_t version = b.le16();
          found |= id == 1 && version == 0x0100;
        }
        if (!b.ok() || !found) [[unlikely]] return Status::Corrupt;
        have_versions_ = true;
        break;
      }
      case kWbtChannels: {
        const uint8_t count = b.u8();
        bool found = false;
        for (uint8_t i = 0; i < count; ++i) {
          const uint8_t id = b.u8();
          const uint16_t w = b.le16(), h = b.le16();
          if (id == 0 && !found) {
            if (w == 0 || h == 0 || w > kMaxSide || h > kMaxSide) [[unlikely]] return Status::Corrupt;
            width_ = w, height_ = h, found = true;
          }
        }
        if (!b.ok() || !found) [[unlikely]] return Status::Corrupt;
        have_channels_ = true;
        break;
      }
      case kWbtContext: {
        b.u8();   // ctxId
        const uint16_t tile_size = b.le16(), properties = b.le16();
        if (!b.ok() || tile_size != 64) [[unlikely]] return Status::Corrupt;
        const uint32_t et = (properties >> 9) & 0x0F, xft = (properties >> 5) & 0x0F, cct = (properties >> 3) & 0x03, qt = (properties >> 13) & 0x03;
        if ((et != 1 && et != 4) || xft != 1 /* CLW_XFORM_DWT_53_A */ || cct != 1 /* CLW_COL_CONV_ICT */ || qt != 1 /* SCALAR_QUANTIZATION */) [[unlikely]]
          return Status::Corrupt;
        entropy_ = static_cast<rfx::Entropy>(et);
        have_context_ = true;
        break;
      }
      case kWbtFrameBegin:
        b.le32();   // frameIdx
        b.le16();   // numRegions
        if (!b.ok() || in_frame_) [[unlikely]] return Status::Corrupt;
        in_frame_ = true;
        have_region_ = false;
        break;
      case kWbtFrameEnd:
        if (!in_frame_) [[unlikely]] return Status::Corrupt;
        in_frame_ = false;
        break;
      case kWbtRegion: {
        if (!in_frame_) [[unlikely]] return Status::Corrupt;
        b.u8();   // regionFlags
        const uint16_t count = b.le16();
        rects_.clear();
        for (uint16_t i = 0; i < count; ++i) {
          const uint16_t x = b.le16(), y = b.le16(), w = b.le16(), h = b.le16();
          if (!b.ok()) [[unlikely]] return Status::Corrupt;
          if (!rects_.push_back(Rect{x, y, int32_t{x} + w, int32_t{y} + h})) [[unlikely]] return Status::OutOfMemory;
        }
        const uint16_t region_type = b.le16();
        b.le16();   // numTilesets
        if (!b.ok() || region_type != kCbtRegion) [[unlikely]] return Status::Corrupt;
        // No rectangles: the whole channel (as Windows and FreeRDP take it).
        if (count == 0 && !rects_.push_back(Rect{0, 0, width_, height_})) [[unlikely]] return Status::OutOfMemory;
        for (const Rect& rect : rects_) {
          Rect d{rect.left + left, rect.top + top, rect.right + left, rect.bottom + top};
          d.left = d.left > clip.left ? d.left : clip.left, d.top = d.top > clip.top ? d.top : clip.top;
          d.right = d.right < clip.right ? d.right : clip.right, d.bottom = d.bottom < clip.bottom ? d.bottom : clip.bottom;
          d.left = d.left > 0 ? d.left : 0, d.top = d.top > 0 ? d.top : 0;
          d.right = d.right < static_cast<int32_t>(target.width) ? d.right : static_cast<int32_t>(target.width);
          d.bottom = d.bottom < static_cast<int32_t>(target.height) ? d.bottom : static_cast<int32_t>(target.height);
          if (d.left >= d.right || d.top >= d.bottom) continue;
          if (drawn->left >= drawn->right) *drawn = d;
          else {
            drawn->left = d.left < drawn->left ? d.left : drawn->left, drawn->top = d.top < drawn->top ? d.top : drawn->top;
            drawn->right = d.right > drawn->right ? d.right : drawn->right, drawn->bottom = d.bottom > drawn->bottom ? d.bottom : drawn->bottom;
          }
        }
        have_region_ = true;
        break;
      }
      case kWbtExtension: {
        if (!in_frame_ || !have_region_) [[unlikely]] return Status::Corrupt;
        const Status s = tileset(b.rest(), target, left, top, clip);
        if (s != Status::Ok) [[unlikely]] return s;
        break;
      }
      default:
        return Status::Corrupt;
    }
  }
  return Status::Ok;
}

RfxDecoder::Status RfxDecoder::tileset(ConstByteView body, Target& target, int32_t left, int32_t top, const Rect& clip) {
  ByteReader b(body);
  const uint16_t subtype = b.le16();
  b.le16();   // idx
  const uint16_t properties = b.le16();
  const uint8_t num_quant = b.u8(), tile_size = b.u8();
  const uint16_t num_tiles = b.le16();
  const uint32_t tiles_size = b.le32();
  if (!b.ok() || subtype != kCbtTileset || tile_size != 64 || num_quant == 0) [[unlikely]] return Status::Corrupt;
  const uint32_t et = (properties >> 10) & 0x0F;
  if (et != 1 && et != 4) [[unlikely]] return Status::Corrupt;
  const rfx::Entropy mode = static_cast<rfx::Entropy>(et);
  quants_.clear();
  for (uint8_t i = 0; i < num_quant; ++i) {
    rfx::Quant q;
    if (!rfx::parse_quant(b.take(5), &q) || !b.ok()) [[unlikely]] return Status::Corrupt;
    if (!quants_.push_back(q)) [[unlikely]] return Status::OutOfMemory;
  }
  if (tiles_size > b.remaining()) [[unlikely]] return Status::Corrupt;
  ByteReader t(b.take(tiles_size));
  const bool valid_target = target.width && target.height && target.pixels.size() >= uint64_t{target.width} * target.height;
  for (uint16_t i = 0; i < num_tiles; ++i) {
    const uint16_t type = t.le16();
    const uint32_t length = t.le32();
    if (!t.ok() || type != kCbtTile || length < 19 || length - 6 > t.remaining()) [[unlikely]] return Status::Corrupt;
    ByteReader tile(t.take(length - 6));
    const uint8_t qy = tile.u8(), qcb = tile.u8(), qcr = tile.u8();
    const uint16_t x_index = tile.le16(), y_index = tile.le16();
    const uint16_t y_length = tile.le16(), cb_length = tile.le16(), cr_length = tile.le16();
    const ConstByteView y = tile.take(y_length), cb = tile.take(cb_length), cr = tile.take(cr_length);
    if (!tile.ok() || qy >= num_quant || qcb >= num_quant || qcr >= num_quant) [[unlikely]] return Status::Corrupt;
    if (!rfx::decode_tile(mode, y, cb, cr, quants_[qy], quants_[qcb], quants_[qcr], *buffers_, ArrayView<uint32_t>(tile_))) [[unlikely]]
      return Status::Corrupt;
    if (!valid_target) continue;
    // The tile clipped to each of the region's rectangles (and the command's rectangle, and the picture).
    const int32_t tx = int32_t{x_index} * 64, ty = int32_t{y_index} * 64;
    for (const Rect& rect : rects_) {
      int32_t x0 = tx > rect.left ? tx : rect.left, y0 = ty > rect.top ? ty : rect.top;
      int32_t x1 = tx + 64 < rect.right ? tx + 64 : rect.right, y1 = ty + 64 < rect.bottom ? ty + 64 : rect.bottom;
      x0 = x0 > clip.left - left ? x0 : clip.left - left, y0 = y0 > clip.top - top ? y0 : clip.top - top;
      x1 = x1 < clip.right - left ? x1 : clip.right - left, y1 = y1 < clip.bottom - top ? y1 : clip.bottom - top;
      x0 = x0 > -left ? x0 : -left, y0 = y0 > -top ? y0 : -top;
      x1 = x1 < static_cast<int32_t>(target.width) - left ? x1 : static_cast<int32_t>(target.width) - left;
      y1 = y1 < static_cast<int32_t>(target.height) - top ? y1 : static_cast<int32_t>(target.height) - top;
      if (x0 >= x1 || y0 >= y1) continue;
      const uint32_t w = static_cast<uint32_t>(x1 - x0);
      for (int32_t yy = y0; yy < y1; ++yy) {
        const ArrayView<const uint32_t> src = ArrayView<const uint32_t>(tile_).subview(static_cast<uint64_t>(yy - ty) * 64 + static_cast<uint64_t>(x0 - tx), w);
        (void)target.pixels.subview(static_cast<uint64_t>(yy + top) * target.width + static_cast<uint64_t>(x0 + left), w).copy_from(src);
      }
    }
  }
  return Status::Ok;
}

}  // namespace network::remote::rdp
