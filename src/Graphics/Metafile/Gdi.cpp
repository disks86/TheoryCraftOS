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

#include "Graphics/Metafile/Gdi.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"

namespace graphics::metafile::gdi {

using emfplus::Path;
using emfplus::kPointBezier;
using emfplus::kPointClose;
using emfplus::kPointLine;
using emfplus::kPointStart;
using emfplus::kPointTypeMask;

namespace {

constexpr double kTolerance = 0.25;
constexpr uint32_t kMaxHandles = 1u << 16;

// The default palette: the 20 static colours.
constexpr uint32_t kDefaultPalette[20] = {0x000000, 0x000080, 0x008000, 0x008080, 0x800000, 0x800080, 0x808000, 0xC0C0C0, 0xC0DCC0, 0xF0CAA6,
                                          0xF0FBFF, 0xA4A0A0, 0x808080, 0x0000FF, 0x00FF00, 0x00FFFF, 0xFF0000, 0xFF00FF, 0xFFFF00, 0xFFFFFF};

bool path_move(Path* p, PointF a) { return p->points.push_back(a) && p->types.push_back(kPointStart); }
bool path_line(Path* p, PointF a) { return p->points.push_back(a) && p->types.push_back(kPointLine); }
bool path_bezier(Path* p, PointF a, PointF b, PointF c) {
  return p->points.push_back(a) && p->types.push_back(kPointBezier) && p->points.push_back(b) && p->types.push_back(kPointBezier) &&
         p->points.push_back(c) && p->types.push_back(kPointBezier);
}
void path_close(Path* p) {
  if (p->types.count()) p->types[p->types.count() - 1] |= kPointClose;
}
void path_clear(Path* p) { p->points.clear(), p->types.clear(); }

// An elliptic arc of the box from angle `a0` sweeping `sweep` (degrees, clockwise in y-down space, true angles) as Beziers; a line (or a move)
// to its start.
bool path_arc(Path* p, double cx, double cy, double rx, double ry, double a0, double sweep, bool move) {
  const auto param = [&](double deg) {
    const double a = radians(deg);
    const double t = datan2(dabs(rx) * dsin(a), dabs(ry) * dcos(a));
    double v = t + 2 * kPi * dfloor(a / (2 * kPi) + 0.5);
    while (v - a > kPi) v -= 2 * kPi;
    while (a - v > kPi) v += 2 * kPi;
    return v;
  };
  const double t0 = param(a0);
  double t1 = param(a0 + sweep);
  if (dabs(sweep) >= 360) t1 = t0 + (sweep > 0 ? 2 * kPi : -2 * kPi);
  else if (sweep > 0) while (t1 < t0) t1 += 2 * kPi;
  else if (sweep < 0) while (t1 > t0) t1 -= 2 * kPi;
  const auto at = [&](double t) { return PointF{cx + rx * dcos(t), cy + ry * dsin(t)}; };
  if (!(move ? path_move(p, at(t0)) : path_line(p, at(t0)))) [[unlikely]] return false;
  const double total = t1 - t0;
  const uint32_t pieces = static_cast<uint32_t>(dceil(dabs(total) / (kPi / 2) - 1e-9));
  for (uint32_t i = 0; i < pieces; ++i) {
    const double a = t0 + total * i / pieces, b = t0 + total * (i + 1) / pieces;
    const double k = 4.0 / 3.0 * fmath::tan((b - a) / 4);
    const PointF da{-rx * dsin(a), ry * dcos(a)}, db{-rx * dsin(b), ry * dcos(b)};
    if (!path_bezier(p, at(a) + da * k, at(b) - db * k, at(b))) [[unlikely]] return false;
  }
  return true;
}

uint32_t colorref_rgb(uint32_t c) { return 0xFF000000u | (c & 0xFF) << 16 | (c & 0xFF00) | ((c >> 16) & 0xFF); }

bool same_rgb(uint32_t premultiplied, uint32_t argb) {
  const uint32_t s = unpremultiply(premultiplied);
  return (s & 0xFFFFFF) == (argb & 0xFFFFFF);
}

}  // namespace

// --- region data and DIBs --------------------------------------------------------------------------------------------------------------

bool parse_region_data(ConstByteView data, RegionRects* out) {
  out->rects.clear();
  ByteReader r(data);
  const uint32_t size = r.le32(), type = r.le32(), count = r.le32();
  (void)r.le32();   // RgnSize
  r.skip(16);       // Bounds
  if (!r.ok() || size < 32 || type != 1 || uint64_t{count} * 16 > r.remaining() + (size - 32)) [[unlikely]] return false;
  if (size > 32) r.skip(size - 32);
  if (uint64_t{count} * 16 > r.remaining()) [[unlikely]] return false;
  if (!out->rects.reserve(count)) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    IRect q{int32_t(r.le32()), int32_t(r.le32()), int32_t(r.le32()), int32_t(r.le32())};
    if (!out->rects.push_back(q)) [[unlikely]] return false;
  }
  return r.ok();
}

bool decode_dib(allocators::IAllocator& allocator, ConstByteView bmi, ConstByteView bits, bool pal_colors, ArrayView<const uint32_t> palette, bool alpha,
                Bitmap* out, bool* top_down_out, uint32_t rows) {
  ByteReader r(bmi);
  const uint32_t header = r.le32();
  int64_t width = 0, height = 0;
  uint32_t bpp = 0, compression = 0, used = 0;
  bool core = header == 12;
  if (core) {
    width = r.le16(), height = static_cast<int16_t>(r.le16());
    (void)r.le16();
    bpp = r.le16();
  } else {
    if (header < 16) [[unlikely]] return false;
    width = static_cast<int32_t>(r.le32()), height = static_cast<int32_t>(r.le32());
    (void)r.le16();
    bpp = r.le16();
    if (header >= 20) compression = r.le32();
    if (header >= 36) {
      r.skip(12);
      used = r.le32();
    }
  }
  if (!r.ok() || header > bmi.size()) [[unlikely]] return false;
  // The colour masks: in the V4/V5 header, or after a 40-byte header with BI_BITFIELDS (3) / BI_ALPHABITFIELDS (6).
  uint32_t masks[4] = {0, 0, 0, 0};
  uint64_t table_at = header;
  if (compression == 3 || compression == 6) {
    ByteReader m(bmi.subview(40 < bmi.size() ? 40 : bmi.size()));
    const uint32_t n = compression == 6 ? 4 : 3;
    for (uint32_t i = 0; i < n; ++i) masks[i] = m.le32();
    if (!m.ok()) [[unlikely]] return false;
    if (header == 40) table_at += n * 4;
    if (header >= 108) {   // the V4/V5 header's alpha mask
      ByteReader v(bmi.subview(52));
      masks[3] = v.le32();
    }
  }
  if (compression == 4 || compression == 5) {   // BI_JPEG, BI_PNG: a whole file in the bits
    media::Image decoded(allocator);
    if (!media::decode_image(bits, &decoded) || decoded.empty() || !out->create(decoded.width(), decoded.height())) [[unlikely]] return false;
    const ArrayView<uint32_t> src = decoded.frame(0);
    for (uint64_t i = 0; i < src.size(); ++i) out->pixels[i] = premultiply(src[i]);
    if (top_down_out) *top_down_out = true;
    return true;
  }
  const bool top_down = height < 0;
  if (top_down) height = -height;
  if (width <= 0 || height <= 0 || width > 65536 || height > 65536) [[unlikely]] return false;
  if (!(bpp == 1 || bpp == 2 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32)) [[unlikely]] return false;
  if (top_down_out) *top_down_out = top_down;
  // The colour table.
  uint32_t table[256];
  uint32_t colors = 0;
  if (bpp <= 8) {
    colors = used ? (used > 256 ? 256 : used) : (1u << bpp);
    ByteReader t(bmi.subview(table_at < bmi.size() ? table_at : bmi.size()));
    for (uint32_t i = 0; i < colors; ++i) {
      if (pal_colors) {
        const uint32_t index = t.le16();
        table[i] = index < palette.size() ? colorref_rgb(palette[index]) : 0xFF000000u;
      } else {
        const uint32_t b = t.u8(), g = t.u8(), rr = t.u8();
        if (!core) (void)t.u8();
        table[i] = 0xFF000000u | rr << 16 | g << 8 | b;
      }
    }
    if (!t.ok()) [[unlikely]] {
      // A short table: what is there, the rest black.
      for (uint32_t i = 0; i < colors; ++i) table[i] |= 0xFF000000u;
    }
  }
  const uint32_t h = static_cast<uint32_t>(rows && rows < height ? rows : height);
  const uint32_t w = static_cast<uint32_t>(width);
  if (!out->create(w, h, 0)) [[unlikely]] return false;
  // Run-length encoded bitmaps decode to indices first (undrawn pixels stay transparent).
  if (compression == 1 || compression == 2) {
    if (bpp != (compression == 1 ? 8u : 4u)) [[unlikely]] return false;
    ByteReader d(bits);
    uint32_t x = 0, y = 0;   // y counts from the bottom (or the top for a top-down bitmap)
    const auto put = [&](uint32_t index) {
      if (x < w && y < h) {
        const uint32_t row = top_down ? y : h - 1 - y;
        out->pixels[uint64_t{row} * w + x] = premultiply(index < colors ? table[index] : 0xFF000000u);
      }
      ++x;
    };
    while (d.remaining() >= 2 && y < h) {
      const uint8_t n = d.u8(), v = d.u8();
      if (n) {
        for (uint32_t i = 0; i < n; ++i) put(compression == 1 ? v : ((i & 1) ? v & 0x0F : v >> 4));
        continue;
      }
      if (v == 0) {
        x = 0, ++y;
      } else if (v == 1) {
        break;
      } else if (v == 2) {
        x += d.u8();
        y += d.u8();
      } else {
        const uint32_t count = v;
        const uint32_t bytes = compression == 1 ? count : (count + 1) / 2;
        const ConstByteView run = d.take(bytes);
        if (!d.ok()) [[unlikely]] return false;
        for (uint32_t i = 0; i < count; ++i) put(compression == 1 ? run[i] : ((i & 1) ? run[i / 2] & 0x0F : run[i / 2] >> 4));
        if (bytes & 1) d.skip(1);
      }
    }
    return true;
  }
  if (compression != 0 && compression != 3 && compression != 6) [[unlikely]] return false;
  const uint64_t stride = ((uint64_t{w} * bpp + 31) / 32) * 4;
  if (stride * h > bits.size()) [[unlikely]] return false;
  if (compression == 0 && bpp == 16) masks[0] = 0x7C00, masks[1] = 0x03E0, masks[2] = 0x001F;
  if (compression == 0 && bpp == 32) masks[0] = 0xFF0000, masks[1] = 0xFF00, masks[2] = 0xFF, masks[3] = alpha ? 0xFF000000u : 0;
  const auto channel = [](uint32_t v, uint32_t mask) -> uint32_t {
    if (!mask) return 0;
    const uint32_t shift = static_cast<uint32_t>(__builtin_ctz(mask));
    const uint32_t m = mask >> shift;
    const uint32_t x = (v >> shift) & m;
    return m == 0xFF ? x : (x * 255 + m / 2) / m;
  };
  for (uint32_t row = 0; row < h; ++row) {
    const ConstByteView src = bits.subview(uint64_t{row} * stride, stride);
    const uint32_t dst_row = top_down ? row : h - 1 - row;
    ArrayView<uint32_t> dst = out->pixels.view().subview(uint64_t{dst_row} * w, w);
    for (uint32_t x = 0; x < w; ++x) {
      uint32_t argb;
      if (bpp <= 8) {
        const uint32_t bit = x * bpp;
        const uint32_t index = (src[bit / 8] >> (8 - bpp - bit % 8)) & ((1u << bpp) - 1);
        argb = index < colors ? table[index] : 0xFF000000u;
        dst[x] = argb;
        continue;
      }
      if (bpp == 24) {
        const uint64_t at = uint64_t{x} * 3;
        dst[x] = 0xFF000000u | uint32_t{src[at + 2]} << 16 | uint32_t{src[at + 1]} << 8 | src[at];
        continue;
      }
      const uint64_t at = uint64_t{x} * (bpp / 8);
      const uint32_t v = bpp == 16 ? uint32_t{src[at]} | uint32_t{src[at + 1]} << 8
                                   : uint32_t{src[at]} | uint32_t{src[at + 1]} << 8 | uint32_t{src[at + 2]} << 16 | uint32_t{src[at + 3]} << 24;
      const uint32_t a = masks[3] && (alpha || compression == 6 || compression == 3) ? channel(v, masks[3]) : 255;
      const uint32_t rr = channel(v, masks[0]), g = channel(v, masks[1]), b = channel(v, masks[2]);
      if (alpha && bpp == 32 && compression == 0) {   // AlphaBlend's AC_SRC_ALPHA pixels are premultiplied already
        dst[x] = a << 24 | (rr > a ? a : rr) << 16 | (g > a ? a : g) << 8 | (b > a ? a : b);
        continue;
      }
      dst[x] = a << 24 | rr << 16 | g << 8 | b;
      dst[x] = premultiply(dst[x]);
      continue;
    }
    if (bpp <= 8 || bpp == 24)
      for (uint32_t& p : dst) p = premultiply(p);
  }
  return true;
}

// --- the device context ----------------------------------------------------------------------------------------------------------------

Dc::Dc(allocators::IAllocator& allocator, Canvas& canvas, TextEngine* text)
    : allocator_(allocator),
      canvas_(canvas),
      text_(text),
      table_(allocator),
      zombies_(allocator),
      s_(allocator),
      saved_(allocator),
      path_(allocator),
      effective_(allocator),
      paint_(allocator),
      stroker_(allocator),
      polys_(allocator),
      outline_(allocator),
      scratch_(allocator),
      mask_(allocator) {}

Dc::~Dc() = default;

bool Dc::begin(const Matrix& device, double width_px, double height_px, double width_mm, double height_mm, const Mask* base_clip, uint32_t handles) {
  device_ = device;
  width_px_ = width_px > 0 ? width_px : 1, height_px_ = height_px > 0 ? height_px : 1;
  width_mm_ = width_mm > 0 ? width_mm : width_px_ * 25.4 / 96, height_mm_ = height_mm > 0 ? height_mm : height_px_ * 25.4 / 96;
  base_clip_ = base_clip;
  table_.clear();
  zombies_.clear();
  saved_.clear();
  if (handles > kMaxHandles) handles = kMaxHandles;
  if (!table_.resize(handles ? handles : 1)) [[unlikely]] return false;
  // The stock objects.
  static constexpr uint32_t kBrushes[] = {0xFFFFFF, 0xC0C0C0, 0x808080, 0x404040, 0x000000};
  for (uint32_t i = 0; i < 20; ++i) {
    stock_[i] = make_object();
    if (!stock_[i]) [[unlikely]] return false;
    Object& o = *stock_[i];
    if (i <= 5 || i == 18) {
      o.kind = Kind::Brush;
      o.brush.style = i == 5 ? 1 : 0;
      o.brush.color = i < 5 ? kBrushes[i] : 0xFFFFFF;
    } else if ((i >= 6 && i <= 8) || i == 19) {
      o.kind = Kind::Pen;
      o.pen.style = i == 8 ? 5 : 0;
      o.pen.brush.color = i == 6 ? 0xFFFFFF : 0;
    } else if (i == 15) {
      o.kind = Kind::Palette;
      if (!o.palette.append(ArrayView<const uint32_t>(kDefaultPalette, 20))) [[unlikely]] return false;
    } else {
      o.kind = Kind::Font;
      o.font.height = i == 17 ? -11 : 16;
      o.font.weight = i == 13 ? 700 : 400;
      if (!o.font.face.append(i == 10 || i == 11 || i == 16 ? "Courier New" : i == 17 ? "Segoe UI" : "Arial")) [[unlikely]] return false;
    }
  }
  State fresh(allocator_);
  if (!copy_state(&s_, fresh)) [[unlikely]] return false;
  s_.pen = stock_[7].get(), s_.brush = stock_[0].get(), s_.font = stock_[13].get(), s_.palette = stock_[15].get();
  path_clear(&path_);
  path_valid_ = false;
  effective_dirty_ = true;
  return true;
}

bool Dc::copy_state(State* to, const State& from) {
  to->map_mode = from.map_mode, to->window_org = from.window_org, to->window_ext = from.window_ext, to->viewport_org = from.viewport_org;
  to->viewport_ext = from.viewport_ext, to->world = from.world, to->graphics_mode = from.graphics_mode;
  to->pen = from.pen, to->brush = from.brush, to->font = from.font, to->palette = from.palette;
  to->text_color = from.text_color, to->bk_color = from.bk_color, to->bk_mode = from.bk_mode, to->text_align = from.text_align;
  to->fill_mode = from.fill_mode, to->rop2 = from.rop2, to->stretch_mode = from.stretch_mode, to->arc_direction = from.arc_direction;
  to->miter_limit = from.miter_limit, to->brush_origin_x = from.brush_origin_x, to->brush_origin_y = from.brush_origin_y;
  to->position = from.position, to->layout = from.layout, to->icm_mode = from.icm_mode, to->relabs = from.relabs;
  to->break_extra = from.break_extra, to->break_count = from.break_count, to->char_extra = from.char_extra, to->adjustment = from.adjustment;
  to->has_clip = from.has_clip, to->has_meta = from.has_meta, to->in_path = from.in_path;
  if (from.has_clip && !to->clip.copy_from(from.clip)) [[unlikely]] return false;
  if (from.has_meta && !to->meta.copy_from(from.meta)) [[unlikely]] return false;
  return true;
}

// --- objects ---------------------------------------------------------------------------------------------------------------------------

bool Dc::create(uint32_t index, UniquePointer<Object> object) {
  if (index == 0 || index >= kMaxHandles) [[unlikely]] return false;   // (index 0 is the metafile itself)
  if (index >= table_.count() && !table_.resize(uint64_t{index} + 1)) [[unlikely]] return false;
  if (table_[index]) (void)remove(index);
  table_[index] = static_cast<UniquePointer<Object>&&>(object);
  return true;
}

int32_t Dc::free_slot() const {
  for (uint64_t i = 0; i < table_.count(); ++i)
    if (!table_[i]) return int32_t(i);
  return int32_t(table_.count());
}

Object* Dc::object(uint32_t index) {
  if (index & 0x80000000u) {
    const uint32_t n = index & 0x7FFFFFFFu;
    return n < 20 ? stock_[n].get() : nullptr;
  }
  return index < table_.count() ? table_[index].get() : nullptr;
}

bool Dc::select(uint32_t index) {
  Object* o = object(index);
  if (!o) [[unlikely]] return false;
  switch (o->kind) {
    case Kind::Pen: s_.pen = o; return true;
    case Kind::Brush: s_.brush = o; return true;
    case Kind::Font: s_.font = o; return true;
    case Kind::Palette: s_.palette = o; return true;
    case Kind::Region: {   // (WMF) selecting a region sets the clip to it
      return false;
    }
    default: return false;
  }
}

bool Dc::remove(uint32_t index) {
  if ((index & 0x80000000u) || index >= table_.count() || !table_[index]) [[unlikely]] return false;
  Object* o = table_[index].get();
  bool in_use = s_.pen == o || s_.brush == o || s_.font == o || s_.palette == o;
  for (const UniquePointer<State>& st : saved_) in_use |= st->pen == o || st->brush == o || st->font == o || st->palette == o;
  if (in_use) {   // still selected: it lives on until the end (GDI deletes it when it is deselected)
    if (!zombies_.push_back(static_cast<UniquePointer<Object>&&>(table_[index]))) [[unlikely]] return false;
  }
  table_[index].reset();
  return true;
}

uint32_t Dc::resolve(uint32_t c) const {
  const uint32_t kind = c >> 24;
  if (kind == 0x01) {   // PALETTEINDEX
    const ArrayView<const uint32_t> p = palette();
    const uint32_t i = c & 0xFFFF;
    return i < p.size() ? colorref_rgb(p[i]) : 0xFF000000u;
  }
  return colorref_rgb(c & 0xFFFFFF);   // RGB, PALETTERGB (0x02)
}

ArrayView<const uint32_t> Dc::palette() const { return s_.palette ? s_.palette->palette.view() : ArrayView<const uint32_t>(); }

// --- mapping ---------------------------------------------------------------------------------------------------------------------------

void Dc::set_map_mode(uint32_t mode) {
  if (mode < 1 || mode > 8) return;
  s_.map_mode = mode;
  // The metric modes: window units per millimetre, y up.
  double per_mm = 0;
  switch (mode) {
    case 2: per_mm = 10; break;            // MM_LOMETRIC
    case 3: per_mm = 100; break;           // MM_HIMETRIC
    case 4: per_mm = 100 / 25.4; break;    // MM_LOENGLISH
    case 5: per_mm = 1000 / 25.4; break;   // MM_HIENGLISH
    case 6: per_mm = 1440 / 25.4; break;   // MM_TWIPS
    case 7:                                // MM_ISOTROPIC starts as MM_LOMETRIC
      per_mm = 10;
      break;
    default: break;
  }
  if (mode == 1) {
    s_.window_ext = {1, 1}, s_.viewport_ext = {1, 1};
  } else if (per_mm > 0) {
    s_.window_ext = {width_mm_ * per_mm, height_mm_ * per_mm};
    s_.viewport_ext = {width_px_, -height_px_};
  }
}

void Dc::set_window_ext(double x, double y) {
  if (s_.map_mode < 7 || x == 0 || y == 0) return;   // only the scalable modes take extents
  s_.window_ext = {x, y};
}

void Dc::set_viewport_ext(double x, double y) {
  if (s_.map_mode < 7 || x == 0 || y == 0) return;
  s_.viewport_ext = {x, y};
}

void Dc::scale_window_ext(double xn, double xd, double yn, double yd) {
  if (s_.map_mode < 7 || xd == 0 || yd == 0 || xn == 0 || yn == 0) return;
  s_.window_ext = {s_.window_ext.x * xn / xd, s_.window_ext.y * yn / yd};
}

void Dc::scale_viewport_ext(double xn, double xd, double yn, double yd) {
  if (s_.map_mode < 7 || xd == 0 || yd == 0 || xn == 0 || yn == 0) return;
  s_.viewport_ext = {s_.viewport_ext.x * xn / xd, s_.viewport_ext.y * yn / yd};
}

void Dc::modify_world(const Matrix& m, uint32_t mode) {
  switch (mode) {
    case 1: s_.world = Matrix{}; break;                       // MWT_IDENTITY
    case 2: s_.world = multiply(m, s_.world); break;          // MWT_LEFTMULTIPLY
    case 3: s_.world = multiply(s_.world, m); break;          // MWT_RIGHTMULTIPLY
    case 4: s_.world = m; break;                              // MWT_SET
    default: break;
  }
}

Matrix Dc::logical_to_device() const {
  double sx = s_.viewport_ext.x / s_.window_ext.x, sy = s_.viewport_ext.y / s_.window_ext.y;
  if (s_.map_mode == 7) {   // MM_ISOTROPIC: the smaller scale on both axes, keeping the signs
    const double m = dmin(dabs(sx), dabs(sy));
    sx = sx < 0 ? -m : m, sy = sy < 0 ? -m : m;
  }
  const Matrix page{sx, 0, 0, sy, s_.viewport_org.x - s_.window_org.x * sx, s_.viewport_org.y - s_.window_org.y * sy};
  return multiply(s_.world, page);
}

Matrix Dc::device_to_canvas() const {
  // LAYOUT_RTL mirrors the device's x axis.
  Matrix m = device_;
  if (s_.layout & 1) m = multiply(Matrix{-1, 0, 0, 1, width_px_ - 1, 0}, m);
  return m;
}

bool Dc::save() {
  if (saved_.count() >= 4096) [[unlikely]] return false;
  UniquePointer<State> st = UniquePointer<State>::make(allocator_, allocator_);
  return st && copy_state(st.get(), s_) && saved_.push_back(static_cast<UniquePointer<State>&&>(st));
}

bool Dc::restore(int32_t which) {
  const int64_t n = int64_t(saved_.count());
  const int64_t target = which < 0 ? n + which : int64_t(which) - 1;
  if (target < 0 || target >= n) [[unlikely]] return false;
  if (!copy_state(&s_, *saved_[uint64_t(target)])) [[unlikely]] return false;
  while (int64_t(saved_.count()) > target) (void)saved_.remove_at(saved_.count() - 1);
  effective_dirty_ = true;
  return true;
}

void Dc::move_to(PointF p) {
  s_.position = p;
  if (s_.in_path && !path_move(&path_, logical_to_device().apply(p))) path_valid_ = false;
}

// --- clipping --------------------------------------------------------------------------------------------------------------------------

bool Dc::ensure_frame_mask(Mask* m, uint8_t value) {
  const Surface& t = canvas_.target();
  return t.valid() && m->create(t.width, t.height, value);
}

const Mask* Dc::effective_clip() {
  if (!s_.has_clip && !s_.has_meta) return base_clip_;
  if (effective_dirty_) {
    if (!ensure_frame_mask(&effective_, 255)) [[unlikely]] return base_clip_;
    effective_.recompute_box();
    if (s_.has_clip) effective_.combine(s_.clip, Mask::Op::Intersect);
    if (s_.has_meta) effective_.combine(s_.meta, Mask::Op::Intersect);
    if (base_clip_) effective_.combine(*base_clip_, Mask::Op::Intersect);
    effective_dirty_ = false;
  }
  return &effective_;
}

PlayStatus Dc::combine_clip(const Mask& shape, uint32_t mode) {
  // RGN_AND 1, RGN_OR 2, RGN_XOR 3, RGN_DIFF 4, RGN_COPY 5.
  if (mode < 1 || mode > 5) [[unlikely]] return PlayStatus::Corrupt;
  if (!s_.has_clip) {
    if (!ensure_frame_mask(&s_.clip, 255)) return PlayStatus::Ok;
    s_.clip.recompute_box();
  }
  static constexpr Mask::Op kOps[] = {Mask::Op::Intersect, Mask::Op::Intersect, Mask::Op::Union, Mask::Op::Xor, Mask::Op::Exclude, Mask::Op::Replace};
  s_.clip.combine(shape, kOps[mode]);
  s_.has_clip = true;
  effective_dirty_ = true;
  return PlayStatus::Ok;
}

bool Dc::region_mask(const RegionRects& rects, bool device_units, Mask* out) {
  if (!ensure_frame_mask(out, 0)) return false;
  const Matrix m = device_units ? device_to_canvas() : multiply(logical_to_device(), device_to_canvas());
  polys_.clear();
  for (const IRect& q : rects.rects) {
    const PointF c[4] = {m.apply({double(q.left), double(q.top)}), m.apply({double(q.right), double(q.top)}), m.apply({double(q.right), double(q.bottom)}),
                         m.apply({double(q.left), double(q.bottom)})};
    if (!polys_.add_positive(c)) [[unlikely]] return false;
  }
  return out->set_polygons(canvas_.rasterizer(), polys_, FillRule::Winding, false);
}

PlayStatus Dc::select_clip_region(const RegionRects* rects, uint32_t mode, bool device_units) {
  if (!rects) {   // RGN_COPY without a region: the default clip (none)
    if (mode != 5) [[unlikely]] return PlayStatus::Corrupt;
    s_.has_clip = false;
    effective_dirty_ = true;
    return PlayStatus::Ok;
  }
  if (!canvas_.target().valid()) return PlayStatus::Ok;
  Mask shape(allocator_);
  if (!region_mask(*rects, device_units, &shape)) [[unlikely]] return PlayStatus::OutOfMemory;
  return combine_clip(shape, mode);
}

PlayStatus Dc::clip_rect(double l, double t, double r, double b, bool exclude) {
  if (!canvas_.target().valid()) return PlayStatus::Ok;
  RegionRects rects(allocator_);
  // The rectangle in device pixels (right and bottom excluded), whatever the transform does to it.
  const Matrix m = logical_to_device();
  const PointF a = m.apply({l, t}), z = m.apply({r, b});
  const IRect q{round_i32(dmin(a.x, z.x)), round_i32(dmin(a.y, z.y)), round_i32(dmax(a.x, z.x)), round_i32(dmax(a.y, z.y))};
  if (!rects.rects.push_back(q)) [[unlikely]] return PlayStatus::OutOfMemory;
  Mask shape(allocator_);
  if (!region_mask(rects, true, &shape)) [[unlikely]] return PlayStatus::OutOfMemory;
  return combine_clip(shape, exclude ? 4 : 1);
}

PlayStatus Dc::offset_clip(double dx, double dy) {
  if (!s_.has_clip) return PlayStatus::Ok;
  const PointF d = multiply(logical_to_device(), device_to_canvas()).apply_vector({dx, dy});
  s_.clip.offset(round_i32(d.x), round_i32(d.y));
  effective_dirty_ = true;
  return PlayStatus::Ok;
}

PlayStatus Dc::set_meta_region() {
  // The meta region becomes the intersection of itself and the clip; the clip is reset.
  if (s_.has_clip) {
    if (!s_.has_meta) {
      if (!s_.meta.copy_from(s_.clip)) [[unlikely]] return PlayStatus::OutOfMemory;
    } else {
      s_.meta.combine(s_.clip, Mask::Op::Intersect);
    }
    s_.has_meta = true;
  }
  s_.has_clip = false;
  effective_dirty_ = true;
  return PlayStatus::Ok;
}

// --- paint -----------------------------------------------------------------------------------------------------------------------------

bool Dc::make_paint(const Brush& b, Paint* paint) {
  const Matrix to_canvas = device_to_canvas();
  const PointF origin = to_canvas.apply({double(s_.brush_origin_x), double(s_.brush_origin_y)});
  switch (b.style) {
    case 0:
      paint->set_solid(resolve(b.color));
      return true;
    case 2: {
      const uint32_t back = s_.bk_mode == 2 ? resolve(s_.bk_color) : 0;
      paint->set_hatch(b.hatch <= 5 ? b.hatch : 0, resolve(b.color), back, round_i32(origin.x), round_i32(origin.y));
      return true;
    }
    case 3: case 5: case 6: {
      if (!b.pattern.view().valid()) return false;
      // The pattern in reference device pixels from the brush origin (fill_device() colours a mono pattern first).
      const Matrix to_image = multiply(to_canvas.inverse(), Matrix::translation(-s_.brush_origin_x, -s_.brush_origin_y));
      paint->set_texture(b.pattern.view(), to_image, Wrap::Tile, Filter::Nearest);
      return true;
    }
    default:
      return false;
  }
}

PlayStatus Dc::fill_device(const Polygons& canvas_polys, FillRule rule, const Brush& brush, const Mask* extra) {
  if (brush.style == 1) return PlayStatus::Ok;   // BS_NULL
  canvas_.set_clip(effective_clip());
  const Brush* use = &brush;
  Brush tinted(allocator_);
  if (brush.mono && brush.pattern.view().valid()) {   // the mono pattern in the DC's colours
    if (!tinted.pattern.create(brush.pattern.width, brush.pattern.height)) [[unlikely]] return PlayStatus::OutOfMemory;
    const uint32_t fore = premultiply(resolve(s_.text_color)), back = premultiply(resolve(s_.bk_color));
    for (uint64_t i = 0; i < tinted.pattern.pixels.count(); ++i) tinted.pattern.pixels[i] = (brush.pattern.pixels[i] & 0xFFFFFF) ? back : fore;
    tinted.style = 3;
    use = &tinted;
  }
  if (!make_paint(*use, &paint_)) return PlayStatus::Ok;
  DrawMode mode;
  mode.rop2 = static_cast<uint8_t>(s_.rop2 >= 1 && s_.rop2 <= 16 ? s_.rop2 : 13);
  return canvas_.fill(canvas_polys, rule, false, paint_, mode, extra) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

// Strokes `path` (in the space `to_canvas` maps from) with `pen`.
PlayStatus Dc::stroke_lines(const Path& path, const Matrix& to_canvas, const Pen& pen) {
  const uint32_t style = pen.style & 0x0F;
  if (style == 5) return PlayStatus::Ok;   // PS_NULL
  const double device_scale = dmax(1e-9, device_to_canvas().scale());
  const bool cosmetic = !pen.geometric || pen.width <= 1;
  StrokeStyle st;
  Matrix stroke_to_canvas;
  Matrix from = Matrix{};
  if (cosmetic && !(pen.geometric && pen.width > 0 && pen.width * dsqrt(dabs(to_canvas.determinant())) > device_scale * 1.5)) {
    // One device pixel, in canvas space.
    stroke_to_canvas = Matrix{};
    from = to_canvas;
    st.width = device_scale;
    st.start_cap = st.end_cap = st.dash_cap = kCapFlat;
    st.join = kJoinMiter;
  } else {
    stroke_to_canvas = to_canvas;
    st.width = pen.width;
    const uint32_t cap = pen.style & 0xF00, join = pen.style & 0xF000;
    st.start_cap = st.end_cap = st.dash_cap = cap == 0x100 ? kCapSquare : cap == 0x200 ? kCapFlat : kCapRound;
    st.join = join == 0x1000 ? kJoinBevel : join == 0x2000 ? kJoinMiter : kJoinRound;
    if (!pen.geometric) st.start_cap = st.end_cap = st.dash_cap = kCapRound, st.join = kJoinRound;   // a wide old-style pen
  }
  st.miter_limit = s_.miter_limit;
  const double k = dsqrt(dabs(stroke_to_canvas.determinant()));
  if (!(k > 0)) return PlayStatus::Ok;
  st.tolerance = kTolerance / k;
  polys_.clear();
  if (!emfplus::flatten_path(path, from, st.tolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
  // Styles: cosmetic in device pixels, geometric in pen widths.
  double dashes[16];
  uint32_t n = 0;
  const double unit = cosmetic ? device_scale : st.width;
  const bool styled_wide_old = !pen.geometric && pen.width > 1;   // CreatePen draws wide styled pens solid
  if (!styled_wide_old) {
    switch (style) {
      case 1: dashes[n++] = 18, dashes[n++] = 6; break;
      case 2: dashes[n++] = 3, dashes[n++] = 3; break;
      case 3: dashes[n++] = 9, dashes[n++] = 6, dashes[n++] = 3, dashes[n++] = 6; break;
      case 4: dashes[n++] = 9, dashes[n++] = 3, dashes[n++] = 3, dashes[n++] = 3, dashes[n++] = 3, dashes[n++] = 3; break;
      case 8: dashes[n++] = 1, dashes[n++] = 1; break;
      case 7:
        for (double d : pen.styles)
          if (n < 16) dashes[n++] = d;
        break;
      default: break;
    }
    if (!cosmetic && style >= 1 && style <= 4) {   // geometric dashes are in widths
      for (uint32_t i = 0; i < n; ++i) dashes[i] /= 3;
    }
  }
  for (uint32_t i = 0; i < n; ++i) dashes[i] *= (style == 7 && !cosmetic) ? 1 : unit;
  // Gaps of a styled pen show the background colour in OPAQUE mode.
  const Brush* brush = &pen.brush;
  if (n && s_.bk_mode == 2) {
    outline_.clear();
    if (!stroker_.stroke(polys_, st, &outline_)) [[unlikely]] return PlayStatus::OutOfMemory;
    outline_.transform(stroke_to_canvas);
    Brush back(allocator_);
    back.color = s_.bk_color;
    const PlayStatus s = fill_device(outline_, FillRule::Winding, back);
    if (s != PlayStatus::Ok) [[unlikely]] return s;
  }
  if (n) st.dashes = ArrayView<const double>(dashes, n);
  outline_.clear();
  if (!stroker_.stroke(polys_, st, &outline_)) [[unlikely]] return PlayStatus::OutOfMemory;
  outline_.transform(stroke_to_canvas);
  return fill_device(outline_, FillRule::Winding, *brush);
}

bool Dc::append_to_path(const Path& logical) {
  const Matrix m = logical_to_device();
  for (uint64_t i = 0; i < logical.points.count(); ++i) {
    uint8_t type = logical.types[i];
    // A figure that starts where the path's current figure ends continues it (as GDI's path does for PolylineTo and friends).
    if ((type & kPointTypeMask) == kPointStart && path_.types.count() > 0 && i == 0 && !(path_.types[path_.types.count() - 1] & kPointClose)) {
      const PointF last = path_.points[path_.points.count() - 1], p = m.apply(logical.points[i]);
      if (dabs(last.x - p.x) < 1e-9 && dabs(last.y - p.y) < 1e-9) continue;
    }
    if (!path_.points.push_back(m.apply(logical.points[i])) || !path_.types.push_back(type)) [[unlikely]] return false;
  }
  path_valid_ = true;
  return true;
}

PlayStatus Dc::draw(const Path& logical, bool fill, bool stroke, bool inside_frame, double inset) {
  (void)inside_frame, (void)inset;
  if (s_.in_path) return append_to_path(logical) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
  const Matrix to_canvas = multiply(multiply(logical_to_device(), Matrix::translation(0.5, 0.5)), device_to_canvas());
  if (fill && s_.brush && s_.brush->kind == Kind::Brush) {
    polys_.clear();
    if (!emfplus::flatten_path(logical, to_canvas, kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
    const PlayStatus st = fill_device(polys_, s_.fill_mode == 2 ? FillRule::Winding : FillRule::Alternate, s_.brush->brush);
    if (st != PlayStatus::Ok) [[unlikely]] return st;
  }
  if (stroke && s_.pen && s_.pen->kind == Kind::Pen) return stroke_lines(logical, to_canvas, s_.pen->pen);
  return PlayStatus::Ok;
}

// --- figures ---------------------------------------------------------------------------------------------------------------------------

PlayStatus Dc::polyline(ArrayView<const PointF> p, bool to) {
  path_clear(&scratch_);
  if (p.size() == 0) return PlayStatus::Ok;
  bool ok = to ? path_move(&scratch_, s_.position) && path_line(&scratch_, p[0]) : path_move(&scratch_, p[0]);
  for (uint64_t i = 1; i < p.size() && ok; ++i) ok = path_line(&scratch_, p[i]);
  if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
  if (to) s_.position = p[p.size() - 1];
  return draw(scratch_, false, true);
}

PlayStatus Dc::line_to(PointF p) {
  const PointF line[1] = {p};
  return polyline(line, true);
}

PlayStatus Dc::polygon(ArrayView<const PointF> p) {
  const uint32_t counts[1] = {static_cast<uint32_t>(p.size())};
  return poly_polygon(p, counts);
}

PlayStatus Dc::poly_polygon(ArrayView<const PointF> p, ArrayView<const uint32_t> counts) {
  path_clear(&scratch_);
  uint64_t at = 0;
  for (uint32_t n : counts) {
    if (n > p.size() - at) [[unlikely]] return PlayStatus::Corrupt;
    if (n >= 2) {
      bool ok = path_move(&scratch_, p[at]);
      for (uint32_t i = 1; i < n && ok; ++i) ok = path_line(&scratch_, p[at + i]);
      if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
      path_close(&scratch_);
    }
    at += n;
  }
  return draw(scratch_, true, true);
}

PlayStatus Dc::poly_polyline(ArrayView<const PointF> p, ArrayView<const uint32_t> counts) {
  path_clear(&scratch_);
  uint64_t at = 0;
  for (uint32_t n : counts) {
    if (n > p.size() - at) [[unlikely]] return PlayStatus::Corrupt;
    bool ok = n == 0 || path_move(&scratch_, p[at]);
    for (uint32_t i = 1; i < n && ok; ++i) ok = path_line(&scratch_, p[at + i]);
    if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
    at += n;
  }
  return draw(scratch_, false, true);
}

PlayStatus Dc::poly_bezier(ArrayView<const PointF> p, bool to) {
  path_clear(&scratch_);
  uint64_t first = 0;
  bool ok;
  if (to) {
    ok = path_move(&scratch_, s_.position);
  } else {
    if (p.size() < 1) return PlayStatus::Ok;
    ok = path_move(&scratch_, p[0]);
    first = 1;
  }
  if ((p.size() - first) % 3 != 0) [[unlikely]] return PlayStatus::Corrupt;
  for (uint64_t i = first; i + 2 < p.size() && ok; i += 3) ok = path_bezier(&scratch_, p[i], p[i + 1], p[i + 2]);
  if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
  if (to && p.size()) s_.position = p[p.size() - 1];
  return draw(scratch_, false, true);
}

PlayStatus Dc::poly_draw(ArrayView<const PointF> p, ArrayView<const uint8_t> types) {
  // PT_CLOSEFIGURE 1, PT_LINETO 2, PT_BEZIERTO 4, PT_MOVETO 6.
  if (types.size() != p.size()) [[unlikely]] return PlayStatus::Corrupt;
  path_clear(&scratch_);
  if (!path_move(&scratch_, s_.position)) [[unlikely]] return PlayStatus::OutOfMemory;
  PointF start = s_.position;
  for (uint64_t i = 0; i < p.size(); ++i) {
    const uint8_t t = types[i] & ~1u;
    bool ok = true;
    if (t == 6) {
      ok = path_move(&scratch_, p[i]);
      start = p[i];
    } else if (t == 2) {
      ok = path_line(&scratch_, p[i]);
    } else if (t == 4) {
      if (i + 2 >= p.size()) [[unlikely]] return PlayStatus::Corrupt;
      ok = path_bezier(&scratch_, p[i], p[i + 1], p[i + 2]);
      i += 2;
    } else {
      return PlayStatus::Corrupt;
    }
    if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
    if (types[i] & 1) {
      path_close(&scratch_);
      if (!path_move(&scratch_, start)) [[unlikely]] return PlayStatus::OutOfMemory;
    }
    s_.position = p[i];
  }
  return draw(scratch_, false, true);
}

bool Dc::box_device(double* l, double* t, double* r, double* b) const {
  // GM_COMPATIBLE: the right and bottom edges are excluded (in device pixels).
  if (s_.graphics_mode == 2) return true;
  const Matrix m = logical_to_device();
  if (!m.axis_aligned() || !m.invertible()) return true;
  PointF a = m.apply({*l, *t}), z = m.apply({*r, *b});
  if (a.x > z.x) a.x -= 1; else z.x -= 1;
  if (a.y > z.y) a.y -= 1; else z.y -= 1;
  const Matrix inv = m.inverse();
  const PointF la = inv.apply(a), lz = inv.apply(z);
  *l = la.x, *t = la.y, *r = lz.x, *b = lz.y;
  return true;
}

PlayStatus Dc::shape(Shape kind, double l, double t, double r, double b, PointF a, PointF z) {
  if (kind != kArc && kind != kArcTo) (void)box_device(&l, &t, &r, &b);
  // PS_INSIDEFRAME: the figure shrinks by half the pen's width so that the pen stays inside the box.
  if (s_.pen && s_.pen->kind == Kind::Pen && (s_.pen->pen.style & 0x0F) == 6 && s_.pen->pen.width > 1 && kind != kArc && kind != kArcTo) {
    const double h = s_.pen->pen.width / 2;
    const double sx = r >= l ? h : -h, sy = b >= t ? h : -h;
    l += sx, r -= sx, t += sy, b -= sy;
  }
  path_clear(&scratch_);
  const double cx = (l + r) / 2, cy = (t + b) / 2, rx = (r - l) / 2, ry = (b - t) / 2;
  bool ok = true;
  if (kind == kRectangle) {
    ok = path_move(&scratch_, {l, t}) && path_line(&scratch_, {r, t}) && path_line(&scratch_, {r, b}) && path_line(&scratch_, {l, b});
    path_close(&scratch_);
  } else if (kind == kEllipse) {
    ok = path_arc(&scratch_, cx, cy, rx, ry, 0, 360, true);
    path_close(&scratch_);
  } else if (kind == kRoundRect) {
    const double ex = dmin(dabs(a.x), dabs(r - l)) / 2 * (r >= l ? 1 : -1), ey = dmin(dabs(a.y), dabs(b - t)) / 2 * (b >= t ? 1 : -1);
    ok = path_arc(&scratch_, r - ex, t + ey, ex, ey, 270, 90, true) && path_arc(&scratch_, r - ex, b - ey, ex, ey, 0, 90, false) &&
         path_arc(&scratch_, l + ex, b - ey, ex, ey, 90, 90, false) && path_arc(&scratch_, l + ex, t + ey, ex, ey, 180, 90, false);
    path_close(&scratch_);
  } else {
    // The radials through `a` and `z`, counter-clockwise by default (in device space).
    const double a0 = datan2(a.y - cy, a.x - cx) * 180 / kPi, a1 = datan2(z.y - cy, z.x - cx) * 180 / kPi;
    const bool flipped = logical_to_device().determinant() < 0;
    const bool clockwise = (s_.arc_direction == 2) != flipped;
    double sweep = clockwise ? dmod(a1 - a0, 360) : -dmod(a0 - a1, 360);
    if (sweep == 0) sweep = clockwise ? 360 : -360;
    if (kind == kPie) {
      ok = path_move(&scratch_, {cx, cy}) && path_arc(&scratch_, cx, cy, rx, ry, a0, sweep, false);
      path_close(&scratch_);
    } else if (kind == kArcTo) {
      ok = path_move(&scratch_, s_.position) && path_arc(&scratch_, cx, cy, rx, ry, a0, sweep, false);
      if (ok) s_.position = scratch_.points[scratch_.points.count() - 1];
    } else {
      ok = path_arc(&scratch_, cx, cy, rx, ry, a0, sweep, true);
      if (kind == kChord) path_close(&scratch_);
    }
  }
  if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
  const bool fill = kind != kArc && kind != kArcTo;
  return draw(scratch_, fill, true);
}

PlayStatus Dc::angle_arc(PointF c, double radius, double start, double sweep) {
  // Angles counter-clockwise from the x axis (y down): the clockwise convention of path_arc negates them.
  path_clear(&scratch_);
  if (!path_move(&scratch_, s_.position) || !path_arc(&scratch_, c.x, c.y, radius, radius, -start, -sweep, false)) [[unlikely]]
    return PlayStatus::OutOfMemory;
  s_.position = scratch_.points[scratch_.points.count() - 1];
  return draw(scratch_, false, true);
}

PlayStatus Dc::set_pixel(PointF p, uint32_t color) {
  const PointF d = logical_to_device().apply(p);
  const double x = dfloor(d.x + 0.5), y = dfloor(d.y + 0.5);
  const Matrix m = device_to_canvas();
  const PointF c[4] = {m.apply({x, y}), m.apply({x + 1, y}), m.apply({x + 1, y + 1}), m.apply({x, y + 1})};
  polys_.clear();
  if (!polys_.add_positive(c)) [[unlikely]] return PlayStatus::OutOfMemory;
  canvas_.set_clip(effective_clip());
  paint_.set_solid(resolve(color));
  DrawMode mode;
  mode.composite = CompositeMode::Copy;
  return canvas_.fill(polys_, FillRule::Winding, false, paint_, mode) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

PlayStatus Dc::flood_fill(PointF p, uint32_t color, uint32_t mode) {
  const Surface& t = canvas_.target();
  if (!t.valid() || !s_.brush || s_.brush->kind != Kind::Brush) return PlayStatus::Ok;
  const PointF d = multiply(multiply(logical_to_device(), Matrix::translation(0.5, 0.5)), device_to_canvas()).apply(p);
  const int32_t sx = floor_i32(d.x), sy = floor_i32(d.y);
  if (sx < 0 || sy < 0 || uint32_t(sx) >= t.width || uint32_t(sy) >= t.height) return PlayStatus::Ok;
  const uint32_t key = resolve(color);
  const Mask* clip = effective_clip();
  // FLOODFILLBORDER 0: everything up to the border colour; FLOODFILLSURFACE 1: the area of that colour.
  const auto inside = [&](int32_t x, int32_t y) {
    if (clip && clip->at(x, y) == 0) return false;
    const bool match = same_rgb(t.pixels[uint64_t(y) * t.width + uint32_t(x)], key);
    return mode == 1 ? match : !match;
  };
  if (!inside(sx, sy)) return PlayStatus::Ok;
  Mask filled(allocator_);
  if (!filled.create(t.width, t.height, 0)) [[unlikely]] return PlayStatus::OutOfMemory;
  struct Seed {
    int32_t x, y;
  };
  List<Seed> stack(allocator_);
  if (!stack.push_back(Seed{sx, sy})) [[unlikely]] return PlayStatus::OutOfMemory;
  while (stack.count()) {
    const Seed s = stack[stack.count() - 1];
    (void)stack.remove_at(stack.count() - 1);
    if (filled.at(s.x, s.y) || !inside(s.x, s.y)) continue;
    int32_t l = s.x, r = s.x;
    while (l > 0 && !filled.at(l - 1, s.y) && inside(l - 1, s.y)) --l;
    while (uint32_t(r + 1) < t.width && !filled.at(r + 1, s.y) && inside(r + 1, s.y)) ++r;
    filled.writable_row(s.y).subview(uint64_t(l), uint64_t(r - l + 1)).fill(255);
    for (int32_t dy = -1; dy <= 1; dy += 2) {
      const int32_t y = s.y + dy;
      if (y < 0 || uint32_t(y) >= t.height) continue;
      bool run = false;
      for (int32_t x = l; x <= r; ++x) {
        const bool open = !filled.at(x, y) && inside(x, y);
        if (open && !run && !stack.push_back(Seed{x, y})) [[unlikely]] return PlayStatus::OutOfMemory;
        run = open;
      }
    }
  }
  filled.recompute_box();
  const IRect box = filled.box();
  polys_.clear();
  const PointF c[4] = {{double(box.left), double(box.top)}, {double(box.right), double(box.top)}, {double(box.right), double(box.bottom)},
                       {double(box.left), double(box.bottom)}};
  if (!polys_.add_contour(c, true)) [[unlikely]] return PlayStatus::OutOfMemory;
  return fill_device(polys_, FillRule::Winding, s_.brush->brush, &filled);
}

PlayStatus Dc::gradient_fill(ArrayView<const PointF> points, ArrayView<const uint32_t> colors, ArrayView<const uint32_t> indexes, uint32_t mode) {
  // colors: straight 0xAARRGGBB per vertex. GRADIENT_FILL_RECT_H 0, RECT_V 1, TRIANGLE 2.
  const Surface& t = canvas_.target();
  if (!t.valid()) return PlayStatus::Ok;
  if (mode > 2 || colors.size() != points.size()) [[unlikely]] return PlayStatus::Corrupt;
  const Matrix to_canvas = multiply(multiply(logical_to_device(), Matrix::translation(0.5, 0.5)), device_to_canvas());
  canvas_.set_clip(effective_clip());
  DrawMode copy;
  copy.composite = CompositeMode::Copy;
  const uint32_t per = mode == 2 ? 3 : 2;
  if (indexes.size() % per) [[unlikely]] return PlayStatus::Corrupt;
  for (uint64_t k = 0; k < indexes.size(); k += per) {
    for (uint32_t i = 0; i < per; ++i)
      if (indexes[k + i] >= points.size()) [[unlikely]] return PlayStatus::Corrupt;
    if (mode < 2) {
      const PointF a = points[indexes[k]], b = points[indexes[k + 1]];
      const RectF box{dmin(a.x, b.x), dmin(a.y, b.y), dabs(b.x - a.x), dabs(b.y - a.y)};
      if (box.width == 0 || box.height == 0) continue;
      // The gradient along x (or y) of the rectangle, from the first vertex's colour to the second's.
      const bool h = mode == 0;
      const bool reversed = h ? a.x > b.x : a.y > b.y;
      const uint32_t c0 = colors[indexes[k + (reversed ? 1 : 0)]], c1 = colors[indexes[k + (reversed ? 0 : 1)]];
      Matrix to_brush = to_canvas.inverse();
      RectF grad = box;
      if (!h) {   // a vertical gradient: brush space with x along the logical y axis
        to_brush = multiply(to_brush, Matrix{0, 1, 1, 0, 0, 0});
        grad = RectF{box.y, box.x, box.height, box.width};
      }
      if (!paint_.set_linear(to_brush, grad, c0, c1, ArrayView<const BlendStop>(), false, Wrap::Clamp, false)) [[unlikely]] return PlayStatus::OutOfMemory;
      polys_.clear();
      const PointF c[4] = {to_canvas.apply({box.x, box.y}), to_canvas.apply({box.right(), box.y}), to_canvas.apply({box.right(), box.bottom()}),
                           to_canvas.apply({box.x, box.bottom()})};
      if (!polys_.add_positive(c)) [[unlikely]] return PlayStatus::OutOfMemory;
      if (!canvas_.fill(polys_, FillRule::Winding, false, paint_, copy)) [[unlikely]] return PlayStatus::OutOfMemory;
      continue;
    }
    // A triangle with its vertex colours interpolated (barycentric, in canvas space).
    const PointF v[3] = {to_canvas.apply(points[indexes[k]]), to_canvas.apply(points[indexes[k + 1]]), to_canvas.apply(points[indexes[k + 2]])};
    const uint32_t col[3] = {colors[indexes[k]], colors[indexes[k + 1]], colors[indexes[k + 2]]};
    const double area = cross(v[1] - v[0], v[2] - v[0]);
    if (dabs(area) < 1e-12) continue;
    polys_.clear();
    if (!polys_.add_positive(ArrayView<const PointF>(v, 3)) || !mask_.create(t.width, t.height, 0) ||
        !mask_.set_polygons(canvas_.rasterizer(), polys_, FillRule::Winding, false)) [[unlikely]]
      return PlayStatus::OutOfMemory;
    const Mask* clip = effective_clip();
    const IRect box = mask_.box();
    for (int32_t y = box.top; y < box.bottom; ++y) {
      for (int32_t x = box.left; x < box.right; ++x) {
        const uint32_t cover = div255(uint32_t{mask_.at(x, y)} * (clip ? clip->at(x, y) : 255));
        if (!cover) continue;
        const PointF p{x + 0.5, y + 0.5};
        const double w1 = cross(v[2] - v[1], p - v[1]) / area, w2 = cross(v[0] - v[2], p - v[2]) / area, w3 = 1 - w1 - w2;
        uint32_t out = 0;
        for (int ch = 0; ch < 4; ++ch) {
          const double c = ((col[0] >> (8 * ch)) & 0xFF) * w1 + ((col[1] >> (8 * ch)) & 0xFF) * w2 + ((col[2] >> (8 * ch)) & 0xFF) * w3;
          out |= uint32_t(dclamp(c + 0.5, 0, 255)) << (8 * ch);
        }
        uint32_t& d = t.pixels[uint64_t(y) * t.width + uint32_t(x)];
        d = lerp_premultiplied(d, premultiply(out), cover);
      }
    }
    canvas_.add_damage(box);
  }
  return PlayStatus::Ok;
}

// --- regions ---------------------------------------------------------------------------------------------------------------------------

PlayStatus Dc::fill_region(const RegionRects& rects, const Brush* brush) {
  if (!brush) {
    if (!s_.brush || s_.brush->kind != Kind::Brush) return PlayStatus::Ok;
    brush = &s_.brush->brush;
  }
  const Matrix m = multiply(logical_to_device(), device_to_canvas());
  polys_.clear();
  for (const IRect& q : rects.rects) {
    const PointF c[4] = {m.apply({double(q.left), double(q.top)}), m.apply({double(q.right), double(q.top)}), m.apply({double(q.right), double(q.bottom)}),
                         m.apply({double(q.left), double(q.bottom)})};
    if (!polys_.add_positive(c)) [[unlikely]] return PlayStatus::OutOfMemory;
  }
  Polygons area(allocator_);
  if (!area.append(polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
  return fill_device(area, FillRule::Winding, *brush);
}

PlayStatus Dc::frame_region(const RegionRects& rects, const Brush* brush, double w, double h) {
  if (!canvas_.target().valid()) return PlayStatus::Ok;
  Mask region(allocator_);
  if (!region_mask(rects, false, &region)) [[unlikely]] return PlayStatus::OutOfMemory;
  // The frame: the region less the region shrunk by the frame's width and height (in canvas pixels).
  const PointF d = multiply(logical_to_device(), device_to_canvas()).apply_vector({w, h});
  const int32_t fw = round_i32(dabs(d.x)) > 0 ? round_i32(dabs(d.x)) : 1, fh = round_i32(dabs(d.y)) > 0 ? round_i32(dabs(d.y)) : 1;
  Mask inner(allocator_);
  if (!inner.copy_from(region) || !inner.erode(allocator_, uint32_t(fw - 1), uint32_t(fh - 1))) [[unlikely]] return PlayStatus::OutOfMemory;
  region.combine(inner, Mask::Op::Exclude);
  if (!brush) {
    if (!s_.brush || s_.brush->kind != Kind::Brush) return PlayStatus::Ok;
    brush = &s_.brush->brush;
  }
  const IRect box = region.box();
  polys_.clear();
  const PointF c[4] = {{double(box.left), double(box.top)}, {double(box.right), double(box.top)}, {double(box.right), double(box.bottom)},
                       {double(box.left), double(box.bottom)}};
  if (!polys_.add_contour(c, true)) [[unlikely]] return PlayStatus::OutOfMemory;
  Polygons area(allocator_);
  if (!area.append(polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
  return fill_device(area, FillRule::Winding, *brush, &region);
}

PlayStatus Dc::invert_region(const RegionRects& rects) {
  const Matrix m = multiply(logical_to_device(), device_to_canvas());
  polys_.clear();
  for (const IRect& q : rects.rects) {
    const PointF c[4] = {m.apply({double(q.left), double(q.top)}), m.apply({double(q.right), double(q.top)}), m.apply({double(q.right), double(q.bottom)}),
                         m.apply({double(q.left), double(q.bottom)})};
    if (!polys_.add_positive(c)) [[unlikely]] return PlayStatus::OutOfMemory;
  }
  canvas_.set_clip(effective_clip());
  return canvas_.blit(polys_, nullptr, Matrix{}, nullptr, 0x55) ? PlayStatus::Ok : PlayStatus::OutOfMemory;   // DSTINVERT
}

// --- paths -----------------------------------------------------------------------------------------------------------------------------

void Dc::begin_path() {
  path_clear(&path_);
  path_valid_ = false;
  s_.in_path = true;
}

void Dc::abort_path() {
  path_clear(&path_);
  path_valid_ = false;
  s_.in_path = false;
}

void Dc::close_figure() {
  if (s_.in_path) path_close(&path_);
}

PlayStatus Dc::fill_path(bool fill, bool stroke) {
  if (s_.in_path) [[unlikely]] return PlayStatus::Corrupt;   // the bracket is still open
  // The path is in device coordinates: back to logical units for the pen (exact while the transform is the one it was made with).
  const Matrix to_canvas = multiply(Matrix::translation(0.5, 0.5), device_to_canvas());
  PlayStatus status = PlayStatus::Ok;
  if (fill && s_.brush && s_.brush->kind == Kind::Brush) {
    // Every figure closed for the fill.
    Path closed(allocator_);
    if (!closed.copy_from(path_)) [[unlikely]] return PlayStatus::OutOfMemory;
    polys_.clear();
    if (!emfplus::flatten_path(closed, to_canvas, kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
    status = fill_device(polys_, s_.fill_mode == 2 ? FillRule::Winding : FillRule::Alternate, s_.brush->brush);
  }
  if (status == PlayStatus::Ok && stroke && s_.pen && s_.pen->kind == Kind::Pen) {
    const Matrix l2d = logical_to_device();
    if (l2d.invertible()) {
      Path logical(allocator_);
      if (!logical.copy_from(path_)) [[unlikely]] return PlayStatus::OutOfMemory;
      const Matrix back = l2d.inverse();
      for (PointF& p : logical.points) p = back.apply(p);
      status = stroke_lines(logical, multiply(l2d, to_canvas), s_.pen->pen);
    }
  }
  path_clear(&path_);
  path_valid_ = false;
  return status;
}

PlayStatus Dc::flatten_path() {
  Polygons flat(allocator_);
  if (!emfplus::flatten_path(path_, Matrix{}, kTolerance, &flat)) [[unlikely]] return PlayStatus::OutOfMemory;
  path_clear(&path_);
  for (const Polygons::Contour& c : flat.contours) {
    const ArrayView<const PointF> pts = flat.contour(c);
    for (uint64_t i = 0; i < pts.size(); ++i)
      if (!(i ? path_line(&path_, pts[i]) : path_move(&path_, pts[i]))) [[unlikely]] return PlayStatus::OutOfMemory;
    if (c.closed) path_close(&path_);
  }
  return PlayStatus::Ok;
}

PlayStatus Dc::widen_path() {
  if (!s_.pen || s_.pen->kind != Kind::Pen) return PlayStatus::Ok;
  const Pen& pen = s_.pen->pen;
  const Matrix l2d = logical_to_device();
  if (!l2d.invertible()) return PlayStatus::Ok;
  // Stroke in logical units (a cosmetic pen: one device pixel), the outline back in device coordinates.
  const Matrix back = l2d.inverse();
  Path logical(allocator_);
  if (!logical.copy_from(path_)) [[unlikely]] return PlayStatus::OutOfMemory;
  for (PointF& p : logical.points) p = back.apply(p);
  Polygons lines(allocator_);
  if (!emfplus::flatten_path(logical, Matrix{}, kTolerance / dmax(1e-9, l2d.scale()), &lines)) [[unlikely]] return PlayStatus::OutOfMemory;
  StrokeStyle st;
  st.width = pen.geometric && pen.width > 0 ? pen.width : 1 / dmax(1e-9, l2d.scale());
  const uint32_t cap = pen.style & 0xF00, join = pen.style & 0xF000;
  st.start_cap = st.end_cap = cap == 0x100 ? kCapSquare : cap == 0x200 ? kCapFlat : kCapRound;
  st.join = join == 0x1000 ? kJoinBevel : join == 0x2000 ? kJoinMiter : kJoinRound;
  st.miter_limit = s_.miter_limit;
  Polygons out(allocator_);
  if (!stroker_.stroke(lines, st, &out)) [[unlikely]] return PlayStatus::OutOfMemory;
  out.transform(l2d);
  path_clear(&path_);
  for (const Polygons::Contour& c : out.contours) {
    const ArrayView<const PointF> pts = out.contour(c);
    for (uint64_t i = 0; i < pts.size(); ++i)
      if (!(i ? path_line(&path_, pts[i]) : path_move(&path_, pts[i]))) [[unlikely]] return PlayStatus::OutOfMemory;
    path_close(&path_);
  }
  return PlayStatus::Ok;
}

PlayStatus Dc::select_clip_path(uint32_t mode) {
  if (s_.in_path) [[unlikely]] return PlayStatus::Corrupt;
  if (!canvas_.target().valid()) return PlayStatus::Ok;
  Mask shape(allocator_);
  polys_.clear();
  if (!emfplus::flatten_path(path_, device_to_canvas(), kTolerance, &polys_) || !ensure_frame_mask(&shape, 0) ||
      !shape.set_polygons(canvas_.rasterizer(), polys_, s_.fill_mode == 2 ? FillRule::Winding : FillRule::Alternate, false)) [[unlikely]]
    return PlayStatus::OutOfMemory;
  path_clear(&path_);
  return combine_clip(shape, mode);
}

// --- bitmaps ---------------------------------------------------------------------------------------------------------------------------

namespace {

// HALFTONE's colour adjustment of a picture (COLORADJUSTMENT): negative, gammas, reference black and white, contrast, brightness,
// colourfulness and red-green tint.
void adjust_colors(Bitmap* b, const ColorAdjustment& ca) {
  const bool identity = ca.values == 0 && ca.red_gamma == 10000 && ca.green_gamma == 10000 && ca.blue_gamma == 10000 && ca.black == 0 && ca.white == 10000 &&
                        ca.contrast == 0 && ca.brightness == 0 && ca.colorfulness == 0 && ca.tint == 0;
  if (identity) return;
  uint8_t table[3][256];
  const uint16_t gammas[3] = {ca.red_gamma, ca.green_gamma, ca.blue_gamma};
  for (int c = 0; c < 3; ++c) {
    const double g = dclamp(gammas[c] / 10000.0, 0.25, 6.5);
    for (uint32_t v = 0; v < 256; ++v) {
      double x = v / 255.0;
      x = dclamp((x - ca.black / 10000.0) / dmax(1e-6, (ca.white - ca.black) / 10000.0), 0, 1);   // reference black and white
      x = fmath::pow(x > 0 ? x : 1e-12, 1 / g) * (x > 0);
      x = (x - 0.5) * (1 + ca.contrast / 100.0) + 0.5 + ca.brightness / 100.0;
      table[c][v] = static_cast<uint8_t>(dclamp(x * 255 + 0.5, 0, 255));
    }
  }
  const double sat = 1 + ca.colorfulness / 100.0, tint = ca.tint / 100.0;
  for (uint32_t& p : b->pixels) {
    const uint32_t s = unpremultiply(p);
    double r = table[0][(s >> 16) & 0xFF], g = table[1][(s >> 8) & 0xFF], bl = table[2][s & 0xFF];
    const double luma = 0.299 * r + 0.587 * g + 0.114 * bl;
    r = luma + (r - luma) * sat, g = luma + (g - luma) * sat, bl = luma + (bl - luma) * sat;
    r -= tint * 32, g += tint * 32;   // red-green tint: positive towards green
    if (ca.values & 1) r = 255 - r, g = 255 - g, bl = 255 - bl;   // CA_NEGATIVE
    const auto c8 = [](double v) { return uint32_t(dclamp(v + 0.5, 0, 255)); };
    p = premultiply((s & 0xFF000000u) | c8(r) << 16 | c8(g) << 8 | c8(bl));
  }
}

}  // namespace

PlayStatus Dc::blit(const PointF dst[3], const Bitmap* source, const RectF& src, uint32_t rop, const Bitmap* mask, PointF mask_at) {
  const Matrix l2c = multiply(logical_to_device(), device_to_canvas());
  const PointF a = l2c.apply(dst[0]), b = l2c.apply(dst[1]), c = l2c.apply(dst[2]);
  polys_.clear();
  const PointF area[4] = {a, b, b + c - a, c};
  if (!polys_.add_contour(area, true)) [[unlikely]] return PlayStatus::OutOfMemory;
  // Canvas -> source pixels: the parallelogram onto the source rectangle.
  Matrix to_source{};
  bool have_source = source && source->view().valid() && src.width != 0 && src.height != 0;
  if (have_source) {
    const PointF ex = (b - a) * (1 / src.width), ey = (c - a) * (1 / src.height);
    const Matrix src_to_canvas{ex.x, ex.y, ey.x, ey.y, a.x - src.x * ex.x - src.y * ey.x, a.y - src.x * ex.y - src.y * ey.y};
    if (!src_to_canvas.invertible()) return PlayStatus::Ok;
    to_source = src_to_canvas.inverse();
  }
  Bitmap adjusted(allocator_);
  const Bitmap* picture = source;
  if (have_source && s_.stretch_mode == 4) {   // HALFTONE: the colour adjustment
    if (!adjusted.create(source->width, source->height)) [[unlikely]] return PlayStatus::OutOfMemory;
    (void)adjusted.pixels.view().copy_from(source->pixels.view());
    adjust_colors(&adjusted, s_.adjustment);
    picture = &adjusted;
  }
  const uint8_t fore = (rop >> 16) & 0xFF, back = (rop >> 24) & 0xFF;
  const bool uses_pattern = ((fore >> 4) & 3) != (fore & 3) || (mask && ((back >> 4) & 3) != (back & 3));
  Paint* pattern = nullptr;
  if (uses_pattern && s_.brush && s_.brush->kind == Kind::Brush && s_.brush->brush.style != 1) {
    if (make_paint(s_.brush->brush, &paint_)) pattern = &paint_;
  }
  const ImageView view = have_source ? picture->view() : ImageView{};
  const Mask* clip = effective_clip();
  // SRCCOPY of a picture scaled with HALFTONE: filtered, as GDI's halftone stretch smooths.
  if (!mask && fore == 0xCC && have_source && s_.stretch_mode == 4) {
    canvas_.set_clip(clip);
    DrawMode copy;
    copy.composite = CompositeMode::Copy;
    Bitmap opaque(allocator_);
    if (!opaque.create(picture->width, picture->height)) [[unlikely]] return PlayStatus::OutOfMemory;
    for (uint64_t i = 0; i < opaque.pixels.count(); ++i) opaque.pixels[i] = picture->pixels[i] | 0xFF000000u;
    const double shrink = dsqrt(dabs(to_source.determinant()));
    return canvas_.draw_image(polys_, false, opaque.view(), to_source, shrink > 1 ? Filter::Box : Filter::Bilinear, Wrap::Extend, 0, 255, copy)
               ? PlayStatus::Ok
               : PlayStatus::OutOfMemory;
  }
  if (!mask) {
    canvas_.set_clip(clip);
    return canvas_.blit(polys_, have_source ? &view : nullptr, to_source, pattern, fore) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
  }
  // MaskBlt / PlgBlt with a mask: the foreground ROP where the mask is 1, the background ROP where it is 0.
  const Surface& t = canvas_.target();
  if (!t.valid() || !mask->view().valid()) return PlayStatus::Ok;
  Mask ones(allocator_), clip_one(allocator_), clip_zero(allocator_);
  if (!ones.create(t.width, t.height, 0)) [[unlikely]] return PlayStatus::OutOfMemory;
  const Matrix to_mask = multiply(to_source, Matrix::translation(mask_at.x - src.x, mask_at.y - src.y));
  for (int32_t y = 0; y < int32_t(t.height); ++y) {
    ArrayView<uint8_t> row = ones.writable_row(y);
    for (int32_t x = 0; x < int32_t(t.width); ++x) {
      const PointF m = to_mask.apply({x + 0.5, y + 0.5});
      const int32_t mx = floor_i32(m.x), my = floor_i32(m.y);
      if (mx < 0 || my < 0 || uint32_t(mx) >= mask->width || uint32_t(my) >= mask->height) continue;
      row[uint32_t(x)] = (mask->pixels[uint64_t(my) * mask->width + uint32_t(mx)] & 0xFFFFFF) ? 255 : 0;
    }
  }
  ones.recompute_box();
  if (!clip_one.copy_from(ones) || !clip_zero.create(t.width, t.height, 255)) [[unlikely]] return PlayStatus::OutOfMemory;
  clip_zero.combine(ones, Mask::Op::Exclude);
  if (clip) clip_one.combine(*clip, Mask::Op::Intersect), clip_zero.combine(*clip, Mask::Op::Intersect);
  canvas_.set_clip(&clip_one);
  bool ok = canvas_.blit(polys_, have_source ? &view : nullptr, to_source, pattern, fore);
  canvas_.set_clip(&clip_zero);
  ok = ok && canvas_.blit(polys_, have_source ? &view : nullptr, to_source, pattern, back);
  canvas_.set_clip(clip);
  return ok ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

PlayStatus Dc::alpha_blend(const PointF dst[3], const Bitmap& source, const RectF& src, uint32_t blend) {
  // BLENDFUNCTION: BlendOp (AC_SRC_OVER 0), BlendFlags, SourceConstantAlpha, AlphaFormat (AC_SRC_ALPHA 1).
  const uint32_t op = blend & 0xFF, constant = (blend >> 16) & 0xFF;
  if (op != 0) [[unlikely]] return PlayStatus::Corrupt;
  if (src.width == 0 || src.height == 0) return PlayStatus::Ok;
  const Matrix l2c = multiply(logical_to_device(), device_to_canvas());
  const PointF a = l2c.apply(dst[0]), b = l2c.apply(dst[1]), c = l2c.apply(dst[2]);
  const PointF ex = (b - a) * (1 / src.width), ey = (c - a) * (1 / src.height);
  const Matrix src_to_canvas{ex.x, ex.y, ey.x, ey.y, a.x - src.x * ex.x - src.y * ey.x, a.y - src.x * ex.y - src.y * ey.y};
  if (!src_to_canvas.invertible()) return PlayStatus::Ok;
  polys_.clear();
  const PointF area[4] = {a, b, b + c - a, c};
  if (!polys_.add_contour(area, true)) [[unlikely]] return PlayStatus::OutOfMemory;
  canvas_.set_clip(effective_clip());
  const Matrix to_source = src_to_canvas.inverse();
  const Filter filter = s_.stretch_mode == 4 ? Filter::Bilinear : Filter::Nearest;
  return canvas_.draw_image(polys_, false, source.view(), to_source, filter, Wrap::Extend, 0, constant, DrawMode{}) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

PlayStatus Dc::transparent_blit(const PointF dst[3], const Bitmap& source, const RectF& src, uint32_t key) {
  Bitmap keyed(allocator_);
  if (!keyed.create(source.width, source.height)) [[unlikely]] return PlayStatus::OutOfMemory;
  const uint32_t k = resolve(key);
  for (uint64_t i = 0; i < keyed.pixels.count(); ++i) keyed.pixels[i] = same_rgb(source.pixels[i], k) ? 0 : (source.pixels[i] | 0xFF000000u);
  return alpha_blend(dst, keyed, src, 0x00FF0000u);
}

PlayStatus Dc::set_dibits(PointF at, const Bitmap& source, const RectF& src) {
  // The destination's origin in logical units, its size the source's in device pixels.
  const PointF d = logical_to_device().apply(at);
  const Matrix inv = logical_to_device().invertible() ? logical_to_device().inverse() : Matrix{};
  const PointF dst[3] = {inv.apply(d), inv.apply(d + PointF{src.width, 0}), inv.apply(d + PointF{0, src.height})};
  return blit(dst, &source, src, 0x00CC0020u);
}

// --- text ------------------------------------------------------------------------------------------------------------------------------

PlayStatus Dc::text_out(PointF at, StringView utf8, ArrayView<const double> dx, ArrayView<const double> dy, uint32_t options, const double* rect,
                        bool glyph_indices, ArrayView<const uint16_t> glyph_list, bool update_cp_allowed) {
  const Matrix l2d = logical_to_device();
  const Matrix to_canvas = multiply(multiply(l2d, Matrix::translation(0.5, 0.5)), device_to_canvas());
  canvas_.set_clip(effective_clip());
  // ETO_OPAQUE: the rectangle in the background colour.
  if (rect && (options & 0x2)) {
    polys_.clear();
    const PointF c[4] = {to_canvas.apply({rect[0], rect[1]}), to_canvas.apply({rect[2], rect[1]}), to_canvas.apply({rect[2], rect[3]}),
                         to_canvas.apply({rect[0], rect[3]})};
    if (!polys_.add_positive(c)) [[unlikely]] return PlayStatus::OutOfMemory;
    Brush back(allocator_);
    back.color = s_.bk_color;
    const PlayStatus st = fill_device(polys_, FillRule::Winding, back);
    if (st != PlayStatus::Ok) [[unlikely]] return st;
  }
  if (!text_ || !text_->available() || !s_.font || s_.font->kind != Kind::Font) return PlayStatus::Ok;
  const Font& f = s_.font->font;
  if (!text_->select(f.face.view(), f.weight >= 600, f.italic)) [[unlikely]] return PlayStatus::OutOfMemory;
  const FaceMetrics fm = text_->metrics();
  // The em in logical units: a negative height is the em, a positive one the cell (ascent and descent).
  double em = f.height < 0 ? -double(f.height) : f.height > 0 ? f.height / dmax(0.1, fm.ascent + fm.descent) : 16 / dmax(0.1, fm.ascent + fm.descent);
  List<ShapedChar> chars(allocator_);
  if (glyph_indices) {
    if (!chars.resize(glyph_list.size())) [[unlikely]] return PlayStatus::OutOfMemory;
    for (uint64_t i = 0; i < glyph_list.size(); ++i) {
      chars[i].face = text_->primary_face();
      chars[i].glyph = glyph_list[i];
      chars[i].advance = text_->glyph_advance(chars[i].face, chars[i].glyph);
    }
  } else if (!text_->shape(utf8, &chars)) [[unlikely]] {
    return PlayStatus::OutOfMemory;
  }
  // The width scale (lfWidth: the average character width; 'x' stands for it).
  double sx = 1;
  if (f.width != 0) {
    const uint32_t x = text_->glyph_for(text_->primary_face(), 'x');
    const double avg = x ? text_->glyph_advance(text_->primary_face(), x) : 0.5;
    sx = dabs(f.width) / dmax(1e-6, avg * em);
  }
  // Glyph space (ems, y down) -> device: GM_COMPATIBLE keeps the glyphs upright whatever the mapping does; GM_ADVANCED transforms them.
  const double angle = -f.escapement / 10.0;
  const bool advanced = s_.graphics_mode == 2;
  const double ky = advanced ? 1 : (l2d.m22 < 0 ? -1 : 1) * (l2d.m11 < 0 ? -1 : 1);
  // The advances run along the baseline, in logical units.
  const PointF base_dir{dcos(radians(angle)), dsin(radians(angle))};
  double total = 0;
  List<double> advances(allocator_);
  if (!advances.resize(chars.count())) [[unlikely]] return PlayStatus::OutOfMemory;
  const double justify = s_.break_count > 0 ? double(s_.break_extra) / s_.break_count : 0;
  for (uint64_t i = 0; i < chars.count(); ++i) {
    double a = i < dx.size() ? dx[i] : chars[i].advance * em * sx + s_.char_extra + (chars[i].codepoint == ' ' ? justify : 0);
    advances[i] = a;
    total += a;
  }
  // Alignment: TA_RIGHT 2, TA_CENTER 6; TA_BOTTOM 8, TA_BASELINE 24 (else TA_TOP); TA_UPDATECP 1.
  const uint32_t align = s_.text_align;
  const bool update_cp = (align & 1) && update_cp_allowed;
  PointF origin = update_cp ? s_.position : at;
  const uint32_t h = align & 6;
  double shift = h == 6 ? -total / 2 : h == 2 ? -total : 0;
  const uint32_t v = align & 24;
  const double drop = v == 24 ? 0 : v == 8 ? -fm.descent * em : fm.ascent * em;
  // Logical offsets along and across the baseline (y down in glyph space).
  const auto place = [&](double along, double across) {
    return origin + PointF{base_dir.x * along - base_dir.y * across * ky, base_dir.y * along + base_dir.x * across * ky};
  };
  polys_.clear();
  // OPAQUE background behind the text.
  if (s_.bk_mode == 2 && total != 0) {
    const PointF c[4] = {place(shift, drop - fm.ascent * em), place(shift + total, drop - fm.ascent * em), place(shift + total, drop + fm.descent * em),
                         place(shift, drop + fm.descent * em)};
    PointF cc[4];
    for (int i = 0; i < 4; ++i) cc[i] = to_canvas.apply(c[i]);
    Polygons box(allocator_);
    Brush back(allocator_);
    back.color = s_.bk_color;
    if (!box.add_positive(cc)) [[unlikely]] return PlayStatus::OutOfMemory;
    const PlayStatus st = fill_device(box, FillRule::Winding, back);
    if (st != PlayStatus::Ok) [[unlikely]] return st;
  }
  double pen = shift, pen_y = 0;
  for (uint64_t i = 0; i < chars.count(); ++i) {
    const PointF o = place(pen + chars[i].x_offset * em * sx, drop + pen_y - chars[i].y_offset * em);
    // The glyph's own axes: x along the baseline scaled by the width, y across.
    const Matrix glyph{em * sx * base_dir.x, em * sx * base_dir.y, -em * base_dir.y * ky, em * base_dir.x * ky, o.x, o.y};
    if (!text_->outline(chars[i].face, chars[i].glyph, multiply(glyph, to_canvas), kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
    pen += advances[i];
    if (i < dy.size()) pen_y -= dy[i] * ky;   // ETO_PDY: the vertical advances (y up in logical units of y-down text)
  }
  // Underline and strikeout bars.
  const auto bar = [&](double y) {
    const double thick = dmax(em / 14, 1 / dmax(1e-9, to_canvas.scale()));
    const PointF c[4] = {to_canvas.apply(place(shift, drop + y)), to_canvas.apply(place(shift + total, drop + y)),
                         to_canvas.apply(place(shift + total, drop + y + thick)), to_canvas.apply(place(shift, drop + y + thick))};
    return polys_.add_positive(c);
  };
  if (f.underline && !bar(fm.descent * em * 0.4)) [[unlikely]] return PlayStatus::OutOfMemory;
  if (f.strikeout && !bar(-fm.ascent * em * 0.3)) [[unlikely]] return PlayStatus::OutOfMemory;
  // ETO_CLIPPED: within the rectangle.
  const Mask* extra = nullptr;
  if (rect && (options & 0x4) && canvas_.target().valid()) {
    Polygons box(allocator_);
    const PointF c[4] = {to_canvas.apply({rect[0], rect[1]}), to_canvas.apply({rect[2], rect[1]}), to_canvas.apply({rect[2], rect[3]}),
                         to_canvas.apply({rect[0], rect[3]})};
    if (!box.add_positive(c) || !ensure_frame_mask(&mask_, 0) || !mask_.set_polygons(canvas_.rasterizer(), box, FillRule::Winding, false)) [[unlikely]]
      return PlayStatus::OutOfMemory;
    extra = &mask_;
  }
  if (update_cp) s_.position = h == 6 ? origin : place(h == 2 ? shift : shift + total, 0);
  paint_.set_solid(resolve(s_.text_color));
  canvas_.set_clip(effective_clip());
  const bool aa = f.quality != 3;   // NONANTIALIASED_QUALITY
  return canvas_.fill(polys_, FillRule::Winding, aa, paint_, DrawMode{}, extra) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

}  // namespace graphics::metafile::gdi
