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

#include "Graphics/Metafile/EmfPlusPlayer.hpp"
#include "Utility/Utf16.hpp"

namespace graphics::metafile {

using namespace emfplus;

namespace {

constexpr uint16_t kFlagS = 0x8000, kFlagC = 0x4000, kFlagL = 0x2000, kFlagW = 0x2000, kFlagE = 0x2000, kFlagP = 0x0800, kFlagA = 0x2000;
constexpr double kTolerance = 0.2;      // device pixels, for flattening
constexpr uint32_t kMaxRegionDepth = 64;

// --- paths built in world coordinates --------------------------------------------------------------------------------------------------

bool move_to(Path* p, PointF a) { return p->points.push_back(a) && p->types.push_back(kPointStart); }
bool line_to(Path* p, PointF a) { return p->points.push_back(a) && p->types.push_back(kPointLine); }
bool bezier_to(Path* p, PointF c1, PointF c2, PointF e) {
  return p->points.push_back(c1) && p->types.push_back(kPointBezier) && p->points.push_back(c2) && p->types.push_back(kPointBezier) &&
         p->points.push_back(e) && p->types.push_back(kPointBezier);
}
void close_figure(Path* p) {
  if (p->types.count() > 0) p->types[p->types.count() - 1] |= kPointClose;
}
bool add_rect(Path* p, const RectF& r) {
  const bool ok = move_to(p, {r.x, r.y}) && line_to(p, {r.right(), r.y}) && line_to(p, {r.right(), r.bottom()}) && line_to(p, {r.x, r.bottom()});
  close_figure(p);
  return ok;
}

// GDI+ arc angles are true angles on the ellipse (measured clockwise in y-down space); Bezier pieces need its parameter.
double arc_parameter(double degrees, double rx, double ry) {
  const double a = radians(degrees);
  const double t = datan2(rx * dsin(a), ry * dcos(a));
  // Into the same turn as the angle.
  const double turn = 2 * kPi * dfloor(a / (2 * kPi) + 0.5);
  double v = t + turn;
  while (v - a > kPi) v -= 2 * kPi;
  while (a - v > kPi) v += 2 * kPi;
  return v;
}

// The arc of the ellipse in `r` from `start` sweeping `sweep` degrees: a line (or a move, starting a figure) to its start, then Beziers.
bool add_arc_path(Path* p, const RectF& r, double start, double sweep, bool move) {
  const double rx = r.width / 2, ry = r.height / 2, cx = r.x + rx, cy = r.y + ry;
  if (sweep > 360) sweep = 360;
  if (sweep < -360) sweep = -360;
  const double t0 = arc_parameter(start, dabs(rx), dabs(ry));
  double t1 = arc_parameter(start + sweep, dabs(rx), dabs(ry));
  if (dabs(sweep) >= 360) t1 = t0 + (sweep > 0 ? 2 * kPi : -2 * kPi);
  else if (sweep > 0) while (t1 < t0) t1 += 2 * kPi;
  else if (sweep < 0) while (t1 > t0) t1 -= 2 * kPi;
  else t1 = t0;
  const auto at = [&](double t) { return PointF{cx + rx * dcos(t), cy + ry * dsin(t)}; };
  if (!(move ? move_to(p, at(t0)) : line_to(p, at(t0)))) [[unlikely]] return false;
  const double total = t1 - t0;
  const uint32_t pieces = static_cast<uint32_t>(dceil(dabs(total) / (kPi / 2) - 1e-9));
  for (uint32_t i = 0; i < pieces; ++i) {
    const double a = t0 + total * i / pieces, b = t0 + total * (i + 1) / pieces;
    const double k = 4.0 / 3.0 * fmath::tan((b - a) / 4);
    const PointF pa = at(a), pb = at(b);
    const PointF da{-rx * dsin(a), ry * dcos(a)}, db{-rx * dsin(b), ry * dcos(b)};
    if (!bezier_to(p, pa + da * k, pb - db * k, pb)) [[unlikely]] return false;
  }
  return true;
}

// A cardinal spline through `pts` (GDI+'s tension scaled by 0.3, as Windows does), segments [first, first + count) of it.
bool add_curve(Path* p, ArrayView<const PointF> pts, double tension, bool closed, uint32_t first, uint32_t count) {
  const uint64_t n = pts.size();
  if (n < 2) [[unlikely]] return false;
  const double t = tension * 0.3;
  const uint64_t segments = closed ? n : n - 1;
  if (first >= segments || count > segments - first) [[unlikely]] return false;
  const auto point = [&](int64_t i) { return pts[uint64_t((i % int64_t(n) + int64_t(n)) % int64_t(n))]; };
  if (!move_to(p, pts[first])) [[unlikely]] return false;
  for (uint64_t s = first; s < first + count; ++s) {
    const PointF a = point(int64_t(s)), b = point(int64_t(s) + 1);
    PointF c1, c2;
    if (!closed && s == 0) c1 = a + (b - a) * t;
    else c1 = a + (b - point(int64_t(s) - 1)) * t;
    if (!closed && s + 1 == n - 1) c2 = b + (a - b) * t;
    else c2 = b - (point(int64_t(s) + 2) - a) * t;
    if (!bezier_to(p, c1, c2, b)) [[unlikely]] return false;
  }
  if (closed && count == segments) close_figure(p);
  return true;
}

Wrap to_wrap(uint32_t w) { return w <= 4 ? static_cast<Wrap>(w) : Wrap::Tile; }

uint32_t read_u32_at(ConstByteView v, uint64_t at) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    uint8_t b = 0;
    if (!v.try_get(at + i, &b)) return 0;
    out |= uint32_t{b} << (8 * i);
  }
  return out;
}

}  // namespace

struct EmfPlusPlayer::Slot {
  explicit Slot(allocators::IAllocator& a) : allocator(a) {}
  allocators::IAllocator& allocator;
  uint8_t type = kObjectInvalid;
  UniquePointer<Brush> brush;
  UniquePointer<Pen> pen;
  UniquePointer<Path> path;
  UniquePointer<Region> region;
  UniquePointer<Image> image;
  UniquePointer<Font> font;
  UniquePointer<StringFormat> format;
  ImageAttributes attributes;
  UniquePointer<CustomCap> cap;
  void clear() {
    type = kObjectInvalid;
    brush.reset(), pen.reset(), path.reset(), region.reset(), image.reset(), font.reset(), format.reset(), cap.reset();
  }
};

struct EmfPlusPlayer::SavedState {
  explicit SavedState(allocators::IAllocator& a) : clip(a) {}
  uint32_t id = 0;
  bool container = false;
  Matrix world, container_matrix;
  uint32_t page_unit = kUnitDisplay;
  double page_scale = 1;
  bool has_clip = false;
  Mask clip;
  bool aa = false;
  uint8_t smoothing = 0, text_hint = 0, interpolation = 0, pixel_offset = 0, compositing_mode = 0, compositing_quality = 1;
  uint32_t text_contrast = 4;
  int32_t origin_x = 0, origin_y = 0;
};

EmfPlusPlayer::EmfPlusPlayer(allocators::IAllocator& allocator, Canvas& canvas, TextEngine* text, uint32_t depth)
    : allocator_(allocator),
      canvas_(canvas),
      text_(text),
      depth_(depth),
      pending_(allocator),
      clip_(allocator),
      saved_(allocator),
      effect_params_(allocator),
      solid_(allocator),
      paint_(allocator),
      stroker_(allocator),
      polys_(allocator),
      outline_(allocator),
      path_(allocator),
      scratch_mask_(allocator),
      points_(allocator),
      rects_(allocator) {
  for (uint32_t i = 0; i < 256; ++i) contrast_map_[i] = static_cast<uint8_t>(i);
}

EmfPlusPlayer::~EmfPlusPlayer() = default;

void EmfPlusPlayer::begin(const Matrix& device, double dpi_x, double dpi_y, const Mask* base_clip) {
  device_ = device;
  dpi_x_ = dpi_x > 0 ? dpi_x : 96;
  dpi_y_ = dpi_y > 0 ? dpi_y : 96;
  base_clip_ = base_clip;
  for (UniquePointer<Slot>& s : slots_) s.reset();
  pending_.clear();
  pending_id_ = -1;
  seen_header_ = dual_ = ended_ = get_dc_ = false;
  video_ = true;
  saved_.clear();
  effect_ = EffectKind::None;
  last_pen_ = -1;
  last_brush_set_ = false;
  reset_state();
}

void EmfPlusPlayer::reset_state() {
  world_ = Matrix{};
  container_ = Matrix{};
  page_unit_ = kUnitDisplay;
  page_scale_ = 1;
  has_clip_ = false;
  aa_ = false;
  smoothing_ = 0, text_hint_ = 0, interpolation_ = 0, pixel_offset_ = 0, compositing_mode_ = 0, compositing_quality_ = 1;
  text_contrast_ = 4;
  origin_x_ = origin_y_ = 0;
}

double EmfPlusPlayer::unit_factor(uint32_t unit) const {
  switch (unit) {
    case kUnitDisplay: return video_ ? 1 : dpi_x_ / 100;
    case kUnitPoint: return dpi_x_ / 72;
    case kUnitInch: return dpi_x_;
    case kUnitDocument: return dpi_x_ / 300;
    case kUnitMillimeter: return dpi_x_ / 25.4;
    default: return 1;   // pixel (and world, which a page unit cannot be)
  }
}

double EmfPlusPlayer::page_factor() const { return unit_factor(page_unit_) * page_scale_; }

Matrix EmfPlusPlayer::world_to_device() const {
  const double fx = page_factor(), fy = fx * (dpi_y_ / dpi_x_) ;
  const double ky = (page_unit_ == kUnitPixel || (page_unit_ == kUnitDisplay && video_) || page_unit_ == kUnitWorld) ? fx : fy;
  Matrix m = multiply(multiply(world_, container_), Matrix::scaling(fx, ky));
  // PixelOffsetMode none (and default, high speed): pixel centres on integer coordinates.
  const bool half = pixel_offset_ == 2 || pixel_offset_ == 4;
  if (!half) m = multiply(m, Matrix::translation(0.5, 0.5));
  return multiply(m, device_);
}

bool EmfPlusPlayer::antialias() const { return aa_; }

DrawMode EmfPlusPlayer::draw_mode() const {
  DrawMode mode;
  mode.composite = compositing_mode_ == 1 ? CompositeMode::Copy : CompositeMode::Over;
  mode.gamma = compositing_quality_ == 4;   // CompositingQualityGammaCorrected
  return mode;
}

// --- records ---------------------------------------------------------------------------------------------------------------------------

PlayStatus EmfPlusPlayer::records(ConstByteView data) {
  ByteReader r(data);
  PlayStatus status = PlayStatus::Ok;
  while (r.remaining() >= 12) {
    const uint16_t type = r.le16(), flags = r.le16();
    const uint32_t size = r.le32(), data_size = r.le32();
    if (size < 12 || size - 12 > r.remaining() || data_size > size - 12) [[unlikely]] return PlayStatus::Corrupt;
    const ConstByteView body = r.take(size - 12);
    const PlayStatus s = record(type, flags, body.first(data_size));
    if (s == PlayStatus::OutOfMemory) [[unlikely]] return s;
    if (s != PlayStatus::Ok && status == PlayStatus::Ok) status = s;
    if (ended_) break;
  }
  if (r.remaining() != 0 && !ended_ && status == PlayStatus::Ok) status = PlayStatus::Corrupt;
  return status;
}

PlayStatus EmfPlusPlayer::record(uint16_t type, uint16_t flags, ConstByteView data) {
  ByteReader r(data);
  const uint8_t id = flags & 0xFF;
  get_dc_ = false;   // (any EMF+ record ends the GDI records a GetDC let through)
  switch (type) {
    case kHeader: {
      if (!read_version(r)) [[unlikely]] return PlayStatus::Corrupt;
      const uint32_t plus_flags = r.le32(), dx = r.le32(), dy = r.le32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      seen_header_ = true;
      dual_ = flags & 0x0001;
      video_ = plus_flags & 0x0001;
      if (dx) dpi_x_ = dx;
      if (dy) dpi_y_ = dy;
      return PlayStatus::Ok;
    }
    case kEndOfFile:
      ended_ = true;
      return PlayStatus::Ok;
    case kComment:   // private data of the application: nothing to play
      return PlayStatus::Ok;
    case kGetDC:
      get_dc_ = true;
      return PlayStatus::Ok;
    case kMultiFormatStart: case kMultiFormatSection: case kMultiFormatEnd:   // reserved, MUST NOT be used
      return PlayStatus::Corrupt;
    case kObject:
      return object(flags, data);
    case kClear: {
      const uint32_t color = r.le32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      canvas_.set_clip(clip());
      canvas_.clear(color);
      return PlayStatus::Ok;
    }
    case kFillRects: case kDrawRects: {
      const bool fill_it = type == kFillRects;
      const uint32_t brush = fill_it ? r.le32() : 0, count = r.le32();
      if (!r.ok() || !read_rects(r, count, flags & kFlagC, &rects_)) [[unlikely]] return PlayStatus::Corrupt;
      path_.points.clear(), path_.types.clear();
      for (const RectF& q : rects_)
        if (!add_rect(&path_, q)) [[unlikely]] return PlayStatus::OutOfMemory;
      if (fill_it) {
        const Brush* b = brush_for(flags & kFlagS, brush);
        return b ? fill(path_, FillRule::Winding, *b) : PlayStatus::Corrupt;
      }
      const Pen* pen = pen_for(id);
      return pen ? stroke(path_, *pen) : PlayStatus::Corrupt;
    }
    case kFillPolygon: {
      const uint32_t brush = r.le32(), count = r.le32();
      if (!r.ok() || !read_points(r, count, flags & kFlagC, flags & kFlagP, &points_)) [[unlikely]] return PlayStatus::Corrupt;
      path_.points.clear(), path_.types.clear();
      for (uint64_t i = 0; i < points_.count(); ++i)
        if (!(i ? line_to(&path_, points_[i]) : move_to(&path_, points_[i]))) [[unlikely]] return PlayStatus::OutOfMemory;
      close_figure(&path_);
      const Brush* b = brush_for(flags & kFlagS, brush);
      return b ? fill(path_, FillRule::Alternate, *b) : PlayStatus::Corrupt;
    }
    case kDrawLines: case kDrawBeziers: {
      const uint32_t count = r.le32();
      if (!r.ok() || !read_points(r, count, flags & kFlagC, flags & kFlagP, &points_)) [[unlikely]] return PlayStatus::Corrupt;
      if (points_.count() < 2 || (type == kDrawBeziers && (points_.count() - 1) % 3 != 0)) [[unlikely]] return PlayStatus::Corrupt;
      path_.points.clear(), path_.types.clear();
      if (!move_to(&path_, points_[0])) [[unlikely]] return PlayStatus::OutOfMemory;
      if (type == kDrawLines) {
        for (uint64_t i = 1; i < points_.count(); ++i)
          if (!line_to(&path_, points_[i])) [[unlikely]] return PlayStatus::OutOfMemory;
      } else {
        for (uint64_t i = 1; i + 2 < points_.count(); i += 3)
          if (!bezier_to(&path_, points_[i], points_[i + 1], points_[i + 2])) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      if (flags & kFlagL) close_figure(&path_);
      const Pen* pen = pen_for(id);
      return pen ? stroke(path_, *pen) : PlayStatus::Corrupt;
    }
    case kFillEllipse: case kDrawEllipse: case kFillPie: case kDrawPie: case kDrawArc: {
      const bool fill_it = type == kFillEllipse || type == kFillPie;
      const uint32_t brush = fill_it ? r.le32() : 0;
      double start = 0, sweep = 360;
      if (type != kFillEllipse && type != kDrawEllipse) start = read_float(r), sweep = read_float(r);
      if (!r.ok() || !read_rects(r, 1, flags & kFlagC, &rects_)) [[unlikely]] return PlayStatus::Corrupt;
      const RectF q = rects_[0];
      path_.points.clear(), path_.types.clear();
      bool ok = true;
      if (type == kFillPie || type == kDrawPie) {
        ok = move_to(&path_, PointF{q.x + q.width / 2, q.y + q.height / 2}) && add_arc_path(&path_, q, start, sweep, false);
        close_figure(&path_);
      } else {
        ok = add_arc_path(&path_, q, start, sweep, true);
        if (type != kDrawArc) close_figure(&path_);
      }
      if (!ok) [[unlikely]] return PlayStatus::OutOfMemory;
      if (fill_it) {
        const Brush* b = brush_for(flags & kFlagS, brush);
        return b ? fill(path_, FillRule::Winding, *b) : PlayStatus::Corrupt;
      }
      const Pen* pen = pen_for(id);
      return pen ? stroke(path_, *pen) : PlayStatus::Corrupt;
    }
    case kFillRegion: {
      const uint32_t brush = r.le32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      const Slot* s = slot(id);
      const Brush* b = brush_for(flags & kFlagS, brush);
      if (!s || s->type != kObjectRegion || !b) [[unlikely]] return PlayStatus::Corrupt;
      const Surface& t = canvas_.target();
      if (!t.valid()) return PlayStatus::Ok;
      if (!scratch_mask_.create(t.width, t.height, 0)) [[unlikely]] return PlayStatus::OutOfMemory;
      if (!region_mask(*s->region, 0, &scratch_mask_, 0)) [[unlikely]] return PlayStatus::Corrupt;
      const IRect box = scratch_mask_.box();
      polys_.clear();
      const PointF corners[4] = {{double(box.left), double(box.top)}, {double(box.right), double(box.top)}, {double(box.right), double(box.bottom)},
                                 {double(box.left), double(box.bottom)}};
      if (!polys_.add_contour(corners, true)) [[unlikely]] return PlayStatus::OutOfMemory;
      return fill_device(polys_, FillRule::Winding, *b, &scratch_mask_, false);
    }
    case kFillPath: {
      const uint32_t brush = r.le32();
      const Slot* s = slot(id);
      const Brush* b = brush_for(flags & kFlagS, brush);
      if (!r.ok() || !s || s->type != kObjectPath || !b) [[unlikely]] return PlayStatus::Corrupt;
      return fill(*s->path, FillRule::Alternate, *b);
    }
    case kDrawPath: {
      const uint32_t pen_id = r.le32();
      const Slot* s = slot(id);
      const Pen* pen = r.ok() && pen_id < kObjectSlots ? pen_for(pen_id) : nullptr;
      if (!s || s->type != kObjectPath || !pen) [[unlikely]] return PlayStatus::Corrupt;
      return stroke(*s->path, *pen);
    }
    case kStrokeFillPath: {
      const Slot* s = slot(id);
      if (!s || s->type != kObjectPath) [[unlikely]] return PlayStatus::Corrupt;
      if (!path_.copy_from(*s->path)) [[unlikely]] return PlayStatus::OutOfMemory;
      // Every open figure closed.
      for (uint64_t i = 0; i < path_.types.count(); ++i)
        if (i + 1 == path_.types.count() || (path_.types[i + 1] & kPointTypeMask) == kPointStart) path_.types[i] |= kPointClose;
      PlayStatus status = PlayStatus::Ok;
      if (last_brush_set_) {
        const Brush* b = brush_for(last_brush_color_, last_brush_value_);
        if (b) status = fill(path_, FillRule::Alternate, *b);
      }
      if (status == PlayStatus::Ok && last_pen_ >= 0) {
        const Pen* pen = pen_for(uint32_t(last_pen_));
        if (pen) status = stroke(path_, *pen);
      }
      return status;
    }
    case kFillClosedCurve: case kDrawClosedCurve: case kDrawCurve: {
      const bool fill_it = type == kFillClosedCurve;
      const uint32_t brush = fill_it ? r.le32() : 0;
      const double tension = read_float(r);
      uint32_t offset = 0, segments = 0;
      if (type == kDrawCurve) offset = r.le32(), segments = r.le32();
      const uint32_t count = r.le32();
      const bool relative = type != kDrawCurve && (flags & kFlagP);
      if (!r.ok() || !read_points(r, count, flags & kFlagC, relative, &points_) || points_.count() < 2) [[unlikely]] return PlayStatus::Corrupt;
      path_.points.clear(), path_.types.clear();
      const bool closed = type != kDrawCurve;
      if (closed) segments = static_cast<uint32_t>(points_.count());
      if (!add_curve(&path_, points_.view(), tension, closed, offset, segments)) [[unlikely]] return PlayStatus::Corrupt;
      if (fill_it) {
        const Brush* b = brush_for(flags & kFlagS, brush);
        return b ? fill(path_, (flags & kFlagW) ? FillRule::Winding : FillRule::Alternate, *b) : PlayStatus::Corrupt;
      }
      const Pen* pen = pen_for(id);
      return pen ? stroke(path_, *pen) : PlayStatus::Corrupt;
    }
    case kDrawImage: case kDrawImagePoints: {
      const uint32_t attributes = r.le32(), unit = r.le32();
      RectF src{read_float(r), read_float(r), 0, 0};
      src.width = read_float(r);
      src.height = read_float(r);
      PointF dst[3];
      if (type == kDrawImage) {
        if (!r.ok() || !read_rects(r, 1, flags & kFlagC, &rects_)) [[unlikely]] return PlayStatus::Corrupt;
        const RectF d = rects_[0];
        dst[0] = {d.x, d.y}, dst[1] = {d.right(), d.y}, dst[2] = {d.x, d.bottom()};
      } else {
        const uint32_t count = r.le32();
        if (!r.ok() || count != 3 || !read_points(r, 3, flags & kFlagC, flags & kFlagP, &points_)) [[unlikely]] return PlayStatus::Corrupt;
        dst[0] = points_[0], dst[1] = points_[1], dst[2] = points_[2];
      }
      const Slot* s = slot(id);
      if (!s || s->type != kObjectImage) [[unlikely]] return PlayStatus::Corrupt;
      const bool effect = type == kDrawImagePoints && (flags & kFlagE);
      return draw_image(*s->image, attributes, unit, src, dst, effect);
    }
    case kDrawString:
      return draw_string(flags, data);
    case kDrawDriverString:
      return draw_driver_string(flags, data);
    case kSetRenderingOrigin:
      origin_x_ = static_cast<int32_t>(r.le32());
      origin_y_ = static_cast<int32_t>(r.le32());
      return r.ok() ? PlayStatus::Ok : PlayStatus::Corrupt;
    case kSetAntiAliasMode:
      aa_ = flags & 0x0001;
      smoothing_ = (flags >> 1) & 0x7F;
      return PlayStatus::Ok;
    case kSetTextRenderingHint:
      text_hint_ = flags & 0xFF;
      return text_hint_ <= 5 ? PlayStatus::Ok : PlayStatus::Corrupt;
    case kSetTextContrast:
      text_contrast_ = flags & 0x0FFF;
      if (text_contrast_ > 12) [[unlikely]] return PlayStatus::Corrupt;
      return PlayStatus::Ok;
    case kSetInterpolationMode:
      interpolation_ = flags & 0xFF;
      return interpolation_ <= 7 ? PlayStatus::Ok : PlayStatus::Corrupt;
    case kSetPixelOffsetMode:
      pixel_offset_ = flags & 0xFF;
      return pixel_offset_ <= 4 ? PlayStatus::Ok : PlayStatus::Corrupt;
    case kSetCompositingMode:
      compositing_mode_ = flags & 0xFF;
      return compositing_mode_ <= 1 ? PlayStatus::Ok : PlayStatus::Corrupt;
    case kSetCompositingQuality:
      compositing_quality_ = flags & 0xFF;
      return compositing_quality_ <= 5 ? PlayStatus::Ok : PlayStatus::Corrupt;
    case kSave: case kBeginContainerNoParams: {
      const uint32_t index = r.le32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      return save(index, type == kBeginContainerNoParams);
    }
    case kRestore: case kEndContainer: {
      const uint32_t index = r.le32();
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      return restore(index, type == kEndContainer);
    }
    case kBeginContainer: {
      RectF dst{read_float(r), read_float(r), 0, 0};
      dst.width = read_float(r), dst.height = read_float(r);
      RectF src{read_float(r), read_float(r), 0, 0};
      src.width = read_float(r), src.height = read_float(r);
      const uint32_t index = r.le32();
      const uint32_t unit = flags >> 8;
      if (!r.ok() || unit > kUnitMillimeter || src.width == 0 || src.height == 0) [[unlikely]] return PlayStatus::Corrupt;
      const PlayStatus s = save(index, true);
      if (s != PlayStatus::Ok) [[unlikely]] return s;
      // SrcRect onto DestRect (in the outer world). The unit only says what SrcRect is measured in; mapped onto DestRect it cancels out.
      const double sx = dst.width / src.width, sy = dst.height / src.height;
      const Matrix map{sx, 0, 0, sy, dst.x - src.x * sx, dst.y - src.y * sy};
      container_ = multiply(map, multiply(world_, container_));
      world_ = Matrix{};
      return PlayStatus::Ok;
    }
    case kSetWorldTransform: {
      Matrix m;
      if (!read_matrix(r, &m) || !m.finite_values()) [[unlikely]] return PlayStatus::Corrupt;
      world_ = m;
      return PlayStatus::Ok;
    }
    case kResetWorldTransform:
      world_ = Matrix{};
      return PlayStatus::Ok;
    case kMultiplyWorldTransform: {
      Matrix m;
      if (!read_matrix(r, &m) || !m.finite_values()) [[unlikely]] return PlayStatus::Corrupt;
      transform(m, flags & kFlagA);
      return PlayStatus::Ok;
    }
    case kTranslateWorldTransform: case kScaleWorldTransform: {
      const double a = read_float(r), b = read_float(r);
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      transform(type == kTranslateWorldTransform ? Matrix::translation(a, b) : Matrix::scaling(a, b), flags & kFlagA);
      return PlayStatus::Ok;
    }
    case kRotateWorldTransform: {
      const double angle = read_float(r);
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      transform(Matrix::rotation(angle), flags & kFlagA);
      return PlayStatus::Ok;
    }
    case kSetPageTransform: {
      const double scale = read_float(r);
      const uint32_t unit = flags & 0xFF;
      if (!r.ok() || unit > kUnitMillimeter || !(scale > 0)) [[unlikely]] return PlayStatus::Corrupt;
      page_unit_ = unit == kUnitWorld ? kUnitPixel : unit;
      page_scale_ = scale;
      return PlayStatus::Ok;
    }
    case kResetClip:
      has_clip_ = false;
      return PlayStatus::Ok;
    case kSetClipRect: case kSetClipPath: case kSetClipRegion: {
      const uint32_t mode = (flags >> 8) & 0x0F;
      if (mode > 5) [[unlikely]] return PlayStatus::Corrupt;
      const Surface& t = canvas_.target();
      if (!t.valid()) return PlayStatus::Ok;
      if (!scratch_mask_.create(t.width, t.height, 0)) [[unlikely]] return PlayStatus::OutOfMemory;
      if (type == kSetClipRegion) {
        const Slot* s = slot(id);
        if (!s || s->type != kObjectRegion) [[unlikely]] return PlayStatus::Corrupt;
        if (!region_mask(*s->region, 0, &scratch_mask_, 0)) [[unlikely]] return PlayStatus::Corrupt;
      } else {
        const Path* shape = nullptr;
        if (type == kSetClipRect) {
          RectF q{read_float(r), read_float(r), 0, 0};
          q.width = read_float(r), q.height = read_float(r);
          if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
          path_.points.clear(), path_.types.clear();
          if (!add_rect(&path_, q)) [[unlikely]] return PlayStatus::OutOfMemory;
          shape = &path_;
        } else {
          const Slot* s = slot(id);
          if (!s || s->type != kObjectPath) [[unlikely]] return PlayStatus::Corrupt;
          shape = s->path.get();
        }
        polys_.clear();
        if (!flatten_path(*shape, world_to_device(), kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
        if (!scratch_mask_.set_polygons(canvas_.rasterizer(), polys_, FillRule::Alternate, false)) [[unlikely]] return PlayStatus::OutOfMemory;
      }
      return set_clip(scratch_mask_, mode);
    }
    case kOffsetClip: {
      const double dx = read_float(r), dy = read_float(r);
      if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
      if (!has_clip_) return PlayStatus::Ok;
      // The offset is in world units: its device displacement (an offset of a mask by whole pixels).
      const Matrix m = world_to_device();
      const PointF d = m.apply_vector(PointF{dx, dy});
      clip_.offset(round_i32(d.x), round_i32(d.y));
      return PlayStatus::Ok;
    }
    case kSerializableObject: {
      const ConstByteView guid = r.take(16);
      const uint32_t size = r.le32();
      if (!r.ok() || size > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
      effect_ = effect_from_guid(guid);
      effect_params_.clear();
      if (effect_ == EffectKind::None) [[unlikely]] return PlayStatus::Corrupt;
      return effect_params_.append(r.take(size)) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
    }
    case kSetTSGraphics: {
      // 36 bytes of state (RDP servers put 4 more bytes before it), then the palette (T flag): count where the palette's would be.
      const bool palette = flags & 0x0001;
      uint64_t base = 0;
      if (!palette) {
        if (data.size() == 40) base = 4;
        else if (data.size() != 36) [[unlikely]] return PlayStatus::Corrupt;
      } else if (data.size() >= 48 && data.size() == 48 + 4ull * read_u32_at(data, 44)) {
        base = 4;
      } else if (!(data.size() >= 44 && data.size() == 44 + 4ull * read_u32_at(data, 40))) [[unlikely]] {
        return PlayStatus::Corrupt;
      }
      ByteReader t(data.subview(base));
      const uint8_t aa = t.u8(), hint = t.u8(), comp = t.u8(), quality = t.u8();
      const int16_t ox = static_cast<int16_t>(t.le16()), oy = static_cast<int16_t>(t.le16());
      const uint16_t contrast = t.le16();
      const uint8_t filter = t.u8(), offset = t.u8();
      Matrix m;
      if (!read_matrix(t, &m) || !m.finite_values() || comp > 1 || contrast > 12) [[unlikely]] return PlayStatus::Corrupt;
      if (flags & 0x0001) {   // an EmfPlusPalette: style, count, colours (the target is true colour: nothing to realize)
        (void)t.le32();
        const uint32_t count = t.le32();
        if (!t.ok() || uint64_t{count} * 4 > t.remaining()) [[unlikely]] return PlayStatus::Corrupt;
      }
      smoothing_ = aa;
      aa_ = aa == 2 || aa == 4 || aa == 5;
      text_hint_ = hint;
      compositing_mode_ = comp;
      compositing_quality_ = quality;
      origin_x_ = ox, origin_y_ = oy;
      text_contrast_ = contrast;
      interpolation_ = filter;
      pixel_offset_ = offset;
      // The world-to-device transform as a whole: the world transform, in pixels, with nothing between.
      world_ = m;
      container_ = Matrix{};
      page_unit_ = kUnitPixel;
      page_scale_ = 1;
      return PlayStatus::Ok;
    }
    case kSetTSClip: {
      const uint32_t count = flags & 0x7FFF;
      const bool compressed = flags & 0x8000;
      const Surface& t = canvas_.target();
      if (!t.valid()) return PlayStatus::Ok;
      if (!scratch_mask_.create(t.width, t.height, 0)) [[unlikely]] return PlayStatus::OutOfMemory;
      int32_t left = 0, top = 0, right = 0;
      for (uint32_t i = 0; i < count; ++i) {
        int32_t v[4];
        if (compressed) {
          for (int32_t& x : v) {
            const uint8_t b = r.u8();
            if (b & 0x80) {
              x = (b & 0x40) ? int32_t(b & 0x7F) - 0x80 : int32_t(b & 0x7F);
            } else {
              const uint8_t c = r.u8();
              const int32_t w = (int32_t(b & 0x7F) << 8) | c;
              x = (w & 0x4000) ? w - 0x8000 : w;
            }
          }
          left += v[0], top += v[1], right += v[2];
          v[0] = left, v[1] = top, v[2] = right, v[3] = top + v[3];
        } else {
          for (int32_t& x : v) x = static_cast<int16_t>(r.le16());
        }
        if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
        // Device coordinates of the server's surface, mapped through `device` (an offset for a surface inside the canvas).
        const PointF a = device_.apply(PointF{double(v[0]), double(v[1])}), b = device_.apply(PointF{double(v[2]), double(v[3])});
        const IRect q = intersect(IRect{round_i32(dmin(a.x, b.x)), round_i32(dmin(a.y, b.y)), round_i32(dmax(a.x, b.x)), round_i32(dmax(a.y, b.y))},
                                  IRect{0, 0, int32_t(t.width), int32_t(t.height)});
        for (int32_t y = q.top; y < q.bottom; ++y) scratch_mask_.writable_row(y).subview(uint64_t(q.left), uint64_t(q.width())).fill(255);
      }
      scratch_mask_.recompute_box();
      return set_clip(scratch_mask_, 0);
    }
    default:
      return PlayStatus::Corrupt;
  }
}

void EmfPlusPlayer::transform(const Matrix& m, bool append) { world_ = append ? multiply(world_, m) : multiply(m, world_); }

// --- objects ---------------------------------------------------------------------------------------------------------------------------

PlayStatus EmfPlusPlayer::object(uint16_t flags, ConstByteView data) {
  const uint8_t id = flags & 0xFF, type = (flags >> 8) & 0x7F;
  if (id >= kObjectSlots || type == kObjectInvalid || type > kObjectCustomLineCap) [[unlikely]] return PlayStatus::Corrupt;
  if (flags & 0x8000) {   // continued: TotalObjectSize, then this piece
    ByteReader r(data);
    const uint32_t total = r.le32();
    if (!r.ok()) [[unlikely]] return PlayStatus::Corrupt;
    if (pending_id_ != id || pending_type_ != type || pending_total_ != total) {
      pending_.clear();
      pending_id_ = id, pending_type_ = type, pending_total_ = total;
    }
    const ConstByteView piece = r.rest();
    if (piece.size() > total - pending_.size()) [[unlikely]] {
      pending_.clear();
      pending_id_ = -1;
      return PlayStatus::Corrupt;
    }
    if (!pending_.append(piece)) [[unlikely]] return PlayStatus::OutOfMemory;
    if (pending_.size() < total) return PlayStatus::Ok;
    // Complete (a writer that sets the flag on the last piece too).
    const PlayStatus s = parse_object(type, id, pending_.view());
    pending_.clear();
    pending_id_ = -1;
    return s;
  }
  if (pending_id_ == id && pending_type_ == type && pending_.size() > 0) {   // the last piece
    PlayStatus s = PlayStatus::Corrupt;
    if (data.size() <= pending_total_ - pending_.size()) {
      if (!pending_.append(data)) [[unlikely]] return PlayStatus::OutOfMemory;
      s = parse_object(type, id, pending_.view());
    }
    pending_.clear();
    pending_id_ = -1;
    return s;
  }
  return parse_object(type, id, data);
}

PlayStatus EmfPlusPlayer::parse_object(uint8_t type, uint8_t id, ConstByteView data) {
  UniquePointer<Slot> slot = UniquePointer<Slot>::make(allocator_, allocator_);
  if (!slot) [[unlikely]] return PlayStatus::OutOfMemory;
  Slot& s = *slot;
  ByteReader r(data);
  bool ok = false, memory = true;
  switch (type) {
    case kObjectBrush:
      s.brush = UniquePointer<Brush>::make(allocator_, allocator_);
      memory = bool(s.brush);
      ok = memory && parse_brush(r, allocator_, s.brush.get());
      break;
    case kObjectPen:
      s.pen = UniquePointer<Pen>::make(allocator_, allocator_);
      memory = bool(s.pen);
      ok = memory && parse_pen(r, allocator_, s.pen.get());
      break;
    case kObjectPath:
      s.path = UniquePointer<Path>::make(allocator_, allocator_);
      memory = bool(s.path);
      ok = memory && parse_path(r, s.path.get());
      break;
    case kObjectRegion:
      s.region = UniquePointer<Region>::make(allocator_, allocator_);
      memory = bool(s.region);
      ok = memory && parse_region(r, allocator_, s.region.get());
      break;
    case kObjectImage:
      s.image = UniquePointer<Image>::make(allocator_, allocator_);
      memory = bool(s.image);
      ok = memory && parse_image(r, allocator_, s.image.get());
      if (ok && s.image->is_metafile) {   // its size in pixels, for the source rectangles of DrawImage
        MetafileFrame frame;
        if (s.image->metafile_type == kMetafileWmf || !metafile_size(s.image->metafile.view(), &frame)) {
          ok = s.image->metafile_type == kMetafileWmf;   // a plain WMF has no size of its own: it is drawn with its window
        } else {
          s.image->width = static_cast<uint32_t>(dmax(1, dround(frame.width)));
          s.image->height = static_cast<uint32_t>(dmax(1, dround(frame.height)));
        }
      }
      break;
    case kObjectFont:
      s.font = UniquePointer<Font>::make(allocator_, allocator_);
      memory = bool(s.font);
      ok = memory && parse_font(r, s.font.get());
      break;
    case kObjectStringFormat:
      s.format = UniquePointer<StringFormat>::make(allocator_, allocator_);
      memory = bool(s.format);
      ok = memory && parse_string_format(r, s.format.get());
      break;
    case kObjectImageAttributes:
      ok = parse_image_attributes(r, &s.attributes);
      break;
    case kObjectCustomLineCap:
      s.cap = UniquePointer<CustomCap>::make(allocator_, allocator_);
      memory = bool(s.cap);
      ok = memory && parse_custom_cap(r, allocator_, s.cap.get());
      break;
    default:
      break;
  }
  if (!memory) [[unlikely]] return PlayStatus::OutOfMemory;
  if (!ok) [[unlikely]] return PlayStatus::Corrupt;
  s.type = type;
  slots_[id] = static_cast<UniquePointer<Slot>&&>(slot);
  return PlayStatus::Ok;
}

const Brush* EmfPlusPlayer::brush_for(bool color, uint32_t value) {
  last_brush_set_ = true, last_brush_color_ = color, last_brush_value_ = value;
  if (color) {
    solid_.type = kBrushSolid;
    solid_.color = value;
    return &solid_;
  }
  if (value >= kObjectSlots) [[unlikely]] return nullptr;
  const Slot* s = slot(value);
  return s && s->type == kObjectBrush ? s->brush.get() : nullptr;
}

const Pen* EmfPlusPlayer::pen_for(uint32_t id) {
  if (id >= kObjectSlots) [[unlikely]] return nullptr;
  const Slot* s = slot(id);
  if (!s || s->type != kObjectPen) [[unlikely]] return nullptr;
  last_pen_ = int32_t(id);
  return s->pen.get();
}

// --- painting --------------------------------------------------------------------------------------------------------------------------

bool EmfPlusPlayer::make_paint(const Brush& b, const Matrix& w2d, Paint* paint) {
  const bool gamma = (b.flags & kBrushDataIsGammaCorrected) != 0;
  // Brush space -> device: the brush transform, then world to device (or, with DoNotTransform, without the world transform).
  Matrix to_device = w2d;
  if (b.flags & kBrushDataDoNotTransform) {
    const Matrix world = multiply(world_, container_);
    if (world.invertible()) to_device = multiply(world.inverse(), w2d);
  }
  const Matrix brush_to_device = multiply(b.transform, to_device);
  if (b.type != kBrushSolid && b.type != kBrushHatch && !brush_to_device.invertible()) {
    paint->set_solid(0);
    return true;
  }
  switch (b.type) {
    case kBrushSolid:
      paint->set_solid(b.color);
      return true;
    case kBrushHatch:
      paint->set_hatch(b.hatch, b.color, b.color2, origin_x_, origin_y_);
      return true;
    case kBrushTexture: {
      if (!b.texture) [[unlikely]] return false;
      paint->set_texture(b.texture->bitmap.view(), brush_to_device.inverse(), to_wrap(b.wrap), Filter::Bilinear);
      return true;
    }
    case kBrushLinearGradient:
      return paint->set_linear(brush_to_device.inverse(), b.rect, b.color, b.color2, b.blend.view(), b.presets, to_wrap(b.wrap), gamma);
    case kBrushPathGradient: {
      ArrayView<const PointF> boundary = b.boundary.view();
      if (b.flags & kBrushDataPath) {
        Polygons flat(allocator_);
        if (!flatten_path(b.boundary_path, Matrix{}, 0.05, &flat)) [[unlikely]] return false;
        points_.clear();
        if (!points_.append(flat.points.view())) [[unlikely]] return false;
        boundary = points_.view();
      }
      return paint->set_path(brush_to_device.inverse(), boundary, b.centre, b.color, b.surround.view(), b.blend.view(), b.presets, b.focus_x, b.focus_y,
                             to_wrap(b.wrap), gamma);
    }
    default:
      return false;
  }
}

PlayStatus EmfPlusPlayer::fill_device(const Polygons& device, FillRule rule, const Brush& brush, const Mask* extra, bool aa) {
  canvas_.set_clip(clip());
  if (!make_paint(brush, world_to_device(), &paint_)) [[unlikely]] return PlayStatus::OutOfMemory;
  return canvas_.fill(device, rule, aa, paint_, draw_mode(), extra) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

PlayStatus EmfPlusPlayer::fill(const Path& path, FillRule rule, const Brush& brush) {
  polys_.clear();
  if (!flatten_path(path, world_to_device(), kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
  return fill_device(polys_, rule, brush, nullptr, antialias());
}

PlayStatus EmfPlusPlayer::stroke(const Path& path, const Pen& pen) {
  const Matrix w2d = world_to_device();
  // The space the pen is round in: world space through the inverse of the pen transform (a world-unit pen), or device space.
  Matrix stroke_to_device = pen.unit == kUnitWorld ? multiply(pen.transform, w2d) : pen.transform;
  if (!stroke_to_device.invertible()) return PlayStatus::Ok;   // a pen collapsed to nothing
  const Matrix world_to_stroke = multiply(w2d, stroke_to_device.inverse());
  double width = pen.unit == kUnitWorld ? pen.width : pen.width * unit_factor(pen.unit);
  const double k = dsqrt(dabs(stroke_to_device.determinant()));
  if (!(width * k >= 1)) width = 1 / k;   // never thinner than a device pixel (a zero width pen is one pixel wide)
  polys_.clear();
  if (!flatten_path(path, world_to_stroke, kTolerance / k, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
  StrokeStyle style;
  style.width = width;
  style.start_cap = pen.start_cap, style.end_cap = pen.end_cap, style.dash_cap = pen.dash_cap, style.join = pen.join;
  style.miter_limit = pen.miter_limit;
  style.tolerance = kTolerance / k;
  if (pen.custom_start) {
    style.custom_start = &pen.custom_start->shape;
    style.start_cap = kCapCustom;
  }
  if (pen.custom_end) {
    style.custom_end = &pen.custom_end->shape;
    style.end_cap = kCapCustom;
  }
  // The dash pattern (LineStyle) in widths.
  static constexpr double kDash[] = {3, 1}, kDot[] = {1, 1}, kDashDot[] = {3, 1, 1, 1}, kDashDotDot[] = {3, 1, 1, 1, 1, 1};
  double dashes[32];
  uint32_t dash_count = 0;
  ArrayView<const double> pattern;
  switch (pen.line_style) {
    case 1: pattern = ArrayView<const double>(kDash, 2); break;
    case 2: pattern = ArrayView<const double>(kDot, 2); break;
    case 3: pattern = ArrayView<const double>(kDashDot, 4); break;
    case 4: pattern = ArrayView<const double>(kDashDotDot, 6); break;
    case 5: pattern = pen.dashes.view(); break;
    default: break;
  }
  List<double> custom(allocator_);
  if (pattern.size() > 0) {
    bool positive = false;
    for (double d : pattern) positive |= d > 0;
    if (positive) {
      if (pattern.size() <= 32) {
        for (double d : pattern) dashes[dash_count++] = dmax(0, d) * width;
        style.dashes = ArrayView<const double>(dashes, dash_count);
      } else {
        for (double d : pattern)
          if (!custom.push_back(dmax(0, d) * width)) [[unlikely]] return PlayStatus::OutOfMemory;
        style.dashes = custom.view();
      }
      style.dash_offset = pen.dash_offset * width;
    }
  }
  if (pen.compound.count() >= 2) style.compound = pen.compound.view();
  outline_.clear();
  if (!stroker_.stroke(polys_, style, &outline_)) [[unlikely]] return PlayStatus::OutOfMemory;
  outline_.transform(stroke_to_device);
  // PenAlignmentInset on closed figures: the stroke twice as wide, within the figure.
  const Mask* extra = nullptr;
  if (pen.alignment == 1) {
    bool all_closed = polys_.contours.count() > 0;
    for (const Polygons::Contour& c : polys_.contours) all_closed &= c.closed;
    const Surface& t = canvas_.target();
    if (all_closed && t.valid()) {
      style.width = width * 2;
      outline_.clear();
      if (!stroker_.stroke(polys_, style, &outline_)) [[unlikely]] return PlayStatus::OutOfMemory;
      outline_.transform(stroke_to_device);
      Polygons inside(allocator_);
      if (!flatten_path(path, w2d, kTolerance, &inside) || !scratch_mask_.create(t.width, t.height, 0) ||
          !scratch_mask_.set_polygons(canvas_.rasterizer(), inside, FillRule::Alternate, antialias())) [[unlikely]]
        return PlayStatus::OutOfMemory;
      extra = &scratch_mask_;
    }
  }
  return fill_device(outline_, FillRule::Winding, pen.brush, extra, antialias());
}

// --- regions and clipping --------------------------------------------------------------------------------------------------------------

bool EmfPlusPlayer::region_mask(const Region& region, uint32_t node, Mask* out, uint32_t depth) {
  if (node >= region.nodes.count() || depth > kMaxRegionDepth) [[unlikely]] return false;
  const Region::Node& n = region.nodes[node];
  const Matrix w2d = world_to_device();
  switch (n.type) {
    case kNodeEmpty:
      out->set_rect(IRect{});
      return true;
    case kNodeInfinite:
      out->set_rect(IRect{0, 0, int32_t(out->width()), int32_t(out->height())});
      return true;
    case kNodeRect: {
      Polygons p(allocator_);
      const RectF q = n.rect;
      const PointF c[4] = {w2d.apply({q.x, q.y}), w2d.apply({q.right(), q.y}), w2d.apply({q.right(), q.bottom()}), w2d.apply({q.x, q.bottom()})};
      return p.add_contour(c, true) && out->set_polygons(canvas_.rasterizer(), p, FillRule::Alternate, false);
    }
    case kNodePath: {
      if (n.path >= region.paths.count()) [[unlikely]] return false;
      Polygons p(allocator_);
      return flatten_path(*region.paths[n.path], w2d, kTolerance, &p) && out->set_polygons(canvas_.rasterizer(), p, FillRule::Alternate, false);
    }
    default: {
      if (!region_mask(region, n.left, out, depth + 1)) [[unlikely]] return false;
      Mask right(allocator_);
      if (!right.create(out->width(), out->height(), 0) || !region_mask(region, n.right, &right, depth + 1)) [[unlikely]] return false;
      const Mask::Op op = n.type == kNodeAnd ? Mask::Op::Intersect : n.type == kNodeOr ? Mask::Op::Union : n.type == kNodeXor ? Mask::Op::Xor
                          : n.type == kNodeExclude ? Mask::Op::Exclude : Mask::Op::Complement;
      out->combine(right, op);
      return true;
    }
  }
}

PlayStatus EmfPlusPlayer::set_clip(const Mask& shape, uint32_t mode) {
  // The current clip as a mask (none: everything, or the base clip).
  if (!has_clip_) {
    if (!clip_.create(shape.width(), shape.height(), 255)) [[unlikely]] return PlayStatus::OutOfMemory;
    if (base_clip_) clip_.combine(*base_clip_, Mask::Op::Intersect);
    else clip_.recompute_box();
  }
  static constexpr Mask::Op kOps[] = {Mask::Op::Replace, Mask::Op::Intersect, Mask::Op::Union, Mask::Op::Xor, Mask::Op::Exclude, Mask::Op::Complement};
  clip_.combine(shape, kOps[mode]);
  if (base_clip_ && mode != 1) clip_.combine(*base_clip_, Mask::Op::Intersect);
  has_clip_ = true;
  return PlayStatus::Ok;
}

PlayStatus EmfPlusPlayer::save(uint32_t id, bool container) {
  if (saved_.count() >= 4096) [[unlikely]] return PlayStatus::Corrupt;
  UniquePointer<SavedState> s = UniquePointer<SavedState>::make(allocator_, allocator_);
  if (!s) [[unlikely]] return PlayStatus::OutOfMemory;
  s->id = id, s->container = container;
  s->world = world_, s->container_matrix = container_;
  s->page_unit = page_unit_, s->page_scale = page_scale_;
  s->has_clip = has_clip_;
  if (has_clip_ && !s->clip.copy_from(clip_)) [[unlikely]] return PlayStatus::OutOfMemory;
  s->aa = aa_, s->smoothing = smoothing_, s->text_hint = text_hint_, s->interpolation = interpolation_, s->pixel_offset = pixel_offset_;
  s->compositing_mode = compositing_mode_, s->compositing_quality = compositing_quality_, s->text_contrast = text_contrast_;
  s->origin_x = origin_x_, s->origin_y = origin_y_;
  if (!saved_.push_back(static_cast<UniquePointer<SavedState>&&>(s))) [[unlikely]] return PlayStatus::OutOfMemory;
  if (container) {
    // A container starts with the outer transform as its base, the outer clip as its own, and the other settings at their defaults.
    container_ = multiply(world_, container_);
    world_ = Matrix{};
    aa_ = false, smoothing_ = 0, text_hint_ = 0, interpolation_ = 0, pixel_offset_ = 0, compositing_mode_ = 0, compositing_quality_ = 1;
    text_contrast_ = 4;
  }
  return PlayStatus::Ok;
}

PlayStatus EmfPlusPlayer::restore(uint32_t id, bool container) {
  // The most recent state of that index; it and every state saved after it go.
  for (uint64_t i = saved_.count(); i > 0; --i) {
    SavedState& s = *saved_[i - 1];
    if (s.id != id || s.container != container) continue;
    world_ = s.world, container_ = s.container_matrix;
    page_unit_ = s.page_unit, page_scale_ = s.page_scale;
    has_clip_ = s.has_clip;
    if (has_clip_ && !clip_.copy_from(s.clip)) [[unlikely]] return PlayStatus::OutOfMemory;
    aa_ = s.aa, smoothing_ = s.smoothing, text_hint_ = s.text_hint, interpolation_ = s.interpolation, pixel_offset_ = s.pixel_offset;
    compositing_mode_ = s.compositing_mode, compositing_quality_ = s.compositing_quality, text_contrast_ = s.text_contrast;
    origin_x_ = s.origin_x, origin_y_ = s.origin_y;
    while (saved_.count() >= i) (void)saved_.remove_at(saved_.count() - 1);
    return PlayStatus::Ok;
  }
  return PlayStatus::Corrupt;   // no such state
}

// --- images ----------------------------------------------------------------------------------------------------------------------------

PlayStatus EmfPlusPlayer::draw_image(const Image& image, uint32_t attributes, uint32_t src_unit, const RectF& src_in, const PointF dst[3], bool effect) {
  const EffectKind kind = effect ? effect_ : EffectKind::None;
  if (effect) effect_ = EffectKind::None;
  if (src_unit > kUnitMillimeter) [[unlikely]] return PlayStatus::Corrupt;
  // The source rectangle in the picture's pixels (a bitmap has no resolution of its own here: 96 dpi).
  const double k = src_unit == kUnitPixel || src_unit == kUnitWorld || src_unit == kUnitDisplay ? 1 : unit_factor(src_unit) * 96 / dpi_x_;
  const RectF src{src_in.x * k, src_in.y * k, src_in.width * k, src_in.height * k};
  if (src.width == 0 || src.height == 0) return PlayStatus::Ok;
  const Matrix w2d = world_to_device();
  // Picture pixels -> world: the source rectangle onto the parallelogram.
  const PointF ex = (dst[1] - dst[0]) * (1 / src.width), ey = (dst[2] - dst[0]) * (1 / src.height);
  const Matrix image_to_world{ex.x, ex.y, ey.x, ey.y, dst[0].x - src.x * ex.x - src.y * ey.x, dst[0].y - src.x * ex.y - src.y * ey.y};
  const Matrix image_to_device = multiply(image_to_world, w2d);
  if (!image_to_device.invertible() || !image_to_device.finite_values()) return PlayStatus::Ok;
  polys_.clear();
  const PointF area[4] = {w2d.apply(dst[0]), w2d.apply(dst[1]), w2d.apply(dst[1] + dst[2] - dst[0]), w2d.apply(dst[2])};
  if (!polys_.add_contour(area, true)) [[unlikely]] return PlayStatus::OutOfMemory;
  canvas_.set_clip(clip());
  if (image.is_metafile) {
    if (depth_ + 1 >= kMaxMetafileDepth) [[unlikely]] return PlayStatus::Corrupt;
    const PlayStatus s = play_metafile(allocator_, image.metafile.view(), canvas_, text_, image_to_device, &polys_, depth_ + 1);
    canvas_.set_clip(clip());
    return s;
  }
  Wrap wrap = Wrap::Extend;
  uint32_t clamp = 0;
  if (attributes < kObjectSlots) {
    const Slot* s = slot(attributes);
    if (s && s->type == kObjectImageAttributes) {
      wrap = to_wrap(s->attributes.wrap);
      clamp = premultiply(s->attributes.clamp);
    }
  }
  const double shrink = dsqrt(dabs(image_to_device.determinant()));
  Filter filter = Filter::Bilinear;
  switch (interpolation_) {
    case 5: filter = Filter::Nearest; break;
    case 2: case 4: case 7: filter = shrink < 1 ? Filter::Box : Filter::Bicubic; break;
    case 6: filter = shrink < 1 ? Filter::Box : Filter::Bilinear; break;
    default: break;
  }
  const Matrix to_image = image_to_device.inverse();
  if (kind == EffectKind::None) {
    return canvas_.draw_image(polys_, antialias(), image.bitmap.view(), to_image, filter, wrap, clamp, 255, draw_mode()) ? PlayStatus::Ok
                                                                                                                     : PlayStatus::OutOfMemory;
  }
  Bitmap copy(allocator_);
  if (!copy.create(image.bitmap.width, image.bitmap.height)) [[unlikely]] return PlayStatus::OutOfMemory;
  (void)copy.pixels.view().copy_from(image.bitmap.pixels.view());
  uint32_t grown = 0;
  if (!apply_effect(kind, effect_params_.view(), &copy, &grown)) [[unlikely]] return PlayStatus::Corrupt;
  const Matrix shifted = multiply(to_image, Matrix::translation(grown, grown));
  if (grown) {   // the picture grew: the area grows with it
    const Matrix grown_to_device = multiply(Matrix::translation(-double(grown), -double(grown)), image_to_device);
    const double w = copy.width, h = copy.height;
    const PointF big[4] = {grown_to_device.apply({0, 0}), grown_to_device.apply({w, 0}), grown_to_device.apply({w, h}), grown_to_device.apply({0, h})};
    polys_.clear();
    if (!polys_.add_contour(big, true)) [[unlikely]] return PlayStatus::OutOfMemory;
  }
  return canvas_.draw_image(polys_, antialias(), copy.view(), shifted, filter, wrap, clamp, 255, draw_mode()) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

// --- text ------------------------------------------------------------------------------------------------------------------------------

PlayStatus EmfPlusPlayer::draw_glyph_outlines(const Polygons& device, const Brush& brush, const Mask* extra) {
  // Text rendering hints: single bit per pixel (1, 2) aliased, the others antialiased (grey scale).
  const bool aa = !(text_hint_ == 1 || text_hint_ == 2);
  // The text contrast (0 to 12, 4 by default) as a gamma on the coverage: 0 leaves it, higher values darken the strokes.
  const double gamma = 1.0 / (1.0 + text_contrast_ / 24.0);
  for (uint32_t i = 0; i < 256; ++i) contrast_map_[i] = static_cast<uint8_t>(dclamp(fmath::pow(i / 255.0, gamma) * 255 + 0.5, 0, 255));
  canvas_.set_clip(clip());
  if (!make_paint(brush, world_to_device(), &paint_)) [[unlikely]] return PlayStatus::OutOfMemory;
  DrawMode mode = draw_mode();
  if (aa && text_contrast_ != 0) mode.coverage_map = contrast_map_;
  return canvas_.fill(device, FillRule::Winding, aa, paint_, mode, extra) ? PlayStatus::Ok : PlayStatus::OutOfMemory;
}

PlayStatus EmfPlusPlayer::draw_string(uint16_t flags, ConstByteView data) {
  ByteReader r(data);
  const uint32_t brush_value = r.le32(), format_id = r.le32(), length = r.le32();
  RectF rect{read_float(r), read_float(r), 0, 0};
  rect.width = read_float(r), rect.height = read_float(r);
  if (!r.ok() || uint64_t{length} * 2 > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
  const ConstByteView units = r.take(uint64_t{length} * 2);
  const uint8_t font_id = flags & 0xFF;
  const Slot* fs = font_id < kObjectSlots ? slots_[font_id].get() : nullptr;
  const Brush* brush = brush_for(flags & kFlagS, brush_value);
  if (!fs || fs->type != kObjectFont || !brush) [[unlikely]] return PlayStatus::Corrupt;
  const Font& font = *fs->font;
  const StringFormat* format = nullptr;
  if (format_id < kObjectSlots && slots_[format_id] && slots_[format_id]->type == kObjectStringFormat) format = slots_[format_id]->format.get();
  if (!text_ || !text_->available()) return PlayStatus::Ok;   // no font engine: text cannot be drawn
  if (!text_->select(font.family.view(), font.style & 1, font.style & 2)) [[unlikely]] return PlayStatus::OutOfMemory;
  String utf8(allocator_);
  if (!util::append_utf8_from_utf16le(&utf8, units)) [[unlikely]] return PlayStatus::OutOfMemory;
  const double em = font.unit == kUnitWorld ? font.em_size : font.em_size * unit_factor(font.unit) / page_factor();
  if (!(em > 0)) return PlayStatus::Ok;
  const bool vertical = format && (format->flags & 0x2);
  LayoutParams p;
  const double box_w = vertical ? rect.height : rect.width, box_h = vertical ? rect.width : rect.height;
  p.width = box_w / em, p.height = box_h / em;
  List<double> tabs(allocator_);
  if (format) {
    p.alignment = format->alignment, p.line_alignment = format->line_alignment;
    p.right_to_left = format->flags & 0x1;
    p.no_wrap = format->flags & 0x1000;
    p.line_limit = format->flags & 0x2000;
    p.measure_trailing_spaces = format->flags & 0x800;
    p.hotkey = format->hotkey;
    p.leading = format->leading, p.trailing = format->trailing;   // (in ems already: GDI+ margins are fractions of the em)
    p.tracking = format->tracking > 0 ? format->tracking : 1;
    p.trimming = format->trimming;
    p.first_tab = format->first_tab / em;
    for (double t : format->tabs)
      if (!tabs.push_back(t / em)) [[unlikely]] return PlayStatus::OutOfMemory;
    p.tabs = tabs.view();
  } else {   // GDI+'s default format: character trimming, margins of a sixth of the em
    p.trimming = 1;
    p.leading = p.trailing = 1.0 / 6;
  }
  p.vertical = vertical;
  List<PlacedGlyph> glyphs(allocator_);
  List<LayoutLine> lines(allocator_);
  if (!text_->layout(utf8.view(), p, &glyphs, &lines)) [[unlikely]] return PlayStatus::OutOfMemory;
  const Matrix w2d = world_to_device();
  // Layout space (ems from the rectangle's corner) -> world.
  Matrix layout_to_world = multiply(Matrix::scaling(em, em), Matrix::translation(rect.x, rect.y));
  if (vertical) layout_to_world = multiply(multiply(Matrix::scaling(em, em), Matrix::rotation(90)), Matrix::translation(rect.x + rect.width, rect.y));
  const Matrix layout_to_device = multiply(layout_to_world, w2d);
  polys_.clear();
  for (const PlacedGlyph& g : glyphs) {
    const Matrix m = multiply(Matrix::translation(g.x, g.y), layout_to_device);
    if (!text_->outline(g.face, g.glyph, m, kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
  }
  // Underline (the style, or a hot key) and strikeout, as bars of the em's 1/14 (at least a pixel).
  const FaceMetrics fm = text_->metrics();
  const double bar = 1.0 / 14;
  const auto add_bar = [&](double x0, double x1, double y) {
    const PointF c[4] = {layout_to_device.apply({x0, y}), layout_to_device.apply({x1, y}), layout_to_device.apply({x1, y + bar}),
                         layout_to_device.apply({x0, y + bar})};
    return polys_.add_positive(c);
  };
  for (const LayoutLine& line : lines) {
    if ((font.style & 4) && !add_bar(line.x, line.x + line.width, line.y + fm.descent * 0.4)) [[unlikely]] return PlayStatus::OutOfMemory;
    if ((font.style & 8) && !add_bar(line.x, line.x + line.width, line.y - fm.ascent * 0.3)) [[unlikely]] return PlayStatus::OutOfMemory;
  }
  for (const PlacedGlyph& g : glyphs)
    if (g.underline && !add_bar(g.x, g.x + g.advance, g.y + fm.descent * 0.4)) [[unlikely]] return PlayStatus::OutOfMemory;
  // The layout rectangle clips (unless NoClip, or the rectangle has no size).
  const Mask* extra = nullptr;
  const Surface& t = canvas_.target();
  if (!(format && (format->flags & 0x4000)) && rect.width > 0 && rect.height > 0 && t.valid()) {
    Polygons box(allocator_);
    const PointF c[4] = {w2d.apply({rect.x, rect.y}), w2d.apply({rect.right(), rect.y}), w2d.apply({rect.right(), rect.bottom()}),
                         w2d.apply({rect.x, rect.bottom()})};
    if (!box.add_contour(c, true) || !scratch_mask_.create(t.width, t.height, 0) ||
        !scratch_mask_.set_polygons(canvas_.rasterizer(), box, FillRule::Alternate, false)) [[unlikely]]
      return PlayStatus::OutOfMemory;
    extra = &scratch_mask_;
  }
  return draw_glyph_outlines(polys_, *brush, extra);
}

PlayStatus EmfPlusPlayer::draw_driver_string(uint16_t flags, ConstByteView data) {
  ByteReader r(data);
  const uint32_t brush_value = r.le32(), options = r.le32(), matrix_present = r.le32(), count = r.le32();
  if (!r.ok() || count > (1u << 20) || uint64_t{count} * 10 > r.remaining()) [[unlikely]] return PlayStatus::Corrupt;
  const ConstByteView glyph_data = r.take(uint64_t{count} * 2);
  if (!read_points(r, count, false, false, &points_)) [[unlikely]] return PlayStatus::Corrupt;
  Matrix glyph_matrix;
  if (matrix_present && !read_matrix(r, &glyph_matrix)) [[unlikely]] return PlayStatus::Corrupt;
  const uint8_t font_id = flags & 0xFF;
  const Slot* fs = font_id < kObjectSlots ? slots_[font_id].get() : nullptr;
  const Brush* brush = brush_for(flags & kFlagS, brush_value);
  if (!fs || fs->type != kObjectFont || !brush) [[unlikely]] return PlayStatus::Corrupt;
  const Font& font = *fs->font;
  if (!text_ || !text_->available()) return PlayStatus::Ok;
  if (!text_->select(font.family.view(), font.style & 1, font.style & 2)) [[unlikely]] return PlayStatus::OutOfMemory;
  const double em = font.unit == kUnitWorld ? font.em_size : font.em_size * unit_factor(font.unit) / page_factor();
  if (!(em > 0)) return PlayStatus::Ok;
  const bool cmap = options & 0x1, vertical = options & 0x2, realized = options & 0x4;
  // The glyph transform applies to the text before the world transform.
  const Matrix w2d = multiply(glyph_matrix, world_to_device());
  const uint32_t face = text_->primary_face();
  polys_.clear();
  PointF pen = count ? points_[0] : PointF{};
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t value = glyph_data[uint64_t{i} * 2] | uint32_t{glyph_data[uint64_t{i} * 2 + 1]} << 8;
    // With CmapLookup the values are characters; otherwise glyph indices of the font (of the face that stands for it here).
    const uint32_t glyph = cmap ? text_->glyph_for(face, value) : value;
    const PointF at = realized ? pen : points_[i];
    Matrix m = multiply(Matrix::scaling(em, em), Matrix::translation(at.x, at.y));
    if (vertical) m = multiply(multiply(Matrix::scaling(em, em), Matrix::rotation(90)), Matrix::translation(at.x, at.y));
    if (!text_->outline(face, glyph, multiply(m, w2d), kTolerance, &polys_)) [[unlikely]] return PlayStatus::OutOfMemory;
    const double advance = text_->glyph_advance(face, glyph) * em;
    if (vertical) pen.y += advance;
    else pen.x += advance;
  }
  return draw_glyph_outlines(polys_, *brush, nullptr);
}

}  // namespace graphics::metafile
