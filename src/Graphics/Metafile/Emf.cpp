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

// The EMF player (MS-EMF 2.3): every record type, drawn through the GDI device context of Gdi.hpp, with the EMF+ records of its comments
// played by the EMF+ player (dual and EMF+ only files: the EMF drawing records of a file with EMF+ are skipped, except those after an
// EmfPlusGetDC), and play_metafile(), which tells EMF from WMF.

#include "Graphics/Metafile/EmfPlusPlayer.hpp"
#include "Graphics/Metafile/Gdi.hpp"
#include "Graphics/Metafile/Metafile.hpp"
#include "Utility/Utf16.hpp"

namespace graphics::metafile {

// Wmf.cpp.
PlayStatus play_wmf(allocators::IAllocator& allocator, ConstByteView data, Canvas& canvas, TextEngine* text, const Matrix& to_device, const Mask* base_clip,
                    uint32_t depth);
bool wmf_size(ConstByteView data, MetafileFrame* frame);

namespace {

using gdi::Dc;
using gdi::Kind;
using gdi::Object;

constexpr uint32_t kEmfSignature = 0x464D4520, kEmfPlusComment = 0x2B464D45, kPublicComment = 0x43494447;

struct EmfHeader {
  int32_t bounds[4] = {};
  int32_t frame[4] = {};
  uint32_t bytes = 0, records = 0, handles = 0;
  double device_w = 0, device_h = 0, mm_w = 0, mm_h = 0;
};

bool parse_header(ConstByteView data, EmfHeader* h) {
  ByteReader r(data);
  const uint32_t type = r.le32(), size = r.le32();
  for (int32_t& v : h->bounds) v = static_cast<int32_t>(r.le32());
  for (int32_t& v : h->frame) v = static_cast<int32_t>(r.le32());
  const uint32_t signature = r.le32();
  (void)r.le32();   // Version
  h->bytes = r.le32(), h->records = r.le32();
  h->handles = r.le16();
  (void)r.le16();
  r.skip(12);   // nDescription, offDescription, nPalEntries
  h->device_w = static_cast<int32_t>(r.le32()), h->device_h = static_cast<int32_t>(r.le32());
  h->mm_w = static_cast<int32_t>(r.le32()), h->mm_h = static_cast<int32_t>(r.le32());
  if (!r.ok() || type != 1 || size < 88 || size > data.size() || signature != kEmfSignature) [[unlikely]] return false;
  if (!(h->device_w > 0) || !(h->device_h > 0) || !(h->mm_w > 0) || !(h->mm_h > 0)) [[unlikely]] return false;
  return true;
}

MetafileFrame frame_pixels(const EmfHeader& h) {
  // rclFrame is in 0.01 mm, inclusive.
  const double kx = h.device_w / (h.mm_w * 100), ky = h.device_h / (h.mm_h * 100);
  MetafileFrame f;
  f.x = h.frame[0] * kx, f.y = h.frame[1] * ky;
  f.width = (h.frame[2] - h.frame[0]) * kx, f.height = (h.frame[3] - h.frame[1]) * ky;
  if (!(f.width > 0) || !(f.height > 0)) {   // no frame: the bounds (inclusive device pixels)
    f.x = h.bounds[0], f.y = h.bounds[1];
    f.width = double(h.bounds[2]) - h.bounds[0] + 1, f.height = double(h.bounds[3]) - h.bounds[1] + 1;
  }
  return f;
}

// Windows-1252 to UTF-8 (EMR_EXTTEXTOUTA and the 8-bit forms).
bool append_cp1252(String* out, ConstByteView bytes) {
  static constexpr uint16_t k80[32] = {0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
                                       0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178};
  ByteBuffer units(out->allocator());
  for (uint8_t b : bytes) {
    const uint16_t u = (b >= 0x80 && b < 0xA0) ? k80[b - 0x80] : b;
    if (!units.put8(static_cast<uint8_t>(u & 0xFF)) || !units.put8(static_cast<uint8_t>(u >> 8))) [[unlikely]] return false;
  }
  return util::append_utf8_from_utf16le(out, units.view());
}

class EmfPlayer {
 public:
  EmfPlayer(allocators::IAllocator& allocator, Canvas& canvas, TextEngine* text, uint32_t depth)
      : allocator_(allocator), canvas_(canvas), text_(text), depth_(depth), dc_(allocator, canvas, text), points_(allocator), counts_(allocator) {}

  PlayStatus play(ConstByteView data, const Matrix& to_device, const Mask* base_clip) {
    EmfHeader h;
    if (!parse_header(data, &h)) [[unlikely]] return PlayStatus::Corrupt;
    const MetafileFrame f = frame_pixels(h);
    device_ = multiply(Matrix::translation(-f.x, -f.y), to_device);
    base_clip_ = base_clip;
    dpi_x_ = h.device_w / h.mm_w * 25.4, dpi_y_ = h.device_h / h.mm_h * 25.4;
    if (!dc_.begin(device_, h.device_w, h.device_h, h.mm_w, h.mm_h, base_clip, h.handles)) [[unlikely]] return PlayStatus::OutOfMemory;
    ByteReader r(data);
    PlayStatus status = PlayStatus::Ok;
    const auto note = [&](PlayStatus s) {
      if (s == PlayStatus::Ok) return;
      if (status == PlayStatus::Ok || s == PlayStatus::OutOfMemory) status = s;
    };
    while (r.remaining() >= 8) {
      const uint64_t start = r.position();
      const uint32_t type = r.le32(), size = r.le32();
      if (size < 8 || (size & 3) || size - 8 > r.remaining()) [[unlikely]] {
        note(PlayStatus::Corrupt);
        break;
      }
      r.skip(size - 8);
      const ConstByteView rec = data.subview(start, size);
      if (type == 0x0E) break;   // EMR_EOF
      // A file with EMF+ draws with its EMF+ records; its EMF drawing records only follow an EmfPlusGetDC.
      if (plus_ && plus_->seen_header() && !plus_->gdi_pending() && type != 0x46 && type != 0x01) continue;
      note(record(type, rec));
      if (status == PlayStatus::OutOfMemory) break;
      if (plus_ && plus_->ended()) plus_->clear_gdi_pending();
    }
    return status;
  }

 private:
  PlayStatus record(uint32_t type, ConstByteView rec);
  PlayStatus comment(ConstByteView rec);
  PlayStatus points(ByteReader& r, uint32_t count, bool small);
  PlayStatus poly(uint32_t type, ConstByteView rec, bool small);
  PlayStatus bitmap(uint32_t type, ConstByteView rec);
  PlayStatus text(uint32_t type, ConstByteView rec);
  PlayStatus emr_text(ConstByteView rec, uint64_t at, bool wide, uint32_t graphics_mode, uint64_t* size_out);
  bool dib(ConstByteView rec, uint32_t off_bmi, uint32_t cb_bmi, uint32_t off_bits, uint32_t cb_bits, uint32_t usage, bool alpha, Bitmap* out,
           uint32_t rows = 0, int32_t* height = nullptr);

  allocators::IAllocator& allocator_;
  Canvas& canvas_;
  TextEngine* text_;
  uint32_t depth_;
  Dc dc_;
  Matrix device_;
  const Mask* base_clip_ = nullptr;
  double dpi_x_ = 96, dpi_y_ = 96;
  UniquePointer<EmfPlusPlayer> plus_;
  List<PointF> points_;
  List<uint32_t> counts_;
};

PlayStatus EmfPlayer::points(ByteReader& r, uint32_t count, bool small) {
  points_.clear();
  if (uint64_t{count} * (small ? 4 : 8) > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
  if (!points_.reserve(count)) [[unlikely]] return PlayStatus::OutOfMemory;
  for (uint32_t i = 0; i < count; ++i) {
    PointF p;
    if (small) p = {double(int16_t(r.le16())), double(int16_t(r.le16()))};
    else p = {double(int32_t(r.le32())), double(int32_t(r.le32()))};
    if (!points_.push_back(p)) [[unlikely]] return PlayStatus::OutOfMemory;
  }
  return PlayStatus::Ok;
}

PlayStatus EmfPlayer::poly(uint32_t type, ConstByteView rec, bool small) {
  ByteReader r(rec.subview(8));
  r.skip(16);   // Bounds
  const uint32_t base = small ? type - 0x53 : type;   // the 16-bit records in the order of the 32-bit ones
  if (base == 7 || base == 8) {   // POLYPOLYLINE, POLYPOLYGON
    const uint32_t polys = r.le32(), count = r.le32();
    if (!r.ok() || uint64_t{polys} * 4 > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
    counts_.clear();
    uint64_t total = 0;
    for (uint32_t i = 0; i < polys; ++i) {
      const uint32_t n = r.le32();
      total += n;
      if (!counts_.push_back(n)) [[unlikely]] return PlayStatus::OutOfMemory;
    }
    if (total != count) [[unlikely]] return PlayStatus::Corrupt;
    const PlayStatus s = points(r, count, small);
    if (s != PlayStatus::Ok) [[unlikely]] return s;
    return base == 7 ? dc_.poly_polyline(points_.view(), counts_.view()) : dc_.poly_polygon(points_.view(), counts_.view());
  }
  const uint32_t count = r.le32();
  if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
  const PlayStatus s = points(r, count, small);
  if (s != PlayStatus::Ok) [[unlikely]] return s;
  switch (base) {
    case 2: return dc_.poly_bezier(points_.view(), false);
    case 3: return dc_.polygon(points_.view());
    case 4: return dc_.polyline(points_.view(), false);
    case 5: return dc_.poly_bezier(points_.view(), true);
    case 6: return dc_.polyline(points_.view(), true);
    default: return PlayStatus::Corrupt;
  }
}

bool EmfPlayer::dib(ConstByteView rec, uint32_t off_bmi, uint32_t cb_bmi, uint32_t off_bits, uint32_t cb_bits, uint32_t usage, bool alpha, Bitmap* out,
                    uint32_t rows, int32_t* height) {
  ConstByteView bmi, bits;
  if (!rec.try_subview(off_bmi, cb_bmi, &bmi) || !rec.try_subview(off_bits, cb_bits, &bits) || cb_bmi < 12) [[unlikely]] return false;
  if (height) {
    ByteReader h(bmi);
    const uint32_t size = h.le32();
    *height = size == 12 ? int32_t(int16_t((h.skip(2), h.le16()))) : (h.skip(4), int32_t(h.le32()));
  }
  return gdi::decode_dib(allocator_, bmi, bits, usage == 1, dc_.palette(), alpha, out, nullptr, rows);
}

PlayStatus EmfPlayer::bitmap(uint32_t type, ConstByteView rec) {
  ByteReader r(rec.subview(8));
  r.skip(16);   // Bounds
  Bitmap source(allocator_), mask(allocator_);
  if (type == 0x4C || type == 0x4D || type == 0x4E || type == 0x72 || type == 0x74) {
    const int32_t x = int32_t(r.le32()), y = int32_t(r.le32()), cx = int32_t(r.le32()), cy = int32_t(r.le32());
    const uint32_t op = r.le32();   // the ROP (ROP4 for MaskBlt), BLENDFUNCTION or the transparent colour
    const int32_t sx = int32_t(r.le32()), sy = int32_t(r.le32());
    Matrix xform;
    if (!emfplus::read_matrix(r, &xform)) [[unlikely]] return PlayStatus::Corrupt;
    (void)r.le32();   // BkColorSrc
    const uint32_t usage = r.le32(), off_bmi = r.le32(), cb_bmi = r.le32(), off_bits = r.le32(), cb_bits = r.le32();
    int32_t scx = cx, scy = cy;
    uint32_t mx = 0, my = 0, mask_usage = 0, moff_bmi = 0, mcb_bmi = 0, moff_bits = 0, mcb_bits = 0;
    if (type == 0x4E) {
      mx = r.le32(), my = r.le32(), mask_usage = r.le32(), moff_bmi = r.le32(), mcb_bmi = r.le32(), moff_bits = r.le32(), mcb_bits = r.le32();
    } else if (type != 0x4C) {
      scx = int32_t(r.le32()), scy = int32_t(r.le32());
    }
    if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
    const bool has_source = cb_bmi != 0;
    const bool alpha = type == 0x72 && ((op >> 24) & 1);
    if (has_source && !dib(rec, off_bmi, cb_bmi, off_bits, cb_bits, usage, alpha, &source)) [[unlikely]] return PlayStatus::Corrupt;
    // The source rectangle through the source DC's transform.
    const PointF s0 = xform.apply({double(sx), double(sy)}), s1 = xform.apply({double(sx) + scx, double(sy) + scy});
    const RectF src{s0.x, s0.y, s1.x - s0.x, s1.y - s0.y};
    const PointF dst[3] = {{double(x), double(y)}, {double(x) + cx, double(y)}, {double(x), double(y) + cy}};
    if (type == 0x72) return has_source ? dc_.alpha_blend(dst, source, src, op) : PlayStatus::Corrupt;
    if (type == 0x74) return has_source ? dc_.transparent_blit(dst, source, src, op) : PlayStatus::Corrupt;
    if (type == 0x4E && mcb_bmi) {
      if (!dib(rec, moff_bmi, mcb_bmi, moff_bits, mcb_bits, mask_usage, false, &mask)) [[unlikely]] return PlayStatus::Corrupt;
      return dc_.blit(dst, has_source ? &source : nullptr, src, op, &mask, PointF{double(mx), double(my)});
    }
    // (MaskBlt without a mask is the foreground ROP alone.)
    return dc_.blit(dst, has_source ? &source : nullptr, src, type == 0x4E ? (op & 0x00FF0000u) : op);
  }
  if (type == 0x4F) {   // PLGBLT
    PointF dst[3];
    for (PointF& p : dst) p = {double(int32_t(r.le32())), double(int32_t(r.le32()))};
    const int32_t sx = int32_t(r.le32()), sy = int32_t(r.le32()), scx = int32_t(r.le32()), scy = int32_t(r.le32());
    Matrix xform;
    if (!emfplus::read_matrix(r, &xform)) [[unlikely]] return PlayStatus::Corrupt;
    (void)r.le32();
    const uint32_t usage = r.le32(), off_bmi = r.le32(), cb_bmi = r.le32(), off_bits = r.le32(), cb_bits = r.le32();
    const uint32_t mx = r.le32(), my = r.le32(), mask_usage = r.le32(), moff_bmi = r.le32(), mcb_bmi = r.le32(), moff_bits = r.le32(),
                   mcb_bits = r.le32();
    if (!r.ok() || !cb_bmi || !dib(rec, off_bmi, cb_bmi, off_bits, cb_bits, usage, false, &source)) [[unlikely]] return PlayStatus::Corrupt;
    const PointF s0 = xform.apply({double(sx), double(sy)}), s1 = xform.apply({double(sx) + scx, double(sy) + scy});
    const RectF src{s0.x, s0.y, s1.x - s0.x, s1.y - s0.y};
    if (mcb_bmi) {
      if (!dib(rec, moff_bmi, mcb_bmi, moff_bits, mcb_bits, mask_usage, false, &mask)) [[unlikely]] return PlayStatus::Corrupt;
      return dc_.blit(dst, &source, src, 0xAACC0000u, &mask, PointF{double(mx), double(my)});   // SRCCOPY where the mask is set
    }
    return dc_.blit(dst, &source, src, 0x00CC0020u);
  }
  if (type == 0x50) {   // SETDIBITSTODEVICE
    const int32_t x = int32_t(r.le32()), y = int32_t(r.le32()), sx = int32_t(r.le32()), sy = int32_t(r.le32());
    const int32_t cx = int32_t(r.le32()), cy = int32_t(r.le32());
    const uint32_t off_bmi = r.le32(), cb_bmi = r.le32(), off_bits = r.le32(), cb_bits = r.le32(), usage = r.le32(), start = r.le32(), scans = r.le32();
    int32_t height = 0;
    if (!r.ok() || !dib(rec, off_bmi, cb_bmi, off_bits, cb_bits, usage, false, &source, scans, &height)) [[unlikely]] return PlayStatus::Corrupt;
    // The source rectangle in the rows that came: bottom-up DIBs count ySrc and the scans from the bottom.
    const double top = height > 0 ? double(start) + scans - sy - cy : double(sy) - start;
    return dc_.set_dibits(PointF{double(x), double(y)}, source, RectF{double(sx), top, double(cx), double(cy)});
  }
  if (type == 0x51) {   // STRETCHDIBITS
    const int32_t x = int32_t(r.le32()), y = int32_t(r.le32()), sx = int32_t(r.le32()), sy = int32_t(r.le32());
    const int32_t scx = int32_t(r.le32()), scy = int32_t(r.le32());
    const uint32_t off_bmi = r.le32(), cb_bmi = r.le32(), off_bits = r.le32(), cb_bits = r.le32(), usage = r.le32(), rop = r.le32();
    const int32_t cx = int32_t(r.le32()), cy = int32_t(r.le32());
    int32_t height = 0;
    if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
    const bool has_source = cb_bmi != 0;
    if (has_source && !dib(rec, off_bmi, cb_bmi, off_bits, cb_bits, usage, false, &source, 0, &height)) [[unlikely]] return PlayStatus::Corrupt;
    const double h = height < 0 ? -double(height) : height;
    const double top = height > 0 ? h - sy - scy : sy;
    const PointF dst[3] = {{double(x), double(y)}, {double(x) + cx, double(y)}, {double(x), double(y) + cy}};
    return dc_.blit(dst, has_source ? &source : nullptr, RectF{double(sx), top, double(scx), double(scy)}, rop);
  }
  return PlayStatus::Corrupt;
}

PlayStatus EmfPlayer::emr_text(ConstByteView rec, uint64_t at, bool wide, uint32_t graphics_mode, uint64_t* size_out) {
  ByteReader r(rec.subview(at < rec.size() ? at : rec.size()));
  const PointF ref{double(int32_t(r.le32())), double(int32_t(r.le32()))};
  const uint32_t chars = r.le32(), off_string = r.le32(), options = r.le32();
  double rect[4] = {0, 0, 0, 0};
  bool has_rect = !(options & 0x100);   // ETO_NO_RECT
  if (has_rect)
    for (double& v : rect) v = int32_t(r.le32());
  const uint32_t off_dx = r.le32();
  if (!r.ok() || chars > (1u << 20)) [[unlikely]] return PlayStatus::Corrupt;
  *size_out = r.position();
  ConstByteView str;
  if (!rec.try_subview(off_string, uint64_t{chars} * (wide ? 2 : 1), &str)) [[unlikely]] return PlayStatus::Corrupt;
  const bool pdy = options & 0x2000;
  List<double> dx(allocator_), dy(allocator_);
  if (off_dx != 0 && chars) {
    ConstByteView dxs;
    if (!rec.try_subview(off_dx, uint64_t{chars} * (pdy ? 8 : 4), &dxs)) [[unlikely]] return PlayStatus::Corrupt;
    ByteReader d(dxs);
    for (uint32_t i = 0; i < chars; ++i) {
      if (!dx.push_back(int32_t(d.le32()))) [[unlikely]] return PlayStatus::OutOfMemory;
      if (pdy && !dy.push_back(int32_t(d.le32()))) [[unlikely]] return PlayStatus::OutOfMemory;
    }
  }
  String utf8(allocator_);
  List<uint16_t> glyphs(allocator_);
  const bool glyph_index = options & 0x10;   // ETO_GLYPH_INDEX
  if (glyph_index) {
    for (uint32_t i = 0; i < chars; ++i)
      if (!glyphs.push_back(wide ? uint16_t(str[2 * i] | str[2 * i + 1] << 8) : str[i])) [[unlikely]] return PlayStatus::OutOfMemory;
  } else if (!(wide ? util::append_utf8_from_utf16le(&utf8, str) : append_cp1252(&utf8, str))) [[unlikely]] {
    return PlayStatus::OutOfMemory;
  }
  const uint32_t saved_mode = dc_.graphics_mode();
  if (graphics_mode == 1 || graphics_mode == 2) dc_.set_graphics_mode(graphics_mode);
  const PlayStatus s = dc_.text_out(ref, utf8.view(), dx.view(), dy.view(), options, has_rect ? rect : nullptr, glyph_index, glyphs.view());
  dc_.set_graphics_mode(saved_mode);
  return s;
}

PlayStatus EmfPlayer::text(uint32_t type, ConstByteView rec) {
  ByteReader r(rec.subview(8));
  if (type == 0x6C) {   // SMALLTEXTOUT
    const PointF at{double(int32_t(r.le32())), double(int32_t(r.le32()))};
    const uint32_t chars = r.le32(), options = r.le32(), mode = r.le32();
    r.skip(8);   // exScale, eyScale
    double rect[4] = {0, 0, 0, 0};
    const bool has_rect = !(options & 0x100);
    if (has_rect)
      for (double& v : rect) v = int32_t(r.le32());
    const bool small = options & 0x200;   // ETO_SMALL_CHARS: 8-bit characters
    const ConstByteView str = r.take(uint64_t{chars} * (small ? 1 : 2));
    if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
    String utf8(allocator_);
    List<uint16_t> glyphs(allocator_);
    const bool glyph_index = options & 0x10;
    if (glyph_index) {
      for (uint32_t i = 0; i < chars; ++i)
        if (!glyphs.push_back(small ? str[i] : uint16_t(str[2 * i] | str[2 * i + 1] << 8))) [[unlikely]] return PlayStatus::OutOfMemory;
    } else if (!(small ? append_cp1252(&utf8, str) : util::append_utf8_from_utf16le(&utf8, str))) [[unlikely]] {
      return PlayStatus::OutOfMemory;
    }
    const uint32_t saved_mode = dc_.graphics_mode();
    if (mode == 1 || mode == 2) dc_.set_graphics_mode(mode);
    const PlayStatus s = dc_.text_out(at, utf8.view(), {}, {}, options, has_rect ? rect : nullptr, glyph_index, glyphs.view());
    dc_.set_graphics_mode(saved_mode);
    return s;
  }
  r.skip(16);   // Bounds
  const uint32_t mode = r.le32();
  r.skip(8);
  if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
  const bool wide = type == 0x54 || type == 0x61;
  uint64_t size = 0;
  if (type == 0x53 || type == 0x54) return emr_text(rec, 8 + 28, wide, mode, &size);
  const uint32_t strings = r.le32();
  if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
  uint64_t at = 8 + 32;
  for (uint32_t i = 0; i < strings; ++i) {
    const PlayStatus s = emr_text(rec, at, wide, mode, &size);
    if (s != PlayStatus::Ok) [[unlikely]] return s;
    at += size;
  }
  return PlayStatus::Ok;
}

PlayStatus EmfPlayer::comment(ConstByteView rec) {
  ByteReader r(rec.subview(8));
  const uint32_t size = r.le32();
  if (!r.ok() || size > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
  const ConstByteView data = r.take(size);
  ByteReader d(data);
  const uint32_t ident = d.le32();
  if (!d.ok()) return PlayStatus::Ok;   // (a comment too short to have an identifier: private data)
  if (ident == kEmfPlusComment) {
    if (!plus_) {
      plus_ = UniquePointer<EmfPlusPlayer>::make(allocator_, allocator_, canvas_, text_, depth_);
      if (!plus_) [[unlikely]] return PlayStatus::OutOfMemory;
      plus_->begin(device_, dpi_x_, dpi_y_, base_clip_);
    }
    return plus_->records(d.rest());
  }
  if (ident == kPublicComment) {
    const uint32_t kind = d.le32();
    if (!d.ok()) [[unlikely]] return PlayStatus::Corrupt;
    if (kind == 0x40000004) {   // EMR_COMMENT_MULTIFORMATS: draw its first EMF
      const int32_t l = int32_t(d.le32()), t = int32_t(d.le32()), rr = int32_t(d.le32()), b = int32_t(d.le32());
      const uint32_t formats = d.le32();
      if (!d.ok() || formats > 1024) [[unlikely]] return PlayStatus::Corrupt;
      for (uint32_t i = 0; i < formats; ++i) {
        const uint32_t signature = d.le32();
        (void)d.le32();
        const uint32_t bytes = d.le32(), offset = d.le32();
        if (!d.ok()) [[unlikely]] return PlayStatus::Corrupt;
        if (signature != kEmfSignature) continue;
        // offData counts from the start of the comment's data (its identifier).
        ConstByteView picture;
        if (!data.try_subview(offset, bytes, &picture)) [[unlikely]] return PlayStatus::Corrupt;
        MetafileFrame f;
        if (!metafile_size(picture, &f) || depth_ + 1 >= kMaxMetafileDepth) [[unlikely]] return PlayStatus::Corrupt;
        const Matrix l2c = multiply(dc_.logical_to_device(), dc_.device_to_canvas());
        const Matrix fit{(rr - l) / f.width, 0, 0, (b - t) / f.height, double(l), double(t)};
        return play_metafile(allocator_, picture, canvas_, text_, multiply(fit, l2c), nullptr, depth_ + 1);
      }
      return PlayStatus::Ok;
    }
    // BEGINGROUP, ENDGROUP (a description of the records between), WINDOWS_METAFILE (the original WMF, which the EMF records already
    // draw), UNICODE_STRING, ANSI_STRING: nothing to draw.
    return PlayStatus::Ok;
  }
  return PlayStatus::Ok;   // an application's private data
}

PlayStatus EmfPlayer::record(uint32_t type, ConstByteView rec) {
  ByteReader r(rec.subview(8));
  const auto u32 = [&]() { return r.le32(); };
  const auto i32 = [&]() { return int32_t(r.le32()); };
  const auto check = [&](PlayStatus s) { return r.ok() ? s : PlayStatus::Corrupt; };
  switch (type) {
    case 0x01: return PlayStatus::Ok;   // EMR_HEADER (read before playing)
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: return poly(type, rec, false);
    case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x5A: case 0x5B: return poly(type, rec, true);
    case 0x09: { const int32_t x = i32(), y = i32(); dc_.set_window_ext(x, y); return check(PlayStatus::Ok); }
    case 0x0A: { const int32_t x = i32(), y = i32(); dc_.set_window_org(x, y); return check(PlayStatus::Ok); }
    case 0x0B: { const int32_t x = i32(), y = i32(); dc_.set_viewport_ext(x, y); return check(PlayStatus::Ok); }
    case 0x0C: { const int32_t x = i32(), y = i32(); dc_.set_viewport_org(x, y); return check(PlayStatus::Ok); }
    case 0x0D: { const int32_t x = i32(), y = i32(); dc_.set_brush_origin(x, y); return check(PlayStatus::Ok); }
    case 0x0F: {
      const PointF p{double(i32()), double(i32())};
      const uint32_t c = u32();
      return r.ok() ? dc_.set_pixel(p, c) : PlayStatus::Corrupt;
    }
    case 0x10:   // SETMAPPERFLAGS: the aspect-ratio filter of the font mapper picks among raster fonts; outline fonts scale to any aspect
      (void)u32();
      return check(PlayStatus::Ok);
    case 0x11: dc_.set_map_mode(u32()); return check(PlayStatus::Ok);
    case 0x12: dc_.set_bk_mode(u32()); return check(PlayStatus::Ok);
    case 0x13: dc_.set_fill_mode(u32()); return check(PlayStatus::Ok);
    case 0x14: dc_.set_rop2(u32()); return check(PlayStatus::Ok);
    case 0x15: dc_.set_stretch_mode(u32()); return check(PlayStatus::Ok);
    case 0x16: dc_.set_text_align(u32()); return check(PlayStatus::Ok);
    case 0x17: {
      gdi::ColorAdjustment ca;
      (void)r.le16();
      ca.values = r.le16(), ca.illuminant = r.le16(), ca.red_gamma = r.le16(), ca.green_gamma = r.le16(), ca.blue_gamma = r.le16();
      ca.black = r.le16(), ca.white = r.le16();
      ca.contrast = int16_t(r.le16()), ca.brightness = int16_t(r.le16()), ca.colorfulness = int16_t(r.le16()), ca.tint = int16_t(r.le16());
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      dc_.set_color_adjustment(ca);
      return PlayStatus::Ok;
    }
    case 0x18: dc_.set_text_color(u32()); return check(PlayStatus::Ok);
    case 0x19: dc_.set_bk_color(u32()); return check(PlayStatus::Ok);
    case 0x1A: { const int32_t x = i32(), y = i32(); return r.ok() ? dc_.offset_clip(x, y) : PlayStatus::Corrupt; }
    case 0x1B: { const PointF p{double(i32()), double(i32())}; dc_.move_to(p); return check(PlayStatus::Ok); }
    case 0x1C: return dc_.set_meta_region();
    case 0x1D: case 0x1E: {
      const int32_t l = i32(), t = i32(), rr = i32(), b = i32();
      return r.ok() ? dc_.clip_rect(l, t, rr, b, type == 0x1D) : PlayStatus::Corrupt;
    }
    case 0x1F: case 0x20: {
      const int32_t xn = i32(), xd = i32(), yn = i32(), yd = i32();
      if (type == 0x1F) dc_.scale_viewport_ext(xn, xd, yn, yd);
      else dc_.scale_window_ext(xn, xd, yn, yd);
      return check(PlayStatus::Ok);
    }
    case 0x21: return dc_.save() ? PlayStatus::Ok : PlayStatus::OutOfMemory;
    case 0x22: { const int32_t n = i32(); return r.ok() && dc_.restore(n) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x23: case 0x24: {
      Matrix m;
      if (!emfplus::read_matrix(r, &m) || !m.finite_values()) [[unlikely]] return PlayStatus::Corrupt;
      if (type == 0x23) {
        dc_.set_world(m);
        return PlayStatus::Ok;
      }
      const uint32_t mode = u32();
      if (!r.ok() || mode < 1 || mode > 4) [[unlikely]] return PlayStatus::Corrupt;
      dc_.modify_world(m, mode);
      return PlayStatus::Ok;
    }
    case 0x25: { const uint32_t ih = u32(); return r.ok() && dc_.select(ih) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x26: {   // CREATEPEN
      const uint32_t ih = u32(), style = u32();
      const int32_t width = i32();
      (void)i32();
      const uint32_t color = u32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Pen;
      o->pen.style = style & 0x0F;
      o->pen.width = width < 0 ? -width : width;
      o->pen.brush.color = color;
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x27: {   // CREATEBRUSHINDIRECT
      const uint32_t ih = u32(), style = u32(), color = u32(), hatch = u32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Brush;
      // Only solid, null and hatched brushes can be made from a LOGBRUSH alone.
      o->brush.style = style == 1 || style == 2 ? style : 0;
      o->brush.color = color, o->brush.hatch = hatch;
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x28: { const uint32_t ih = u32(); return r.ok() && dc_.remove(ih) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x29: {
      const PointF c{double(i32()), double(i32())};
      const uint32_t radius = u32();
      const double start = emfplus::read_float(r), sweep = emfplus::read_float(r);
      return r.ok() ? dc_.angle_arc(c, radius, start, sweep) : PlayStatus::Corrupt;
    }
    case 0x2A: case 0x2B: case 0x2C: case 0x2D: case 0x2E: case 0x2F: case 0x37: {
      const int32_t l = i32(), t = i32(), rr = i32(), b = i32();
      PointF a, z;
      if (type == 0x2C) a = {double(i32()), double(i32())};
      if (type >= 0x2D) a = {double(i32()), double(i32())}, z = {double(i32()), double(i32())};
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      const Dc::Shape kind = type == 0x2A ? Dc::kEllipse : type == 0x2B ? Dc::kRectangle : type == 0x2C ? Dc::kRoundRect : type == 0x2D ? Dc::kArc
                             : type == 0x2E ? Dc::kChord : type == 0x2F ? Dc::kPie : Dc::kArcTo;
      return dc_.shape(kind, l, t, rr, b, a, z);
    }
    case 0x30: { const uint32_t ih = u32(); return r.ok() && dc_.select(ih) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x31: {   // CREATEPALETTE
      const uint32_t ih = u32();
      (void)r.le16();
      const uint32_t count = r.le16();
      if (!r.ok() || uint64_t{count} * 4 > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
      UniquePointer<Object> o = dc_.make_object();
      if (!o || !o->palette.resize(count)) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Palette;
      for (uint32_t& e : o->palette) {
        const uint32_t red = r.u8(), green = r.u8(), blue = r.u8();
        (void)r.u8();
        e = blue << 16 | green << 8 | red;
      }
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x32: {   // SETPALETTEENTRIES
      const uint32_t ih = u32(), start = u32(), count = u32();
      Object* o = dc_.object(ih);
      if (!r.ok() || !o || o->kind != Kind::Palette || uint64_t{count} * 4 > r.remaining() || uint64_t{start} + count > o->palette.count()) [[unlikely]]
        return PlayStatus::Corrupt;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t red = r.u8(), green = r.u8(), blue = r.u8();
        (void)r.u8();
        o->palette[start + i] = blue << 16 | green << 8 | red;
      }
      return PlayStatus::Ok;
    }
    case 0x33: {   // RESIZEPALETTE
      const uint32_t ih = u32(), count = u32();
      Object* o = dc_.object(ih);
      if (!r.ok() || !o || o->kind != Kind::Palette || count > 4096) [[unlikely]] return PlayStatus::Corrupt;
      const uint64_t old = o->palette.count();
      if (!o->palette.resize(count)) [[unlikely]] return PlayStatus::OutOfMemory;
      for (uint64_t i = old; i < count; ++i) o->palette[i] = 0;
      return PlayStatus::Ok;
    }
    case 0x34:   // REALIZEPALETTE: the target is true colour, so palette colours draw as their RGB values with no realization step
      return PlayStatus::Ok;
    case 0x35: {
      const PointF p{double(i32()), double(i32())};
      const uint32_t color = u32(), mode = u32();
      return r.ok() ? dc_.flood_fill(p, color, mode) : PlayStatus::Corrupt;
    }
    case 0x36: { const PointF p{double(i32()), double(i32())}; return r.ok() ? dc_.line_to(p) : PlayStatus::Corrupt; }
    case 0x38: case 0x5C: {   // POLYDRAW
      r.skip(16);
      const uint32_t count = u32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      const PlayStatus s = points(r, count, type == 0x5C);
      if (s != PlayStatus::Ok) [[unlikely]] return s;
      const ConstByteView types = r.take(count);
      return r.ok() ? dc_.poly_draw(points_.view(), types) : PlayStatus::Corrupt;
    }
    case 0x39: dc_.set_arc_direction(u32()); return check(PlayStatus::Ok);
    case 0x3A: dc_.set_miter_limit(u32()); return check(PlayStatus::Ok);
    case 0x3B: dc_.begin_path(); return PlayStatus::Ok;
    case 0x3C: dc_.end_path(); return PlayStatus::Ok;
    case 0x3D: dc_.close_figure(); return PlayStatus::Ok;
    case 0x3E: return dc_.fill_path(true, false);
    case 0x3F: return dc_.fill_path(true, true);
    case 0x40: return dc_.fill_path(false, true);
    case 0x41: return dc_.flatten_path();
    case 0x42: return dc_.widen_path();
    case 0x43: { const uint32_t mode = u32(); return r.ok() ? dc_.select_clip_path(mode) : PlayStatus::Corrupt; }
    case 0x44: dc_.abort_path(); return PlayStatus::Ok;
    case 0x46: return comment(rec);
    case 0x47: case 0x48: case 0x49: case 0x4A: {
      r.skip(16);
      const uint32_t size = u32();
      uint32_t brush = 0;
      int32_t w = 0, h = 0;
      if (type == 0x47 || type == 0x48) brush = u32();
      if (type == 0x48) w = i32(), h = i32();
      if (!r.ok() || size > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
      gdi::RegionRects rects(allocator_);
      if (!gdi::parse_region_data(r.take(size), &rects)) [[unlikely]] return PlayStatus::Corrupt;
      const gdi::Brush* b = nullptr;
      if (type == 0x47 || type == 0x48) {
        Object* o = dc_.object(brush);
        if (!o || o->kind != Kind::Brush) [[unlikely]] return PlayStatus::Corrupt;
        b = &o->brush;
      }
      if (type == 0x47) return dc_.fill_region(rects, b);
      if (type == 0x48) return dc_.frame_region(rects, b, w, h);
      if (type == 0x49) return dc_.invert_region(rects);
      return dc_.fill_region(rects, nullptr);
    }
    case 0x4B: {   // EXTSELECTCLIPRGN: the region in the reference device's pixels
      const uint32_t size = u32(), mode = u32();
      if (!r.ok() || size > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
      if (size == 0) return dc_.select_clip_region(nullptr, mode, true);
      gdi::RegionRects rects(allocator_);
      if (!gdi::parse_region_data(r.take(size), &rects)) [[unlikely]] return PlayStatus::Corrupt;
      return dc_.select_clip_region(&rects, mode, true);
    }
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: case 0x50: case 0x51: case 0x72: case 0x74: return bitmap(type, rec);
    case 0x52: {   // EXTCREATEFONTINDIRECTW: a LOGFONTW first (whatever extension follows)
      const uint32_t ih = u32();
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Font;
      gdi::Font& f = o->font;
      f.height = i32(), f.width = i32(), f.escapement = i32(), f.orientation = i32(), f.weight = i32();
      f.italic = r.u8(), f.underline = r.u8(), f.strikeout = r.u8(), f.charset = r.u8();
      r.skip(2);
      f.quality = r.u8();
      (void)r.u8();
      ConstByteView name = r.take(64);
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      for (uint64_t i = 0; i + 1 < name.size(); i += 2)
        if (name[i] == 0 && name[i + 1] == 0) {
          name = name.first(i);
          break;
        }
      if (!util::append_utf8_from_utf16le(&f.face, name)) [[unlikely]] return PlayStatus::OutOfMemory;
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x53: case 0x54: case 0x60: case 0x61: case 0x6C: return text(type, rec);
    case 0x5D: case 0x5E: {   // CREATEMONOBRUSH, CREATEDIBPATTERNBRUSHPT
      const uint32_t ih = u32(), usage = u32(), off_bmi = u32(), cb_bmi = u32(), off_bits = u32(), cb_bits = u32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Brush;
      o->brush.style = type == 0x5D ? 3 : 5;
      o->brush.mono = type == 0x5D;
      if (!dib(rec, off_bmi, cb_bmi, off_bits, cb_bits, type == 0x5D ? 0 : usage, false, &o->brush.pattern)) [[unlikely]] return PlayStatus::Corrupt;
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x5F: {   // EXTCREATEPEN
      const uint32_t ih = u32(), off_bmi = u32(), cb_bmi = u32(), off_bits = u32(), cb_bits = u32();
      const uint32_t style = u32(), width = u32(), brush_style = u32(), color = u32(), hatch = u32(), entries = u32();
      if (!r.ok() || entries > 16 || uint64_t{entries} * 4 > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Pen;
      gdi::Pen& p = o->pen;
      p.style = style & 0xFFFF;
      p.geometric = (style & 0x000F0000u) == 0x00010000u;   // PS_GEOMETRIC
      p.width = width;
      for (uint32_t i = 0; i < entries; ++i)
        if (!p.styles.push_back(u32())) [[unlikely]] return PlayStatus::OutOfMemory;
      p.brush.style = brush_style, p.brush.color = color, p.brush.hatch = hatch;
      if ((brush_style == 3 || brush_style == 5 || brush_style == 6) && cb_bmi) {
        if (!dib(rec, off_bmi, cb_bmi, off_bits, cb_bits, brush_style == 5 ? color : 0, false, &p.brush.pattern)) [[unlikely]] return PlayStatus::Corrupt;
      } else if (brush_style >= 3) {
        p.brush.style = 0;
      }
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x62: dc_.set_icm_mode(u32()); return check(PlayStatus::Ok);
    case 0x63: case 0x7A: {   // CREATECOLORSPACE(W): kept so that it can be selected and deleted
      const uint32_t ih = u32();
      r.skip(12);   // Signature, Version, Size
      const uint32_t cs_type = u32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::ColorSpace;
      o->color_space = cs_type;
      return dc_.create(ih, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x64: {   // SETCOLORSPACE: sRGB and the Windows colour space are what the target is; a calibrated space needs colour management
      const uint32_t ih = u32();
      Object* o = dc_.object(ih);
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      if (ih == 0x80000000u + 21 || !o) return PlayStatus::Ok;   // (the stock sRGB space)
      return o->color_space == 0x73524742u || o->color_space == 0x57696E20u ? PlayStatus::Ok : PlayStatus::Unsupported;
    }
    case 0x65: { const uint32_t ih = u32(); return r.ok() && dc_.remove(ih) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x6F: case 0x70: case 0x71: case 0x79:
      // COLORCORRECTPALETTE, SETICMPROFILEA/W, COLORMATCHTOTARGETW: ICC colour management, which this player does not do.
      return PlayStatus::Unsupported;
    case 0x66: case 0x67:   // GLSRECORD, GLSBOUNDEDRECORD: OpenGL command streams, which need an OpenGL renderer
      return PlayStatus::Unsupported;
    case 0x68:   // PIXELFORMAT: the pixel format of OpenGL output; with no OpenGL records drawn, nothing uses it
      return PlayStatus::Ok;
    case 0x69: case 0x6A: case 0x6E:   // DRAWESCAPE, EXTESCAPE, NAMEDESCAPE: data for a printer driver; a display driver has no escapes
      return PlayStatus::Ok;
    case 0x6D: case 0x77:   // FORCEUFIMAPPING, SETLINKEDUFIS: the font's identifiers on the recording system; fonts are matched by name here
      return PlayStatus::Ok;
    case 0x73: dc_.set_layout(u32()); return check(PlayStatus::Ok);
    case 0x76: {   // GRADIENTFILL
      r.skip(16);
      const uint32_t vertices = u32(), shapes = u32(), mode = u32();
      if (!r.ok() || mode > 2 || vertices > (1u << 16) || shapes > (1u << 16)) [[unlikely]] return PlayStatus::Corrupt;
      List<uint32_t> colors(allocator_), indexes(allocator_);
      points_.clear();
      for (uint32_t i = 0; i < vertices; ++i) {
        const PointF p{double(i32()), double(i32())};
        const uint32_t red = r.le16() >> 8, green = r.le16() >> 8, blue = r.le16() >> 8, alpha = r.le16() >> 8;
        if (!points_.push_back(p) || !colors.push_back(alpha << 24 | red << 16 | green << 8 | blue)) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      const uint32_t per = mode == 2 ? 3 : 2;
      for (uint32_t i = 0; i < shapes * per; ++i)
        if (!indexes.push_back(u32())) [[unlikely]] return PlayStatus::OutOfMemory;
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      return dc_.gradient_fill(points_.view(), colors.view(), indexes.view(), mode);
    }
    case 0x78: { const int32_t extra = i32(), count = i32(); dc_.set_text_justification(extra, count); return check(PlayStatus::Ok); }
    default:
      return PlayStatus::Corrupt;   // not a record type of MS-EMF
  }
}

}  // namespace

bool metafile_size(ConstByteView data, MetafileFrame* frame) {
  EmfHeader h;
  if (parse_header(data, &h)) {
    *frame = frame_pixels(h);
    return frame->width > 0 && frame->height > 0;
  }
  return wmf_size(data, frame);
}

PlayStatus play_metafile(allocators::IAllocator& allocator, ConstByteView data, Canvas& canvas, TextEngine* text, const Matrix& to_device, const Polygons* area,
                         uint32_t depth) {
  if (depth >= kMaxMetafileDepth) [[unlikely]] return PlayStatus::Corrupt;
  // The clip the metafile draws within: the canvas's, and the area.
  const Mask* outer = canvas.clip();
  Mask base(allocator);
  const Mask* base_clip = outer;
  const Surface& t = canvas.target();
  if (area && t.valid()) {
    if (!base.create(t.width, t.height, 0) || !base.set_polygons(canvas.rasterizer(), *area, FillRule::Winding, false)) [[unlikely]]
      return PlayStatus::OutOfMemory;
    if (outer) base.combine(*outer, Mask::Op::Intersect);
    base_clip = &base;
  }
  PlayStatus status;
  EmfHeader h;
  if (parse_header(data, &h)) {
    UniquePointer<EmfPlayer> player = UniquePointer<EmfPlayer>::make(allocator, allocator, canvas, text, depth);
    if (!player) [[unlikely]] return PlayStatus::OutOfMemory;
    status = player->play(data, to_device, base_clip);
  } else {
    status = play_wmf(allocator, data, canvas, text, to_device, base_clip, depth);
  }
  canvas.set_clip(outer);
  return status;
}

}  // namespace graphics::metafile
