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

// The WMF player (MS-WMF): the placeable header, META_HEADER and every record of the format, drawn through the GDI device context of
// Gdi.hpp. A placeable file maps its bounding box (in logical units, `Inch` of them to the inch) to the frame; a file without one is
// played in MM_TEXT as it stands (it has no size of its own).

#include "Graphics/Metafile/Gdi.hpp"
#include "Graphics/Metafile/Metafile.hpp"
#include "Utility/Utf16.hpp"

namespace graphics::metafile {

namespace {

using gdi::Dc;
using gdi::Kind;
using gdi::Object;

constexpr uint32_t kPlaceableKey = 0x9AC6CDD7;

struct WmfInfo {
  bool placeable = false;
  int16_t box[4] = {};   // left, top, right, bottom
  uint32_t inch = 1440;
  uint64_t records = 0;  // where the records start
  uint32_t objects = 0;
};

bool parse_wmf(ConstByteView data, WmfInfo* w) {
  ByteReader r(data);
  uint64_t at = 0;
  if (r.le32() == kPlaceableKey) {
    w->placeable = true;
    (void)r.le16();
    for (int16_t& v : w->box) v = int16_t(r.le16());
    w->inch = r.le16();
    r.skip(6);
    if (!r.ok() || w->inch == 0) [[unlikely]] return false;
    at = 22;
  }
  ByteReader h(data.subview(at < data.size() ? at : data.size()));
  const uint16_t type = h.le16(), header_size = h.le16();
  (void)h.le16();
  (void)h.le32();
  w->objects = h.le16();
  (void)h.le32();
  (void)h.le16();
  if (!h.ok() || (type != 1 && type != 2) || header_size != 9) [[unlikely]] return false;
  w->records = at + 18;
  return true;
}

class WmfPlayer {
 public:
  WmfPlayer(allocators::IAllocator& allocator, Canvas& canvas, TextEngine* text) : allocator_(allocator), dc_(allocator, canvas, text), points_(allocator) {}

  PlayStatus play(ConstByteView data, const Matrix& to_device, const Mask* base_clip) {
    WmfInfo w;
    if (!parse_wmf(data, &w)) [[unlikely]] return PlayStatus::Corrupt;
    double width_px = 1024, height_px = 768;
    if (w.placeable) {
      width_px = dmax(1, dabs(double(w.box[2]) - w.box[0]) * 96 / w.inch);
      height_px = dmax(1, dabs(double(w.box[3]) - w.box[1]) * 96 / w.inch);
    }
    if (!dc_.begin(to_device, width_px, height_px, width_px * 25.4 / 96, height_px * 25.4 / 96, base_clip, w.objects + 1)) [[unlikely]]
      return PlayStatus::OutOfMemory;
    if (w.placeable) {   // the bounding box onto the frame
      dc_.set_map_mode(8);
      dc_.set_window_org(w.box[0], w.box[1]);
      dc_.set_window_ext(double(w.box[2]) - w.box[0], double(w.box[3]) - w.box[1]);
      dc_.set_viewport_org(0, 0);
      dc_.set_viewport_ext(width_px, height_px);
    }
    ByteReader r(data.subview(w.records));
    PlayStatus status = PlayStatus::Ok;
    while (r.remaining() >= 6) {
      const uint64_t start = r.position();
      const uint32_t words = r.le32();
      const uint16_t function = r.le16();
      if (words < 3 || uint64_t{words} * 2 - 6 > r.remaining()) [[unlikely]] {
        status = PlayStatus::Corrupt;
        break;
      }
      r.skip(uint64_t{words} * 2 - 6);
      if (function == 0) break;   // META_EOF
      const PlayStatus s = record(function, data.subview(w.records + start + 6, uint64_t{words} * 2 - 6));
      if (s != PlayStatus::Ok && (status == PlayStatus::Ok || s == PlayStatus::OutOfMemory)) status = s;
      if (status == PlayStatus::OutOfMemory) break;
    }
    return status;
  }

 private:
  PlayStatus record(uint16_t function, ConstByteView p);
  PlayStatus create(UniquePointer<Object> o) {
    // WMF objects take the lowest free index, counting from 0; object i lives in the table's slot i + 1.
    for (uint32_t i = 1;; ++i) {
      if (!dc_.object(i)) return dc_.create(i, static_cast<UniquePointer<Object>&&>(o)) ? PlayStatus::Ok : PlayStatus::Corrupt;
      if (i > (1u << 16)) [[unlikely]] return PlayStatus::Corrupt;
    }
  }
  Object* get(uint16_t index) { return dc_.object(uint32_t{index} + 1); }
  bool bitmap16(ByteReader& r, Bitmap* out);
  bool dib(ConstByteView data, uint32_t usage, Bitmap* out, uint32_t rows = 0, int32_t* height = nullptr);
  bool region_of(uint16_t index, gdi::RegionRects* out);

  allocators::IAllocator& allocator_;
  Dc dc_;
  List<PointF> points_;
};

bool WmfPlayer::dib(ConstByteView data, uint32_t usage, Bitmap* out, uint32_t rows, int32_t* height) {
  // A DIB packed as BITMAPINFO then the bits.
  ByteReader r(data);
  const uint32_t header = r.le32();
  if (!r.ok() || header < 12 || header > data.size()) [[unlikely]] return false;
  uint32_t bpp = 0, used = 0, compression = 0;
  int32_t h = 0;
  if (header == 12) {
    r.skip(2);
    h = int16_t(r.le16());
    r.skip(2);
    bpp = r.le16();
  } else {
    r.skip(4);
    h = int32_t(r.le32());
    r.skip(2);
    bpp = r.le16();
    compression = r.le32();
    r.skip(12);
    used = r.le32();
  }
  if (!r.ok()) [[unlikely]] return false;
  if (height) *height = h;
  uint64_t table = bpp <= 8 ? (used ? used : (1u << bpp)) : 0;
  const uint64_t entry = usage == 1 ? 2 : header == 12 ? 3 : 4;
  uint64_t bmi = header + table * entry + ((compression == 3 && header == 40) ? 12 : 0);
  if (bmi > data.size()) [[unlikely]] return false;
  return gdi::decode_dib(allocator_, data.first(bmi), data.subview(bmi), usage == 1, dc_.palette(), false, out, nullptr, rows);
}

bool WmfPlayer::bitmap16(ByteReader& r, Bitmap* out) {
  // A device-dependent Bitmap16: Type, Width, Height, WidthBytes, Planes, BitsPixel, then the bits (top row first, monochrome or packed).
  (void)r.le16();
  const uint32_t w = r.le16(), h = r.le16(), width_bytes = r.le16(), planes = r.u8(), bpp = r.u8();
  if (!r.ok() || planes != 1 || w == 0 || h == 0 || uint64_t{width_bytes} * h > r.remaining() || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32))
    [[unlikely]]
    return false;
  if (uint64_t{width_bytes} * 8 < uint64_t{w} * bpp) [[unlikely]] return false;
  const ConstByteView bits = r.take(uint64_t{width_bytes} * h);
  if (!out->create(w, h)) [[unlikely]] return false;
  for (uint32_t y = 0; y < h; ++y) {
    const ConstByteView row = bits.subview(uint64_t{y} * width_bytes, width_bytes);
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t argb;
      if (bpp == 1) {
        argb = (row[x / 8] >> (7 - x % 8)) & 1 ? 0xFFFFFFFFu : 0xFF000000u;
      } else if (bpp <= 8) {
        const uint32_t bit = x * bpp;
        const uint32_t index = (row[bit / 8] >> (8 - bpp - bit % 8)) & ((1u << bpp) - 1);
        const ArrayView<const uint32_t> pal = dc_.palette();
        argb = index < pal.size() ? dc_.resolve(pal[index]) : 0xFF000000u;
      } else {
        const uint64_t at = uint64_t{x} * (bpp / 8);
        argb = 0xFF000000u | uint32_t{row[at + 2]} << 16 | uint32_t{row[at + 1]} << 8 | row[at];
      }
      out->pixels[uint64_t{y} * w + x] = argb;
    }
  }
  return true;
}

bool WmfPlayer::region_of(uint16_t index, gdi::RegionRects* out) {
  const Object* o = get(index);
  if (!o || o->kind != Kind::Region) [[unlikely]] return false;
  out->rects.clear();
  return out->rects.append(o->region.view());
}

PlayStatus WmfPlayer::record(uint16_t function, ConstByteView p) {
  ByteReader r(p);
  const auto s16 = [&]() { return double(int16_t(r.le16())); };
  const auto ok = [&](PlayStatus s) { return r.ok() ? s : PlayStatus::Corrupt; };
  switch (function) {
    case 0x0035: return PlayStatus::Ok;   // META_REALIZEPALETTE: the target is true colour (palette colours draw as their RGB values)
    case 0x0037: case 0x0436: {           // META_SETPALENTRIES, META_ANIMATEPALETTE: into the selected palette
      const uint32_t start = r.le16(), count = r.le16();
      gdi::Object* pal = dc_.selected_palette();
      if (!r.ok() || !pal || pal->kind != Kind::Palette || uint64_t{start} + count > pal->palette.count()) [[unlikely]] return PlayStatus::Corrupt;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t red = r.u8(), green = r.u8(), blue = r.u8();
        (void)r.u8();
        pal->palette[start + i] = blue << 16 | green << 8 | red;
      }
      return ok(PlayStatus::Ok);
    }
    case 0x0102: dc_.set_bk_mode(r.le16()); return ok(PlayStatus::Ok);
    case 0x0103: dc_.set_map_mode(r.le16()); return ok(PlayStatus::Ok);
    case 0x0104: dc_.set_rop2(r.le16()); return ok(PlayStatus::Ok);
    case 0x0105: dc_.set_relabs(r.le16()); return ok(PlayStatus::Ok);
    case 0x0106: dc_.set_fill_mode(r.le16()); return ok(PlayStatus::Ok);
    case 0x0107: dc_.set_stretch_mode(r.le16()); return ok(PlayStatus::Ok);
    case 0x0108: dc_.set_text_character_extra(int16_t(r.le16())); return ok(PlayStatus::Ok);
    case 0x001E: return dc_.save() ? PlayStatus::Ok : PlayStatus::OutOfMemory;
    case 0x0127: { const double n = s16(); return r.ok() && dc_.restore(int32_t(n)) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x0139: {   // META_RESIZEPALETTE
      const uint32_t count = r.le16();
      gdi::Object* o = dc_.selected_palette();
      if (!r.ok() || !o || o->kind != Kind::Palette || count > 4096) [[unlikely]] return PlayStatus::Corrupt;
      const uint64_t old = o->palette.count();
      if (!o->palette.resize(count)) [[unlikely]] return PlayStatus::OutOfMemory;
      for (uint64_t k = old; k < count; ++k) o->palette[k] = 0;
      return PlayStatus::Ok;
    }
    case 0x0149: dc_.set_layout(r.le32()); return ok(PlayStatus::Ok);
    case 0x0231: (void)r.le32(); return ok(PlayStatus::Ok);   // META_SETMAPPERFLAGS: picks among raster fonts; outline fonts take any aspect
    case 0x0201: dc_.set_bk_color(r.le32()); return ok(PlayStatus::Ok);
    case 0x0209: dc_.set_text_color(r.le32()); return ok(PlayStatus::Ok);
    case 0x020A: { const double count = s16(), extra = s16(); dc_.set_text_justification(int32_t(extra), int32_t(count)); return ok(PlayStatus::Ok); }
    case 0x020B: { const double y = s16(), x = s16(); dc_.set_window_org(x, y); return ok(PlayStatus::Ok); }
    case 0x020C: { const double y = s16(), x = s16(); dc_.set_window_ext(x, y); return ok(PlayStatus::Ok); }
    case 0x020D: { const double y = s16(), x = s16(); dc_.set_viewport_org(x, y); return ok(PlayStatus::Ok); }
    case 0x020E: { const double y = s16(), x = s16(); dc_.set_viewport_ext(x, y); return ok(PlayStatus::Ok); }
    case 0x020F: { const double y = s16(), x = s16(); dc_.offset_window_org(x, y); return ok(PlayStatus::Ok); }
    case 0x0211: { const double y = s16(), x = s16(); dc_.offset_viewport_org(x, y); return ok(PlayStatus::Ok); }
    case 0x0410: case 0x0412: {
      const double yd = s16(), yn = s16(), xd = s16(), xn = s16();
      if (function == 0x0410) dc_.scale_window_ext(xn, xd, yn, yd);
      else dc_.scale_viewport_ext(xn, xd, yn, yd);
      return ok(PlayStatus::Ok);
    }
    case 0x0213: { const double y = s16(), x = s16(); return r.ok() ? dc_.line_to({x, y}) : PlayStatus::Corrupt; }
    case 0x0214: { const double y = s16(), x = s16(); dc_.move_to({x, y}); return ok(PlayStatus::Ok); }
    case 0x0220: { const double y = s16(), x = s16(); return r.ok() ? dc_.offset_clip(x, y) : PlayStatus::Corrupt; }
    case 0x0415: case 0x0416: {
      const double b = s16(), rr = s16(), t = s16(), l = s16();
      return r.ok() ? dc_.clip_rect(l, t, rr, b, function == 0x0415) : PlayStatus::Corrupt;
    }
    case 0x0418: case 0x041B: case 0x061C: case 0x0817: case 0x0830: case 0x081A: {
      double a[8] = {};
      const uint32_t n = function == 0x061C ? 6 : (function == 0x0418 || function == 0x041B) ? 4 : 8;
      for (uint32_t i = 0; i < n; ++i) a[i] = s16();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      // Parameters come last first: ... bottom, right, top, left.
      const double l = a[n - 1], t = a[n - 2], rr = a[n - 3], b = a[n - 4];
      if (function == 0x0418) return dc_.shape(Dc::kEllipse, l, t, rr, b);
      if (function == 0x041B) return dc_.shape(Dc::kRectangle, l, t, rr, b);
      if (function == 0x061C) return dc_.shape(Dc::kRoundRect, l, t, rr, b, PointF{a[1], a[0]});
      const PointF start{a[3], a[2]}, end{a[1], a[0]};
      return dc_.shape(function == 0x0817 ? Dc::kArc : function == 0x0830 ? Dc::kChord : Dc::kPie, l, t, rr, b, start, end);
    }
    case 0x041F: {   // META_SETPIXEL
      const uint32_t color = r.le32();
      const double y = s16(), x = s16();
      return r.ok() ? dc_.set_pixel({x, y}, color) : PlayStatus::Corrupt;
    }
    case 0x0419: case 0x0548: {   // META_FLOODFILL, META_EXTFLOODFILL
      const uint32_t mode = function == 0x0548 ? r.le16() : 0;
      const uint32_t color = r.le32();
      const double y = s16(), x = s16();
      return r.ok() ? dc_.flood_fill({x, y}, color, mode) : PlayStatus::Corrupt;
    }
    case 0x0324: case 0x0325: {
      const uint32_t count = r.le16();
      points_.clear();
      for (uint32_t i = 0; i < count; ++i) {
        const double x = s16(), y = s16();
        if (!points_.push_back({x, y})) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      return function == 0x0324 ? dc_.polygon(points_.view()) : dc_.polyline(points_.view(), false);
    }
    case 0x0538: {   // META_POLYPOLYGON
      const uint32_t polys = r.le16();
      List<uint32_t> counts(allocator_);
      uint64_t total = 0;
      for (uint32_t i = 0; i < polys; ++i) {
        const uint32_t n = r.le16();
        total += n;
        if (!counts.push_back(n)) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      points_.clear();
      for (uint64_t i = 0; i < total && r.ok(); ++i) {
        const double x = s16(), y = s16();
        if (!points_.push_back({x, y})) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      return r.ok() ? dc_.poly_polygon(points_.view(), counts.view()) : PlayStatus::Corrupt;
    }
    case 0x061D: {   // META_PATBLT
      const uint32_t rop = r.le32();
      const double h = s16(), w = s16(), y = s16(), x = s16();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      const PointF dst[3] = {{x, y}, {x + w, y}, {x, y + h}};
      return dc_.blit(dst, nullptr, RectF{}, rop);
    }
    case 0x0521: {   // META_TEXTOUT
      const uint32_t length = r.le16();
      const ConstByteView str = r.take(length);
      if (length & 1) r.skip(1);
      const double y = s16(), x = s16();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      String utf8(allocator_);
      ByteBuffer units(allocator_);
      for (uint8_t b : str)
        if (!units.put8(b) || !units.put8(0)) [[unlikely]] return PlayStatus::OutOfMemory;
      if (!util::append_utf8_from_utf16le(&utf8, units.view())) [[unlikely]] return PlayStatus::OutOfMemory;
      return dc_.text_out({x, y}, utf8.view(), {}, {}, 0, nullptr, false, {});
    }
    case 0x0A32: {   // META_EXTTEXTOUT
      const double y = s16(), x = s16();
      const uint32_t length = r.le16(), options = r.le16();
      double rect[4] = {0, 0, 0, 0};
      const bool has_rect = options & 0x6;
      if (has_rect)
        for (double& v : rect) v = s16();
      const ConstByteView str = r.take(length);
      if (length & 1) r.skip(1);
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      List<double> dx(allocator_);
      if (r.remaining() >= uint64_t{length} * 2)
        for (uint32_t i = 0; i < length; ++i)
          if (!dx.push_back(int16_t(r.le16()))) [[unlikely]] return PlayStatus::OutOfMemory;
      String utf8(allocator_);
      ByteBuffer units(allocator_);
      for (uint8_t b : str)
        if (!units.put8(b) || !units.put8(0)) [[unlikely]] return PlayStatus::OutOfMemory;
      if (!util::append_utf8_from_utf16le(&utf8, units.view())) [[unlikely]] return PlayStatus::OutOfMemory;
      return dc_.text_out({x, y}, utf8.view(), dx.view(), {}, options, has_rect ? rect : nullptr, false, {});
    }
    case 0x0626:   // META_ESCAPE: driver escapes (and the copy of an EMF some writers keep in them); a display driver takes none
      return PlayStatus::Ok;
    case 0x012D: {   // META_SELECTOBJECT (a region selects the clip)
      const uint16_t index = r.le16();
      Object* o = get(index);
      if (!r.ok() || !o) [[unlikely]] return PlayStatus::Corrupt;
      if (o->kind == Kind::Region) {
        gdi::RegionRects rects(allocator_);
        if (!region_of(index, &rects)) [[unlikely]] return PlayStatus::OutOfMemory;
        return dc_.select_clip_region(&rects, 5, false);
      }
      return dc_.select(uint32_t{index} + 1) ? PlayStatus::Ok : PlayStatus::Corrupt;
    }
    case 0x0234: { const uint16_t index = r.le16(); return r.ok() && dc_.select(uint32_t{index} + 1) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x012C: {   // META_SELECTCLIPREGION
      const uint16_t index = r.le16();
      gdi::RegionRects rects(allocator_);
      if (!r.ok() || !region_of(index, &rects)) [[unlikely]] return PlayStatus::Corrupt;
      return dc_.select_clip_region(&rects, 5, false);
    }
    case 0x012E: dc_.set_text_align(r.le16()); return ok(PlayStatus::Ok);
    case 0x01F0: { const uint16_t index = r.le16(); return r.ok() && dc_.remove(uint32_t{index} + 1) ? PlayStatus::Ok : PlayStatus::Corrupt; }
    case 0x0228: case 0x0429: case 0x012A: case 0x012B: {
      const uint16_t region = r.le16();
      uint16_t brush = 0;
      double h = 0, w = 0;
      if (function == 0x0228 || function == 0x0429) brush = r.le16();
      if (function == 0x0429) h = s16(), w = s16();
      gdi::RegionRects rects(allocator_);
      if (!r.ok() || !region_of(region, &rects)) [[unlikely]] return PlayStatus::Corrupt;
      const gdi::Brush* b = nullptr;
      if (function == 0x0228 || function == 0x0429) {
        Object* o = get(brush);
        if (!o || o->kind != Kind::Brush) [[unlikely]] return PlayStatus::Corrupt;
        b = &o->brush;
      }
      if (function == 0x0228) return dc_.fill_region(rects, b);
      if (function == 0x0429) return dc_.frame_region(rects, b, w, h);
      if (function == 0x012A) return dc_.invert_region(rects);
      return dc_.fill_region(rects, nullptr);
    }
    case 0x0922: case 0x0B23: case 0x0940: case 0x0B41: {   // BITBLT, STRETCHBLT, DIBBITBLT, DIBSTRETCHBLT
      const bool stretch = function == 0x0B23 || function == 0x0B41;
      const uint32_t fixed = (function >> 8) + 3;   // the size in words without a bitmap
      const bool has_bitmap = p.size() / 2 + 3 != fixed;
      const uint32_t rop = r.le32();
      double sh = 0, sw = 0;
      if (stretch) sh = s16(), sw = s16();
      const double sy = s16(), sx = s16();
      if (!has_bitmap) r.skip(2);
      double dh = s16(), dw = s16();
      const double dy = s16(), dx = s16();
      if (!stretch) sh = dh, sw = dw;
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      Bitmap source(allocator_);
      if (has_bitmap) {
        const bool fine = function >= 0x0940 ? dib(r.rest(), 0, &source) : bitmap16(r, &source);
        if (!fine) [[unlikely]] return PlayStatus::Corrupt;
      }
      const PointF dst[3] = {{dx, dy}, {dx + dw, dy}, {dx, dy + dh}};
      return dc_.blit(dst, has_bitmap ? &source : nullptr, RectF{sx, sy, sw, sh}, rop);
    }
    case 0x0F43: {   // META_STRETCHDIB
      const uint32_t rop = r.le32(), usage = r.le16();
      const double sh = s16(), sw = s16(), sy = s16(), sx = s16(), dh = s16(), dw = s16(), dy = s16(), dx = s16();
      Bitmap source(allocator_);
      int32_t height = 0;
      if (!r.ok() || !dib(r.rest(), usage, &source, 0, &height)) [[unlikely]] return PlayStatus::Corrupt;
      const double hh = height < 0 ? -double(height) : height;
      const double top = height > 0 ? hh - sy - sh : sy;
      const PointF dst[3] = {{dx, dy}, {dx + dw, dy}, {dx, dy + dh}};
      return dc_.blit(dst, &source, RectF{sx, top, sw, sh}, rop);
    }
    case 0x0D33: {   // META_SETDIBTODEV
      const uint32_t usage = r.le16(), scans = r.le16(), start = r.le16();
      const double sy = s16(), sx = s16(), h = s16(), w = s16(), dy = s16(), dx = s16();
      Bitmap source(allocator_);
      int32_t height = 0;
      if (!r.ok() || !dib(r.rest(), usage, &source, scans, &height)) [[unlikely]] return PlayStatus::Corrupt;
      const double top = height > 0 ? double(start) + scans - sy - h : sy - start;
      return dc_.set_dibits({dx, dy}, source, RectF{sx, top, w, h});
    }
    case 0x00F7: {   // META_CREATEPALETTE
      (void)r.le16();
      const uint32_t count = r.le16();
      UniquePointer<Object> o = dc_.make_object();
      if (!o || !o->palette.resize(count)) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Palette;
      for (uint32_t& e : o->palette) {
        const uint32_t red = r.u8(), green = r.u8(), blue = r.u8();
        (void)r.u8();
        e = blue << 16 | green << 8 | red;
      }
      return r.ok() ? create(static_cast<UniquePointer<Object>&&>(o)) : PlayStatus::Corrupt;
    }
    case 0x01F9: case 0x0142: {   // META_CREATEPATTERNBRUSH (Bitmap16), META_DIBCREATEPATTERNBRUSH
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Brush;
      bool fine;
      if (function == 0x01F9) {
        ByteReader b(p);
        fine = bitmap16(b, &o->brush.pattern);
        // (Bitmap16 here is followed by 18 reserved bytes before the bits in some writers: try that form too.)
        if (!fine) {
          ByteReader c(p);
          ByteBuffer joined(allocator_);
          const ConstByteView head = c.take(10);
          c.skip(18);
          fine = c.ok() && joined.append(head) && joined.append(c.rest());
          if (fine) {
            ByteReader d(joined.view());
            fine = bitmap16(d, &o->brush.pattern);
          }
        }
        o->brush.style = 3;
        o->brush.mono = fine && o->brush.pattern.view().valid();
      } else {
        const uint32_t style = r.le16(), usage = r.le16();
        if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
        o->brush.style = style == 3 ? 3 : 5;
        fine = dib(r.rest(), style == 3 ? 0 : usage, &o->brush.pattern);
        o->brush.mono = false;
      }
      if (!fine) [[unlikely]] return PlayStatus::Corrupt;
      return create(static_cast<UniquePointer<Object>&&>(o));
    }
    case 0x02FA: {   // META_CREATEPENINDIRECT
      const uint32_t style = r.le16();
      const double width = s16();
      (void)r.le16();
      const uint32_t color = r.le32();
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Pen;
      o->pen.style = style;
      o->pen.width = dabs(width);
      o->pen.brush.color = color;
      return r.ok() ? create(static_cast<UniquePointer<Object>&&>(o)) : PlayStatus::Corrupt;
    }
    case 0x02FC: {   // META_CREATEBRUSHINDIRECT
      const uint32_t style = r.le16(), color = r.le32(), hatch = r.le16();
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Brush;
      o->brush.style = style == 1 || style == 2 ? style : 0;
      o->brush.color = color, o->brush.hatch = hatch;
      return r.ok() ? create(static_cast<UniquePointer<Object>&&>(o)) : PlayStatus::Corrupt;
    }
    case 0x02FB: {   // META_CREATEFONTINDIRECT
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Font;
      gdi::Font& f = o->font;
      f.height = int16_t(r.le16()), f.width = int16_t(r.le16()), f.escapement = int16_t(r.le16()), f.orientation = int16_t(r.le16());
      f.weight = int16_t(r.le16());
      f.italic = r.u8(), f.underline = r.u8(), f.strikeout = r.u8(), f.charset = r.u8();
      r.skip(2);
      f.quality = r.u8();
      (void)r.u8();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      ConstByteView name = r.rest().at_most(32);
      ByteBuffer units(allocator_);
      for (uint8_t b : name) {
        if (b == 0) break;
        if (!units.put8(b) || !units.put8(0)) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      if (!util::append_utf8_from_utf16le(&f.face, units.view())) [[unlikely]] return PlayStatus::OutOfMemory;
      return create(static_cast<UniquePointer<Object>&&>(o));
    }
    case 0x06FF: {   // META_CREATEREGION: scans of x pairs
      r.skip(10);    // nextInChain, ObjectType, ObjectCount, RegionSize
      const uint32_t scans = r.le16();
      r.skip(2 + 8);   // MaxScan, Bounding rectangle
      UniquePointer<Object> o = dc_.make_object();
      if (!o) [[unlikely]] return PlayStatus::OutOfMemory;
      o->kind = Kind::Region;
      for (uint32_t s = 0; s < scans && r.ok(); ++s) {
        const uint32_t count = r.le16();
        const int32_t top = int16_t(r.le16()), bottom = int16_t(r.le16());
        if (count & 1) [[unlikely]] return PlayStatus::Corrupt;
        for (uint32_t i = 0; i < count / 2 && r.ok(); ++i) {
          const int32_t left = int16_t(r.le16()), right = int16_t(r.le16());
          if (!o->region.push_back(IRect{left, top, right, bottom})) [[unlikely]] return PlayStatus::OutOfMemory;
        }
        (void)r.le16();   // Count2
      }
      return r.ok() ? create(static_cast<UniquePointer<Object>&&>(o)) : PlayStatus::Corrupt;
    }
    default:
      return PlayStatus::Corrupt;   // not a record of MS-WMF
  }
}

}  // namespace

bool wmf_size(ConstByteView data, MetafileFrame* frame) {
  WmfInfo w;
  if (!parse_wmf(data, &w) || !w.placeable) return false;
  frame->x = 0, frame->y = 0;
  frame->width = dabs(double(w.box[2]) - w.box[0]) * 96 / w.inch;
  frame->height = dabs(double(w.box[3]) - w.box[1]) * 96 / w.inch;
  return frame->width > 0 && frame->height > 0;
}

PlayStatus play_wmf(allocators::IAllocator& allocator, ConstByteView data, Canvas& canvas, TextEngine* text, const Matrix& to_device, const Mask* base_clip,
                    uint32_t depth) {
  (void)depth;
  UniquePointer<WmfPlayer> player = UniquePointer<WmfPlayer>::make(allocator, allocator, canvas, text);
  if (!player) [[unlikely]] return PlayStatus::OutOfMemory;
  return player->play(data, to_device, base_clip);
}

}  // namespace graphics::metafile
