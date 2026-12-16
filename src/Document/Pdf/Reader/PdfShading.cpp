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

#include "Document/Pdf/Reader/PdfShading.hpp"

namespace document::pdf {

struct Shading::Bits {
  ConstByteView data;
  uint64_t at = 0;   // in bits
  bool at_end() const { return at / 8 >= data.size(); }
  uint32_t take(uint32_t count) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < count; ++i, ++at) v = v << 1 | (at / 8 < data.size() ? data[at / 8] >> (7 - at % 8) & 1 : 0);
    return static_cast<uint32_t>(v);
  }
  void align() { at = (at + 7) & ~uint64_t{7}; }
};

SharedPointer<Shading> Shading::parse(File& file, const Object& object, const Dictionary* resources) {
  const Object whole = file.resolve(object);
  const Dictionary* d = whole.as_dictionary();
  if (!d) return {};
  SharedPointer<Shading> s = SharedPointer<Shading>::make(file.allocator(), file.allocator());
  if (!s) [[unlikely]] return {};
  s->object_ = whole;
  const int64_t type = file.get(d, "ShadingType").as_int();
  s->space_ = ColorSpace::parse(file, d->get("ColorSpace"), resources);
  if (!s->space_ || s->space_->kind() == ColorSpace::Kind::Pattern || type < 1 || type > 7) return {};
  s->type_ = static_cast<uint32_t>(type);
  const auto numbers = [&](StringView key, double* out, uint32_t count) {
    const Object value = file.get(d, key);
    const Array* a = value.as_array();
    if (!a || a->count() < count) return false;
    for (uint32_t i = 0; i < count; ++i) out[i] = file.get(a, i).as_number();
    return true;
  };
  if (!file.get(d, "Function").is_null()) s->function_ = Function::parse(file, d->get("Function"));
  s->has_box_ = numbers("BBox", s->box_, 4);
  double components[ColorSpace::kMaxComponents] = {};
  if (s->space_->components() <= ColorSpace::kMaxComponents && numbers("Background", components, s->space_->components())) {
    s->has_background_ = true;
    s->background_ = 0xFF000000u | s->color_of(components);
  }
  (void)numbers("Domain", s->domain_, type == 1 ? 4 : 2);
  if (type == 1) {
    double m[6];
    if (numbers("Matrix", m, 6)) s->matrix_ = {m[0], m[1], m[2], m[3], m[4], m[5]};
    return s->function_ && s->function_->inputs() == 2 ? s : SharedPointer<Shading>();
  }
  if (type <= 3) {
    if (!numbers("Coords", s->coords_, type == 2 ? 4 : 6)) return {};
    const Object extend = file.get(d, "Extend");
    s->extend_[0] = file.get(extend.as_array(), 0).as_bool();
    s->extend_[1] = file.get(extend.as_array(), 1).as_bool();
    if (!s->function_) return {};
  } else {
    const Object decode = file.get(d, "Decode");
    const Array* a = decode.as_array();
    const uint64_t wanted = 4 + 2 * uint64_t{s->function_ ? 1 : s->space_->components()};
    if (!a || a->count() < wanted || !whole.is_stream()) return {};
    for (uint64_t i = 0; i < wanted; ++i)
      if (!s->values_.push_back(file.get(a, i).as_number())) [[unlikely]] return {};
    if (s->function_) {   // the parameter of the colours is what the vertices have
      s->domain_[0] = s->values_[4];
      s->domain_[1] = s->values_[5];
    }
  }
  if (s->function_) {
    if (s->function_->inputs() != 1 || !s->ramp_.resize(kRamp)) return {};
    for (uint32_t i = 0; i < kRamp; ++i) {
      const double t = s->domain_[0] + (s->domain_[1] - s->domain_[0]) * i / (kRamp - 1);
      double out[Function::kMaxOutputs] = {};
      s->function_->evaluate(&t, out);
      s->ramp_[i] = 0xFF000000u | s->color_of(out);
    }
  }
  return s;
}

bool Shading::box(Point* low, Point* high) const {
  *low = {box_[0] < box_[2] ? box_[0] : box_[2], box_[1] < box_[3] ? box_[1] : box_[3]};
  *high = {box_[0] < box_[2] ? box_[2] : box_[0], box_[1] < box_[3] ? box_[3] : box_[1]};
  return has_box_;
}

bool Shading::prepare(File& file, const Matrix& to_device, const IRect& area) {
  to_device_ = type_ == 1 ? matrix_.then(to_device) : to_device;
  area_ = area;
  flat_ = !to_device_.invert(&from_device_);
  return flat_ || type_ < 4 || draw_mesh(file);
}

uint32_t Shading::ramp(double t) const {
  t = t < 0 ? 0 : t > 1 ? 1 : t;
  return ramp_[static_cast<uint64_t>(t * (kRamp - 1) + 0.5)];
}

uint32_t Shading::axial(Point p) const {
  const double dx = coords_[2] - coords_[0], dy = coords_[3] - coords_[1], length = dx * dx + dy * dy;
  if (length == 0) return 0;
  const double t = ((p.x - coords_[0]) * dx + (p.y - coords_[1]) * dy) / length;
  if ((t < 0 && !extend_[0]) || (t > 1 && !extend_[1])) return 0;
  return ramp(t);
}

// The circle that was painted last over the point: the greatest s for which it lies on the circle between the two (8.7.4.5.4).
uint32_t Shading::radial(Point p) const {
  const double x0 = coords_[0], y0 = coords_[1], r0 = coords_[2], dx = coords_[3] - x0, dy = coords_[4] - y0, dr = coords_[5] - r0;
  const double px = p.x - x0, py = p.y - y0;
  const double a = dx * dx + dy * dy - dr * dr, b = px * dx + py * dy + r0 * dr, c = px * px + py * py - r0 * r0;
  double s[2];
  uint32_t n = 0;
  if (a < 1e-9 && a > -1e-9) {
    if (b != 0) s[n++] = c / (2 * b);
  } else {
    const double d = b * b - a * c;
    if (d < 0) return 0;
    const double root = xps::xps_sqrt(d);
    const double s1 = (b + root) / a, s2 = (b - root) / a;
    s[n++] = s1 > s2 ? s1 : s2;
    s[n++] = s1 > s2 ? s2 : s1;
  }
  for (uint32_t i = 0; i < n; ++i) {
    if (r0 + s[i] * dr < 0 || (s[i] < 0 && !extend_[0]) || (s[i] > 1 && !extend_[1])) continue;
    return ramp(s[i]);
  }
  return 0;
}

uint32_t Shading::by_function(Point p) const {
  if (p.x < domain_[0] || p.x > domain_[1] || p.y < domain_[2] || p.y > domain_[3]) return 0;
  const double in[2] = {p.x, p.y};
  double out[Function::kMaxOutputs] = {};
  function_->evaluate(in, out);
  return 0xFF000000u | color_of(out);
}

void Shading::colors(int32_t y, int32_t x0, ArrayView<uint32_t> out) {
  const uint32_t behind = background_used_ ? background_ : 0;
  for (uint64_t i = 0; i < out.size(); ++i) {
    const int32_t x = x0 + static_cast<int32_t>(i);
    uint32_t c = 0;
    if (type_ >= 4 && !flat_) {
      if (x >= area_.x0 && x < area_.x1 && y >= area_.y0 && y < area_.y1) c = mesh_[static_cast<uint64_t>(y - area_.y0) * static_cast<uint64_t>(area_.x1 - area_.x0) + static_cast<uint64_t>(x - area_.x0)];
    } else if (!flat_) {
      const Point p = from_device_.apply({x + 0.5, y + 0.5});
      c = type_ == 1 ? by_function(p) : type_ == 2 ? axial(p) : radial(p);
    }
    out[i] = c ? c : behind;
  }
}

// ---- Meshes

void Shading::triangle(const Vertex& a, const Vertex& b, const Vertex& c) {
  const double area = (b.at.x - a.at.x) * (c.at.y - a.at.y) - (c.at.x - a.at.x) * (b.at.y - a.at.y);
  if (area == 0 || !(area > -1e15 && area < 1e15)) return;
  const auto low = [](double p, double q, double r) { return p < q ? (p < r ? p : r) : (q < r ? q : r); };
  const double top = low(a.at.y, b.at.y, c.at.y), bottom = -low(-a.at.y, -b.at.y, -c.at.y);
  const int32_t y0 = top - 1 > area_.y0 ? static_cast<int32_t>(top) - 1 : area_.y0, y1 = bottom + 1 < area_.y1 ? static_cast<int32_t>(bottom) + 1 : area_.y1;
  const uint64_t width = static_cast<uint64_t>(area_.x1 - area_.x0);
  for (int32_t y = y0; y < y1; ++y) {
    // Where the row through the pixels' centres crosses the triangle.
    const double cy = y + 0.5;
    double left = 1e30, right = -1e30;
    const Point* p[4] = {&a.at, &b.at, &c.at, &a.at};
    for (uint32_t i = 0; i < 3; ++i) {
      const double ya = p[i]->y, yb = p[i + 1]->y;
      if ((cy < ya && cy < yb) || (cy > ya && cy > yb) || ya == yb) continue;
      const double x = p[i]->x + (p[i + 1]->x - p[i]->x) * (cy - ya) / (yb - ya);
      left = x < left ? x : left;
      right = x > right ? x : right;
    }
    if (left > right || right < area_.x0 || left > area_.x1) continue;
    const int32_t x0 = left - 0.5 <= area_.x0 ? area_.x0 : static_cast<int32_t>(left - 0.5 + 0.9999), x1 = right - 0.5 >= area_.x1 - 1 ? area_.x1 : static_cast<int32_t>(right + 0.5);
    for (int32_t x = x0; x < x1; ++x) {
      const double cx = x + 0.5;
      double wb = ((cx - a.at.x) * (c.at.y - a.at.y) - (c.at.x - a.at.x) * (cy - a.at.y)) / area, wc = ((b.at.x - a.at.x) * (cy - a.at.y) - (cx - a.at.x) * (b.at.y - a.at.y)) / area;
      wb = wb < 0 ? 0 : wb > 1 ? 1 : wb;
      wc = wc < 0 ? 0 : wc > 1 - wb ? 1 - wb : wc;
      const double wa = 1 - wb - wc;
      const auto value = [&](uint32_t i) {
        const double v = wa * static_cast<double>(a.v[i]) + wb * static_cast<double>(b.v[i]) + wc * static_cast<double>(c.v[i]);
        return static_cast<uint32_t>(v < 0 ? 0 : v > kRamp - 1 ? kRamp - 1 : v + 0.5);
      };
      uint32_t color;
      if (function_) {
        const uint32_t i = value(0);
        color = ramp_[i < kRamp ? i : kRamp - 1];
      } else {
        const uint32_t r = value(0), g = value(1), bl = value(2);
        color = 0xFF000000u | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (bl > 255 ? 255 : bl);
      }
      mesh_[static_cast<uint64_t>(y - area_.y0) * width + static_cast<uint64_t>(x - area_.x0)] = color;
    }
  }
}

// `boundary`: the 12 points around the patch, in the order of the file; `inner`: the four inside (p11, p12, p22, p21); `corners`: the colours at boundary points
// 0, 3, 6 and 9.
void Shading::patch(const Point* b, const Point* inner, const Vertex* corners) {
  // p[row][column]: the first index goes with u, the second with v; the boundary runs from p00 along v.
  const Point p[4][4] = {{b[0], b[1], b[2], b[3]}, {b[11], inner[0], inner[1], b[4]}, {b[10], inner[3], inner[2], b[5]}, {b[9], b[8], b[7], b[6]}};
  Point low = b[0], high = b[0];
  for (uint32_t i = 1; i < 12; ++i) {
    low = {b[i].x < low.x ? b[i].x : low.x, b[i].y < low.y ? b[i].y : low.y};
    high = {b[i].x > high.x ? b[i].x : high.x, b[i].y > high.y ? b[i].y : high.y};
  }
  if (!(high.x >= area_.x0 && low.x <= area_.x1 && high.y >= area_.y0 && low.y <= area_.y1)) return;
  const double extent = high.x - low.x > high.y - low.y ? high.x - low.x : high.y - low.y;
  const uint32_t n = extent < 16 ? 4 : extent < 400 ? 4 + static_cast<uint32_t>(extent / 8) : 54;
  const auto at = [&](uint32_t i, uint32_t k) {
    const double u = static_cast<double>(i) / n, v = static_cast<double>(k) / n, u1 = 1 - u, v1 = 1 - v;
    const double bu[4] = {u1 * u1 * u1, 3 * u * u1 * u1, 3 * u * u * u1, u * u * u}, bv[4] = {v1 * v1 * v1, 3 * v * v1 * v1, 3 * v * v * v1, v * v * v};
    Vertex r{};
    for (uint32_t s = 0; s < 4; ++s)
      for (uint32_t t = 0; t < 4; ++t) {
        r.at.x += p[s][t].x * bu[s] * bv[t];
        r.at.y += p[s][t].y * bu[s] * bv[t];
      }
    for (uint32_t c = 0; c < 3; ++c)
      r.v[c] = static_cast<float>(u1 * (v1 * static_cast<double>(corners[0].v[c]) + v * static_cast<double>(corners[1].v[c])) + u * (v1 * static_cast<double>(corners[3].v[c]) + v * static_cast<double>(corners[2].v[c])));
    return r;
  };
  for (uint32_t i = 0; i < n; ++i) {
    Vertex left0 = at(i, 0), left1 = at(i + 1, 0);
    for (uint32_t k = 1; k <= n; ++k) {
      const Vertex right0 = at(i, k), right1 = at(i + 1, k);
      triangle(left0, left1, right0);
      triangle(right0, left1, right1);
      left0 = right0;
      left1 = right1;
    }
  }
}

bool Shading::read_vertex(Bits& bits, Vertex* out, bool point, bool color) {
  if (bits.at_end()) return false;
  const uint32_t coordinate_bits = static_cast<uint32_t>(coords_[0]), component_bits = static_cast<uint32_t>(coords_[1]);
  const auto value = [&](uint32_t size, uint32_t pair) {
    const double full = size >= 32 ? 4294967295.0 : static_cast<double>((uint64_t{1} << size) - 1);
    return values_[pair * 2] + bits.take(size) / full * (values_[pair * 2 + 1] - values_[pair * 2]);
  };
  if (point) {
    const double x = value(coordinate_bits, 0), y = value(coordinate_bits, 1);
    out->at = to_device_.apply({x, y});
  }
  if (color) {
    if (function_) {
      const double t = value(component_bits, 2), span = domain_[1] - domain_[0];
      out->v[0] = static_cast<float>(span != 0 ? (t - domain_[0]) / span * (kRamp - 1) : 0);
      out->v[1] = out->v[2] = 0;
    } else {
      double c[ColorSpace::kMaxComponents] = {};
      for (uint32_t i = 0; i < space_->components(); ++i) c[i] = value(component_bits, 2 + i);
      const uint32_t rgb = color_of(c);
      out->v[0] = static_cast<float>(rgb >> 16 & 255);
      out->v[1] = static_cast<float>(rgb >> 8 & 255);
      out->v[2] = static_cast<float>(rgb & 255);
    }
  }
  return true;
}

bool Shading::draw_mesh(File& file) {
  mesh_.clear();
  if (area_.empty()) return true;
  if (!mesh_.resize(static_cast<uint64_t>(area_.x1 - area_.x0) * static_cast<uint64_t>(area_.y1 - area_.y0))) [[unlikely]] return false;
  const Dictionary* d = object_.as_dictionary();
  ByteBuffer data(allocator_);
  if (!file.decode(object_, &data)) [[unlikely]] return false;
  const int64_t coordinate = file.get(d, "BitsPerCoordinate").as_int(), component = file.get(d, "BitsPerComponent").as_int(), flag = file.get(d, "BitsPerFlag").as_int(8);
  if (coordinate < 1 || coordinate > 32 || component < 1 || component > 16 || flag < 1 || flag > 8) return true;
  coords_[0] = static_cast<double>(coordinate);
  coords_[1] = static_cast<double>(component);
  Bits bits{data.view()};
  if (type_ == 4) {
    Vertex v[3] = {};
    while (!bits.at_end()) {
      const uint32_t f = bits.take(static_cast<uint32_t>(flag)) & 3;
      Vertex fresh{};
      if (!read_vertex(bits, &fresh, true, true)) break;
      bits.align();
      if (f == 0) {
        v[0] = fresh;
        for (uint32_t i = 1; i < 3; ++i) {
          (void)bits.take(static_cast<uint32_t>(flag));
          if (!read_vertex(bits, &v[i], true, true)) return true;
          bits.align();
        }
      } else {
        if (f == 1) v[0] = v[1];
        v[1] = v[2];
        v[2] = fresh;
      }
      triangle(v[0], v[1], v[2]);
    }
    return true;
  }
  if (type_ == 5) {
    const int64_t columns = file.get(d, "VerticesPerRow").as_int();
    if (columns < 2 || columns > 1 << 20) return true;
    List<Vertex> above(allocator_), row(allocator_);
    while (!bits.at_end()) {
      row.clear();
      for (int64_t i = 0; i < columns; ++i) {
        Vertex v{};
        if (!read_vertex(bits, &v, true, true)) return true;
        bits.align();
        if (!row.push_back(v)) [[unlikely]] return false;
      }
      for (uint64_t i = 0; i + 1 < above.count(); ++i) {
        triangle(above[i], above[i + 1], row[i]);
        triangle(above[i + 1], row[i], row[i + 1]);
      }
      above.clear();
      if (!above.append(row.view())) [[unlikely]] return false;
    }
    return true;
  }
  Point b[12] = {}, inner[4] = {};
  Vertex corners[4] = {};
  bool first = true;
  while (!bits.at_end()) {
    uint32_t f = bits.take(static_cast<uint32_t>(flag)) & 3;
    if (first) f = 0;
    first = false;
    uint32_t from = 0, color = 0;
    if (f != 0) {   // a side shared with the patch before
      const Point side[4] = {b[f * 3], b[f * 3 + 1], b[f * 3 + 2], b[(f * 3 + 3) % 12]};
      const Vertex c0 = corners[f], c1 = corners[(f + 1) % 4];
      for (uint32_t i = 0; i < 4; ++i) b[i] = side[i];
      corners[0] = c0;
      corners[1] = c1;
      from = 4;
      color = 2;
    }
    Vertex v{};
    for (uint32_t i = from; i < 12; ++i) {
      if (!read_vertex(bits, &v, true, false)) return true;
      b[i] = v.at;
    }
    if (type_ == 7) {
      for (Point& p : inner) {
        if (!read_vertex(bits, &v, true, false)) return true;
        p = v.at;
      }
    } else {
      const Point p00 = b[0], p01 = b[1], p02 = b[2], p03 = b[3], p13 = b[4], p23 = b[5], p33 = b[6], p32 = b[7], p31 = b[8], p30 = b[9], p20 = b[10], p10 = b[11];
      const auto mix = [](Point a, Point b1, Point b2, Point c1, Point c2, Point d1, Point d2, Point e) {
        return Point{(-4 * a.x + 6 * (b1.x + b2.x) - 2 * (c1.x + c2.x) + 3 * (d1.x + d2.x) - e.x) / 9, (-4 * a.y + 6 * (b1.y + b2.y) - 2 * (c1.y + c2.y) + 3 * (d1.y + d2.y) - e.y) / 9};
      };
      inner[0] = mix(p00, p01, p10, p03, p30, p31, p13, p33);
      inner[1] = mix(p03, p02, p13, p00, p33, p32, p10, p30);
      inner[2] = mix(p33, p32, p23, p30, p03, p02, p20, p00);
      inner[3] = mix(p30, p31, p20, p33, p00, p01, p23, p03);
    }
    for (uint32_t i = color; i < 4; ++i)
      if (!read_vertex(bits, &corners[i], false, true)) return true;
    bits.align();
    patch(b, inner, corners);
  }
  return true;
}

}  // namespace document::pdf
