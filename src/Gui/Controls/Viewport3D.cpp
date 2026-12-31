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

#include "Gui/Controls/Viewport3D.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Math/FloatMath.hpp"

namespace gui {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr float kFocal = 2.41421356f;        // 1 / tan(45 / 2 degrees)
constexpr float kTanHalfFov = 0.41421356f;   // tan(45 / 2 degrees)
constexpr float kNear = 0.05f;
constexpr float kFarDepth = -1e30f;

float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
float absf(float v) { return v < 0 ? -v : v; }
int32_t absi(int32_t v) { return v < 0 ? -v : v; }
float minf(float a, float b) { return a < b ? a : b; }
float maxf(float a, float b) { return a > b ? a : b; }

model3d::Vec3 light_direction() {
  model3d::Vec3 n;
  (void)model3d::normalize({-0.35f, -0.55f, 0.75f}, &n);
  return n;
}

uint32_t scaled_color(uint32_t color, float factor) {
  if (factor < 0) factor = 0;
  if (factor > 1.5f) factor = 1.5f;
  const auto channel = [&](int shift) {
    uint32_t c = (color >> shift) & 0xFF;
    c = static_cast<uint32_t>(static_cast<float>(c) * factor + 0.5f);
    return c > 255 ? 255u : c;
  };
  return 0xFF000000u | (channel(16) << 16) | (channel(8) << 8) | channel(0);
}

// The part of the segment (x0, y0) - (x1, y1) inside [0, max_x] x [0, max_y], as t in [0, 1].
bool clip_segment(float* x0, float* y0, float* x1, float* y1, float max_x, float max_y, float* key0, float* key1) {
  const float dx = *x1 - *x0, dy = *y1 - *y0;
  float t0 = 0, t1 = 1;
  const float dk = *key1 - *key0, k0 = *key0;
  auto edge = [&](float p, float q) {
    if (p == 0) return q >= 0;
    const float r = q / p;
    if (p < 0) {
      if (r > t1) return false;
      if (r > t0) t0 = r;
    } else {
      if (r < t0) return false;
      if (r < t1) t1 = r;
    }
    return true;
  };
  if (!edge(-dx, *x0) || !edge(dx, max_x - *x0) || !edge(-dy, *y0) || !edge(dy, max_y - *y0)) return false;
  const float nx0 = *x0 + dx * t0, ny0 = *y0 + dy * t0;
  const float nx1 = *x0 + dx * t1, ny1 = *y0 + dy * t1;
  *x0 = nx0, *y0 = ny0, *x1 = nx1, *y1 = ny1;
  *key0 = k0 + dk * t0;
  *key1 = k0 + dk * t1;
  return true;
}

}  // namespace

Viewport3D::Viewport3D(allocators::IAllocator& allocator) : Control(allocator) {}

Viewport3D::~Viewport3D() {
  release_view(allocator(), pixels_);
  release_view(allocator(), depth_);
}

void Viewport3D::set_scene(model3d::Scene* scene) {
  UiGuard lock(this);
  scene_ = scene;
  drag_ = Drag::None;
  refresh();
}

void Viewport3D::refresh() {
  UiGuard lock(this);
  dirty_ = true;
  invalidate();
}

void Viewport3D::set_tool(ViewportTool tool) {
  UiGuard lock(this);
  if (tool_ == tool) return;
  tool_ = tool;
  fire(tool_changed_);
  invalidate();
}

void Viewport3D::set_wireframe(bool wireframe) {
  UiGuard lock(this);
  if (wireframe_ == wireframe) return;
  wireframe_ = wireframe;
  refresh();
}

bool Viewport3D::has_shift() const {
  const Window* win = window();
  return win && (win->held_modifiers() & hardware::modifier::kShift);
}

void Viewport3D::set_camera(float yaw_degrees, float pitch_degrees, float distance, const model3d::Vec3& target) {
  UiGuard lock(this);
  yaw_ = yaw_degrees;
  pitch_ = clampf(pitch_degrees, -90.0f, 90.0f);
  distance_ = clampf(distance, 0.3f, 2000.0f);
  target_ = target;
  drag_ = Drag::None;
  refresh();
}

void Viewport3D::reset_camera() {
  UiGuard lock(this);
  yaw_ = 35;
  pitch_ = 25;
  distance_ = 7;
  target_ = {0, 0, 0};
  perspective_ = true;
  preset_ = ViewPreset::Perspective;
  drag_ = Drag::None;
  refresh();
}

void Viewport3D::set_view(ViewPreset preset) {
  UiGuard lock(this);
  preset_ = preset;
  target_ = {0, 0, 0};
  yaw_ = 35;
  pitch_ = 25;
  distance_ = 7;
  perspective_ = preset == ViewPreset::Perspective;
  switch (preset) {
    case ViewPreset::Perspective: break;
    case ViewPreset::Front: yaw_ = 0; pitch_ = 0; break;
    case ViewPreset::Top: yaw_ = 0; pitch_ = 90; break;
    case ViewPreset::Side: yaw_ = 90; pitch_ = 0; break;
  }
  drag_ = Drag::None;
  refresh();
}

void Viewport3D::frame_all() {
  UiGuard lock(this);
  bool any = false;
  model3d::Vec3 center{0, 0, 0};
  if (scene_) {
    for (uint64_t i = 0; i < scene_->object_count(); ++i) {
      const model3d::Object3D* o = scene_->object(i);
      if (!o || !o->visible) continue;
      for (uint64_t v = 0; v < o->mesh.vertex_count(); ++v) {
        const model3d::Vec3 p = o->to_world(o->mesh.vertices()[v]);
        if (!any) {
          center = p;
          any = true;
        } else {
          center += p;
        }
      }
    }
  }
  if (!any) {
    target_ = {0, 0, 0};
    distance_ = 7;
    refresh();
    return;
  }
  uint64_t total = 0;
  for (uint64_t i = 0; i < scene_->object_count(); ++i) {
    const model3d::Object3D* o = scene_->object(i);
    if (o && o->visible) total += o->mesh.vertex_count();
  }
  if (total > 0) center = center / static_cast<float>(total);
  float radius = 0;
  for (uint64_t i = 0; i < scene_->object_count(); ++i) {
    const model3d::Object3D* o = scene_->object(i);
    if (!o || !o->visible) continue;
    for (uint64_t v = 0; v < o->mesh.vertex_count(); ++v) {
      const model3d::Vec3 p = o->to_world(o->mesh.vertices()[v]);
      const float d = model3d::length(p - center);
      if (d > radius) radius = d;
    }
  }
  if (radius < 0.1f) radius = 0.1f;
  target_ = center;
  distance_ = clampf(radius * kFocal * 1.3f, 0.5f, 2000.0f);
  refresh();
}

Viewport3D::Basis Viewport3D::make_basis() const {
  Basis b;
  const double yaw = static_cast<double>(yaw_) * kPi / 180.0;
  const double pitch = static_cast<double>(pitch_) * kPi / 180.0;
  const double cp = fmath::cos(pitch), sp = fmath::sin(pitch);
  const double sy = fmath::sin(yaw), cy = fmath::cos(yaw);
  const model3d::Vec3 offset{static_cast<float>(cp * sy), static_cast<float>(-cp * cy), static_cast<float>(sp)};
  b.eye = target_ + offset * distance_;
  model3d::normalize(target_ - b.eye, &b.forward);
  model3d::Vec3 world_up;
  if (absf(pitch_) > 89.5f) world_up = pitch_ > 0 ? model3d::Vec3(0, 1, 0) : model3d::Vec3(0, -1, 0);
  else world_up = {0, 0, 1};
  if (!model3d::normalize(model3d::cross(b.forward, world_up), &b.right)) {
    (void)model3d::normalize(model3d::cross(b.forward, model3d::Vec3(1, 0, 0)), &b.right);
  }
  b.up = model3d::cross(b.right, b.forward);
  b.focal = kFocal;
  return b;
}

float Viewport3D::ortho_scale() const {
  if (height_ == 0 || distance_ <= 0) return 1;
  return kFocal * (static_cast<float>(height_) * 0.5f) / distance_;
}

Viewport3D::CamPoint Viewport3D::to_camera(const Basis& basis, const model3d::Vec3& world) {
  const model3d::Vec3 d = world - basis.eye;
  return {model3d::dot(d, basis.right), model3d::dot(d, basis.up), model3d::dot(d, basis.forward)};
}

bool Viewport3D::project(const Basis& basis, const CamPoint& point, ScreenPoint* out) const {
  if (!out || width_ == 0 || height_ == 0) return false;
  if (!(point.z >= kNear)) return false;
  const float hw = static_cast<float>(width_) * 0.5f, hh = static_cast<float>(height_) * 0.5f;
  if (perspective_) {
    const float scale = basis.focal * hh / point.z;
    out->x = hw + point.x * scale;
    out->y = hh - point.y * scale;
    out->key = 1.0f / point.z;
  } else {
    const float scale = basis.focal * hh / distance_;
    out->x = hw + point.x * scale;
    out->y = hh - point.y * scale;
    out->key = -point.z;
  }
  out->ok = out->x == out->x && out->y == out->y && out->key == out->key;
  return out->ok;
}

bool Viewport3D::project_world(const Basis& basis, const model3d::Vec3& world, ScreenPoint* out) const {
  return project(basis, to_camera(basis, world), out);
}

uint32_t Viewport3D::pixel(int32_t x, int32_t y) const {
  if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ || static_cast<uint32_t>(y) >= height_ || pixels_.empty()) return 0;
  return pixels_[static_cast<uint64_t>(y) * width_ + static_cast<uint32_t>(x)];
}

bool Viewport3D::world_to_view(const model3d::Vec3& world, int32_t* x, int32_t* y) const {
  ScreenPoint p;
  if (!project_world(make_basis(), world, &p)) return false;
  if (p.x < -2e9f || p.x > 2e9f || p.y < -2e9f || p.y > 2e9f) return false;
  if (x) *x = static_cast<int32_t>(p.x < 0 ? p.x - 0.5f : p.x + 0.5f);
  if (y) *y = static_cast<int32_t>(p.y < 0 ? p.y - 0.5f : p.y + 0.5f);
  return true;
}

void Viewport3D::resize_buffers(uint32_t width, uint32_t height) {
  release_view(allocator(), pixels_);
  release_view(allocator(), depth_);
  surface_ = graphics::Surface();
  width_ = height_ = 0;
  if (width == 0 || height == 0 || width > kMaxViewSide || height > kMaxViewSide) return;
  const uint64_t count = static_cast<uint64_t>(width) * height;
  pixels_ = allocate_view<uint32_t>(allocator(), count);
  depth_ = allocate_view<float>(allocator(), count);
  if (pixels_.empty() || depth_.empty()) {
    release_view(allocator(), pixels_);
    release_view(allocator(), depth_);
    return;
  }
  width_ = width;
  height_ = height;
  surface_.pixels = pixels_;
  surface_.width = width;
  surface_.height = height;
  surface_.pitch = width;
  surface_.format = graphics::Format::B8G8R8A8Unorm;
}

void Viewport3D::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.shadow);
  painter.bevel(all, true);
  if (background_ != t.dark || grid_color_ != t.shadow || axis_x_color_ != t.error || axis_y_color_ != t.information || axis_z_color_ != t.warning ||
      selection_color_ != t.selection_text)
    dirty_ = true;
  const int32_t view_w = static_cast<int32_t>(bounds_.width) - 2 * kBorder;
  const int32_t view_h = static_cast<int32_t>(bounds_.height) - 2 * kBorder;
  const uint32_t w = view_w > 0 ? static_cast<uint32_t>(view_w < static_cast<int32_t>(kMaxViewSide) ? view_w : static_cast<int32_t>(kMaxViewSide)) : 0;
  const uint32_t h = view_h > 0 ? static_cast<uint32_t>(view_h < static_cast<int32_t>(kMaxViewSide) ? view_h : static_cast<int32_t>(kMaxViewSide)) : 0;
  if (w != width_ || h != height_) {
    resize_buffers(w, h);
    dirty_ = true;
  }
  if (w == 0 || h == 0) return;
  if (pixels_.empty()) {
    painter.fill({kBorder, kBorder, w, h}, t.dark);
    return;
  }
  if (dirty_) render(t);
  painter.image(surface_, {0, 0, width_, height_}, kBorder, kBorder);
  if (focused()) painter.focus_frame({1, 1, bounds_.width - 2, bounds_.height - 2});
}

uint32_t Viewport3D::shade(uint32_t color, const model3d::Vec3& normal) const {
  const float l = absf(model3d::dot(normal, light_direction()));
  const float factor = 0.25f + 0.75f * l;
  return scaled_color(color & 0x00FFFFFFu, factor);
}

void Viewport3D::fill_triangle(const ScreenPoint& a, const ScreenPoint& b, const ScreenPoint& c, uint32_t color) {
  if (!a.ok || !b.ok || !c.ok || pixels_.empty()) return;
  float min_x = minf(a.x, minf(b.x, c.x)), max_x = maxf(a.x, maxf(b.x, c.x));
  float min_y = minf(a.y, minf(b.y, c.y)), max_y = maxf(a.y, maxf(b.y, c.y));
  if (max_x < 0 || max_y < 0 || min_x >= static_cast<float>(width_) || min_y >= static_cast<float>(height_)) return;
  const int32_t x0 = static_cast<int32_t>(min_x < 0 ? 0 : min_x);
  const int32_t y0 = static_cast<int32_t>(min_y < 0 ? 0 : min_y);
  const int32_t x1 = static_cast<int32_t>(max_x >= static_cast<float>(width_) ? static_cast<float>(width_) - 1 : max_x);
  const int32_t y1 = static_cast<int32_t>(max_y >= static_cast<float>(height_) ? static_cast<float>(height_) - 1 : max_y);
  const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
  if (!(absf(area) > 1e-7f)) return;
  const float sign = area < 0 ? -1.0f : 1.0f;
  for (int32_t y = y0; y <= y1; ++y) {
    const float py = static_cast<float>(y) + 0.5f;
    for (int32_t x = x0; x <= x1; ++x) {
      const float px = static_cast<float>(x) + 0.5f;
      const float e0 = ((px - b.x) * (c.y - b.y) - (py - b.y) * (c.x - b.x)) * sign;
      if (e0 < 0) continue;
      const float e1 = ((px - c.x) * (a.y - c.y) - (py - c.y) * (a.x - c.x)) * sign;
      if (e1 < 0) continue;
      const float e2 = ((px - a.x) * (b.y - a.y) - (py - a.y) * (b.x - a.x)) * sign;
      if (e2 < 0) continue;
      const float inv = 1.0f / (absf(area));
      const float key = (e0 * a.key + e1 * b.key + e2 * c.key) * inv;
      const uint64_t at = static_cast<uint64_t>(y) * width_ + static_cast<uint32_t>(x);
      if (key > depth_[at]) {
        depth_[at] = key;
        pixels_[at] = color;
      }
    }
  }
}

void Viewport3D::draw_line(const Basis& basis, const model3d::Vec3& from, const model3d::Vec3& to, uint32_t color, bool depth_test) {
  if (pixels_.empty() || width_ == 0 || height_ == 0) return;
  CamPoint a = to_camera(basis, from), b = to_camera(basis, to);
  const bool a_in = a.z >= kNear, b_in = b.z >= kNear;
  if (!a_in && !b_in) return;
  if (a_in != b_in) {
    const float t = (kNear - a.z) / (b.z - a.z);
    CamPoint cross_point;
    cross_point.x = a.x + (b.x - a.x) * t;
    cross_point.y = a.y + (b.y - a.y) * t;
    cross_point.z = kNear;
    if (a_in) b = cross_point;
    else a = cross_point;
  }
  ScreenPoint p0, p1;
  if (!project(basis, a, &p0) || !project(basis, b, &p1)) return;
  float x0 = p0.x, y0 = p0.y, x1 = p1.x, y1 = p1.y, k0 = p0.key, k1 = p1.key;
  if (!clip_segment(&x0, &y0, &x1, &y1, static_cast<float>(width_) - 1.0f, static_cast<float>(height_) - 1.0f, &k0, &k1)) return;
  const float dx = x1 - x0, dy = y1 - y0;
  const int32_t steps = static_cast<int32_t>(maxf(absf(dx), absf(dy)));
  for (int32_t i = 0; i <= steps; ++i) {
    const float t = steps > 0 ? static_cast<float>(i) / static_cast<float>(steps) : 0;
    const int32_t x = static_cast<int32_t>(x0 + dx * t + 0.5f), y = static_cast<int32_t>(y0 + dy * t + 0.5f);
    if (x < 0 || y < 0 || x >= static_cast<int32_t>(width_) || y >= static_cast<int32_t>(height_)) continue;
    const uint64_t at = static_cast<uint64_t>(y) * width_ + static_cast<uint32_t>(x);
    if (depth_test) {
      const float key = k0 + (k1 - k0) * t;
      const float bias = perspective_ ? (key > 0 ? key * 0.006f : 0) : 0.02f;
      if (key + bias < depth_[at]) continue;
    }
    pixels_[at] = color;
  }
}

void Viewport3D::draw_object(const Theme& theme, const Basis& basis, uint64_t index, bool selected) {
  const model3d::Object3D* object = scene_->object(index);
  if (!object || !object->visible) return;
  const uint32_t color = object->color;
  const uint32_t edge_color = selected ? selection_color_ : (wireframe_ ? color : scaled_color(color & 0x00FFFFFFu, 0.35f));
  const model3d::Vec3 light = light_direction();
  for (uint64_t f = 0; f < object->mesh.face_count(); ++f) {
    const model3d::Face& face = object->mesh.faces()[f];
    model3d::Vec3 world[4];
    for (uint8_t k = 0; k < face.count; ++k) world[k] = object->to_world(object->mesh.vertices()[face.index(k)]);
    if (!wireframe_) {
      model3d::Vec3 normal;
      const model3d::Vec3 raw = model3d::cross(world[1] - world[0], world[2] - world[0]);
      if (model3d::normalize(raw, &normal)) {
        const float l = absf(model3d::dot(normal, light));
        const uint32_t face_color = scaled_color(color & 0x00FFFFFFu, 0.25f + 0.75f * l);
        const uint32_t triangle_count = face.count == 4 ? 2 : 1;
        for (uint32_t t = 0; t < triangle_count; ++t) {
          const model3d::Vec3& wa = world[0];
          const model3d::Vec3& wb = t == 0 ? world[1] : world[2];
          const model3d::Vec3& wc = t == 0 ? world[2] : world[3];
          CamPoint poly[3] = {to_camera(basis, wa), to_camera(basis, wb), to_camera(basis, wc)};
          CamPoint clipped[4];
          int count = 0;
          for (int i = 0; i < 3; ++i) {
            const CamPoint& cur = poly[i];
            const CamPoint& prev = poly[(i + 2) % 3];
            const bool cur_in = cur.z >= kNear, prev_in = prev.z >= kNear;
            if (cur_in != prev_in) {
              const float alpha = (kNear - prev.z) / (cur.z - prev.z);
              CamPoint at;
              at.x = prev.x + (cur.x - prev.x) * alpha;
              at.y = prev.y + (cur.y - prev.y) * alpha;
              at.z = kNear;
              if (count < 4) clipped[count++] = at;
            }
            if (cur_in && count < 4) clipped[count++] = cur;
          }
          ScreenPoint projected[4];
          for (int i = 0; i < count; ++i) (void)project(basis, clipped[i], &projected[i]);
          for (int i = 1; i + 1 < count; ++i) fill_triangle(projected[0], projected[i], projected[i + 1], face_color);
        }
      }
    }
    for (uint8_t k = 0; k < face.count; ++k) {
      const uint8_t next = static_cast<uint8_t>((k + 1) % face.count);
      draw_line(basis, world[k], world[next], edge_color, !wireframe_);
    }
  }
  (void)theme;
}

void Viewport3D::render(const Theme& theme) {
  background_ = theme.dark;
  grid_color_ = theme.shadow;
  axis_x_color_ = theme.error;
  axis_y_color_ = theme.information;
  axis_z_color_ = theme.warning;
  selection_color_ = theme.selection_text;
  dirty_ = false;
  if (pixels_.empty() || depth_.empty() || width_ == 0 || height_ == 0) return;
  const uint64_t count = static_cast<uint64_t>(width_) * height_;
  for (uint64_t i = 0; i < count; ++i) {
    pixels_[i] = background_;
    depth_[i] = kFarDepth;
  }
  const Basis basis = make_basis();
  // The ground grid on z = 0, with the axes in their colours.
  constexpr int32_t kGridExtent = 10;
  for (int32_t i = -kGridExtent; i <= kGridExtent; ++i) {
    if (i == 0) continue;
    draw_line(basis, {static_cast<float>(i), -static_cast<float>(kGridExtent), 0}, {static_cast<float>(i), static_cast<float>(kGridExtent), 0}, grid_color_, false);
    draw_line(basis, {-static_cast<float>(kGridExtent), static_cast<float>(i), 0}, {static_cast<float>(kGridExtent), static_cast<float>(i), 0}, grid_color_, false);
  }
  draw_line(basis, {-static_cast<float>(kGridExtent), 0, 0}, {static_cast<float>(kGridExtent), 0, 0}, axis_x_color_, false);
  draw_line(basis, {0, -static_cast<float>(kGridExtent), 0}, {0, static_cast<float>(kGridExtent), 0}, axis_y_color_, false);
  draw_line(basis, {0, 0, 0}, {0, 0, 3}, axis_z_color_, false);
  if (!scene_) return;
  for (uint64_t i = 0; i < scene_->object_count(); ++i) {
    draw_object(theme, basis, i, scene_->selected_index() == static_cast<int32_t>(i));
  }
}

bool Viewport3D::view_point(const MouseArgs& args, int32_t* x, int32_t* y) const {
  const int32_t vx = args.x - kBorder, vy = args.y - kBorder;
  if (width_ == 0 || height_ == 0 || vx < 0 || vy < 0 || static_cast<uint32_t>(vx) >= width_ || static_cast<uint32_t>(vy) >= height_) return false;
  *x = vx;
  *y = vy;
  return true;
}

int32_t Viewport3D::pick_at(int32_t x, int32_t y) const {
  if (!scene_ || width_ == 0 || height_ == 0 || x < 0 || y < 0 || static_cast<uint32_t>(x) >= width_ || static_cast<uint32_t>(y) >= height_) return -1;
  const Basis basis = make_basis();
  const float hw = static_cast<float>(width_) * 0.5f, hh = static_cast<float>(height_) * 0.5f;
  const float sx = static_cast<float>(x) + 0.5f, sy = static_cast<float>(y) + 0.5f;
  model3d::Vec3 origin, direction;
  if (perspective_) {
    const float nx = (sx - hw) / (basis.focal * hh), ny = (hh - sy) / (basis.focal * hh);
    direction = basis.forward + basis.right * nx + basis.up * ny;
    if (!model3d::normalize(direction, &direction)) return -1;
    origin = basis.eye;
  } else {
    const float scale = basis.focal * hh / distance_;
    origin = basis.eye + basis.right * ((sx - hw) / scale) + basis.up * ((hh - sy) / scale);
    direction = basis.forward;
  }
  int32_t best_index = -1;
  float best_t = 1e30f;
  for (uint64_t i = 0; i < scene_->object_count(); ++i) {
    const model3d::Object3D* object = scene_->object(i);
    if (!object || !object->visible) continue;
    for (uint64_t f = 0; f < object->mesh.face_count(); ++f) {
      const model3d::Face& face = object->mesh.faces()[f];
      model3d::Vec3 w[4];
      for (uint8_t k = 0; k < face.count; ++k) w[k] = object->to_world(object->mesh.vertices()[face.index(k)]);
      auto hit = [&](const model3d::Vec3& a, const model3d::Vec3& b, const model3d::Vec3& c) {
        const model3d::Vec3 e1 = b - a, e2 = c - a;
        const model3d::Vec3 pvec = model3d::cross(direction, e2);
        const float det = model3d::dot(e1, pvec);
        if (absf(det) < 1e-8f) return;
        const float inv = 1.0f / det;
        const model3d::Vec3 tvec = origin - a;
        const float u = model3d::dot(tvec, pvec) * inv;
        if (u < 0 || u > 1) return;
        const model3d::Vec3 qvec = model3d::cross(tvec, e1);
        const float v = model3d::dot(direction, qvec) * inv;
        if (v < 0 || u + v > 1) return;
        const float t = model3d::dot(e2, qvec) * inv;
        if (t > 1e-4f && t < best_t) {
          best_t = t;
          best_index = static_cast<int32_t>(i);
        }
      };
      hit(w[0], w[1], w[2]);
      if (face.count == 4) hit(w[0], w[2], w[3]);
    }
  }
  return best_index;
}

void Viewport3D::on_mouse_down(const MouseArgs& args) {
  if (!scene_) return;
  int32_t vx = 0, vy = 0;
  if (!view_point(args, &vx, &vy)) return;
  down_x_ = last_x_ = vx;
  down_y_ = last_y_ = vy;
  drag_moved_ = false;
  if (args.button == MouseButton::Middle) {
    drag_ = has_shift() ? Drag::Pan : Drag::Orbit;
    drag_yaw_ = yaw_;
    drag_pitch_ = pitch_;
    drag_target_ = target_;
    return;
  }
  if (args.button != MouseButton::Left) return;
  if (tool_ == ViewportTool::Select) {
    const int32_t hit = pick_at(vx, vy);
    const int32_t old = scene_->selected_index();
    scene_->select(hit);
    if (scene_->selected_index() != old) fire(selection_changed_);
    refresh();
    return;
  }
  const model3d::Object3D* selected = scene_->selected_object();
  if (!selected) return;
  drag_index_ = scene_->selected_index();
  start_position_ = selected->position;
  start_rotation_ = selected->rotation;
  start_scale_ = selected->scale;
  drag_ = tool_ == ViewportTool::Move ? Drag::Translate : tool_ == ViewportTool::Rotate ? Drag::Rotate : Drag::Scale;
}

void Viewport3D::update_tool_drag(int32_t view_x, int32_t view_y) {
  if (!scene_ || drag_index_ < 0) {
    drag_ = Drag::None;
    return;
  }
  model3d::Object3D* object = scene_->object(static_cast<uint64_t>(drag_index_));
  if (!object) {
    drag_ = Drag::None;
    return;
  }
  const int32_t dx = view_x - down_x_, dy = view_y - down_y_;
  if (!drag_moved_) {
    if (absi(dx) + absi(dy) < 2) return;
    if (!scene_->checkpoint()) return;   // (no undo step could be kept: leave the object as it was)
    drag_moved_ = true;
  }
  const Basis basis = make_basis();
  if (drag_ == Drag::Translate) {
    float depth = perspective_ ? model3d::dot(object->position - basis.eye, basis.forward) : distance_;
    if (depth < 0.05f) depth = 0.05f;
    const float wpp = 2.0f * kTanHalfFov * depth / static_cast<float>(height_ > 0 ? height_ : 1);
    const model3d::Vec3 delta = basis.right * (static_cast<float>(dx) * wpp) + basis.up * (-static_cast<float>(dy) * wpp);
    object->position = start_position_ + delta;
  } else if (drag_ == Drag::Rotate) {
    object->rotation.x = start_rotation_.x + static_cast<float>(dy) * 0.5f;
    object->rotation.y = start_rotation_.y;
    object->rotation.z = start_rotation_.z + static_cast<float>(dx) * 0.5f;
  } else if (drag_ == Drag::Scale) {
    float factor = 1.0f + static_cast<float>(dx - dy) * 0.005f;
    factor = clampf(factor, 0.05f, 50.0f);
    object->scale = start_scale_ * factor;
  }
  refresh();
  fire(scene_changed_);
}

void Viewport3D::on_mouse_move(const MouseArgs& args) {
  if (drag_ == Drag::None) return;
  const int32_t vx = args.x - kBorder, vy = args.y - kBorder;
  if (drag_ == Drag::Orbit) {
    yaw_ -= static_cast<float>(vx - last_x_) * 0.45f;
    pitch_ = clampf(pitch_ + static_cast<float>(vy - last_y_) * 0.45f, -90.0f, 90.0f);
    last_x_ = vx;
    last_y_ = vy;
    refresh();
  } else if (drag_ == Drag::Pan) {
    const Basis basis = make_basis();
    const float depth = perspective_ ? distance_ : distance_;
    const float wpp = 2.0f * kTanHalfFov * depth / static_cast<float>(height_ > 0 ? height_ : 1);
    target_ -= basis.right * (static_cast<float>(vx - last_x_) * wpp);
    target_ += basis.up * (static_cast<float>(vy - last_y_) * wpp);
    last_x_ = vx;
    last_y_ = vy;
    refresh();
  } else {
    update_tool_drag(vx, vy);
    last_x_ = vx;
    last_y_ = vy;
  }
}

void Viewport3D::on_mouse_up(const MouseArgs&) {
  drag_ = Drag::None;
  drag_index_ = -1;
  drag_moved_ = false;
}

void Viewport3D::on_mouse_wheel(const MouseArgs& args) {
  if (args.wheel == 0) return;
  int32_t notches = args.wheel > 0 ? args.wheel : -args.wheel;
  if (notches > 6) notches = 6;
  for (int32_t i = 0; i < notches; ++i) distance_ *= args.wheel > 0 ? 0.9f : 1.111111f;
  distance_ = clampf(distance_, 0.3f, 2000.0f);
  refresh();
}

bool Viewport3D::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  if (args.modifiers & hardware::modifier::kControl) return false;
  switch (args.usage) {
    case key::kLeft: yaw_ -= 10; refresh(); return true;
    case key::kRight: yaw_ += 10; refresh(); return true;
    case key::kUp: pitch_ = clampf(pitch_ + 10, -90.0f, 90.0f); refresh(); return true;
    case key::kDown: pitch_ = clampf(pitch_ - 10, -90.0f, 90.0f); refresh(); return true;
    case 0x4A: frame_all(); return true;   // Home
    case 0x2E: case 0x57:
      distance_ = clampf(distance_ * 0.9f, 0.3f, 2000.0f);
      refresh();
      return true;
    case 0x2D: case 0x56:
      distance_ = clampf(distance_ * 1.111111f, 0.3f, 2000.0f);
      refresh();
      return true;
    default: return false;
  }
}

CursorShape Viewport3D::cursor_shape(int32_t, int32_t) const {
  if (tool_ == ViewportTool::Move) return CursorShape::Move;
  if (tool_ == ViewportTool::Select) return CursorShape::Arrow;
  return CursorShape::Crosshair;
}

void Viewport3D::describe(ControlDescription* out) const {
  out->is("3D view");
  String text(allocator());
  if (!text.append_uint(scene_ ? scene_->object_count() : 0) || !text.append(" objects, ")) return;
  if (wireframe_) (void)text.append("wireframe");
  else (void)text.append("solid");
  if (!perspective_) (void)text.append(", orthographic");
  out->holds(text.view());
}

}  // namespace gui
